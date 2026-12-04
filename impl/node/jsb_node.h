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
        // Node 那边替一个 Environment 记住的东西：它建的 isolate 数据、libuv 循环、node 的 require。
        // 定义在 jsb_node.cpp 里，外面只拿指针，免得 node 的头文件扩散到整个模块。
        struct NodeState;

        // Node 的进程级状态（V8 的 platform、线程池、共用的 libuv 循环）。整个进程建一次。
        //
        // 为什么不能像 V8 模式那样自己建 platform：Node 的库里有大量代码假定
        // “当前 isolate 一定在 MultiIsolatePlatform 上登记过”，没登记的 isolate 一进
        // Node 的代码就会撞上断言。所以 GodotJS 里所有 isolate（包括 Worker、Shadow 这些
        // 不用 node: 模块的）都得登记到这一份 platform 上。
        class Node
        {
        public:
            // 建 platform 并 v8::V8::Initialize()。重复调用只生效一次，返回是否可用。
            static bool initialize();
            static node::MultiIsolatePlatform* platform();

            // 主环境用的 libuv 循环（就是进程共用的那个 uv_default_loop）。
            static uv_loop_t* main_loop();

            // ---- 主环境：isolate / context / node::Environment 都由 node 建 ----

            // 建 isolate，同时 new 出这个 Environment 的 NodeState 交出去（调用方负责释放）。
            static NodeState* create_main_isolate(v8::Isolate*& r_isolate);
            static v8::Local<v8::Context> create_context(NodeState* state, v8::Isolate* isolate);
            // 跑完 node 的自举。之后 process、Buffer、node: 内置模块就都能用了。
            static bool start_main(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context);
            // 停掉 node 环境并释放它的 isolate 数据，但先不动 isolate 本身。
            // 调用时 isolate 与 context 必须还处于已 Entered 状态（process 的 exit 钩子在这里跑）。
            static void stop_main(NodeState* state, v8::Isolate* isolate);

            // ---- 非主环境（Worker / Shadow）：只用 node 带的那份 V8 ----
            // isolate 在这里建：登记到 platform 上必须落在 Allocate 与 Initialize 之间，
            // 先 Isolate::New() 再登记已经晚了（V8 初始化这个 isolate 时就要用 platform）。
            // dedicated_loop = true 时给这个 isolate 单独建一个 libuv 循环（Worker 在自己的线程上，
            // 不能跟主线程共用一个循环）。
            static NodeState* attach(v8::Isolate*& r_isolate, const v8::Isolate::CreateParams& p_params, bool dedicated_loop);

            // ---- 收尾与每帧 ----

            // 释放 isolate，同时把 state 一起释放（state 之后不能再使用）。登记过 platform 的 isolate
            // 必须走这里：它会先解除登记再释放，内部已经包含了 isolate 自身的释放，不要再 Dispose()。
            // 调用时当前线程不能还进入着这个 isolate。
            static void dispose_isolate(NodeState* state, v8::Isolate* isolate);

            // 转一轮 libuv 任务 + 取回 node 线程池做完的后台任务。每帧一次，缺了它
            // setTimeout、fs 的异步回调、Promise 都不会兑现。
            // context 收 Global：调用方那一帧未必已经开着 HandleScope，句柄只能在 scope 里读。
            static void pump(NodeState* state, v8::Isolate* isolate, const v8::Global<v8::Context>& context);

            // node 的 require。GodotJS 自己的 require 处理不了 node: 内置模块和真实磁盘上的
            // node_modules，就转给它。返回空表示这个环境没有 node 环境（Worker/Shadow）。
            static v8::Local<v8::Function> get_require(NodeState* state, v8::Isolate* isolate);

            // 打开 node 自带的 DevTools 调试口（ws://127.0.0.1:<p_port>）。p_wait 为真时会卡到
            // 前端连上来。只能在项目脚本还没加载的时候叫，迟了先前编译的脚本在 DevTools
            // 里看不到。返回 false = 这个环境没有 node 环境，或者开启失败。
            static bool open_devtools(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context,
                uint16_t p_port, bool p_wait);
        };
    }
}

#endif
#endif
