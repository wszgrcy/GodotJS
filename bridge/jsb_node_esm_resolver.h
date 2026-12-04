#ifndef GODOTJS_NODE_ESM_RESOLVER_H
#define GODOTJS_NODE_ESM_RESOLVER_H

#include "jsb_bridge_pch.h"

#if JSB_WITH_NODE

#include "jsb_module_resolver.h"

namespace jsb
{
    /**
     * ES 模块的模块解析器：解析与求值整个交给 Node 自带的 ESM 加载器。
     *
     * 走这里的文件：`.mjs`，以及那些被自己那份 package.json 声明为 `"type": "module"` 的 `.js`。
     * 其余 `.js` / `.cjs` / `.json` 仍由 `DefaultModuleResolver` 按 CommonJS 加载。
     *
     * 本文件只负责跟 JS 侧的入口说话（让 Node 的加载器去读 `res://` / `user://` 里的文件、
     * 把拿到的命名空间挂回 JavaScriptModule）；读文件、判断模块格式这些事都在钩子那边，
     * 见 bridge/jsb_node_module_hooks.cpp。
     */
    class NodeESMModuleResolver : public DefaultModuleResolver
    {
    public:
        virtual bool get_source_info(const String& p_module_id, ModuleSourceInfo& r_source_info) override;

        /** 见 `IModuleResolver::load`：Node 的加载器把整个依赖图一次求值完，`p_defer_esm_evaluation` 用不上 */
        virtual bool load(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module, bool p_defer_esm_evaluation = false) override;
    };

    /**
     * 给 isolate 登记脚本用的动态 import 回调，`Environment::init` 里调一次。
     *
     * 脚本（不是 ES 模块）里写 `import(...)` 时，node 准备的回调要求发起方带着 node 那套
     * host-defined options，GodotJS 的脚本没有，交过去只会报「没提供动态 import 回调」，
     * 所以这里自己登记一份：把引用方的资源路径和引用原样交给 `Environment::_load_module`，
     * 由它按 GodotJS 的解析规则找模块（ES 模块最终仍是 Node 的加载器在跑）。
     * ES 模块里写的 import() 不经这里——模块自己的记录带着 node 那份回调。
     */
    void install_node_esm_dynamic_import(Environment* p_env);

    /**
     * 这个源文件是否该按 ES 模块读（`.mjs` / `.mts` / `.cts`，或包声明 `"type": "module"` 的 `.js`）。
     * 用来决定 GodotJS 脚本里的 `import` 声明走哪条路。
     */
    bool is_node_esm_source_path(const String& p_path);
}

#endif // JSB_WITH_NODE

#endif // GODOTJS_NODE_ESM_RESOLVER_H
