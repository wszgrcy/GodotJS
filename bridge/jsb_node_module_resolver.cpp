#include "jsb_node_module_resolver.h"

#if JSB_WITH_NODE

#include "jsb_environment.h"
#include "../impl/node/jsb_node.h"

namespace jsb
{
    namespace
    {
        // 内置模块的名字不会是相对路径，也不会带目录分隔符
        bool looks_like_node_builtin(const String& p_module_id)
        {
            if (p_module_id.begins_with("node:"))
            {
                return p_module_id.length() > 5;
            }
            if (p_module_id.contains("/"))
            {
                return false;
            }
            static const char* const kBuiltins[] = {
                "assert", "async_hooks", "buffer", "child_process", "cluster", "console",
                "constants", "crypto", "dgram", "diagnostics_channel", "dns", "domain",
                "events", "fs", "http", "http2", "https", "inspector", "module", "net",
                "os", "path", "perf_hooks", "process", "punycode", "querystring", "readline",
                "repl", "sqlite", "stream", "string_decoder", "sys", "test", "timers",
                "tls", "trace_events", "tty", "url", "util", "v8", "vm", "wasi", "worker_threads", "zlib"
            };
            for (const char* name : kBuiltins)
            {
                if (p_module_id == String::utf8(name))
                {
                    return true;
                }
            }
            return false;
        }
    }

    bool NodeModuleResolver::get_source_info(Environment* p_env, const String& p_referrer, const String& p_module_id, ModuleSourceInfo& r_source_info)
    {
        jsb_unused(p_env);
        jsb_unused(p_referrer);
        // 只认前缀的那一份不收 `fs`、`os` 这类名字，把它们留给排在后面的那份，
        // 以便项目里同名的文件/包能先命中。
        if (prefix_only_ && !p_module_id.begins_with("node:"))
        {
            return false;
        }

        if (!looks_like_node_builtin(p_module_id))
        {
            return false;
        }

        // 内置模块没有源文件，这个 id 同时当作模块缓存的键
        r_source_info.source_filepath = p_module_id;
        return true;
    }

    bool NodeModuleResolver::load(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module, bool p_defer_esm_evaluation)
    {
        // 内置模块不是 JS 源文件，原生 ESM 的求值路径在这里用不上
        jsb_unused(p_defer_esm_evaluation);

        v8::Isolate* isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = isolate->GetCurrentContext();
        const v8::Local<v8::Object> module_obj = p_module.module.Get(isolate);

        const v8::Local<v8::Function> node_require = impl::Node::get_require(p_env->node_state(), isolate);
        if (node_require.IsEmpty())
        {
            // 只有主环境有 node 环境：Worker 里要用内置模块，得走 node:worker_threads 自己起环境
            jsb_throw(isolate, "Node built-in modules are only available in the main environment");
            return false;
        }

        v8::Local<v8::Value> specifier = impl::Helper::new_string(isolate, p_asset_path);
        v8::Local<v8::Value> exports;
        if (!node_require->Call(context, v8::Undefined(isolate), 1, &specifier).ToLocal(&exports))
        {
            // node 那边已经把异常挂上去了（比如模块名写错），不要再补一份
            return false;
        }

        module_obj->Set(context, jsb_name(p_env, filename), impl::Helper::new_string(isolate, p_asset_path)).Check();
        module_obj->Set(context, jsb_name(p_env, exports), exports).Check();
        p_module.exports.Reset(isolate, exports);
        return true;
    }
}

#endif
