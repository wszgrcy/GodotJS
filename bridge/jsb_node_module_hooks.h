#ifndef GODOTJS_NODE_MODULE_HOOKS_H
#define GODOTJS_NODE_MODULE_HOOKS_H

#include "jsb_bridge_pch.h"

namespace jsb
{
    /**
     * 这个名字是不是内嵌模块：源码在构建时嵌进了引擎二进制，项目目录里没有对应的文件（表在
     * jsb_node_module_hooks.cpp）。内嵌源里的条目名跟模块名一样，所以预设列表里用这个名字就能认出
     * 这些条目 —— 它们不是文件，导出资源时不该当文件打包。
     */
    bool is_embedded_module_name(const String& p_name);

    /**
     * 运行期内嵌模块的名字表（`godot.lib.api`、`jsb.core` 这些）。
     * 导出浏览器产物时要把这几份源码一并发出去：浏览器读不到引擎二进制里嵌的东西。
     */
    void get_embedded_runtime_module_names(Vector<String>& r_names);

    /** 读一份内嵌模块的源码（构建时嵌进引擎二进制的那份）；没这个名字返回 false */
    bool read_embedded_module_source(const String& p_name, String& r_source);

    /** 说明符解析的结果：文件在哪、是什么模块格式 */
    struct ModuleSourceLocation
    {
        // 命中的文件，资源路径（`res://` / `user://` 开头）。为空表示没找到。
        String path;

        // Node 判出来的模块格式：`commonjs` / `module` / `module-typescript` / `json` ...
        // 为空表示这个扩展形没有明说，按 CommonJS 处理。
        String format;

        // 管这个文件的 package.json（按目录一层层往上找到的第一份），没有就是空。
        // 导出资源时要连它一起进包，不然运行时没得判。
        String package_json;

        bool found() const { return !path.is_empty(); }
    };
}

#if JSB_WITH_NODE

namespace jsb
{
    class Environment;

    // 给 Node 的模块加载器装上 res:// / user:// 的加载钩子。
    //
    // Node 自己的文件系统读不到 Godot 的虚拟路径，所以碰到这两种前缀的说明符时，由钩子用 Godot 的
    // FileAccess 把源码读出来交回 Node，说明符解析、类型剥离、编译执行仍然全部由 Node 完成。
    //
    // 只能装一次，而且要等全局 require 和 Node 的自举都就绪之后再装：Environment 构造函数末尾调。
    // 调用时当前线程要已经进入着这个环境的 isolate 与 context。
    // 返回 false 表示钩子没装上去（原因已经报错出去），这份环境的模块解析只能回退到引擎自己那一份。
    bool install_node_module_hooks(Environment* p_env);

    /**
     * 说明符 → 文件位置与模块格式，全工程只有这一份判定（见钩子脚本里的 `jsb.node.module.find`）。
     *
     * 引擎的 require、静态 import、动态 import 都问它，三方才不会把同一个说明符算成不同文件。
     * 内置模块（`godot` / `godot-jsb` / `node:xxx`）没有文件，返回空结果，那是引擎的 require 自己收的。
     *
     * @param p_referrer 引用方的资源路径（或者钩子造的 file:// 地址），可以为空
     */
    ModuleSourceLocation resolve_module_source(Environment* p_env, const String& p_specifier, const String& p_referrer);
}

#endif // JSB_WITH_NODE

#endif // GODOTJS_NODE_MODULE_HOOKS_H
