#include "jsb_module_resolver.h"
#include "jsb_environment.h"
#include "jsb_node_module_hooks.h"

#include "../internal/jsb_path_util.h"

#if JSB_WITH_NODE
#include "jsb_node_esm_resolver.h"
#endif

namespace jsb
{
    bool IModuleResolver::load_as_json(Environment* p_env, JavaScriptModule& p_module, const String& p_asset_path, const Vector<uint8_t>& p_bytes, size_t p_len)
    {
        v8::Isolate* isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = isolate->GetCurrentContext();
        const v8::Local<v8::Object> module_obj = p_module.module.Get(isolate);
        const String& filename = p_asset_path;
        const String dirname = internal::PathUtil::dirname(filename);

        module_obj->Set(context, jsb_name(p_env, filename), impl::Helper::new_string(isolate, filename)).Check();
        module_obj->Set(context, jsb_name(p_env, path), impl::Helper::new_string(isolate, dirname)).Check();

        v8::Local<v8::Value> updated_exports;
        if (const v8::MaybeLocal<v8::Value> rval = impl::Helper::parse_json(isolate, context, p_bytes.ptr(), p_len); rval.ToLocal(&updated_exports))
        {
            p_module.exports.Reset(isolate, updated_exports);
            return true;
        }
        return false;
    }

    bool IModuleResolver::load_from_evaluator(Environment* p_env, JavaScriptModule& p_module, const String& p_asset_path, const v8::Local<v8::Function>& p_elevator)
    {
        v8::Isolate* isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = isolate->GetCurrentContext();

        // use resource path here (begins with `res://`)
        // to make path identification easier during exporting
        // (see `GodotJSExportPlugin::export_script_dependencies`)
        const String& filename = p_asset_path;
        const String dirname = internal::PathUtil::dirname(filename);
        const v8::Local<v8::Object> module_obj = p_module.module.Get(isolate);

        static constexpr int kIndexExports = 0;
        static constexpr int kIndexFileName = 3;
        static constexpr int kIndexPath = 4;
        v8::Local<v8::Value> argv[] = {
            /* 0: exports  */ p_module.exports.Get(isolate),
            /* 1: require  */ p_env->_new_require_func(p_module.id),
            /* 2: module   */ module_obj,
            /* 3: filename */ impl::Helper::new_string(isolate, filename),
            /* 4: dirname  */ impl::Helper::new_string(isolate, dirname),
        };

        // init module properties (filename, path)
        module_obj->Set(context, jsb_name(p_env, filename), argv[kIndexFileName]).Check();
        module_obj->Set(context, jsb_name(p_env, path), argv[kIndexPath]).Check();

        if (const v8::MaybeLocal<v8::Value> result = p_elevator->Call(context, v8::Undefined(isolate), ::std::size(argv), argv);
            result.IsEmpty())
        {
            // failed, usually means error thrown
            return false;
        }

        // update `exports`, because its value may be covered during the execution process of the elevator script.
        const v8::Local<v8::Value> updated_exports = module_obj->Get(context, jsb_name(p_env, exports)).ToLocalChecked();
        jsb_unused(kIndexExports);

        p_module.exports.Reset(isolate, updated_exports);
        return true;
    }

    bool DefaultModuleResolver::get_source_info(Environment* p_env, const String& p_referrer, const String& p_module_id, ModuleSourceInfo& r_source_info)
    {
        const ModuleSourceLocation location = resolve_module_source(p_env, p_module_id, p_referrer);
        if (!location.found())
        {
            return false;
        }

        r_source_info.source_filepath = location.path;
        r_source_info.format = location.format;
        r_source_info.package_filepath = location.package_json;
        return true;
    }

    bool DefaultModuleResolver::load(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module, bool /*p_defer_esm_evaluation*/)
    {
#if JSB_WITH_NODE
        // 要靠 Node 剥类型的格式（`.ts` / `.mts` / `.cts`）整个交给 Node 的加载器：
        // 读文件、剥类型、链接依赖都在它那边一次做完
        const String& format = p_module.source_info.format;
        if (format == "module" || format == "module-typescript" || format == "commonjs-typescript")
        {
            return load_module_via_node(p_env, p_asset_path, p_module);
        }
#endif

        internal::FileAccessSourceReader reader(p_asset_path);
        return load(p_env, p_asset_path, reader, p_module);
    }

    bool DefaultModuleResolver::load(Environment* p_env, const String& p_asset_path, const internal::ISourceReader& p_reader, JavaScriptModule& p_module)
    {
        if (p_reader.is_null() || p_reader.get_length() == 0)
        {
            jsb_throw(p_env->get_isolate(), "failed to read module source");
            return false;
        }

#if JSB_SUPPORT_RELOAD && defined(TOOLS_ENABLED)
        p_module.time_modified = p_reader.get_time_modified();
        p_module.hash = p_reader.get_hash();
#endif

        // parse as JSON
        if (p_asset_path.ends_with("." JSB_JSON_EXT))
        {
            Vector<uint8_t> source;
            const uint64_t len = p_reader.get_length();
            source.resize((int) len + 1);
            source.write[(int) len] = 0; // ensure it's zero-terminated
            p_reader.get_buffer(source.ptrw(), len);
            return load_as_json(p_env, p_module, p_asset_path, source, len);
        }

#if JSB_DEBUG
        if (!internal::PathUtil::is_recognized_script_extension(p_asset_path))
        {
            JSB_LOG(Warning, "%s is suspiciously not JS", p_asset_path);
        }
#endif
        {
            v8::Isolate* isolate = p_env->get_isolate();
            v8::Isolate::Scope isolate_scope(isolate);
            v8::HandleScope handle_scope(isolate);
            v8::Local<v8::Context> context = isolate->GetCurrentContext();
            v8::Context::Scope context_scope(context);

            const String source_url = p_reader.get_source_url();
            Vector<uint8_t> source;
            const size_t len = read_all_bytes_with_shebang(p_reader, source);
            jsb_check((size_t)(int)len == len);

            // source evaluator (the module protocol)
            const v8::MaybeLocal<v8::Value> func_maybe = impl::Helper::compile_function(isolate, context, (const char*) source.ptr(), (int) len, source_url);
            if (func_maybe.IsEmpty())
            {
                static constexpr size_t kDiagnosticPrefixMaxBytes = 192;
                const size_t diagnostic_prefix_len = std::min(len, kDiagnosticPrefixMaxBytes);
                String diagnostic_prefix;
                if (diagnostic_prefix_len > 0)
                {
                    PackedByteArray diagnostic_bytes;
                    diagnostic_bytes.resize((int) diagnostic_prefix_len);
                    memcpy(diagnostic_bytes.ptrw(), source.ptr(), diagnostic_prefix_len);
                    diagnostic_prefix = String::utf8((const char*) diagnostic_bytes.ptr(), (int) diagnostic_prefix_len);
                }
                JSB_LOG(Warning,
                    "module compile failed asset_path='%s' source_url='%s' source_len=%s prefix='%s'",
                    p_asset_path,
                    source_url,
                    String::num_uint64((uint64_t) len),
                    diagnostic_prefix);
                //NOTE an exception should have been thrown in _compile_run if MaybeLocal is empty
                return false;
            }

            v8::Local<v8::Value> func;
            if (!func_maybe.ToLocal(&func) || !func->IsFunction())
            {
                jsb_throw(p_env->get_isolate(), "bad module elevator");
                return false;
            }

            return load_from_evaluator(p_env, p_module, p_asset_path, func.As<v8::Function>());
        }
    }

    size_t DefaultModuleResolver::read_all_bytes_with_shebang(const internal::ISourceReader& p_reader, Vector<uint8_t>& o_bytes)
    {
        static constexpr char header[] = "(function(exports,require,module,__filename,__dirname){";
        static constexpr char footer[] = "\n})";

        jsb_check(!p_reader.is_null());
        const size_t file_len = p_reader.get_length();
        jsb_check(file_len);
        o_bytes.resize((int) (
            file_len +
            ::std::size(header) + ::std::size(footer) - 2
            + 1 // zero_terminated anyway
        ));

        memcpy(o_bytes.ptrw(), header, ::std::size(header) - 1);
        p_reader.get_buffer(o_bytes.ptrw() + ::std::size(header) - 1, file_len);
        memcpy(o_bytes.ptrw() + file_len + ::std::size(header) - 1, footer, ::std::size(footer)); // include the ending zero
        return o_bytes.size() - 1;
    }

}
