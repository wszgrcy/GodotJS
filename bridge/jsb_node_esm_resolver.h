#ifndef GODOTJS_NODE_ESM_RESOLVER_H
#define GODOTJS_NODE_ESM_RESOLVER_H

#include "jsb_bridge_pch.h"

#if JSB_WITH_NODE

#include "jsb_module.h"

namespace jsb
{
    class Environment;

    /**
     * 读一个要靠 Node 剥类型的脚本：整个依赖图交给 Node 自带的模块加载器，
     * 拿到的导出（ES 模块的命名空间 / CommonJS 的 module.exports）挂回 `p_module.exports`。
     *
     * 文件位置与模块格式都在加载钩子那边判（见 bridge/jsb_node_module_hooks.cpp），
     * 本文件只负责跟 JS 侧的入口说话。
     *
     * Node 的加载器把整个依赖图一次求值完，没有「先编译、稍后再求值」这一档。
     */
    bool load_module_via_node(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module);

    /**
     * 给 isolate 登记脚本用的动态 import 回调，`Environment::init` 里调一次。
     *
     * 脚本（不是 ES 模块）里写 `import(...)` 时，node 准备的回调要求发起方带着 node 那套
     * host-defined options，GodotJS 的脚本没有，交过去只会报「没提供动态 import 回调」，
     * 所以这里自己登记一份：把引用方的资源路径和引用原样交给钩子那边统一处理，
     * ES 模块最终仍是 Node 的加载器在跑。
     * ES 模块里写的 import() 不经这里——模块自己的记录带着 node 那份回调。
     */
    void install_node_esm_dynamic_import(Environment* p_env);
}

#endif // JSB_WITH_NODE

#endif // GODOTJS_NODE_ESM_RESOLVER_H
