#ifndef GODOTJS_MODULE_H
#define GODOTJS_MODULE_H

#include "jsb_bridge_pch.h"

namespace jsb
{
    class Environment;

    namespace ModuleReloadResult
    {
        enum Type : uint8_t
        {
            NoSuchModule,
            NoChanges,
            Requested,
            Disabled,
        };
    }

    struct ModuleSourceInfo
    {
        // source file path (also used as the moduleid in module_cache)
        String source_filepath;

        // 文件按哪种模块格式读，见 `IModuleResolver::get_source_info`
        String format;

        // [optional] filepath of package.json which the source file is indirectly resolved from
        String package_filepath;
    };

    struct JavaScriptModule
    {
        StringName id;

        // asset path
        ModuleSourceInfo source_info;

        v8::Global<v8::Object> module;
        v8::Global<v8::Value> exports;

        // the default class exported in this JS module
        ScriptClassID script_class_id;

        // 读源码、编译、求值任一步失败过。没有这个标记，下一次加载会把缓存里那个空壳
        // 当“加载成功”交出去。
        bool load_failed = false;

        // 上次失败时抛出的那个异常，留着是为了同一个模块再加载一次还能报出原来的错，
        // 而不是只给一句“之前失败过”。
        v8::Global<v8::Value> load_error;

        // 上一次加载失败过，就继续按失败处理：把异常挂到 isolate 上并返回 true，
        // 调用方据此不能把这个模块当“加载成功”交出去。
        bool rethrow_load_failure(v8::Isolate* p_isolate) const;

#if JSB_SUPPORT_RELOAD && defined(TOOLS_ENABLED)
        bool reload_requested = false;
        uint64_t time_modified = 0;
        String hash;

        jsb_force_inline bool is_reloading() const { return reload_requested; }

        // can't reload modules if it's time_modified is unknown or non-file modules
        bool is_reloadable() const { return time_modified != 0 && !source_info.source_filepath.is_empty(); }
#else
        jsb_force_inline constexpr bool is_reloading() const { return false; }
        jsb_force_inline constexpr bool is_reloadable() const { return false; }
#endif

        void on_load(v8::Isolate* isolate, const v8::Local<v8::Context>& context);
        bool mark_as_reloading();
        void mark_as_reloaded();

    };

    struct JavaScriptModuleCache
    {
    private:
        friend class Environment;

        StringName main_;
        HashMap<StringName, JavaScriptModule*> modules_;
        v8::Global<v8::Object> cache_object_;

    public:
        void init(v8::Isolate* isolate, const v8::Local<v8::Object>& cache_obj)
        {
            cache_object_.Reset(isolate, cache_obj);
        }

        void deinit()
        {
            cache_object_.Reset();
            for (const KeyValue<StringName, JavaScriptModule*>& it : modules_)
            {
                memdelete(it.value);
            }
            modules_.clear();
        }

        jsb_force_inline ~JavaScriptModuleCache()
        {
            jsb_check(cache_object_.IsEmpty());
            jsb_check(modules_.is_empty());
        }

        jsb_force_inline JavaScriptModule* find(const StringName& p_name) const
        {
            JavaScriptModule* const * it = modules_.getptr(p_name);
            return it ? *it : nullptr;
        }

        jsb_force_inline JavaScriptModule* get_main() const
        {
            return find(main_);
        }

        jsb_force_inline bool is_main(const StringName& p_name) const
        {
            return p_name == main_;
        }

        jsb_force_inline v8::Local<v8::Object> get_cache(v8::Isolate* isolate) const
        {
            return cache_object_.Get(isolate);
        }

        JavaScriptModule& insert(v8::Isolate* isolate, const v8::Local<v8::Context>& context, const StringName& p_name, bool p_main_candidate, bool p_init_loaded);
    };

}

#endif
