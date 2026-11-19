#ifndef GODOTJS_V8_GLOBAL_INIT_H
#define GODOTJS_V8_GLOBAL_INIT_H
#include "jsb_v8_pch.h"

#include "../node/jsb_node.h"

namespace jsb::impl
{
#if !JSB_WITH_NODE
#error "V8's platform, ICU data and V8::Initialize are owned by Node in this module (see impl/node/jsb_node.cpp); the standalone V8 backend is not part of this branch."
#endif

    // 进程级的 V8 只初始化一次，这件事整体交给 Node：platform（连同后台编译线程池）、
    // ICU 语言数据、V8::Initialize 都在 Node 的包里。这里自己再建一份 platform、或者
    // 多跑一次 V8::Initialize，V8 都不认（它只认第一个 platform）。
    // ICU 也不用管：Node 的语言数据编在它自己的库里，运行时不需要 icudtl.dat。
    struct GlobalInitialize
    {
        GlobalInitialize()
        {
            jsb_ensure(Node::initialize());
        }

        static v8::Platform* get_platform()
        {
            // 谁先来拿 platform，谁就把进程级初始化跑一遍（这个静态局部变量就是入口）
            static GlobalInitialize global_initialize;
            return Node::platform();
        }

        static void init()
        {
            jsb_ensure(get_platform());
        }
    };

}
#endif
