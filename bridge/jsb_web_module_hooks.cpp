#include "jsb_web_module_hooks.h"

#if JSB_WITH_WEB

#include "jsb_environment.h"

#include "../impl/web/jsb_web_interop.h"
#include "core/io/resource_loader.h"
#include "../internal/jsb_macros.h"

namespace jsb
{
    namespace
    {
        /** 浏览器桥只支持一个引擎，engine_id 就是这份 isolate 的运行时编号 */
        jsb::impl::JSRuntime engine_id_of(Environment* p_env)
        {
            return p_env->get_isolate()->rt();
        }

        /**
         * 浏览器构建里的 `require`：什么都不读，只把「这份构建没有 Node 的模块系统」说清楚。
         * 模块只能由浏览器自己取、自己执行（原生 ES 模块），这边没有也不该有第二套模块执行器。
         */
        void require_not_available_callback(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            String specifier;
            if (info.Length() > 0 && info[0]->IsString())
            {
                const v8::HandleScope handle_scope(isolate);
                specifier = impl::Helper::to_string(isolate, info[0]);
            }
            impl::Helper::throw_error(isolate, jsb_format(
                "`require` reads no module in this build: a web build has no Node module system (tried '%s'). "
                "Use ES modules instead: `import x from \"./x.js\"` or `const x = await import(\"./x.js\")`",
                specifier));
        }
    } // namespace

    void install_web_module_hooks(Environment* env)
    {
        // 导出器生成的 godot.js / godot-jsb.js 里那句取引擎自带模块的调用得有落点，不然连引擎自己的模块都读不进来
        install_engine_module_loader_global(env);

        v8::Isolate* isolate = env->get_isolate();
        const v8::Local<v8::Context> context = env->get_context();
        const v8::Local<v8::Function> require_func = JSB_NEW_FUNCTION(context, require_not_available_callback, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "require"), require_func)
                .Check();
    }

    bool web_module_boot_start(Environment* env)
    {
        // 引导场景是导出器写进包里的：有它才说明这包是 GodotJS 导的、需要等浏览器把模块取齐。
        // 没有它（比如直接跑模板、或者包是别的工具产的）就什么都不做，免得白等一帧还多一条报错。
        if (!ResourceLoader::exists(String(kWebBootScenePath)))
        {
            return false;
        }
        const CharString manifest = String(kWebModuleManifestPath).utf8();
        jsbi_StartModuleBoot(engine_id_of(env), manifest.get_data());
        return true;
    }

    WebModuleBootState web_module_boot_poll(Environment* env, String* r_error)
    {
        const WebModuleBootState state = static_cast<WebModuleBootState>(jsbi_GetModuleBootState(engine_id_of(env)));
        if ((state == WebModuleBootState::kFailed || state == WebModuleBootState::kReady) && r_error != nullptr)
        {
            v8::Isolate* isolate = env->get_isolate();
            const v8::HandleScope handle_scope(isolate);
            const jsb::impl::StackPosition sp = jsbi_GetModuleBootError(engine_id_of(env));
            if (sp != jsb::impl::StackBase::Error && sp != jsb::impl::StackBase::Undefined)
            {
                *r_error = impl::Helper::to_string(isolate, v8::Local<v8::Value>(v8::Data(isolate, sp)));
            }
        }
        return state;
    }

    bool web_module_lookup(Environment* env, const String& p_specifier, v8::Local<v8::Value>& r_exports)
    {
        v8::Isolate* isolate = env->get_isolate();
        const CharString specifier = p_specifier.utf8();
        const jsb::impl::StackPosition sp = jsbi_GetLoadedModule(engine_id_of(env), specifier.get_data());
        if (sp == jsb::impl::StackBase::Error || sp == jsb::impl::StackBase::Undefined)
        {
            // 浏览器里没法「现取现跑」一个模块：脚本要用的模块必须在导出时就列进清单，
            // 不然这里只能报错。报错里说清该做什么，别让人去猜是不是引擎坏了。
            impl::Helper::throw_error(isolate, jsb_format(
                "the module '%s' was not preloaded. a web build can only use the modules listed in '%s' "
                "(written by the exporter when it packs the project), and scripts can only be listed by "
                "being reachable from the exported scenes and scripts",
                p_specifier, String(kWebModuleManifestPath)));
            return false;
        }
        r_exports = v8::Local<v8::Value>(v8::Data(isolate, sp));
        return true;
    }
} // namespace jsb

#endif // JSB_WITH_WEB
