#ifndef GODOTJS_NODE_LOADER_H
#define GODOTJS_NODE_LOADER_H

#include "jsb_bridge_pch.h"

#if JSB_WITH_NODE

namespace jsb
{
    class Environment;

    /**
     * C++ 这边跟 Node 的模块加载器说话的那几扇窗，都收在这个文件里。
     * 加载钩子本身在 bridge/jsb_node_module_hooks.cpp。
     */

    /**
     * 把说明符交给 Node 的 require，拿回导出对象。
     *
     * 读文件、套 CommonJS 的模块外壳、`require.cache`、循环依赖、ES 模块、`.ts` 剥类型
     * 全部在 Node 那边一次做完。Node 的 require 是同步的，能一次把整条依赖链读+链接+求值完，
     * 跟 Godot 读脚本的节奏一致。
     *
     * 带顶层 await 的模块 Node 不让 require，在 Godot 这边也只能报错：读脚本没有异步入口，
     * 而异步的 import() 是下面那个动态导入回调在负责，绕不回 Node。
     *
     * 返回 false 表示失败，异常已经挂在 isolate 上。
     */
    bool require_module_via_node(Environment* p_env, const String& p_specifier, v8::Local<v8::Value>& r_exports);

    /**
     * 让 Node 把这份模块忘掉，下一次 require 重新读文件、重新执行（编辑器里改了脚本之后热重载用）。
     * 返回是否真的清掉了。ES 模块的模块图 Node 没留清除入口，那份只能等下次启动。
     */
    bool forget_module_via_node(Environment* p_env, const String& p_module_id);

    /**
     * 这个模块直接 require 进来的那互文件（只一层），交回的是资源路径。
     * 导出打包要顺着依赖把文件收齐；这份关系直读 Node 自己的模块图，GodotJS 不另建一份。
     * 返回 false 表示问不到（这个模块没跑过，或者本环境没有 Node）。
     */
    bool list_module_children_via_node(Environment* p_env, const String& p_module_id, Vector<String>& r_files);

    /**
     * 给 isolate 登记脚本用的动态 import 回调，`Environment::init` 里调一次。
     *
     * 脚本（不是 ES 模块）里写 `import(...)` 时，node 准备的回调要求发起方带着 node 那套
     * host-defined options，GodotJS 的脚本没有，交过去只会报「没提供动态 import 回调」，
     * 所以这里自己登记一份：把引用方的地址和说明符原样交给钩子那边统一处理，
     * ES 模块最终仍是 Node 的加载器在跑。
     * ES 模块里写的 import() 不经这里——模块自己的记录带着 node 那份回调。
     */
    void install_node_esm_dynamic_import(Environment* p_env);
}

#endif // JSB_WITH_NODE

#endif // GODOTJS_NODE_LOADER_H
