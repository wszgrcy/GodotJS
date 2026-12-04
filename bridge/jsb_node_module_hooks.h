#ifndef GODOTJS_NODE_MODULE_HOOKS_H
#define GODOTJS_NODE_MODULE_HOOKS_H

#include "jsb_bridge_pch.h"

#if JSB_WITH_NODE

namespace jsb
{
    class Environment;

    // 给 Node 的模块加载器装上 res:// / user:// 的加载钩子。
    //
    // Node 自己的文件系统读不到 Godot 的虚拟路径，所以碰到这两种前缀的说明符时，由钩子用 Godot 的
    // FileAccess 把源码读出来交回 Node，说明符解析、类型剥离、编译执行仍然全部由 Node 完成。
    // 其余说明符（node: 内置模块、磁盘上的 node_modules、GodotJS 自己的 godot / godot-jsb）
    // 一律交回原路，不走这里。
    //
    // 只能装一次，而且要等全局 require 和 Node 的自举都就绪之后再装：Environment 构造函数末尾调。
    // 调用时当前线程要已经进入着这个环境的 isolate 与 context。
    // 返回 false 表示这个环境没有 Node 环境（Shadow 环境只是给编辑器后台读脚本类名用的），没装。
    bool install_node_module_hooks(Environment* p_env);
}

#endif // JSB_WITH_NODE

#endif // GODOTJS_NODE_MODULE_HOOKS_H
