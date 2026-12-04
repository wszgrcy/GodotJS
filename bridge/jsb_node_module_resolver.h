#ifndef GODOTJS_NODE_MODULE_RESOLVER_H
#define GODOTJS_NODE_MODULE_RESOLVER_H

#include "jsb_module_resolver.h"

namespace jsb
{
    /**
     * 把 `node:` 开头的模块交给 Node 自己的 require 去加载（node:fs、node:crypto 这些内置模块）。
     *
     * 只认带前缀的写法。不带前缀的 `fs`、`path` 与项目 node_modules 里的包名撞车时没有唯一答案，
     * 所以一律要求写 `node:fs`（Node 官方也推荐带前缀）。
     */
    class NodeModuleResolver : public IModuleResolver
    {
    public:
        // p_prefix_only = true 时只收 `node:` 前缀的写法。这条路径没有歧义，可以抢在 res:// 那一串
        // 查找之前；不带前缀的 `fs`、`os` 留给排到最后的那一份，让项目里同名的文件/包先命中。
        explicit NodeModuleResolver(bool p_prefix_only = false) :
            prefix_only_(p_prefix_only)
        {}

        virtual bool get_source_info(Environment* p_env, const String& p_referrer, const String& p_module_id, ModuleSourceInfo& r_source_info) override;

        virtual bool load(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module, bool p_defer_esm_evaluation = false) override;

    private:
        bool prefix_only_;
    };
}

#endif
