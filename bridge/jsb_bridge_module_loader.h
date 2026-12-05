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

        virtual v8::Local<v8::Value> load(Environment* p_env) override;

        /// 导出表是运行时现造出来的对象，链接 ES 模块时列不全导出名
        virtual bool has_named_exports() const override { return false; }

    private:
        // 导出表只造一次，重复 require 拿到的必须是同一份
        v8::Global<v8::Value> exports_;
    };

}

#endif
