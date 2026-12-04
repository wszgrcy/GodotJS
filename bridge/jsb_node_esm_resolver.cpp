#include "jsb_node_esm_resolver.h"

#if JSB_WITH_NODE

#include "jsb_bridge_helper.h"
#include "jsb_environment.h"
#include "jsb_module.h"

#include "../internal/jsb_path_util.h"

namespace jsb {

    namespace {
        bool path_has_extension(const String &p_path, const char *p_ext)
        {
            return p_path.get_extension().to_lower() == String(p_ext);
        }

        /** 读对象上的一个属性，读不到就返回空 */
        v8::Local<v8::Value> read_field(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> p_object, const char *p_field)
        {
            return p_object->Get(context, impl::Helper::new_string_ascii(isolate, p_field)).FromMaybe(v8::Local<v8::Value>());
        }

        /** 钩子装在 globalThis 上的那组入口（见 jsb_node_module_hooks.cpp），取不到返回空 */
        v8::Local<v8::Object> esm_api(v8::Isolate *isolate, v8::Local<v8::Context> context)
        {
            v8::Local<v8::Value> holder = context->Global();
            for (const char *name : { "jsb", "node", "esm" }) {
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

        /**
         * 从文件所在目录往上找第一份 package.json，看它有没有把包声明成 ES 模块。
         *
         * 跟着 Node 的两条规矩：最近的一份说了算；走到 `res://` / `user://` 这一层就停
         * （协议根目录那份 package.json 说的是仓库自己的模块格式，不是这些资源的）。
         */
        bool package_boundary_declares_esm(const String &p_source_path)
        {
            const int protocol_end = p_source_path.find("://");
            const int protocol_root_length = protocol_end >= 0 ? protocol_end + 3 : 0;

            for (String dir = internal::PathUtil::dirname(p_source_path); dir.length() > protocol_root_length;) {
                const String package_json_path = internal::PathUtil::combine(dir, "package.json");
                if (FileAccess::exists(package_json_path)) {
                    const Ref<FileAccess> file = FileAccess::open(package_json_path, FileAccess::READ);
                    if (file.is_null()) {
                        return false;
                    }
                    const Ref<JSON> json = memnew(JSON);
                    if (json->parse(file->get_as_utf8_string()) != OK) {
                        JSB_LOG(Error, "GodotJS: cannot parse %s", package_json_path);
                        return false;
                    }
                    const Dictionary package_json = json->get_data();
                    return package_json.has("type") && package_json["type"] == "module";
                }

                const String parent = internal::PathUtil::dirname(dir);
                if (parent == dir) {
                    break;
                }
                dir = parent;
            }
            return false;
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

    bool is_node_esm_source_path(const String &p_path)
    {
        if (p_path.is_empty()) {
            return false;
        }

        if (path_has_extension(p_path, JSB_MODULE_EXT) || path_has_extension(p_path, "mts") || path_has_extension(p_path, "cts")) {
            return true;
        }

        // `.js` 走哪种格式由包自带的 package.json 决定；`.ts` 已由 weaver 编成 CommonJS 的 `.js`
        return path_has_extension(p_path, JSB_JAVASCRIPT_EXT) && package_boundary_declares_esm(p_path);
    }

    void install_node_esm_dynamic_import(Environment *p_env)
    {
        v8::Isolate *isolate = p_env->get_isolate();
        isolate->SetHostImportModuleDynamicallyCallback(&host_import_module_dynamically);
        // node 会连这个带阶段的版本一起装上，而 V8 两个都装了的时候只走这一个（连普通 `import()` 也算）。
        // 只登记上面那个的话，`import()` 会被 node 抢走，报「没提供动态 import 回调」。
        isolate->SetHostImportModuleWithPhaseDynamicallyCallback(&host_import_module_with_phase_dynamically);
    }

    bool NodeESMModuleResolver::get_source_info(const String &p_module_id, ModuleSourceInfo &r_source_info)
    {
        ModuleSourceInfo info;
        // 搜索路径沿用 DefaultModuleResolver 的，只是把结果限制在 ES 模块文件
        if (!DefaultModuleResolver::get_source_info(p_module_id, info) || !is_node_esm_source_path(info.source_filepath)) {
            return false;
        }

        r_source_info = info;
        return true;
    }

    bool NodeESMModuleResolver::load(Environment *p_env, const String &p_asset_path, JavaScriptModule &p_module, bool p_defer_esm_evaluation)
    {
        // Node 的加载器把整个依赖图一次求值完，没有「先编译、稍后再求值」这一档
        jsb_unused(p_defer_esm_evaluation);

        v8::Isolate *isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = isolate->GetCurrentContext();

        const v8::Local<v8::Object> api = esm_api(isolate, context);
        if (api.IsEmpty()) {
            impl::Helper::throw_error(isolate, jsb_format("GodotJS: node's ES module loader is not installed in this environment, cannot load '%s'", p_asset_path));
            return false;
        }
        const v8::Local<v8::Value> load_module = read_field(isolate, context, api, "loadModule");
        if (!load_module->IsFunction()) {
            impl::Helper::throw_error(isolate, jsb_format("GodotJS: node's ES module loader has no loadModule entry, cannot load '%s'", p_asset_path));
            return false;
        }

        // module.filename / module.path 由这里负责填（DefaultModuleResolver 也是这么做的）
        v8::Local<v8::Object> module_obj = p_module.module.Get(isolate);
        module_obj->Set(context, jsb_name(p_env, filename), impl::Helper::new_string(isolate, p_asset_path)).Check();
        module_obj->Set(context, jsb_name(p_env, path), impl::Helper::new_string(isolate, internal::PathUtil::dirname(p_asset_path))).Check();

        // Node 那边只认资源路径；脚本的模块 id 可能是 globalize 之后的磁盘路径（相对路径的
        // 引用方就是这种），先换回资源路径再递过去。
        const String asset_path = ProjectSettings::get_singleton()->localize_path(p_asset_path);

        v8::Local<v8::Value> specifier = impl::Helper::new_string(isolate, asset_path);
        v8::Local<v8::Value> box;
        if (!load_module.As<v8::Function>()->Call(context, api, 1, &specifier).ToLocal(&box) || !box->IsObject()) {
            p_module.load_failed = true;
            return false;
        }

        const v8::Local<v8::Object> result = box.As<v8::Object>();
        const v8::Local<v8::Value> ok = read_field(isolate, context, result, "ok");
        if (!ok->IsBoolean()) {
            impl::Helper::throw_error(isolate, jsb_format("GodotJS: node's ES module loader returned an unexpected result for '%s'", p_asset_path));
            p_module.load_failed = true;
            return false;
        }

        if (!ok->IsTrue()) {
            p_module.load_failed = true;
            // 把原来的异常原样挂回去：调用方看到的原因跟模块里 throw 出来的一致（带顶层 await 的模块
            // 就由 Node 自己说“require 不了”），同一个模块再加载一次也报同一个错
            const v8::Local<v8::Value> error_value = read_field(isolate, context, result, "error_value");
            if (!error_value.IsEmpty() && !error_value->IsUndefined()) {
                // Node 把模块求值的失败先做成一个被 reject 的 promise，再由 require 把这个 reject 换成抛出的异常。
                // 那个 promise 不会有人再去接（Node 自己也只是把它换成异常），不勾掉的话，
                // 帧末会把同一个异常当成未处理的 Promise 拒结再报一次。
                p_env->drop_promise_rejection(error_value);
                p_module.load_error.Reset(isolate, error_value);
                isolate->ThrowException(error_value);
            } else {
                impl::Helper::throw_error(isolate, jsb_format("GodotJS: failed to load ES module '%s'", p_asset_path));
            }
            return false;
        }

        // 模块的 exports 就是导出的命名空间
        const v8::Local<v8::Value> ns = read_field(isolate, context, result, "value");
        module_obj->Set(context, jsb_name(p_env, exports), ns).Check();
        p_module.exports.Reset(isolate, ns.As<v8::Object>());
        return true;
    }
} // namespace jsb

#endif // JSB_WITH_NODE
