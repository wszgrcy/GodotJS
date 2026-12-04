#ifndef GODOTJS_GODOT_MODULE_LOADER_H
#define GODOTJS_GODOT_MODULE_LOADER_H

#include "jsb_module_loader.h"

namespace jsb
{
    // a lazy loader for Godot classes (and singletons/constants)
    class GodotModuleLoader : public IModuleLoader
    {
    public:
        virtual ~GodotModuleLoader() override = default;

        virtual bool load(Environment* p_env, JavaScriptModule& p_module) override;

        /// 导出表是个代理：属性（引擎类）第一次读到时才造出来，链接 ES 模块时列不全
        virtual bool has_named_exports() const override { return false; }

    private:
        v8::Local<v8::Object> _get_loader_proxy(Environment* p_env);

        v8::Global<v8::Object> loader_;

    };

}

#endif
