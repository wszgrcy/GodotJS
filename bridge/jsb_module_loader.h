#ifndef GODOTJS_MODULE_LOADER_H
#define GODOTJS_MODULE_LOADER_H

#include "jsb_module.h"

namespace jsb
{
    class Environment;

    /**
     * 引擎自带的模块（不靠文件的那几个：`godot`、`godot-jsb`）。
     *
     * 这类模块的导出对象由 C++ 现场造，一份环境里只造一次：不管从 Node 的 require 还是从别处取，
     * 拿到的都是同一个对象。
     */
    class IModuleLoader
    {
    public:
        virtual ~IModuleLoader() = default;

        /**
         * 造出（或者取回已经造好的）导出对象。返回空表示失败，异常已经挂在 isolate 上。
         */
        virtual v8::Local<v8::Value> load(Environment* p_env) = 0;

        /// 这个模块的导出表是不是普通 JS 对象，即属性名能不能列出来。
        /// ES 模块的具名 import 要求加载前就报得出导出名，列不出名字时只能取默认导出。
        /// `godot` 与 `godot-jsb` 是运行时现造的代理对象（类按需生成），所以它们返 false。
        virtual bool has_named_exports() const { return true; }
    };

}
#endif
