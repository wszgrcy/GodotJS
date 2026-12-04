#include "jsb_builtins.h"

#include "jsb_environment.h"

namespace jsb
{
    void Builtins::_require(const v8::FunctionCallbackInfo<v8::Value>& info)
    {
        JSB_BENCHMARK_SCOPE(JSRealm, _require);
        v8::Isolate* isolate = info.GetIsolate();
        v8::Local<v8::Context> context = isolate->GetCurrentContext();

        if (info.Length() != 1)
        {
            jsb_throw(isolate, "bad argument");
            return;
        }

        const v8::Local<v8::Value> arg0 = info[0];
        if (!arg0->IsString())
        {
            jsb_throw(isolate, "bad argument");
            return;
        }

        // read parent module id from magic data
        const String parent_id = impl::Helper::to_string(isolate, info.Data());
        const String module_id = impl::Helper::to_string(isolate, arg0);
        Environment* env = Environment::wrap(context);

        // the impl should return an empty string for null or undefined value
        jsb_check(!info.Data()->IsNullOrUndefined() || parent_id.is_empty());
        jsb_check(!arg0->IsNullOrUndefined() || module_id.is_empty());

        if (const JavaScriptModule* module = env->_load_module(parent_id, module_id))
        {
            info.GetReturnValue().Set(module->exports);
            return;
        }
        JSB_LOG(Error, "can not load module '%s' (with parent '%s')", module_id, parent_id);
    }

}
