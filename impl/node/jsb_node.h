#ifndef GODOTJS_NODE_RUNTIME_H
#define GODOTJS_NODE_RUNTIME_H

#include "../../jsb.config.h"

#if JSB_WITH_NODE

#include "../v8/jsb_v8_pch.h"

#include <node.h>
#include <uv.h>

namespace jsb
{
    namespace impl
    {
        // Node 那边替一个 Environment 记住的东西：它建的 isolate 数据与 libuv 循环。
        // 定义在 jsb_node.cpp 里，外面只拿指针，免得 node 的头文件扩散到整个模块。
        struct NodeState;

        // Node 的进程级状态（V8 的 platform、线程池、共用的 libuv 循环）。整个进程建一次。
        //
        // 为什么不能像 V8 模式那样自己建 platform：Node 的库里有大量代码假定
        // “当前 isolate 一定在 MultiIsolatePlatform 上登记过”，没登记的 isolate 一进
        // Node 的代码就会撞上断言。所以 GodotJS 里每一份 isolate 都登记在这一份 platform 上。
        class Node
        {
        public:
            // 建 platform 并 v8::V8::Initialize()。重复调用只生效一次，返回是否可用。
            static bool initialize();
            static node::MultiIsolatePlatform* platform();

            // ---- 每个环境一套：isolate / context / node 环境 ----

            // 建 isolate，同时 new 出这个 Environment 的 NodeState 交出去（调用方负责释放）。
            // isolate 在这里建：登记到 platform 上必须落在 Allocate 与 Initialize 之间，
            // 先 Isolate::New() 再登记已经晚了（V8 初始化这个 isolate 时就要用 platform）。
            //
            // dedicated_loop = true 给这个环境单独建一个 libuv 循环。主环境用进程共用的那个；
            // 跑在别的线程上的环境（Shadow）必须自己一个，两个线程同时转同一个循环会把 libuv
            // 的内部队列打坏。
            static NodeState* create_isolate(v8::Isolate*& r_isolate, bool dedicated_loop);

            static v8::Local<v8::Context> create_context(NodeState* state, v8::Isolate* isolate);

            // 跑完 node 的自举。之后 process、Buffer、node: 内置模块、module.registerHooks 才可用。
            //
            // p_background_thread = true 说明这份环境跑在 Godot 的后台线程上（Shadow）。
            // node 分不出这件事，会把这份环境当成主线程；start 负责把它说清，见 jsb_node.cpp 里的
            // make_thread_identity_unanswerable。
            static bool start(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context, bool p_background_thread);

            // 停掉 node 环境并释放它的 isolate 数据，但先不动 isolate 本身。
            // 调用时 isolate 与 context 必须还处于已 Entered 状态（process 的 exit 钩子在这里跑）。
            static void stop(NodeState* state, v8::Isolate* isolate);

            // ---- 收尾与每帧 ----

            // 释放 isolate，同时把 state 一起释放（state 之后不能再使用）。登记过 platform 的 isolate
            // 必须走这里：它会先解除登记再释放，内部已经包含了 isolate 自身的释放，不要再 Dispose()。
            // 调用时当前线程不能还进入着这个 isolate。
            static void dispose_isolate(NodeState* state, v8::Isolate* isolate);

            // 转一轮 libuv 任务 + 取回 node 线程池做完的后台任务 + 清一次微任务队列。
            // 主环境每帧一次；缺了它 setTimeout、fs 的异步回调、await 的后半段都不会兑现。
            // context 收 Global：调用方那一帧未必已经开着 HandleScope，句柄只能在 scope 里读。
            static void pump(NodeState* state, v8::Isolate* isolate, const v8::Global<v8::Context>& context);

            // 打开 node 自带的 DevTools 调试口（前端是 Chrome DevTools）。p_port 的取值跟设置项一致：
            // 0 = 引擎自己挑一个空闲端口（最多试 AUTO_DEBUGGER_PORT_ATTEMPTS 次，每次尝试都打进日志），
            // 其他正数 = 就试这个端口。p_wait 为真时会卡到前端连上来。只能在项目脚本还没加载的时候叫，
            // 迟了先前编译的脚本在 DevTools 里看不到。
            // 返回 true = 端口上真的有人监听了（开之前先试绑一次、开完再试绑一次，两次都认账才算开成），
            // 实际生效的地址（Node 自己报的那一份）写进 r_url；
            // 返回 false = 没开成，失败原因（哪个端口、为什么）写进 r_error。
            static bool open_devtools(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context,
                int32_t p_port, bool p_wait, String& r_url, String& r_error);
        };
    }
}

#endif
#endif
