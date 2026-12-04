#ifndef GODOTJS_MODULE_LOADER_H
#define GODOTJS_MODULE_LOADER_H

#include "jsb_module.h"

namespace jsb
{
    class Environment;

    // resolve module with a name already known when registering to runtime
    class IModuleLoader
    {
    public:
        virtual ~IModuleLoader() = default;

        virtual bool load(Environment* p_env, JavaScriptModule& p_module) = 0;

        /// 这个模块的导出表是不是普通 JS 对象，即属性名能不能列出来。
        /// ES 模块的具名 import 要求加载前就报得出导出名，列不出名字时只能取默认导出。
        /// `godot` 与 `godot-jsb` 是运行时现造的代理对象（类按需生成），所以它们返 false。
        virtual bool has_named_exports() const { return true; }
    };

}
#endif
