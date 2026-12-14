#include "jsb_environment.h"

#include "jsb_bridge_module_loader.h"
#include "jsb_godot_module_loader.h"
#include "jsb_transpiler.h"
#include "jsb_ref.h"
#include "jsb_bridge_helper.h"
#include "jsb_object_bindings.h"
#include "jsb_type_convert.h"
#include "jsb_class_register.h"
#include "jsb_essentials.h"
#include "jsb_node_loader.h"
#include "jsb_thread_safe_for_nodes_scope.h"
#include "jsb_node_module_hooks.h"
#include "jsb_web_module_hooks.h"

#include "../impl/node/jsb_node.h"

#include "../internal/jsb_path_util.h"
#include "../internal/jsb_class_util.h"
#include "../internal/jsb_variant_util.h"
#include "../internal/jsb_settings.h"

#ifdef TOOLS_ENABLED
#if GODOT_4_5_OR_NEWER
#include "editor/settings/editor_settings.h"
#else
#include "editor/editor_settings.h"
#endif
#endif
#include "main/performance.h"
#include "core/io/resource_loader.h"
#include "core/os/thread_safe.h"
#include "scene/main/node.h"

//TODO remove this
#include "../weaver/jsb_script.h"
#include "modules/GodotJS/weaver/jsb_script_instance.h"
#include "modules/GodotJS/weaver/jsb_script_language.h"

#if JSB_WITH_WEB
#include "../impl/web/jsb_web_interop.h"
#endif

#if !JSB_WITH_STATIC_BINDINGS
#include "jsb_primitive_bindings_reflect.h"
#define register_primitive_bindings(param) register_primitive_bindings_reflect(param)
#else
#include "jsb_primitive_bindings_static.h"
#define register_primitive_bindings(param) register_primitive_bindings_static(param)
#endif

namespace jsb
{
#if JSB_V8_CPPGC
    // for cppgc wrapper descriptor
    enum
    {
        kWrapperTypeIndex,
        kWrapperInstanceIndex,
        kWrapperFieldCount,
    };
    namespace { const uint16_t kWrapperID = 1; }
#endif

    struct EnvironmentStore
    {
        std::vector<std::shared_ptr<Environment>> get_list()
        {
            std::vector<std::shared_ptr<Environment>> rval;
            lock_.lock();
            for (void* ptr : all_runtimes_)
            {
                //TODO check if it's not removed from `all_runtimes_` but being destructed already (consider remove it from the list immediately on destructor called)
                Environment* env = (Environment*) ptr;
                rval.push_back(env->shared_from_this());
            }
            lock_.unlock();
            return rval;
        }

        // return an Environment shared pointer with an unknown pointer if it's a valid Environment instance.
        std::shared_ptr<Environment> access(void* p_runtime)
        {
            std::shared_ptr<Environment> rval;
            lock_.lock();
            if (all_runtimes_.has(p_runtime))
            {
                //TODO check if it's not removed from `all_runtimes_` but being destructed already (consider remove it from the list immediately on destructor called)
                Environment* env = (Environment*) p_runtime;
                rval = env->shared_from_this();
            }
            lock_.unlock();
            return rval;
        }

        // return existing Environment on the caller thread
        std::shared_ptr<Environment> access()
        {
            std::shared_ptr<Environment> rval;
            lock_.lock();
            for (void* ptr : all_runtimes_)
            {
                //TODO check if it's not removed from `all_runtimes_` but being destructed already (consider remove it from the list immediately on destructor called)
                Environment* env = (Environment*) ptr;
                if (env->thread_id_ != Thread::UNASSIGNED_ID && env->is_caller_thread())
                {
                    rval = env->shared_from_this();
                    break;
                }
            }
            lock_.unlock();
            return rval;
        }

        // unsafe, may be destructing
        Environment* internal_access(void* p_runtime)
        {
            Environment* rval = nullptr;
            lock_.lock();
            if (all_runtimes_.has(p_runtime))
            {
                rval = (Environment*) p_runtime;
            }
            lock_.unlock();
            return rval;
        }

        bool exists(void* p_runtime) const
        {
            lock_.lock();
            const bool rval = all_runtimes_.has(p_runtime);
            lock_.unlock();
            return rval;
        }

        void add(void* p_runtime)
        {
            lock_.lock();
            jsb_check(!all_runtimes_.has(p_runtime));
            all_runtimes_.insert(p_runtime);
            lock_.unlock();
        }

        void remove(void* p_runtime)
        {
            lock_.lock();
            jsb_check(all_runtimes_.has(p_runtime));
            all_runtimes_.erase(p_runtime);
            lock_.unlock();
        }

        jsb_force_inline static EnvironmentStore& get_shared()
        {
            static EnvironmentStore global_store;
            return global_store;
        }

    private:
        BinaryMutex lock_;
        HashSet<void*> all_runtimes_;
    };

    struct InstanceBindingCallbacks
    {
        jsb_force_inline operator const GDExtensionInstanceBindingCallbacks* () const { return &callbacks_; }

        InstanceBindingCallbacks()
            : callbacks_ { create_callback, free_callback, reference_callback }
        {}

    private:
        static void* create_callback(void* p_token, void* p_instance)
        {
            return p_instance;
        }

        static void free_callback(void* p_token, void* p_instance, void* p_binding)
        {
            if (const std::shared_ptr<Environment> env = EnvironmentStore::get_shared().access(p_token))
            {
                // p_binding must equal to the return value of `create_callback`
                jsb_check(p_instance == p_binding);

                // must check before async, InstanceBindingCallback need to know whether the object should die or not if it's a ref-counted object.
                if (env->verify_object(p_binding))
                {
                    // Note: Our pointer to the native Godot object is about to become invalid. We must IMMEDIATELY
                    //       remove this pointer/address from our data structures. It's not safe to post a message and
                    //       do this work on the environment's thread, because another Godot object may be allocated at
                    //       the same address before our message is handled. This is not hypothetical, it was observed
                    //       in practice several times.
                    env->free_object(p_binding, FinalizationType::None);
                }
            }
        }

        static GDExtensionBool reference_callback(void* p_token, void* p_binding, GDExtensionBool p_reference)
        {
            if (const std::shared_ptr<Environment> env = EnvironmentStore::get_shared().access(p_token))
            {
                if (env->verify_object(p_binding) && env->add_async_call(
                    p_reference ? Environment::AsyncCall::TYPE_REF : Environment::AsyncCall::TYPE_DEREF,
                    p_binding))
                {
                    //NOTE Always return false to avoid `delete` in godot unreference() call,
                    //     object_gc_callback would eventually delete the RefCounted Object.
                    return false;
                }
            }
            return true;
        }

        GDExtensionInstanceBindingCallbacks callbacks_;
    };

    namespace { InstanceBindingCallbacks gd_instance_binding_callbacks = {}; }

    namespace
    {
#if JSB_PRINT_GC_TIME
        uint64_t gc_ticks = 0;

        void OnPreGCCallback(v8::Isolate* isolate, v8::GCType type, v8::GCCallbackFlags flags)
        {
            if (const OS* os = OS::get_singleton())
            {
                gc_ticks = os->get_ticks_msec();
            }
        }

        void OnPostGCCallback(v8::Isolate* isolate, v8::GCType type, v8::GCCallbackFlags flags)
        {
            JSB_LOG(VeryVerbose, "v8 gc time %dms type:%d flags:%d",
                OS::get_singleton() ? OS::get_singleton()->get_ticks_msec() - gc_ticks : -1, type, flags);
        }
#endif

    }

    namespace
    {
        /**
         * `__jsbLoadEngineModule("godot")` 的实现：不靠文件的那批模块（`godot`、`godot-jsb`）
         * 直接从 C++ 这边登记的那份表里取。Node 的加载钩子与浏览器构建生成的代码是同一份，
         * 两边共用这个入口。
         */
        void load_engine_module_callback(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            Environment* env = Environment::wrap(isolate->GetCurrentContext());
            if (env == nullptr || info.Length() < 1 || !info[0]->IsString())
            {
                impl::Helper::throw_error(isolate, "a module name is expected");
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            const String name = impl::Helper::to_string(isolate, info[0]);
            v8::Local<v8::Value> exports;
            if (!env->load_engine_module(name, exports))
            {
                // 失败时异常已经挂在 isolate 上，交给调用方原样抛出去
                return;
            }
            info.GetReturnValue().Set(exports);
        }
    } // namespace

    void install_engine_module_loader_global(Environment* p_env)
    {
        v8::Isolate* isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = p_env->get_context();
        const v8::Local<v8::Function> func = JSB_NEW_FUNCTION(context, load_engine_module_callback, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbLoadEngineModule"), func)
                .Check();
    }

    Environment::Environment(const CreateParams& p_params)
        : thread_id_(p_params.thread_id)
        , object_db_(p_params.initial_object_slots)
    {
        JSB_BENCHMARK_SCOPE(JSEnvironment, Construct);
        impl::GlobalInitialize::init();
        v8::Isolate::CreateParams create_params;
        create_params.array_buffer_allocator = &allocator_;
#if JSB_V8_CPPGC
        // old version:
        cpp_heap_ = v8::CppHeap::Create(impl::GlobalInitialize::get_platform(),
            v8::CppHeapCreateParams({}, v8::WrapperDescriptor(kWrapperTypeIndex, kWrapperInstanceIndex, kWrapperID)));
        // new version:
        // cpp_heap_ = v8::CppHeap::Create(impl::GlobalInitialize::get_platform(), v8::CppHeapCreateParams({}));
        create_params.cpp_heap = cpp_heap_.get();
#endif

        if (p_params.type == Type::Shadow) flags_ |= EF_Shadow;

#if JSB_WITH_NODE
        // isolate 交给 node 建：它要按 node 的方式算堆大小、配 allocator、登记到 platform。
        // 主环境与 Shadow 都建完整的 node 环境，差别只在这一行：Shadow 跑在编辑器的后台线程上，
        // 要用自己的 libuv 循环。
        node_ = impl::Node::create_isolate(isolate_, p_params.type == Type::Shadow);
        // 先算好结果再交给 jsb_checkf：那个宏在发布构建里会被整个去掉，写在条件里的调用也不会被求值。
        jsb_checkf(node_ != nullptr, "cannot start the Node environment");
#else
        isolate_ = v8::Isolate::New(create_params);
#endif
        isolate_->SetData(kIsolateEmbedderData, this);
#if JSB_PRINT_GC_TIME
        isolate_->AddGCPrologueCallback(&OnPreGCCallback);
        isolate_->AddGCEpilogueCallback(&OnPostGCCallback);
#endif

        {
            v8::Isolate::Scope isolate_scope(isolate_);

            // create context
            {
                v8::HandleScope handle_scope(isolate_);

                for (int index = 0; index < Symbols::kNum; ++index)
                {
                    symbols_[index].Reset(isolate_, v8::Symbol::New(isolate_));
                }

                native_classes_.reserve(p_params.initial_class_slots);
                script_classes_.reserve(p_params.initial_script_slots);

                module_loaders_.insert("godot", memnew(GodotModuleLoader));
                module_loaders_.insert("godot-jsb", memnew(BridgeModuleLoader));
                EnvironmentStore::get_shared().add(this);

                JSB_BENCHMARK_SCOPE(JSRealm, Construct);

#if JSB_WITH_NODE
                v8::Local<v8::Context> context = impl::Node::create_context(node_, isolate_);
#else
                v8::Local<v8::Context> context = v8::Context::New(isolate_);
#endif
                const v8::Context::Scope context_scope(context);
                const v8::Local<v8::Object> global = context->Global();

                context->SetAlignedPointerInEmbedderData(kContextEmbedderData, this, v8::kEmbedderDataTypeTagDefault);
                context_.Reset(isolate_, context);

#if JSB_WITH_NODE
                // 让 node 把 process、console、定时器这些全局装上；node 的模块钩子也要在这之后才装得上。
                // 「哪条 Promise 拒结到最终都没人接」由 node 自己判（见 impl::Node::start 里挂的那个监听器），
                // 这里不能再换掉 isolate 的 PromiseRejectCallback：一换掉，node 那套拒结记账就不运行了。
                const bool node_started = impl::Node::start(node_, isolate_, context, p_params.type == Type::Shadow);
                jsb_checkf(node_started, "cannot load the Node environment");
#endif

                // 全局 `require` 由加载钩子那一段装（装完就是 Node 的那一份 require）。

                internal::StringNames& names = internal::StringNames::get_singleton();

                // Populate StringNames replacement list so that classes can be lazily loaded by their exposed class name.
                if (internal::Settings::get_camel_case_bindings_enabled())
                {
                    List<StringName> exposed_class_list = internal::NamingUtil::get_exposed_original_class_list();

                    for (auto it = exposed_class_list.begin(); it != exposed_class_list.end(); ++it)
                    {
                        String exposed_name = internal::NamingUtil::get_class_name(*it);

                        if (exposed_name != *it)
                        {
                            names.add_replacement(*it, exposed_name);
                        }
                    }

                    List<Engine::Singleton> singleton_list;
                    Engine::get_singleton()->get_singletons(&singleton_list);

                    for (auto it = singleton_list.begin(); it != singleton_list.end(); ++it)
                    {
                        String exposed_name = internal::NamingUtil::get_class_name(it->name);

                        if (exposed_name != it->name)
                        {
                            names.add_replacement(it->name, exposed_name);
                        }
                    }

                    Vector<String> reserved_words = GodotJSScriptLanguage::get_singleton()->get_reserved_words();

                    List<StringName> utility_function_list;
                    Variant::get_utility_function_list(&utility_function_list);

                    for (auto it = utility_function_list.begin(); it != utility_function_list.end(); ++it)
                    {
                        String exposed_name = internal::NamingUtil::get_member_name(*it);

                        if (reserved_words.find(exposed_name) >= 0)
                        {
                            exposed_name = internal::NamingUtil::get_member_name("godot_" + exposed_name);
                        }

                        if (exposed_name != *it)
                        {
                            names.add_replacement(*it, exposed_name);
                        }
                    }

                    const int constant_count = CoreConstants::get_global_constant_count();
                    for (int index = 0; index < constant_count; ++index)
                    {
                        const StringName enum_name = CoreConstants::get_global_constant_enum(index);
                        String exposed_name = internal::NamingUtil::get_class_name(enum_name);

                        if (reserved_words.find(exposed_name) >= 0)
                        {
                            exposed_name = internal::NamingUtil::get_member_name("godot_" + exposed_name);
                        }

                        if (exposed_name != enum_name)
                        {
                            names.add_replacement(enum_name, exposed_name);
                        }
                    }
                }

                Essentials::register_(isolate_, context, global);
                register_primitive_bindings(this);

#if JSB_WITH_NODE
                // res:// / user:// 交给 Node 的加载器：必须在脚本开始加载之前装好，
                // 后面第一次 require/import 到这些路径时才认得它们。
                const bool hooks_installed = install_node_module_hooks(this);
                jsb_checkf(hooks_installed, "cannot install the Node module loader hooks");
#elif JSB_WITH_WEB
                // 没有 Node 的加载器：只装两个全局——引擎自带模块的取用入口，以及一个只会说「用不了」的 require。
                install_web_module_hooks(this);
#endif
            }

            //TODO call `start_debugger` at different stages for Editor/Game Runtimes.
            start_debugger(p_params.debugger_port);
        }
    }

    // no JS code should be executed in the destructor.
    Environment::~Environment()
    {
        //TODO not always safe
        if ((flags_ & EF_PreDispose) == 0)
        {
            JSB_LOG(Warning, "Environment is not disposed before destructing it %s", (uintptr_t) id());;
            check_internal_state();
            dispose();
        }

        JSB_LOG(Verbose, "destructing Environment %s", (uintptr_t) id());
#if JSB_WITH_ESSENTIALS
        timer_tags_.tags.clear();
        timer_manager_.clear_all();
#endif

        for (KeyValue<StringName, IModuleLoader*>& pair : module_loaders_)
        {
            memdelete(pair.value);
            pair.value = nullptr;
        }

        jsb_check(object_db_.size() == 0);
        string_name_cache_.clear();

        // cleanup all class templates (must do after objects cleaned up)
        native_classes_.clear();

        //NOTE make sure that the isolate is not used in the bindings (such as Callable)
#if JSB_WITH_NODE
        // 登记在 node platform 上的 isolate 不能直接 Dispose：要先解除登记（内部会顺带释放 isolate）
        impl::Node::dispose_isolate(node_, isolate_);
#else
        isolate_->Dispose();
#endif
        isolate_ = nullptr;

        variant_allocator_.drain();
    }

    void Environment::init()
    {
#if JSB_WITH_NODE
        // 脚本（不是 ES 模块）里写的 `import(...)`：node 给脚本准备的回调认不了 GodotJS 的脚本，自己登记一份
        install_node_esm_dynamic_import(this);
#endif

        // 运行期内嵌模块：`godot.annotations` 与 `jsb.inject` 给 Godot 的类型装上注入（后者会顺带
        // 把 `godot.lib.api`、`godot.typeloader` 拉起来）；`jsb.core` 里的函数给 C++ 侧读（脚本注解与
        // `$wait`）。这些源码嵌在引擎二进制里（见 SCsub）。
        // Shadow 环境也要跑脚本（编辑器后台读脚本的类名、属性、信号），所以这三份跟主环境一样载入。
        // 浏览器构建先跳过：这几份模块也是导到发布目录里的普通文件，要等浏览器取上来才有
        //（见 GodotJSScriptLanguage::resume_after_web_boot）。
#if !JSB_WITH_WEB
        jsb_ensuref(ensure_runtime_entry_modules() == OK,
                "the embedded modules were not found, run 'scons' again to refresh all *.gen.cpp sources");
#endif
    }

    Error Environment::ensure_runtime_entry_modules()
    {
        if (runtime_entry_modules_loaded_)
        {
            return OK;
        }

        // 先立旗再读：`jsb.inject` 会顺着 require 把 `godot.lib.api`、`godot.typeloader` 拉起来，
        // 那几份也走 load()，不先立旗就会绕回这里重复载入
        runtime_entry_modules_loaded_ = true;

        static constexpr const char* const kRuntimeEntryModules[] = { "jsb.core", "godot.annotations", "jsb.inject" };
        for (const char* const module_id : kRuntimeEntryModules)
        {
            if (load(module_id) != OK)
            {
                // 没读成就当没读过，下次有人要用再试一次，报错也跟着报在那次上
                runtime_entry_modules_loaded_ = false;
                JSB_LOG(Error, "the runtime module '%s' could not be loaded", module_id);
                return ERR_COMPILATION_FAILED;
            }
        }
        return OK;
    }

#if JSB_WITH_NODE
    bool Environment::strip_types(const String& p_source, String& r_stripped)
    {
        // 导出发浏览器的包时由导出插件调用，那时候引擎这边没开过任何 V8 作用域，自己套上。
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        const v8::Local<v8::Context> context = context_.Get(isolate_);
        const v8::Context::Scope context_scope(context);

        v8::Local<v8::Value> strip_fn;
        if (!context->Global()
                     ->Get(context, impl::Helper::new_string_ascii(isolate_, "__jsbStripTypes"))
                     .ToLocal(&strip_fn)
                || !strip_fn->IsFunction())
        {
            JSB_LOG(Error,
                "this Node build cannot strip TypeScript types, so `.ts` sources cannot be turned into "
                "browser modules (looking for node:module's stripTypeScriptTypes)");
            return false;
        }

        v8::Local<v8::Value> argv[] = { impl::Helper::new_string(isolate_, p_source) };
        const v8::TryCatch try_catch(isolate_);
        v8::Local<v8::Value> result;
        if (!strip_fn.As<v8::Function>()->Call(context, v8::Undefined(isolate_), 1, argv).ToLocal(&result))
        {
            String message = "(unknown error)";
            if (!try_catch.Message().IsEmpty())
            {
                const v8::String::Utf8Value utf8(isolate_, try_catch.Message()->Get());
                message = String::utf8(*utf8);
            }
            JSB_LOG(Error, "cannot strip the TypeScript types from this source: %s", message);
            return false;
        }
        r_stripped = impl::Helper::to_string(isolate_, result);
        return true;
    }
#endif // JSB_WITH_NODE

    void Environment::dispose()
    {
        JSB_LOG(Verbose, "disposing Environment %s", (uintptr_t) id());

        flags_ |= EF_PreDispose;

#if JSB_WITH_NODE
        // 收摊前再替这个环境推一帧：到这一步才产生、或者到这一步才被判成“没人接”的 Promise 拒结，
        // 要在这一帧里被 node 发出来、再由它写进引擎日志；不推这一帧就退得悄无声息。转完再走下面的 stop()。
        advance_one_frame();

        {
            // 收摊顺序照 node 自己嵌 node 的做法：先在 isolate 与 context 还进入着的时候把 JS 世界关掉
            // （process 的 exit 钩子要执行 JS），环境放完才动 context 与 isolate。
            v8::Isolate::Scope isolate_scope(isolate_);
            v8::HandleScope handle_scope(isolate_);
            v8::Local<v8::Context> context = context_.Get(isolate_);
            v8::Context::Scope context_scope(context);
            impl::Node::stop(node_, isolate_);
        }
#endif
        // destroy context
        {
            v8::Isolate* isolate = this->isolate_;
            v8::Isolate::Scope isolate_scope(isolate);
            v8::HandleScope handle_scope(isolate);
            v8::Local<v8::Context> context = context_.Get(get_isolate());

            function_refs_.clear();
            while (!function_bank_.is_empty()) function_bank_.remove_last();
            // function_bank_.clear();

            context->SetAlignedPointerInEmbedderData(kContextEmbedderData, nullptr, v8::kEmbedderDataTypeTagDefault);

            script_modules_.clear();
            typeloader_exports_.Reset();
            context_.Reset();
        }

        while (!script_classes_.is_empty())
        {
            const ScriptClassID id = script_classes_.get_first_index();
            script_classes_.remove_at_checked(id);
        }

        for (int index = 0; index < Symbols::kNum; ++index)
        {
            symbols_[index].Reset();
        }

        exec_async_calls();
        _on_gc_request();

        // Cleanup all objects by forcibly invoke all callbacks not invoked by v8.
        JSB_LOG(Verbose, "cleanup %d objects", object_db_.size());
        while (void* pointer = object_db_.try_get_first_pointer())
        {
            JSB_LOG(VeryVerbose, " - %s", (uintptr_t) pointer);
            free_object(pointer, FinalizationType::Default /* Force? */);
        }

        variant_allocator_.drain();
        flags_ |= EF_PostDispose;
        EnvironmentStore::get_shared().remove(this);
    }

    void Environment::advance_one_frame()
    {
        // 排着的东西自己又用到这个环境时（比如微任务里再去读一份脚本），里层那一次不再推一遍，
        // 外层的这一轮会把它们一起带过去。
        if (frame_advancing_)
        {
            return;
        }

        struct Scope
        {
            bool& flag;
            ~Scope() { flag = false; }
        } scope { frame_advancing_ };

        frame_advancing_ = true;
        update();
    }

    void Environment::update()
    {
#if JSB_WITH_NODE
        // node 的定时器、异步 IO 排在 libuv 循环和它的线程池里，每帧各转一轮
        impl::Node::pump(node_, isolate_, context_);
#endif

#if JSB_WITH_ESSENTIALS
        const uint64_t now_usec = OS::get_singleton()->get_ticks_usec();
        if (!timer_clock_baselined_)
        {
            timer_clock_baselined_ = true;
            timer_wall_base_usec_ = now_usec;
        }

        // 时间回退按 0 处理，避免无符号相减绕回巨大值
        const uint64_t elapsed_micro = now_usec > timer_wall_base_usec_ ? now_usec - timer_wall_base_usec_ : 0;
        timer_wall_base_usec_ = now_usec;

        timer_micro_accum_ += elapsed_micro;
        const uint64_t elapsed_msecs = timer_micro_accum_ / 1000ULL;
        timer_micro_accum_ %= 1000ULL;

        const bool timers_ready = timer_manager_.tick(elapsed_msecs);
        if (timers_ready)
        {
            v8::Isolate::Scope isolate_scope(isolate_);
            v8::HandleScope handle_scope(isolate_);

            //TODO be able to handle the uncaught exceptions in env (instead of being swallowed in the timer invocation).
            //     we need to forward it to onerror (if the current env is the master of a worker)
            if (timer_manager_.invoke_timers(isolate_))
            {
                notify_microtasks_run();
            }
        }
#endif

        exec_async_calls();

        if (flags_ & EF_MicrotaskCheckpoint)
        {
            flags_ &= ~EF_MicrotaskCheckpoint;
            if (!context_.IsEmpty())
            {
                // 跑微任务时 V8 要求已经进入了上下文：`async` 函数 await 后面那一半就是靠微任务
                // 接上的，没进入上下文就接，拿到的是空上下文。这里自己套一层，不指望调用方进入过。
                v8::HandleScope handle_scope(isolate_);
                const v8::Local<v8::Context> context = context_.Get(isolate_);
                const v8::Context::Scope context_scope(context);
                isolate_->PerformMicrotaskCheckpoint();
            }
        }

        variant_allocator_.drain();
    }

    uint64_t Environment::timer_clock_pending_msec() const
    {
#if JSB_WITH_ESSENTIALS
        if (!timer_clock_baselined_)
        {
            return 0;
        }
        const uint64_t now_usec = OS::get_singleton()->get_ticks_usec();
        const uint64_t elapsed_micro = now_usec > timer_wall_base_usec_ ? now_usec - timer_wall_base_usec_ : 0;
        return (elapsed_micro + timer_micro_accum_) / 1000ULL;
#else
        return 0;
#endif
    }

    // handle async calls (from InstanceBindingCallbacks)
    void Environment::exec_async_calls()
    {
#if JSB_THREADING
        std::vector<AsyncCall>& calls = async_calls_.swap();
        if (!calls.empty())
        {
            for (const AsyncCall& call : calls)
            {
                exec_async_call(call.type_, call.binding_);
            }
            calls.clear();
        }
#endif
    }

    void Environment::exec_async_call(AsyncCall::Type p_type, void* p_binding)
    {
        switch (p_type)
        {
        case AsyncCall::TYPE_REF:       reference_object(p_binding, true); break;
        case AsyncCall::TYPE_DEREF:     reference_object(p_binding, false); break;
        case AsyncCall::TYPE_GC_FREE:   free_object(p_binding, FinalizationType::Default); break;
        case AsyncCall::TYPE_GC_REQUEST: _on_gc_request(); break;
        default: jsb_checkf(false, "unknown AsyncCall: %d", p_type); break;
        }
    }

    bool Environment::add_async_call(AsyncCall::Type p_type, void* p_binding)
    {
#if JSB_THREADING
        if (Thread::get_caller_id() != thread_id_)
        {
            async_calls_.add(AsyncCall(p_type, p_binding));
            return true;
        }
#endif
        exec_async_call(p_type, p_binding);
        return true;
    }

    std::shared_ptr<Environment> Environment::_access(void* p_runtime)
    {
        return EnvironmentStore::get_shared().access(p_runtime);
    }

    std::shared_ptr<Environment> Environment::_access()
    {
        return EnvironmentStore::get_shared().access();
    }

    NativeObjectID Environment::bind_godot_object(NativeClassID p_class_id, Object* p_pointer, const v8::Local<v8::Object>& p_object, bool p_js_owned_non_ref)
    {
        // handle the shadow instance created by asynchronous ResourceLoader
        if (ScriptInstance* si = p_pointer->get_script_instance(); si && !si->is_placeholder())
        {
            // to ensure the type of the script instance is GodotJSScriptInstanceBase
            if (si->get_language() == GodotJSScriptLanguage::get_singleton())
            {
                GodotJSScriptInstanceBase* script_instance = (GodotJSScriptInstanceBase*) si;
                if (script_instance->is_shadow())
                {
                    // need to strongly reference the owner object if it's RefCounted. we use Variant for simplicity
                    const Variant holder = p_pointer;
                    const Ref<GodotJSScript> script = script_instance->get_js_script();
                    jsb_check(script.is_valid());
                    JSB_LOG(Verbose, "displace a shadow script instance %s (%s)", (uintptr_t) p_pointer, script->get_path());
                    List<Pair<StringName, Variant>> state;
                    script_instance->get_property_state(state);
                    p_pointer->set_script_instance(nullptr);
                    ScriptInstance* new_script_instance = script->instance_create(p_object, p_pointer, this);
                    jsb_check(new_script_instance);
                    jsb_unused(new_script_instance);
                    for (const Pair<StringName, Variant>& pair : state)
                    {
                        new_script_instance->set(pair.first, pair.second);
                    }
                    const NativeObjectID new_id = try_get_object_id(p_pointer);
                    jsb_check(new_id);
                    return new_id;
                }
            }
        }

        // We need to increase the refcount because Godot Objects are bound as external pointer with a strong JS reference,
        // and unreference() will always be called on gc callbacks.
        int external_rc = 1;
        if (p_pointer->is_ref_counted())
        {
            RefCounted* ref_counted = (RefCounted*) p_pointer;
            if (!ref_counted->init_ref())
            {
                JSB_LOG(Error, "can not bind a dead object %d", (uintptr_t) p_pointer);
                return {};
            }
            // for a ref-counted object which instantiated by GodotJS, the external_rc will be 0.
            // then, the object will behave like a managed JS object.
            // otherwise, it will be strongly referenced in JS until all external references are released (unreference).
            external_rc = ref_counted->get_reference_count() - 1;
        }
        const NativeObjectID object_id = bind_pointer(p_class_id, NativeClassType::GodotObject, (void*) p_pointer, p_object, external_rc, p_js_owned_non_ref);

        p_pointer->get_instance_binding(this, gd_instance_binding_callbacks);
        return object_id;
    }

    NativeObjectID Environment::bind_pointer(NativeClassID p_class_id, NativeClassType::Type p_type, void* p_pointer, const v8::Local<v8::Object>& p_object, int p_external_rc, bool p_js_owned_non_ref)
    {
        check_internal_state();
        jsb_checkf(native_classes_.is_valid_index(p_class_id), "bad class_id");

        ObjectHandlePtr handle;
        const NativeObjectID object_id = object_db_.add_object(p_pointer, &handle);
        jsb_check(p_object->InternalFieldCount() == IF_ObjectFieldCount);
        jsb_check((uintptr_t) p_type % 2 == 0); // fake 2-byte alignment

        // V8 15.x dropped the bulk setter, so each field is written on its own
        p_object->SetAlignedPointerInInternalField(IF_Pointer, p_pointer, v8::kEmbedderDataTypeTagDefault);
        p_object->SetAlignedPointerInInternalField(IF_ClassType, (void*)(uintptr_t) p_type, v8::kEmbedderDataTypeTagDefault);

        handle->class_id = p_class_id;
        handle->js_owned_non_ref_ = p_js_owned_non_ref;
#if JSB_DEBUG
        handle->pointer = p_pointer;
#endif

        jsb_v8_check(native_classes_.get_value(p_class_id).type == p_type);
        handle->ref_.Reset(isolate_, p_object);
        if (p_external_rc == 0)
        {
            handle->ref_.SetWeak(p_pointer, &object_gc_callback, v8::WeakCallbackType::kInternalFields);
        }
        else
        {
            jsb_check(p_external_rc > 0);
            handle->ref_count_ = p_external_rc;
        }
        JSB_LOG(VeryVerbose, "bind object class:%s(%d) addr:%d id:%d",
            (String) native_classes_.get_value(p_class_id).name, p_class_id,
            (uintptr_t) p_pointer, object_id);
        return object_id;
    }

    void Environment::mark_as_persistent_object(void* p_pointer)
    {
        if (!persistent_objects_.has(p_pointer))
        {
            persistent_objects_.insert(p_pointer);
            reference_object(p_pointer, true);
            return;
        }
        JSB_LOG(Error, "duplicate adding persistent object: %d", (uintptr_t) p_pointer);
    }

    void* Environment::get_verified_object(const v8::Local<v8::Object>& p_obj, NativeClassType::Type p_type) const
    {
        if (!TypeConvert::is_object(p_obj, p_type))
        {
            return nullptr;
        }
        void* pointer = p_obj->GetAlignedPointerFromInternalField(IF_Pointer, v8::kEmbedderDataTypeTagDefault);
        return verify_object(pointer) ? pointer : nullptr;
    }

    bool Environment::reference_object(void* p_pointer, bool p_is_inc)
    {
        check_internal_state();
        const ObjectHandlePtr object_handle = object_db_.try_get_object(p_pointer);
        if (jsb_unlikely(!object_handle))
        {
            JSB_LOG(Verbose, "UNEXPECTED bad pointer %d", (uintptr_t) p_pointer);
            return false;
        }

        // must not be a valuetype object
        // jsb_check(native_classes_.get_value(object_handle->class_id).type != NativeClassType::GodotPrimitive);

        // adding references
        if (p_is_inc)
        {
            if (object_handle->ref_count_ == 0)
            {
                // A first-pass GC callback may already have reset `ref_` while second-pass free
                // is still pending. Treat this as a stale/dead binding instead of crashing.
                if (jsb_unlikely(object_handle->ref_.IsEmpty()))
                {
                    JSB_LOG(Warning, "UNEXPECTED inc reference on dead value %d", (uintptr_t) p_pointer);
                    return false;
                }
                object_handle->ref_.ClearWeak();
            }
            ++object_handle->ref_count_;
            return true;
        }

        // removing references
        if (jsb_unlikely(object_handle->ref_.IsEmpty()))
        {
            JSB_LOG(Warning, "UNEXPECTED dec reference on dead value %d", (uintptr_t) p_pointer);
            return false;
        }

        jsb_check(object_handle->ref_count_ > 0);

        --object_handle->ref_count_;
        if (object_handle->ref_count_ == 0)
        {
            object_handle->ref_.SetWeak(p_pointer, &object_gc_callback, v8::WeakCallbackType::kInternalFields);
        }
        return true;
    }

    // jsb_force_inline static void clear_internal_field(v8::Isolate* isolate, const v8::Global<v8::Object>& p_obj)
    // {
    //     v8::HandleScope handle_scope(isolate);
    //     const v8::Local<v8::Object> obj = p_obj.Get(isolate);
    //     obj->SetAlignedPointerInInternalField(IF_Pointer, nullptr);
    // }

    // the only case `free_object` called from background threads is when it's called from InstanceBindingCallbacks::free_callback
    // in this case, the only modified state is object_db_ (p_finalize is FinalizationType::None)
    // ---
    // whether the ObjectHandlePtr lock satisfies the requirement of thread safety is still unknown
    void Environment::free_object(void* p_pointer, FinalizationType p_finalize)
    {
        if (p_finalize != FinalizationType::None)
        {
            check_internal_state();
        }
        ObjectHandlePtr object_handle = object_db_.try_get_object(p_pointer);

        // avoid crash in the situation that `InstanceBindingCallbacks::free_callback` is called before JS object gc callback is called,
        // which makes the pointer already erased in `object_gc_callback`
        if (jsb_unlikely(!object_handle))
        {
            return;
        }

#if JSB_DEBUG
        jsb_check(object_handle->pointer == p_pointer);
#endif
        const NativeClassID class_id = object_handle->class_id;
        const bool js_owned_non_ref = object_handle->js_owned_non_ref_;
        // hold it in a local variable to avoid gc too early
        v8::Global<v8::Object> obj_ref = std::move(object_handle->ref_);

        // erase from ObjectDB before clearing the ref to avoid exposing a transient state
        // with an empty `ref_` in the ObjectDB, which can race with reference callbacks.
        object_db_.remove_object(object_handle, p_pointer);

        // TODO: Look into if we ought to be calling obj->free_instance_binding(this)

        //TODO do not clear the internal field if calling from JS GC
        // if (p_finalize != FinalizationType::None)
        // {
        //     //NOTE if we clear the internal field here,
        //     //     only null check is required when reading this value later
        //     //     (like the usage in '_godot_object_method')
        //     clear_internal_field(isolate_, obj_ref);
        // }

        obj_ref.Reset();

        if (p_finalize != FinalizationType::None)
        {
            const NativeClassInfo& class_info = native_classes_.get_value(class_id);
            const bool is_persistent = persistent_objects_.erase(p_pointer);

            JSB_LOG(VeryVerbose, "free_object class:%s(%d) addr:%d",
                (String) class_info.name, class_id,
                (uintptr_t) p_pointer);

            FinalizationType finalize_type = is_persistent ? FinalizationType::None : p_finalize;
            if (finalize_type != FinalizationType::None && class_info.type == NativeClassType::GodotObject)
            {
                const Object* godot_object = static_cast<const Object*>(p_pointer);
                if (!godot_object->is_ref_counted() && !js_owned_non_ref)
                {
                    finalize_type = FinalizationType::None;
                }
            }

            //NOTE Godot will call Object::_predelete to post a notification NOTIFICATION_PREDELETE which finally call `ScriptInstance::callp`
            class_info.finalizer(this, p_pointer, finalize_type);
        }
        else
        {
            jsb_check(!persistent_objects_.has(p_pointer));
            JSB_LOG(VeryVerbose, "(skip) free_object class_id:%d addr:%d", class_id, (uintptr_t) p_pointer);
        }
    }

    void Environment::start_debugger(int32_t p_port)
    {
#if JSB_WITH_NODE
        // 带 node 的环境用 node 自带的调试器，前端就是普通的 DevTools（ws://127.0.0.1:<端口>）。
        // 只能在这里开，也就是项目脚本还没开始加载的时候：V8 只把“当时已经有调试器客户端”时
        // 编译的脚本登记给 DevTools，晚一步开，先前加载的脚本在 DevTools 里看不到，断点也打不上。
        if (p_port != internal::Settings::kDebuggerPortDisabled && node_ != nullptr)
        {
            JSB_HANDLE_SCOPE(isolate_);

            String url;
            String reason;
            if (impl::Node::open_devtools(node_, isolate_, context_.Get(isolate_), p_port,
                    internal::Settings::get_wait_for_debugger(), url, reason))
            {
                // 记下真正生效的那份地址：端口可能是引擎自己挑的，用户手上没有“设置里那个数”可对。
                debugger_url_ = url;
                return;
            }

            // 没真绑上就不报成功：调试口没开成不影响游戏跑，但用调试器的人得知道它不在、以及为什么不在。
            JSB_LOG(Warning, "node: the debugger did not start: %s", reason.utf8().get_data());
        }
#endif
        // 调试口是 node 自带的，没 node 环境就没得开。
        jsb_unused(p_port);
    }

    void Environment::get_statistics(Statistics& r_stats) const
    {
        check_internal_state();
        impl::Helper::get_statistics(isolate_, r_stats.custom_fields);

        r_stats.objects = object_db_.size();
        r_stats.native_classes = native_classes_.size();
        r_stats.script_classes = script_classes_.size();
        r_stats.cached_string_names = string_name_cache_.size();
        r_stats.persistent_objects = persistent_objects_.size();
        r_stats.allocated_variants = variant_allocator_.get_allocated_num();
    }

    ObjectCacheID Environment::get_cached_function(const v8::Local<v8::Function>& p_func)
    {
        v8::Isolate* isolate = get_isolate();
        const auto& it = function_refs_.find(TWeakRef(isolate, p_func));
        if (it != function_refs_.end())
        {
            const ObjectCacheID callback_id = it->second;
            TStrongRef<v8::Function>& strong_ref = function_bank_.get_value(callback_id);
            strong_ref.ref();
            return callback_id;
        }
        const ObjectCacheID new_id = function_bank_.add(TStrongRef(isolate, p_func));
        function_refs_.insert(std::pair(TWeakRef(isolate, p_func), new_id));
        return new_id;
    }

    void Environment::scan_external_changes()
    {
        check_internal_state();
        Vector<StringName> changed_modules;
        for (KeyValue<StringName, LoadedScript>& kv : script_modules_)
        {
            LoadedScript& script = kv.value;
            // 挂着 Godot 脚本的那份由资源管理器通知（见 GodotJSScript::reload），这里只管其余的
            if (script.script_class_id) continue;
            if (script.mark_as_reloading())
            {
                changed_modules.append(kv.key);
            }
        }

        for (const StringName& id : changed_modules)
        {
            JSB_LOG(Verbose, "changed module check: %s", id);
            load(id);
        }
    }

    ModuleReloadResult::Type Environment::mark_as_reloading(const StringName& p_name)
    {
        check_internal_state();
        if (LoadedScript* script = find_script_module(p_name))
        {
            if (script->is_reloading() || script->mark_as_reloading())
            {
                return ModuleReloadResult::Requested;
            }
            return ModuleReloadResult::NoChanges;
        }
        return ModuleReloadResult::NoSuchModule;
    }

    void Environment::forget_module(const StringName& p_module_id)
    {
#if JSB_WITH_NODE
        // 这两个入口都从引擎那边进来（热重载、资源刷新），调用方不一定已经进入过 isolate 和上下文：
        // V8 造句柄要有 HandleScope，没有就直接把进程判死，所以自己把作用域套上。
        // 同一个 isolate 重复进入是允许的，已经套过的外层不受影响。
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        const v8::Local<v8::Context> context = context_.Get(isolate_);
        const v8::Context::Scope context_scope(context);

        forget_module_via_node(this, p_module_id);
#else
        jsb_unused(p_module_id);
#endif
    }

    bool Environment::list_required_children(const String& p_module_id, Vector<String>& r_files)
    {
#if JSB_WITH_NODE
        // 同上：导出打包时由导出插件调用，那时候引擎这边没有开过任何 V8 作用域。
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        const v8::Local<v8::Context> context = context_.Get(isolate_);
        const v8::Context::Scope context_scope(context);

        return list_module_children_via_node(this, p_module_id, r_files);
#else
        jsb_unused(p_module_id);
        jsb_unused(r_files);
        return false;
#endif
    }

    bool Environment::require_module(const String& p_specifier, v8::Local<v8::Value>& r_exports)
    {
        check_internal_state();
        jsb_check(!p_specifier.is_empty());

#if JSB_WITH_NODE
        return require_module_via_node(this, p_specifier, r_exports);
#elif JSB_WITH_WEB
        // 浏览器构建：模块由浏览器提前加载好（见 bridge/jsb_web_module_hooks.cpp），这里只负责取出来。
        return web_module_lookup(this, p_specifier, r_exports);
#else
        // 两边都没有：这份构建既不读文件也不跑模块，说清楚比编一个错强
        impl::Helper::throw_error(isolate_, jsb_format("reading a module needs a module loader, which this build does not have (tried '%s')", p_specifier));
        return false;
#endif
    }

    Error Environment::load(const String& p_name, LoadedScript** r_script)
    {
        JSB_BENCHMARK_SCOPE(JSRealm, load);
        check_internal_state();

#if JSB_WITH_WEB
        // 浏览器构建里那三份内嵌模块是导到发布目录里的文件，引擎刚启动那会儿浏览器还没取上来；
        // 取齐之后第一次用到这里补上（取齐的动作在 GodotJSScriptLanguage::resume_after_web_boot）。
        if (Error err = ensure_runtime_entry_modules(); err != OK)
        {
            if (r_script) *r_script = nullptr;
            return err;
        }
#endif

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        v8::Local<v8::Context> context = context_.Get(isolate);
        v8::Context::Scope context_scope(context);

        const impl::TryCatch try_catch_run(isolate);

        const StringName requested_id(p_name);

        // 已经读过的直接拿 id 去 require（Node 的缓存会当场把导出交回来），没读过的先问一次“这个说明符是哪个文件”：
        // 模块 id 一律用资源路径，同一个文件不管从哪边引都落到同一条记录、同一个实例上
        ModuleSourceLocation location;
#if JSB_WITH_NODE
        if (find_script_module(requested_id) == nullptr)
        {
            location = resolve_module_source(this, p_name, String());
        }
#elif JSB_WITH_WEB
        // 浏览器构建里没有 Node 那套说明符解析：预载清单里的模块名就是资源路径（导出器写的就是
        // res:// 路径），这里直接照原样认。不认就进不了下面那段“这是不是一份工程脚本”的判断，
        // 脚本类永远解不出来，挂上去的就是个空壳脚本。
        if (p_name.begins_with("res://") || p_name.begins_with("user://"))
        {
            location.path = p_name;
            location.format = p_name.ends_with(".cjs") ? "commonjs" : "module";
        }
#endif

        const StringName module_id = location.found() ? StringName(location.path) : requested_id;

        LoadedScript* reloading = find_script_module(module_id);
        const bool is_reloading = reloading != nullptr && reloading->is_reloading();
        if (is_reloading)
        {
            // 文件改了：先让 Node 把它忘掉，下面这次 require 才会重新读、重新执行
            forget_module(module_id);
        }

        v8::Local<v8::Value> exports;
        if (!require_module(module_id, exports))
        {
            // 异常是模块里原样抛出来的，这里报出来；调用方只拿到一个失败码
            JSB_LOG(Warning, "something went wrong on loading '%s'\n%s", module_id, BridgeHelper::get_exception(try_catch_run));
            if (r_script) *r_script = nullptr;
            return ERR_COMPILATION_FAILED;
        }

        // 依赖是在 require 的过程中读的，它们也会往这张表里加东西，所以记录到这一步才取
        LoadedScript* record = find_script_module(module_id);
        const bool is_new = record == nullptr;
        if (is_new)
        {
            record = &script_modules_[module_id];
            record->id = module_id;
            record->source_info.source_filepath = location.path;
            record->source_info.format = location.format;
            record->source_info.package_filepath = location.package_json;
        }
        if (is_reloading)
        {
            record->mark_as_reloaded();
        }
        record->note_source_state();

        if (is_new || is_reloading)
        {
            if (!record->source_info.source_filepath.is_empty())
            {
                get_source_map_cache().invalidate(record->source_info.source_filepath);
            }

            if (record->is_script_module())
            {
                const impl::TryCatch try_catch_parse(isolate);
                ScriptClassInfo::_parse_script_class(isolate, context, *record, exports);
                if (try_catch_parse.has_caught())
                {
                    JSB_LOG(Error, "something wrong when parsing '%s'\n%s", module_id, BridgeHelper::get_exception(try_catch_parse));
                }
            }
        }

        if (r_script) *r_script = record;
        return OK;
    }

    void Environment::note_evaluated_module(const String& p_module_id, const String& p_format, const v8::Local<v8::Value>& p_exports)
    {
        check_internal_state();
        // 从 JS 那边直接进来，已经身处 isolate；重复进入同一个 isolate 是允许的。
        v8::Isolate* isolate = get_isolate();
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = context_.Get(isolate);
        const v8::Context::Scope context_scope(context);

        LoadedScript* record = find_script_module(p_module_id);
        const bool is_new = record == nullptr;
        if (is_new)
        {
            record = &script_modules_[p_module_id];
            record->id = p_module_id;
            record->source_info.source_filepath = p_module_id;
            record->source_info.format = p_format;
            record->note_source_state();
            get_source_map_cache().invalidate(p_module_id);
        }
        if (!record->is_script_module() || !p_exports->IsObject())
        {
            return;
        }

        // 这里不要加「类上已有 ClassModuleId 标记就跳过」的防重登记判断：
        // 脚本子类会从基类继承这个符号，那样会把所有跨脚本类继承的子类误判成已登记。
        // 重复解析本身不需要防：footer 只在模块求值那次跑，热重载重新求值后
        // `_parse_script_class` 走 existed 分支刷新同一份类信息，是幂等的。
        const impl::TryCatch try_catch_parse(isolate);
        ScriptClassInfo::_parse_script_class(isolate, context, *record, p_exports);
        if (try_catch_parse.has_caught())
        {
            JSB_LOG(Error, "something wrong when parsing the evaluated module '%s'\n%s", p_module_id, BridgeHelper::get_exception(try_catch_parse));
        }
    }

    NativeObjectID Environment::crossbind(Object* p_this, ScriptClassID p_class_id, const Variant** p_args, int p_argcount)
    {
        this->check_internal_state();
        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        v8::Local<v8::Context> context = context_.Get(isolate);
        v8::Context::Scope context_scope(context);

        // Can occur at runtime if object.set_script(...) is used, or in the editor due to hot-reloading etc.
        if (const NativeObjectID object_id = this->try_get_object_id(p_this))
        {
            JSB_LOG(Verbose, "crossbinding on previously bound object %d (addr:%d), rebind it to script class %d", object_id, (uintptr_t) p_this, p_class_id);

            //TODO may not work in this way
            _rebind(isolate, context, p_this, p_class_id);
            return object_id;
        }

        StringName js_class_name;
        v8::Local<v8::Object> class_obj;

        {
            const ScriptClassInfoPtr class_info = this->get_script_class(p_class_id);
            js_class_name = class_info->js_class_name;
            class_obj = class_info->js_class.Get(isolate);
            JSB_LOG(VeryVerbose, "crossbind %s %s(%d) %d", class_info->js_class_name, class_info->native_class_name, class_info->native_class_id, (uintptr_t) p_this);
            jsb_check(!class_obj->IsNullOrUndefined());
        }

        v8::Local<v8::Array> arguments = v8::Array::New(isolate, p_argcount);

        for (int index = 0; index < p_argcount; ++index)
        {
            v8::Local<v8::Value> argument;

            if (TypeConvert::gd_var_to_js(isolate, context, *p_args[index], argument))
            {
                arguments->Set(context, index, argument);
            }
            else
            {
                JSB_LOG(Error,
                    "failed to convert constructor argument %d for '%s' (%s)",
                    index,
                    js_class_name,
                    Variant::get_type_name((*p_args[index]).get_type()));
                return {};
            }
        }

        const impl::TryCatch try_catch_run(isolate);

        v8::Local<v8::Value> class_prototype = class_obj->Get(context, jsb_name(this, prototype)).ToLocalChecked();
        v8::Local<v8::Function> new_target = impl::Helper::new_noop_constructor(isolate_, context);
        new_target->Set(context, jsb_name(this, prototype), class_prototype).Check();
        new_target->Set(context, jsb_symbol(this, ConstructorBindObject), v8::External::New(isolate, p_this, v8::kExternalPointerTypeTagDefault)).Check();

        v8::Local<v8::Object> reflect = context->Global()->Get(context, jsb_name(this, Reflect)).ToLocalChecked().As<v8::Object>();
        v8::Local<v8::Function> reflect_construct = reflect->Get(context, jsb_name(this, construct)).ToLocalChecked().As<v8::Function>();
        v8::Local<v8::Value> reflect_args[] = {
                class_obj,
                arguments,
                new_target
        };

        v8::MaybeLocal<v8::Value> constructed_value = reflect_construct->Call(context, reflect, 3, reflect_args);

        if (try_catch_run.has_caught())
        {
            JSB_LOG(Error, "something went wrong when constructing '%s'\n%s", js_class_name, BridgeHelper::get_exception(try_catch_run));
            return {};
        }

        jsb_check(!constructed_value.IsEmpty());
        v8::Local<v8::Value> instance;
        if (!constructed_value.ToLocal(&instance) || !instance->IsObject())
        {
            JSB_LOG(Error, "bad instance '%s", js_class_name);
            return {};
        }

        const NativeObjectID bound_object_id = this->try_get_object_id(p_this);
        if (!bound_object_id)
        {
            JSB_LOG(Error, "constructed '%s' but did not bind native object %d", js_class_name, (uintptr_t) p_this);
        }
        return bound_object_id;
    }

    void Environment::rebind(Object *p_this, ScriptClassID p_class_id)
    {
        //TODO a dirty but approaching solution for hot-reloading
        this->check_internal_state();
        v8::Isolate* isolate = get_isolate();
        // 这个入口由引擎那边进来（脚本资源被标成待重读之后，下一次用到这份脚本时重挂原型），
        // 调用方不一定已经进入过 isolate：GDScript 里问一句 `script.can_instantiate()` 就会走到这里。
        // 进上下文要先有「当前线程的 isolate」，没进入过就是拿空指针当 isolate 用，当场段错误。
        // 从 JS 那边过来时已经进过了，重复进入同一个 isolate 是允许的，外层作用域不受影响。
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        v8::Local<v8::Context> context = context_.Get(isolate);
        v8::Context::Scope context_scope(context);

        _rebind(isolate, context, p_this, p_class_id);
    }

    void Environment::_rebind(v8::Isolate* isolate, const v8::Local<v8::Context> context, Object *p_this, ScriptClassID p_class_id)
    {
        //TODO a dirty but approaching solution for hot-reloading
        v8::Local<v8::Object> instance;
        if (!this->try_get_object(p_this, instance))
        {
            JSB_LOG(Fatal, "bad instance");
            return;
        }

        const ScriptClassInfoPtr class_info = this->get_script_class(p_class_id);
        const StringName class_name = class_info->js_class_name;
        const v8::Local<v8::Object> class_obj = class_info->js_class.Get(isolate);
        const v8::Local<v8::Value> prototype = class_obj->Get(context, jsb_name(this, prototype)).ToLocalChecked();

        const impl::TryCatch try_catch(isolate);
        jsb_check(instance->IsObject());
        jsb_check(prototype->IsObject());
        if (impl::Helper::SetPrototype(instance, context, prototype).IsNothing())
        {
            if (try_catch.has_caught())
            {
                JSB_LOG(Warning, "something wrong\n%s", BridgeHelper::get_exception(try_catch));
            }
        }
    }

    bool Environment::load_engine_module(const StringName& p_module_id, v8::Local<v8::Value>& r_exports)
    {
        check_internal_state();

        IModuleLoader* loader = find_module_loader(p_module_id);
        if (loader == nullptr)
        {
            impl::Helper::throw_error(isolate_, jsb_format("unknown engine module: %s", (String) p_module_id));
            return false;
        }

        r_exports = loader->load(this);
        return !r_exports.IsEmpty();
    }

    v8::Local<v8::Value> Environment::typeloader_exports()
    {
        if (!typeloader_exports_.IsEmpty())
        {
            return typeloader_exports_.Get(isolate_);
        }

        v8::Local<v8::Value> exports;
        if (!require_module(jsb_string_name(godot_typeloader), exports) || exports.IsEmpty() || !exports->IsObject())
        {
            return v8::Local<v8::Value>();
        }        typeloader_exports_.Reset(isolate_, exports);
        return typeloader_exports_.Get(isolate_);
    }

    void Environment::_execute_class_post_bind(const StringName& p_class_name, const v8::Local<v8::Function>& p_class)
    {
        // `godot.typeloader` 是个内嵌模块，说明符跟它解析出来的地址对不上，取过一次就记下来
        const v8::Local<v8::Value> typeloader = typeloader_exports();
        if (typeloader.IsEmpty())
        {
            // 内嵌运行期没跑起来（没编进 Node 的构建，或者载入失败）才会走到这里。
            // 那种环境只要脚本自己的导出，类型加载回调本来也用不上。
            JSB_LOG(Verbose, "godot.typeloader is not loaded, skip the post-bind callback of %s", p_class_name);
            return;
        }
        const v8::Local<v8::Context> context = context_.Get(isolate_);
        const v8::Local<v8::Value> post_bind_val = typeloader.As<v8::Object>()->Get(context, jsb_name(this, godot_postbind)).ToLocalChecked();
        jsb_check(!post_bind_val.IsEmpty() && post_bind_val->IsFunction());
        const v8::Local<v8::Function> post_bind = post_bind_val.As<v8::Function>();
        v8::Local<v8::Value> argv[] = { this->get_string_value(p_class_name), p_class };
        v8::MaybeLocal<v8::Value> rval = post_bind->Call(context, v8::Undefined(isolate_), std::size(argv), argv);
        jsb_unused(rval);
        jsb_check(rval.ToLocalChecked()->IsUndefined());
    }

    void Environment::_execute_deferred()
    {
        jsb_check(!_execution_deferred);

        if (deferred_class_post_binds_.is_empty())
        {
            return;
        }

        for (const auto& pair : deferred_class_post_binds_)
        {
            _execute_class_post_bind(pair.first, pair.second);
        }

        deferred_class_post_binds_.clear();
    }

    NativeClassInfoPtr Environment::expose_class(const StringName& p_type_name, NativeClassID* r_class_id)
    {
        DeferredClassRegister* class_register = class_register_map_.getptr(p_type_name);
        if (jsb_unlikely(!class_register))
        {
            if (r_class_id) *r_class_id = {};
            return nullptr;
        }

        // return cache
        if (class_register->id)
        {
            if (r_class_id) *r_class_id = class_register->id;
            NativeClassInfoPtr class_info = this->get_native_class(class_register->id);
            jsb_check(class_info->name == p_type_name);
            return class_info;
        }

        // bind and cache the class immediately
        {
            const v8::Local<v8::Function> class_ = class_register->register_func(ClassRegister {
                this,
                p_type_name,
                this->isolate_,
                this->context_.Get(this->isolate_),
            }, &class_register->id)->clazz.Get(this->isolate_);
            jsb_check(class_register->id);
            JSB_LOG(VeryVerbose, "register class %s (%d)", (String) p_type_name, class_register->id);
            if (r_class_id) *r_class_id = class_register->id;

            on_class_post_bind(p_type_name, class_);
            return get_native_class(class_register->id);
        }
    }

    NativeClassInfoPtr Environment::expose_godot_object_class(const ClassDB::ClassInfo* p_class_info, NativeClassID* r_class_id)
    {
        if (!p_class_info)
        {
            if (r_class_id) *r_class_id = {};
            return nullptr;
        }

        String class_name = internal::NamingUtil::get_class_name(compat::get_class_name(p_class_info));

        if (const NativeClassID* it = godot_classes_index_.getptr(class_name))
        {
            if (r_class_id) *r_class_id = *it;
            NativeClassInfoPtr class_info = native_classes_.get_value_scoped(*it);
            JSB_LOG(VeryVerbose, "return cached native class %s (%d) addr:%s", class_info->name, *it, class_info.ptr());
            jsb_check(internal::NamingUtil::get_class_name(class_info->name) == class_name);
            jsb_check(!class_info->clazz.IsEmpty());
            return class_info;
        }

        NativeClassID class_id;
        const v8::Local<v8::Function> class_ = ObjectReflectBindingUtil::reflect_bind(this, p_class_info, &class_id)->clazz.Get(isolate_);
        jsb_check(class_id);
        if (r_class_id) *r_class_id = class_id;
        on_class_post_bind(class_name, class_);

        return this->get_native_class(class_id);
    }

    void Environment::on_class_post_bind(const StringName& p_class_name, const v8::Local<v8::Function>& p_class)
    {
        if (_execution_deferred)
        {
            deferred_class_post_binds_.push_back({ p_class_name, p_class });
            return;
        }

        _execute_class_post_bind(p_class_name, p_class);
    }

    JSValueMove Environment::eval_source(const char* p_source, int p_length, const String& p_filename, Error& r_err)
    {
        JSB_BENCHMARK_SCOPE(JSRealm, eval_source);
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        const v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        const impl::TryCatch try_catch_run(isolate_);
        const v8::MaybeLocal<v8::Value> maybe = impl::Helper::eval(isolate_, context, p_source, p_length, p_filename);
        if (try_catch_run.has_caught())
        {
            r_err = ERR_COMPILATION_FAILED;
            JSB_LOG(Error, "failed to eval_source: %s", BridgeHelper::get_exception(try_catch_run));
            return JSValueMove();
        }

        r_err = OK;
        v8::Local<v8::Value> rval;
        if (!maybe.ToLocal(&rval))
        {
            return JSValueMove();
        }
        return JSValueMove(shared_from_this(), rval);
    }

    bool Environment::validate_script(const String &p_path)
    {
        //TODO try to compile?
        return true;
    }

    bool Environment::release_function(ObjectCacheID p_func_id)
    {
        this->check_internal_state();
        if (function_bank_.is_valid_index(p_func_id))
        {
            TStrongRef<v8::Function>& strong_ref = function_bank_.get_value(p_func_id);
            if (strong_ref.unref())
            {
                v8::Isolate* isolate = get_isolate();
                v8::Isolate::Scope isolate_scope(isolate);
                v8::HandleScope handle_scope(isolate);
                if (jsb_likely(!strong_ref.object_.IsEmpty()))
                {
                    const size_t r = function_refs_.erase(TWeakRef(isolate, strong_ref.object_));
                    jsb_unused(r);
                    jsb_check(r != 0);
                }
                else
                {
                    JSB_LOG(Verbose, "(not an error if Environment is disposing) try to release a function which has already been disposed %s", p_func_id);
                }
                function_bank_.remove_at_checked(p_func_id);
            }
            return true;
        }
        return false;
    }

    Variant Environment::_call(v8::Isolate* isolate, const v8::Local<v8::Context>& context, const v8::Local<v8::Function>& p_func, const v8::Local<v8::Value>& p_self, const Variant** p_args, int p_argcount, Callable::CallError& r_error)
    {
        using LocalValue = v8::Local<v8::Value>;
        LocalValue* argv = jsb_stackalloc(LocalValue, p_argcount);
        for (int index = 0; index < p_argcount; ++index)
        {
            memnew_placement(&argv[index], LocalValue);
            if (!TypeConvert::gd_var_to_js(isolate, context, *p_args[index], argv[index]))
            {
                // revert constructed values if error occurred
                while (index >= 0) argv[index--].~LocalValue();
                r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
                return {};
            }
        }

        const impl::TryCatch try_catch_run(isolate);
        v8::MaybeLocal<v8::Value> rval = p_func->Call(context, p_self, p_argcount, argv);

        for (int index = 0; index < p_argcount; ++index)
        {
            argv[index].~LocalValue();
        }
        if (try_catch_run.has_caught())
        {
            JSB_LOG(Error, "exception thrown in function:\n%s", BridgeHelper::get_exception(try_catch_run));
            r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
            return {};
        }

        v8::Local<v8::Value> rval_checked;
        if (!rval.ToLocal(&rval_checked))
        {
            return {};
        }

        Variant rvar;
        if (!TypeConvert::js_to_gd_var(isolate, context, rval_checked, rvar))
        {
            //TODO if a function returns a Promise for godot script callbacks (such as _ready), it's safe to return as nothing without error?
            if (!rval_checked->IsPromise())
            {
                JSB_LOG(Error, "failed to translate returned value");
                r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
            }
            return {};
        }
        return rvar;
    }

    bool Environment::get_script_property_value(NativeObjectID p_object_id, const ScriptPropertyInfo& p_info, Variant& r_val)
    {
        this->check_internal_state();
        if (!this->object_db_.has_object(p_object_id))
        {
            return false;
        }

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = this->get_context();
        v8::Context::Scope context_scope(context);
        const v8::Local<v8::Object> self = this->get_object(p_object_id);
        const v8::Local<v8::String> name = this->get_string_value(p_info.name);
        v8::Local<v8::Value> value;

        impl::TryCatch try_catch(isolate);
        bool get_result = self->Get(context, name).ToLocal(&value);

        if (try_catch.has_caught())
        {
            JSB_LOG(Error, "Failed to get property '%s' on a %s: %s", p_info.name, p_info.class_name, jsb::BridgeHelper::get_exception(try_catch));
            return false;
        }

        if (!get_result)
        {
            return false;
        }

        if (!TypeConvert::js_to_gd_var(isolate, context, value, p_info.type, r_val))
        {
            JSB_LOG(Error, "Failed to get property '%s' on a %s: Failed to convert result to a Godot type", p_info.name, p_info.class_name);
            return false;
        }
        return true;
    }

    bool Environment::set_script_property_value(NativeObjectID p_object_id, const ScriptPropertyInfo& p_info, const Variant& p_val)
    {
        this->check_internal_state();
        if (!this->object_db_.has_object(p_object_id))
        {
            return false;
        }

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = this->get_context();
        v8::Context::Scope context_scope(context);
        const v8::Local<v8::Object> self = this->get_object(p_object_id);
        const v8::Local<v8::String> name = this->get_string_value(p_info.name);
        v8::Local<v8::Value> value;
        if (!TypeConvert::gd_var_to_js(isolate, context, p_val, p_info.type, value))
        {
            return false;
        }

        impl::TryCatch try_catch(isolate);
        v8::Maybe<bool> set_result = self->Set(context, name, value);

        if (try_catch.has_caught())
        {
            JSB_LOG(Error, "Failed to set property '%s' on a %s: %s", p_info.name, p_info.class_name, jsb::BridgeHelper::get_exception(try_catch));
            return false;
        }

        return set_result.IsJust();
    }

    bool Environment::get_default_property_value(ScriptClassInfo& p_class_info, const StringName& p_name, Variant& r_val)
    {
        evaluate_default_values(p_class_info);
        if (const ScriptPropertyInfo* script_prop = p_class_info.properties.getptr(p_name))
        {
            r_val = script_prop->default_value;
            return true;
        }

        return false;
    }

    void Environment::evaluate_default_values(ScriptClassInfo& p_class_info)
    {
        if (p_class_info.flags & ScriptClassFlags::_Evaluated)
        {
            return;
        }

        check_internal_state();
        p_class_info.flags = (ScriptClassFlags::Type) (p_class_info.flags | ScriptClassFlags::_Evaluated);

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = get_context();
        v8::Context::Scope context_scope(context);

        {
            const v8::Local<v8::Object> class_obj = p_class_info.js_class.Get(isolate);
            const impl::TryCatch try_catch_run(isolate);
            const v8::MaybeLocal<v8::Value> constructed_value = class_obj->CallAsConstructor(context, 0, nullptr);

            if (try_catch_run.has_caught())
            {
                JSB_LOG(Error, "something wrong when constructing '%s'\n%s",
                    p_class_info.js_class_name,
                    BridgeHelper::get_exception(try_catch_run));
                return;
            }

            v8::Local<v8::Value> instance;
            if (!constructed_value.ToLocal(&instance) || !instance->IsObject())
            {
                JSB_LOG(Error, "bad instance '%s", p_class_info.js_class_name);
                return;
            }

            const v8::Local<v8::Object> class_default_object = instance.As<v8::Object>();

            // read from the class default object
            for (auto& prop_kv : p_class_info.properties)
            {
                const ScriptPropertyInfo& prop_info = prop_kv.value;
                v8::Local<v8::Value> value;

                if (!class_default_object->Get(context, get_string_value(prop_kv.key)).ToLocal(&value))
                {
                    // 读不出值一般是属性自己那一侧出了错（比如它是个 getter，读的时候抛了异常）
                    JSB_LOG(Warning, "failed to read the default value of '%s' from the default object of '%s'",
                        prop_kv.key, p_class_info.js_class_name);
                    ::jsb::internal::VariantUtil::construct_variant(prop_kv.value.default_value, prop_info.type);
                    continue;
                }

                // 只登记了属性、类上没给初值是合法用法（值等构造之后或运行时再填）。
                // 这里按该类型的空值处理，不报东西：这类属性在测试工程里每装一个就要刷两行警告，
                // 真正的默认值问题反而被埋掉了。
                // OBJECT 与 NIL 这两类本身允许空值（js_to_gd_var 对它们处理 null 不会报错），仍走下面的转换。
                const bool no_default = value->IsNullOrUndefined()
                    && prop_info.type != Variant::OBJECT && prop_info.type != Variant::NIL;
                if (no_default)
                {
                    ::jsb::internal::VariantUtil::construct_variant(prop_kv.value.default_value, prop_info.type);
                    continue;
                }

                if (!TypeConvert::js_to_gd_var(isolate, context, value, prop_info.type, prop_kv.value.default_value))
                {
                    // 类上的初值与登记的类型对不上（比如登记为 bool，初值却是个字符串）。
                    // 默认值最后仍按该类型的空值填，但这个登记错误必须报出来
                    JSB_LOG(Warning, "failed to translate the default value of '%s' (declared as %s) from the default object of '%s'",
                        prop_kv.key, Variant::get_type_name(prop_info.type), p_class_info.js_class_name);
                    ::jsb::internal::VariantUtil::construct_variant(prop_kv.value.default_value, prop_info.type);
                }
            }

            Object* pointer = (Object*) get_verified_object(class_default_object, NativeClassType::GodotObject);

            if (!pointer)
            {
                JSB_LOG(Error, "failed to obtain reference to instantiated '%s' default object", p_class_info.js_class_name);
                return;
            }

            memdelete(pointer);
        }
    }

    void Environment::call_script_prelude(ScriptClassID p_script_class_id, NativeObjectID p_object_id)
    {
        this->check_internal_state();
        jsb_check(p_object_id);
        jsb_checkf(ClassDB::is_parent_class(this->get_script_class(p_script_class_id)->native_class_name, jsb_string_name(Node)), "only Node has a prelude call");

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = this->get_context();
        v8::Context::Scope context_scope(context);
        const v8::Local<v8::Object> self = this->get_object(p_object_id);

        Variant unpacked;
        if (!TypeConvert::js_to_gd_var(isolate, context, self, Variant::OBJECT, unpacked) || unpacked.is_null())
        {
            JSB_LOG(Error, "failed to access 'this'");
            return;
        }

        // handle all @onready properties
        v8::Local<v8::Value> val_test;
        if (self->Get(context, jsb_symbol(this, ClassImplicitReadyFuncs)).ToLocal(&val_test) && val_test->IsArray())
        {
            const v8::Local<v8::Array> collection = val_test.As<v8::Array>();
            const uint32_t len = collection->Length();
            const Node* node = (Node*)(Object*) unpacked;

            for (uint32_t index = 0; index < len; ++index)
            {
                const v8::Local<v8::Object> element = collection->Get(context, index).ToLocalChecked().As<v8::Object>();
                const v8::Local<v8::String> element_name = element->Get(context, jsb_name(this, name)).ToLocalChecked().As<v8::String>();
                v8::Local<v8::Value> element_value = element->Get(context, jsb_name(this, evaluator)).ToLocalChecked();

                if (element_value->IsString())
                {
                    const String node_path_str = impl::Helper::to_string(isolate, element_value);
                    Node* child_node = node->get_node(node_path_str);
                    if (!child_node)
                    {
                        self->Set(context, element_name, v8::Null(isolate)).Check();
                        return;
                    }
                    v8::Local<v8::Object> child_object;
                    if (!TypeConvert::gd_obj_to_js(isolate, context, child_node, child_object))
                    {
                        JSB_LOG(Error, "failed to evaluate onready value for %s", node_path_str);
                        return;
                    }
                    self->Set(context, element_name, child_object).Check();
                }
                else if (element_value->IsFunction())
                {
                    v8::Local<v8::Value> argv[] = { self };
                    const impl::TryCatch try_catch_run(isolate);
                    v8::MaybeLocal<v8::Value> result = element_value.As<v8::Function>()->Call(context, self, std::size(argv), argv);
                    if (try_catch_run.has_caught())
                    {
                        JSB_LOG(Warning, "something wrong when evaluating onready '%s'\n%s",
                            impl::Helper::to_string(isolate, element_name),
                            BridgeHelper::get_exception(try_catch_run));
                        return;
                    }

                    v8::Maybe<bool> assignment = result.IsEmpty()
                        ? self->Set(context, element_name, v8::Local<v8::Value>(v8::Undefined(isolate)))
                        : self->Set(context, element_name, result.ToLocalChecked());
                    if (try_catch_run.has_caught())
                    {
                        JSB_LOG(Warning, "something wrong assigning onready result to '%s'\n%s",
                            impl::Helper::to_string(isolate, element_name),
                            BridgeHelper::get_exception(try_catch_run));
                        return;
                    }
                    if (assignment.IsNothing())
                    {
                        JSB_LOG(Warning, "failed to assign onready result to '%s'\n%s",
                            impl::Helper::to_string(isolate, element_name));
                        return;
                    }
                }
            }
        }
    }

    Variant Environment::call_script_method(ScriptClassID p_script_class_id, NativeObjectID p_object_id, const StringName& p_method, const Variant** p_argv, int p_argc, Callable::CallError& r_error)
    {
        // static calls are not supported
        if (!p_object_id)
        {
            return {};
        }

        if (!is_caller_thread())
        {
            const uint64_t caller_thread_id = Thread::get_caller_id();
            String object_type = "<unresolved>";
            String node_path = "<not-node-or-not-in-tree>";
            String owner_instance_id = "0";
            String script_instance_ptr = "0";
            String script_env_thread = "0";

            if (object_db_.has_object(p_object_id))
            {
                Object* object = jsb::compat::ObjectDB::get_instance(ObjectID(*p_object_id));

                if (object)
                {
                    owner_instance_id = String::num_uint64(object->get_instance_id());
                    object_type = object->get_class();

                    if (ScriptInstance* script_instance = object->get_script_instance())
                    {
                        script_instance_ptr = String::num_uint64((uintptr_t) script_instance);

                        if (const GodotJSScriptInstance* godot_js_instance = dynamic_cast<const GodotJSScriptInstance*>(script_instance))
                        {
                            script_env_thread = String::num_uint64(godot_js_instance->get_env_thread_id());
                        }
                    }

                    if (const Node* node = Object::cast_to<Node>(object))
                    {
                        if (node->is_inside_tree())
                        {
                            node_path = String(node->get_path());
                        }
                    }
                }
            }

            JSB_LOG(Error, "can not call script method from a different thread (env_thread=%s caller_thread=%s node_safe=%d group_processing=%d object_id=%s object_instance_id=%s script_instance_ptr=%s script_env_thread=%s method=%s object_type=%s node_path=%s)",
                String::num_uint64((uint64_t) thread_id_),
                String::num_uint64((uint64_t) caller_thread_id),
                (int) is_current_thread_safe_for_nodes(),
                (int) Node::is_group_processing(),
                String::num_uint64(*p_object_id),
                owner_instance_id,
                script_instance_ptr,
                script_env_thread,
                String(p_method),
                object_type,
                node_path);

            r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
            return {};
        }

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = this->get_context();
        v8::Context::Scope context_scope(context);

        ScriptClassInfoPtr script_class_info = script_classes_.get_value_scoped(p_script_class_id);
        const internal::TypeGen<StringName, v8::Global<v8::Function>>::UnorderedMapIt it = script_class_info->method_cache.find(p_method);
        v8::Local<v8::Function> method_func;
        if (it == script_class_info->method_cache.end())
        {
            const v8::Local<v8::Object> class_obj = script_class_info->js_class.Get(isolate);
            const v8::Local<v8::Value> prototype = class_obj->Get(context, jsb_name(this, prototype)).ToLocalChecked();
            jsb_check(prototype->IsObject());
            v8::Local<v8::Value> method;
            String exposed_name = p_method;

            if (exposed_name.begins_with("_"))
            {
                exposed_name = internal::NamingUtil::get_member_name(exposed_name);
            }

            if (prototype.As<v8::Object>()->Get(context, this->get_string_value(exposed_name)).ToLocal(&method) && method->IsFunction())
            {
                method_func = method.As<v8::Function>();
                script_class_info->method_cache[p_method] = v8::Global<v8::Function>(isolate_, method_func);
            }
            else
            {
                script_class_info->method_cache[p_method] = v8::Global<v8::Function>();
                JSB_LOG(Verbose, "method not found %s.%s (%s)", script_class_info->js_class_name, exposed_name, script_class_info->module_id);
            }
        }
        else
        {
            if (!it->second.IsEmpty()) method_func = it->second.Get(isolate);
        }
        script_class_info = nullptr;

        v8::Local<v8::Object> self;
        if (!this->try_get_object(p_object_id, self))
        {
            JSB_LOG(Error, "invalid `this` for calling function");
            r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
            return {};
        }

        if (p_method == SceneStringNames::get_singleton()->_ready)
        {
            call_script_prelude(p_script_class_id, p_object_id);
        }

        if (method_func.IsEmpty())
        {
            r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
            return {};
        }
        return _call(isolate, context, method_func, self, p_argv, p_argc, r_error);
    }

    Variant Environment::call_function(void* p_pointer, ObjectCacheID p_func_id, const Variant** p_args, int p_argcount, Callable::CallError& r_error)
    {
        this->check_internal_state();
        if (!function_bank_.is_valid_index(p_func_id))
        {
            r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
            return {};
        }

        v8::Isolate* isolate = get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = this->get_context();
        v8::Context::Scope context_scope(context);

        if (p_pointer)
        {
            v8::Local<v8::Object> self;

            // if object_id is nonzero but can't be found in `objects_` registry, it usually means that this invocation originally triggered by JS GC.
            // the JS Object is disposed before the Godot Object, but Godot will post notifications (like NOTIFICATION_PREDELETE) to script instances.
            if (!this->try_get_object(p_pointer, self))
            {
                JSB_LOG(Error, "invalid `this` for calling function");
                r_error.error = Callable::CallError::CALL_ERROR_INVALID_METHOD;
                return {};
            }
            const TStrongRef<v8::Function>& js_func = function_bank_.get_value(p_func_id);
            jsb_check(js_func);
            return _call(isolate, context, js_func.object_.Get(isolate), self, p_args, p_argcount, r_error);
        }

        // if pointer is nullptr, we just call the func with `this` as undefined (a dead object),
        // let JS throw an error if the function is actually not expected to be called without `this`
        const TStrongRef<v8::Function>& js_func = function_bank_.get_value(p_func_id);
        jsb_check(js_func);
        return _call(isolate, context, js_func.object_.Get(isolate), v8::Undefined(isolate), p_args, p_argcount, r_error);
    }

    void Environment::_on_gc_request()
    {
        string_name_cache_.shrink();
        source_map_cache_.clear();

        // `dispose()` explicitly destroys bound objects, and shutdown-time forced GC has caused
        // fatal crashes while V8 is invoking weak callbacks. Skip forced collection in this state.
        if (flags_ & EF_PreDispose)
        {
            return;
        }

        // 调用这个入口的不一定在 JS 调用栈上：编辑 REPL 工具条上的「Explicit GC」按钮是从
        // GUI 回调里进来的，那时候当前线程还没进入过 isolate。Isolate 上的方法（连内部
        // 的垃圾回收一起）要求当前线程已 enter，没进入过就是拿空的线程数据当 isolate 用，当场段错误。
        // 从 JS 那边过来时已经进过了，重复进入同一个 isolate 是允许的。
        v8::Isolate::Scope isolate_scope(isolate_);
#if JSB_EXPOSE_GC_FOR_TESTING
        isolate_->RequestGarbageCollectionForTesting(v8::Isolate::kFullGarbageCollection);
#else
        isolate_->LowMemoryNotification();
#endif
    }

    void Environment::gc()
    {
        const auto list = EnvironmentStore::get_shared().get_list();
        for (auto& it : list)
        {
            // skip environments that are about to be disposed or already disposed
            if (it->flags_ & EF_PreDispose) continue;

            it->add_async_call(AsyncCall::TYPE_GC_REQUEST, nullptr);
        }
    }

}
