#ifndef GODOTJS_BRIDGE_MODULE_LOADER_H
#define GODOTJS_BRIDGE_MODULE_LOADER_H

#include "jsb_module_loader.h"

namespace jsb
{
    // internal module 'godot-jsb'
    class BridgeModuleLoader : public IModuleLoader
    {
    public:
        virtual ~BridgeModuleLoader() override = default;

        virtual bool load(Environment* p_env, JavaScriptModule& p_module) override;

        /// 导出表是运行时现造出来的对象，链接 ES 模块时列不全导出名
        virtual bool has_named_exports() const override { return false; }
    };

}

#endif
