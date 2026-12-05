#include "jsb_node_loader.h"

#if JSB_WITH_NODE

#include "jsb_bridge_helper.h"
#include "jsb_environment.h"

#include "../internal/jsb_path_util.h"

namespace jsb {

    namespace {
        /** 读对象上的一个属性，读不到就返回空 */
        v8::Local<v8::Value> read_field(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> p_object, const char *p_field)
        {
            return p_object->Get(context, impl::Helper::new_string_ascii(isolate, p_field)).FromMaybe(v8::Local<v8::Value>());
        }

        /** 钩子装在 globalThis 上的那组入口（按路径逐层取，见 jsb_node_module_hooks.cpp），取不到返回空 */
        v8::Local<v8::Object> global_api(v8::Isolate *isolate, v8::Local<v8::Context> context, std::initializer_list<const char *> p_path)
        {
            v8::Local<v8::Value> holder = context->Global();
            for (const char *name : p_path) {
                v8::Local<v8::Value> next;
                if (!holder->IsObject() ||
                        !holder.As<v8::Object>()->Get(context, impl::Helper::new_string_ascii(isolate, name)).ToLocal(&next) ||
                        !next->IsObject()) {
                    return v8::Local<v8::Object>();
                }
                holder = next;
            }
            return holder.As<v8::Object>();
        }

        v8::Local<v8::Object> esm_api(v8::Isolate *isolate, v8::Local<v8::Context> context)
        {
            return global_api(isolate, context, { "jsb", "node", "esm" });
        }


        // 脚本里写的 `import(...)` 落到这里；ES 模块里写的 import() 也由这份回调负责（V8 只用 isolate 上这一份）。
        v8::MaybeLocal<v8::Promise> dynamic_import(v8::Local<v8::Context> p_context, v8::Local<v8::Value> p_resource_name, v8::Local<v8::String> p_specifier)
        {
            // V8 15 起 Context 不再提供 GetIsolate()，官方给的替代就是 Isolate::GetCurrent()
            v8::Isolate *isolate = v8::Isolate::GetCurrent();

            v8::Local<v8::Promise::Resolver> resolver;
            if (!v8::Promise::Resolver::New(p_context).ToLocal(&resolver)) {
                return v8::MaybeLocal<v8::Promise>();
            }

            Environment *env = Environment::wrap(p_context);
            const String specifier = impl::Helper::to_string(isolate, p_specifier);
            // 发起方是脚本时这里就是它的资源路径，是 ES 模块时就是钩子造的 file:// 地址；
            // 两种都直接交给钩子，说明符的解析和加载都在钩子那边统一完成。
            const String referrer = p_resource_name->IsString() ? impl::Helper::to_string(isolate, p_resource_name) : String();

            v8::Local<v8::Value> failure;
            v8::Local<v8::Value> exports;
            bool failed = false;
            {
                // 加载失败要变成 reject，不能把异常直接抛回调用 `import()` 的代码
                const v8::TryCatch try_catch(isolate);
                const v8::Local<v8::Object> api = esm_api(isolate, p_context);
                const v8::Local<v8::Value> fn = api.IsEmpty() ? v8::Local<v8::Value>() : read_field(isolate, p_context, api, "dynamicImport");
                v8::Local<v8::Value> argv[] = { impl::Helper::new_string(isolate, specifier), impl::Helper::new_string(isolate, referrer) };
                v8::Local<v8::Value> box;
                if (!fn->IsFunction() ||
                        !fn.As<v8::Function>()->Call(p_context, api, 2, argv).ToLocal(&box) || !box->IsObject()) {
                    failed = true;
                    failure = try_catch.HasCaught()
                            ? try_catch.Exception()
                            : (v8::Local<v8::Value>) impl::Helper::new_string(isolate, jsb_format("GodotJS: failed to import '%s'", specifier));
                } else {
                    const v8::Local<v8::Object> box_obj = box.As<v8::Object>();
                    if (read_field(isolate, p_context, box_obj, "ok")->IsTrue()) {
                        exports = read_field(isolate, p_context, box_obj, "value");
                    } else {
                        failed = true;
                        failure = read_field(isolate, p_context, box_obj, "error_value");
                        if (failure.IsEmpty()) {
                            failure = read_field(isolate, p_context, box_obj, "error");
                        }
                    }
                }
            }

            const v8::Maybe<bool> settled = failed ? resolver->Reject(p_context, failure) : resolver->Resolve(p_context, exports);
            if (settled.IsNothing()) {
                return v8::MaybeLocal<v8::Promise>();
            }
            return resolver->GetPromise();
        }

        v8::MaybeLocal<v8::Promise> host_import_module_dynamically(
                v8::Local<v8::Context> p_context,
                v8::Local<v8::Data> /*p_host_defined_options*/,
                v8::Local<v8::Value> p_resource_name,
                v8::Local<v8::String> p_specifier,
                v8::Local<v8::FixedArray> /*p_import_attributes*/)
        {
            return dynamic_import(p_context, p_resource_name, p_specifier);
        }

        v8::MaybeLocal<v8::Promise> host_import_module_with_phase_dynamically(
                v8::Local<v8::Context> p_context,
                v8::Local<v8::Data> /*p_host_defined_options*/,
                v8::Local<v8::Value> p_resource_name,
                v8::Local<v8::String> p_specifier,
                v8::ModuleImportPhase p_phase,
                v8::Local<v8::FixedArray> /*p_import_attributes*/)
        {
            if (p_phase != v8::ModuleImportPhase::kEvaluation) {
                v8::Isolate *isolate = v8::Isolate::GetCurrent();
                v8::Local<v8::Promise::Resolver> resolver;
                if (!v8::Promise::Resolver::New(p_context).ToLocal(&resolver)) {
                    return v8::MaybeLocal<v8::Promise>();
                }
                // `import("x", { with: { phase: "source" } })`：只能交回已求值的模块，源阶段这层没有对应的东西
                resolver->Reject(p_context, impl::Helper::new_string_ascii(isolate, "GodotJS: import with the 'source' phase is not supported"))
                        .ToChecked();
                return resolver->GetPromise();
            }
            return dynamic_import(p_context, p_resource_name, p_specifier);
        }
    } // namespace

    void install_node_esm_dynamic_import(Environment *p_env)
    {
        v8::Isolate *isolate = p_env->get_isolate();
        isolate->SetHostImportModuleDynamicallyCallback(&host_import_module_dynamically);
        // node 会连这个带阶段的版本一起装上，而 V8 两个都装了的时候只走这一个（连普通 `import()` 也算）。
        // 只登记上面那个的话，`import()` 会被 node 抢走，报「没提供动态 import 回调」。
        isolate->SetHostImportModuleWithPhaseDynamicallyCallback(&host_import_module_with_phase_dynamically);
    }

    bool list_module_children_via_node(Environment *p_env, const String &p_module_id, Vector<String> &r_files)
    {
        const v8::Local<v8::Object> api = global_api(p_env->get_isolate(), p_env->get_context(), { "jsb", "node" });
        if (api.IsEmpty()) {
            return false;
        }
        v8::Isolate *isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = p_env->get_context();
        const v8::Local<v8::Value> fn = read_field(isolate, context, api, "moduleChildren");
        if (!fn->IsFunction()) {
            return false;
        }

        const v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> argv[] = { impl::Helper::new_string(isolate, p_module_id) };
        v8::Local<v8::Value> result;
        if (!fn.As<v8::Function>()->Call(context, api, 1, argv).ToLocal(&result) || !result->IsArray()) {
            return false;
        }

        const v8::Local<v8::Array> files = result.As<v8::Array>();
        for (uint32_t i = 0; i < files->Length(); i++) {
            v8::Local<v8::Value> item;
            if (!files->Get(context, i).ToLocal(&item) || !item->IsString()) {
                continue;
            }
            // Node 交回的是磁盘地址，统一换回资源路径再去查文件
            r_files.append(ProjectSettings::get_singleton()->localize_path(impl::Helper::to_string(isolate, item)));
        }
        return true;
    }

    bool forget_module_via_node(Environment *p_env, const String &p_module_id)
    {
        const v8::Local<v8::Object> api = global_api(p_env->get_isolate(), p_env->get_context(), { "jsb", "node" });
        if (api.IsEmpty()) {
            return false;
        }
        v8::Isolate *isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = p_env->get_context();
        const v8::Local<v8::Value> fn = read_field(isolate, context, api, "forget");
        if (!fn->IsFunction()) {
            return false;
        }

        // 清不掉就算了（没进过缓存、或者解析不了），不能把个异常到调用方手上
        const v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> argv[] = { impl::Helper::new_string(isolate, p_module_id) };
        v8::Local<v8::Value> result;
        if (!fn.As<v8::Function>()->Call(context, api, 1, argv).ToLocal(&result)) {
            return false;
        }
        return result->IsTrue();
    }

    bool require_module_via_node(Environment *p_env, const String &p_specifier, v8::Local<v8::Value> &r_exports)
    {
        v8::Isolate *isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = isolate->GetCurrentContext();

        const v8::Local<v8::Object> api = global_api(isolate, context, { "jsb", "node" });
        if (api.IsEmpty()) {
            impl::Helper::throw_error(isolate, jsb_format("GodotJS: node's module loader is not installed in this environment, cannot load '%s'", p_specifier));
            return false;
        }
        const v8::Local<v8::Value> try_require = read_field(isolate, context, api, "tryRequire");
        if (!try_require->IsFunction()) {
            impl::Helper::throw_error(isolate, jsb_format("GodotJS: node's module loader has no tryRequire entry, cannot load '%s'", p_specifier));
            return false;
        }

        // 说明符原样递给 Node：它长什么样（res:// / user:// / preset:// / 裸名字）由加载钩子判。
        // 这里不能拿 localize_path 加 res:// 前缀——那会把内嵌模块名当成项目里的文件
        v8::Local<v8::Value> specifier = impl::Helper::new_string(isolate, p_specifier);
        v8::Local<v8::Value> box;
        if (!try_require.As<v8::Function>()->Call(context, api, 1, &specifier).ToLocal(&box) || !box->IsObject()) {
            return false;
        }

        const v8::Local<v8::Object> result = box.As<v8::Object>();
        const v8::Local<v8::Value> ok = read_field(isolate, context, result, "ok");
        if (!ok->IsBoolean()) {
            impl::Helper::throw_error(isolate, jsb_format("GodotJS: node's module loader returned an unexpected result for '%s'", p_specifier));
            return false;
        }

        if (!ok->IsTrue()) {
            // 把原来的异常原样挂回去：调用方看到的原因跟模块里 throw 出来的一致（带顶层 await 的模块
            // 就由 Node 自己说“require 不了”），同一个模块再读一次也报同一个错
            const v8::Local<v8::Value> error_value = read_field(isolate, context, result, "error_value");
            if (!error_value.IsEmpty() && !error_value->IsUndefined()) {
                // Node 把模块求值的失败先做成一个被 reject 的 promise，再由 require 把这个 reject 换成抛出的异常。
                // 那个 promise 不会有人再去接（Node 自己也只是把它换成异常），不勾掉的话，
                // 帧末会把同一个异常当成未处理的 Promise 拒结再报一次。
                p_env->drop_promise_rejection(error_value);
                isolate->ThrowException(error_value);
            } else {
                impl::Helper::throw_error(isolate, jsb_format("GodotJS: failed to load module '%s'", p_specifier));
            }
            return false;
        }

        // ES 模块交回来的是命名空间，CommonJS 交回来的是 module.exports，JSON 是解出来的值：
        // 这里不做区分，拿着直接用
        r_exports = read_field(isolate, context, result, "value");
        return true;
    }
} // namespace jsb

#endif // JSB_WITH_NODE
