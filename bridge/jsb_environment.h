#ifndef GODOTJS_ENVIRONMENT_H
#define GODOTJS_ENVIRONMENT_H

#include <future>
#include "jsb_bridge_pch.h"
#include "jsb_module.h"
#include "jsb_object_db.h"
#include "jsb_class_info.h"
#include "jsb_value_move.h"
#include "jsb_statistics.h"
#include "jsb_timer_tags.h"
#include "jsb_timer_action.h"
#include "jsb_object_handle.h"
#include "jsb_module_loader.h"
#include "jsb_string_name_cache.h"
#include "jsb_array_buffer_allocator.h"
#include "jsb_type_convert.h"
#include "../internal/jsb_internal.h"
#include "../internal/jsb_settings.h"

// get v8 string value from string name cache with the given name
#define jsb_name(env, name) (env)->get_string_value(jsb_string_name(name))

// get v8 symbol value from pre-allocated symbol registry
#define jsb_symbol(env, name) (env)->get_symbol(Symbols::name)

namespace jsb
{
    enum : uint32_t { kIsolateEmbedderData = 0, };
    enum : uint32_t { kContextEmbedderData = 0, };

#if JSB_WITH_NODE
    namespace impl
    {
        // 字段只在 impl/node/jsb_node.cpp 里，这里只需要一个指针
        struct NodeState;
    }
#endif

    // pre-allocated Symbols which usually used as key of Object to store some hidden info on it.
    namespace Symbols
    {
        enum Type : uint8_t
        {
            ClassId,
            ClassSignals,            // array of all @signal annotations
            ClassProperties,         // array of all @export annotations
            ClassImplicitReadyFuncs, // array of all @onready annotations
            ClassToolScript,         // @tool annotated scripts
            ClassIcon,               // @icon
            ClassRPCConfig,          // @rpc annotation for rpc functions
            Doc,
            MemberDocMap,

            ClassModuleId,           // provides quick access from a class' constructor to its corresponding module ID
            ConstructorBindObject,   // indicates a constructor invocation is binding to an existing Godot native object

            // Exposed as properties on the `godot` module
            FloatType,
            IntegerType,
            ProxyTarget,

            kNum,
        };
    }

    // Environment it-self is NOT thread-safe.
    class Environment : public std::enable_shared_from_this<Environment>
    {
    private:
        struct AsyncCall
        {
            enum Type : uint8_t
            {
                TYPE_NONE,

                // should only be used in gc callback.
                // break the binding. free the managed native object.
                TYPE_GC_FREE,

                TYPE_REF,
                TYPE_DEREF,

                // request a full gc from other threads
                TYPE_GC_REQUEST,
            };

            Type type_;

            void* binding_;

            AsyncCall(Type p_type, void* p_binding)
                : type_(p_type), binding_(p_binding)
            {}
            ~AsyncCall() = default;

            AsyncCall(AsyncCall&&) noexcept = default;
            AsyncCall& operator=(AsyncCall&&) noexcept = default;
        };

        enum EnvironmentFlags : uint8_t
        {
            EF_None = 0,
            EF_MicrotaskCheckpoint = 1 << 0,
            EF_PreDispose = 1 << 1,
            EF_PostDispose = 1 << 2,
            EF_Shadow = 1 << 4,
        };

        friend class Builtins;
        friend struct InstanceBindingCallbacks;
        friend struct ClassRegister;
        friend struct EnvironmentStore;

        //TODO remove this later
        friend struct ScriptClassInfo;

        // symbol for class_id on FunctionTemplate of native class
        v8::Global<v8::Symbol> symbols_[Symbols::kNum];

        /*volatile*/
        Thread::ID thread_id_;

        v8::Isolate* isolate_;
        v8::Global<v8::Context> context_;

#if JSB_WITH_NODE
        // Node 那边给这个环境记的账（isolate 数据、它用的 libuv 循环、node 的 require）。
        impl::NodeState* node_ = nullptr;
#endif

        // 调试口实际开在了哪（没有 Node 环境的浏览器档永远为空串）。
        String debugger_url_;

        ArrayBufferAllocator allocator_;

#if JSB_THREADING
        internal::DoubleBuffered<AsyncCall> async_calls_;
#endif

#if JSB_V8_CPPGC
        std::unique_ptr<v8::CppHeap> cpp_heap_;
#endif

        // indirect lookup
        // only godot object classes are mapped
        HashMap<StringName, NativeClassID> godot_classes_index_;

        // all exposed native classes
        internal::SArray<NativeClassInfo, NativeClassID> native_classes_;

        bool _execution_deferred = false;

        // in certain contexts (such as cross-worker deserialization) we may encounter a class and bind it lazily as
        // per usual. However, we're unable to execute JavaScript mid-deserialization. Instead we need to keep track of
        // pending class post bind classes and execute them when it's safe to do so.
        Vector<Pair<StringName, v8::Local<v8::Function>>> deferred_class_post_binds_;

        //TODO all exported default classes inherit native godot class (directly or indirectly)
        // they're only collected on a module loaded
        ScriptClassInfoArray script_classes_;

        StringNameCache string_name_cache_;

        ObjectDB object_db_;
        HashSet<void*> persistent_objects_;

        internal::VariantAllocator variant_allocator_;

        // module_id => loader
        HashMap<StringName, class IModuleLoader*> module_loaders_;

#if JSB_WITH_ESSENTIALS
        JSTimerTags<uint64_t> timer_tags_;
        internal::TTimerManager<JavaScriptTimerAction> timer_manager_;

        // 定时器轮自己不看表，只累加每次喂进来的毫秒数，所以要记住「这个时钟现在对应墙上哪一刻」。
        // 主线程被占住期间 update() 不跑，那段真实时间就是时钟欠下的账。武装定时器时把它补进
        // 首次延时（见 timer_clock_pending_msec），否则到期时间是拿一个落后的钟算出来的，
        // 欠的那段会在下一次推进时被算成「已经等过了」，定时器就提前触发了。
        bool timer_clock_baselined_ = false;
        uint64_t timer_wall_base_usec_ = 0;

        /// 两次推进之间不足 1ms 的余量，攒满 1ms 才交给定时器轮。没有它的话，两次推进之间
        /// 不足 1ms 时（高帧率，或 `--fixed-fps` 关掉帧率节流之后），每次推进量恒为 0，
        /// 定时器会不报错地永久停摆。
        uint64_t timer_micro_accum_ = 0;
#endif

        // EnvironmentFlags
        uint32_t flags_ = EF_None;

        // advance_one_frame() 重入开关，见那个方法的注释
        bool frame_advancing_ = false;

        internal::SourceMapCache source_map_cache_;

        internal::CFunctionPointers function_pointers_;

        // 读过的脚本模块：模块 id（资源路径）=> Godot 这边的记录，模块实例本身在 Node 的 require.cache 里
        HashMap<StringName, LoadedScript> script_modules_;

        internal::TypeGen<TWeakRef<v8::Function>, internal::Index32>::UnorderedMap function_refs_; // backlink
        internal::SArray<TStrongRef<v8::Function>, internal::Index32> function_bank_;

        struct DeferredClassRegister
        {
            NativeClassID id = {};

            // see VariantBind::reflect_bind
            ClassRegisterFunc register_func = nullptr;
        };

        HashMap<StringName, DeferredClassRegister> class_register_map_;
        StringName godot_primitive_map_[Variant::VARIANT_MAX];

        internal::VariantInfoCollection variant_info_collection_;

    public:
        enum class Type : uint8_t
        {
            Default,

            // 编辑器在后台线程上读脚本的类名、属性、信号时用的环境（见 GodotJSScriptLanguage）。
            // 跟主环境一样建 isolate、node 环境与模块钩子，只是 libuv 循环自己一个。
            Shadow,
        };

        struct CreateParams
        {
            int initial_class_slots = 0;
            int initial_object_slots = 0;
            int initial_script_slots = 0;

            // 调试口开在哪（取值见 internal::Settings 的 kDebuggerPort* 三个常量）。
            // 默认不开：只有跑项目脚本的那份环境按设置去开，后台线程上那份环境不该各自再去抢一个端口。
            int32_t debugger_port = internal::Settings::kDebuggerPortDisabled;

            Thread::ID thread_id = 0;
            Type type = Type::Default;
        };

        class ExecutionDeferredScope
        {
            Environment* env_;
            bool previous_execution_deferred_;

        public:
            explicit ExecutionDeferredScope(Environment* p_env) : env_(p_env),
                                                                    previous_execution_deferred_(
                                                                        env_->_execution_deferred)
            {
                env_->_execution_deferred = true;
            }

            ~ExecutionDeferredScope()
            {
                env_->_execution_deferred = previous_execution_deferred_;

                if (!previous_execution_deferred_)
                {
                    env_->_execute_deferred();
                }
            }
        };

        Environment(const CreateParams& p_params);
        ~Environment();

        // standard init
        void init();

        // In general use cases, the lifetime of Environment is explicitly managed by ScriptLanguage,
        // and it must be disposed with the ScriptLanguage finished.
        //
        // At the same time, as a shared_ptr, the underlying `Isolate` in Environment will be eventually disposed/deleted until there
        // is no critical references exist (such as Global handles) to avoid crashes.
        // Should avoid any script execution during this phase (after disposed before destructed).
        void dispose();

        jsb_force_inline static Environment* wrap(v8::Isolate* p_isolate)
        {
            Environment* env = (Environment*) p_isolate->GetData(kIsolateEmbedderData);
            // jsb_check(env && env->thread_id_ == Thread::get_caller_id());
            return env;
        }
        jsb_force_inline static Environment* wrap(const v8::Local<v8::Context>& p_context)
        {
            Environment* env = (Environment*) p_context->GetAlignedPointerFromEmbedderData(kContextEmbedderData, v8::kEmbedderDataTypeTagDefault);
            // jsb_check(env && env->thread_id_ == Thread::get_caller_id());
            return env;
        }

        jsb_force_inline v8::Isolate* get_isolate() const { return isolate_; }
        jsb_force_inline v8::Local<v8::Context> get_context() const { return context_.Get(isolate_); }
        jsb_force_inline EnvironmentID id() const { return (EnvironmentID) this; }

#if JSB_WITH_NODE
        // Node 那边的账（拿 node 的 require 用）
        jsb_force_inline impl::NodeState* node_state() const { return node_; }
#endif

        // 实际开起来的调试口地址，就是 Node 自己报的那一份（端口可能是引擎挑的，后面还带调试目标编号）。
        // 没开调试口就是空串。脚本里用 jsb.get_debugger_url() 读这个值。
        const String& get_debugger_url() const { return debugger_url_; }

        jsb_force_inline internal::VariantInfoCollection& get_variant_info_collection() { return variant_info_collection_; }

        void add_class_register(const Variant::Type p_type, const ClassRegisterFunc p_func)
        {
            jsb_check(!internal::VariantUtil::is_valid_name(godot_primitive_map_[p_type]));
            const String original_name = Variant::get_type_name(p_type);
            const StringName type_name = internal::NamingUtil::get_class_name(original_name);

            if (type_name != original_name)
            {
                internal::StringNames::get_singleton().add_replacement(original_name, type_name);
            }

            godot_primitive_map_[p_type] = type_name;
            add_class_register(type_name, p_func);
        }

        void add_class_register(const StringName& p_type_name, const ClassRegisterFunc p_func)
        {
            String name = internal::NamingUtil::get_class_name(p_type_name);
            jsb_check(internal::VariantUtil::is_valid_name(name));
            jsb_check(!class_register_map_.has(name));
            class_register_map_.insert(name, { {}, p_func });
        }

        //TODO temp, get C++ function pointer (include class methods)
        jsb_force_inline static uint8_t* get_function_pointer(const v8::Local<v8::Context>& p_context, uint32_t p_offset)
        {
            return wrap(p_context)->function_pointers_[p_offset];
        }

        ObjectCacheID get_cached_function(const v8::Local<v8::Function>& p_func);
        bool release_function(ObjectCacheID p_func_id);
        Variant call_function(void* p_pointer, ObjectCacheID p_func_id, const Variant** p_args, int p_argcount, Callable::CallError &r_error);

        /**
         * This method will not throw any JS exception.
         */
        Variant call_script_method(ScriptClassID p_script_class_id, NativeObjectID p_object_id, const StringName& p_method, const Variant** p_argv, int p_argc, Callable::CallError& r_error);

        bool get_script_property_value(NativeObjectID p_object_id, const ScriptPropertyInfo& p_info, Variant& r_val);
        bool set_script_property_value(NativeObjectID p_object_id, const ScriptPropertyInfo& p_info, const Variant& p_val);

        // Get default property value of a script class.
        // Potential side effects: This procedure may construct a new CDO instance (the reason why an `Environment` is required).
        bool get_default_property_value(ScriptClassInfo& p_class_info, const StringName& p_name, Variant& r_val);

        void evaluate_default_values(ScriptClassInfo& p_class_info);

        jsb_force_inline const HashMap<StringName, LoadedScript>& get_script_modules() const { return script_modules_; }

        /**
         * 已经读过的模块在 Godot 这边的记录（脚本类归属、文件新旧）。没读过返回空。
         *
         * 模块实例与导出对象都存在 Node 的加载器那里，这里查不到不表示那个模块不存在。
         */
        LoadedScript* find_script_module(const StringName& p_module_id) const
        {
            const HashMap<StringName, LoadedScript>::ConstIterator it = script_modules_.find(p_module_id);
            return it ? const_cast<LoadedScript*>(&it->value) : nullptr;
        }

        /**
         * 模块被 Node 的加载器求值完成后登记它的默认导出（脚本类），调用方是加载钩子
         * 追加在每个工程脚本模块源码末尾的那段代码（见 bridge/jsb_node_module_hooks.cpp 的 `scriptClassFooter`）。
         *
         * 这件事原先由引擎自己的 ES 模块解析器做（依赖图求值完后逐个模块解析）；求值交给 Node 之后，
         * 引擎没有一个「求值结束」的回调可用，只能由源码末尾的登记代码在模块体跑完时反过来调这里。
         * 少了这一步，`await import(...)` 拿到的类直接 `new` 会失败，得先有一份脚本资源把它带起来。
         */
        void note_evaluated_module(const String& p_module_id, const String& p_format, const v8::Local<v8::Value>& p_exports);

        /**
         * 内嵌的 `godot.typeloader` 的导出对象，给类型绑定后的回调与 `godot` 模块的按需加载用。
         *
         * 取一次存着。返回空表示内嵌运行期没跑起来，或者那份模块自己加载失败。
         */
        v8::Local<v8::Value> typeloader_exports();

        // 上面那份查询的缓存，见 `typeloader_exports`
        v8::Global<v8::Value> typeloader_exports_;

        //NOTE AVOID USING THIS CALL, CONSIDERING REMOVING IT.
        //     eval from source
        JSValueMove eval_source(const char* p_source, int p_length, const String& p_filename, Error& r_err);

        /**
         * \brief 读一个模块：读文件、套模块外壳、执行、缓存，全部交给 Node 的模块加载器
         * \param p_name 模块 id（资源路径），或者一个能解析到文件的说明符
         * \param r_script Godot 这边的模块记录，DO NOT STORE IT OUTSIDE OF REALM.
         * \return OK if compiled and run with no error
         */
        Error load(const String& p_name, LoadedScript** r_script = nullptr);

        /**
         * 把运行期自己要用的那几份内嵌模块（`jsb.core`、`godot.annotations`、`jsb.inject`）读进来，读过一次就不再读。
         *
         * Node 构建在 `init()` 里就读了（源码嵌在引擎二进制里）；浏览器构建那会儿还什么都读不到
         * （模块得等浏览器按发布目录里的清单预载完），所以改成第一次要用的时候再读。
         */
        Error ensure_runtime_entry_modules();

        /**
         * C++ 这边要执行一个模块的入口：把说明符交给 Node 的 require，拿回导出对象。
         *
         * CommonJS 的模块外壳、`require.cache`、循环依赖、ES 模块、`.ts` 剥类型全部由 Node 负责。
         * 返回 false 表示失败，异常已经挂在 isolate 上（调用方要么报出来，要么自己接掉）。
         */
        bool require_module(const String& p_specifier, v8::Local<v8::Value>& r_exports);

        /**
         * 让 Node 把这份模块忘掉，下一次 require 时重新执行它（编辑器里改了脚本之后的热重载）。
         */
        void forget_module(const StringName& p_module_id);

        /**
         * 这份模块直接 require 进来的那互文件（只一层），交回的是资源路径。
         * 关系直读 Node 自己的模块图，GodotJS 不另建一份。返回 false 表示问不到。
         */
        bool list_required_children(const String& p_module_id, Vector<String>& r_files);

        //TODO is there a simple way to compile (validate) the script without any side effect?
        bool validate_script(const String& p_path);

        NativeObjectID crossbind(Object* p_this, ScriptClassID p_class_id, const Variant** p_args, int p_argcount);

        void rebind(Object* p_this, ScriptClassID p_class_id);

        // return nullptr if no register for `p_type_name`
        NativeClassInfoPtr expose_class(const StringName& p_type_name, NativeClassID* r_class_id = nullptr);

        NativeClassInfoPtr expose_godot_object_class(const ClassDB::ClassInfo* p_class_info, NativeClassID* r_class_id = nullptr);

        NativeClassInfoPtr expose_godot_primitive_class(const Variant::Type p_type, NativeClassID* r_class_id = nullptr)
        {
            jsb_check(internal::VariantUtil::is_valid_name(godot_primitive_map_[p_type]));
            return expose_class(godot_primitive_map_[p_type], r_class_id);
        }

        NativeClassID get_godot_primitive_class_id(const Variant::Type p_type) const
        {
            return class_register_map_.get(godot_primitive_map_[p_type]).id;
        }

        // 手动扫一遍模块文件改动，改了的就重新读（编辑器里没重启就拿到新代码靠这个）。
        // 注意：没挂 GodotJS 脚本的模块不会被资源管理器自动通知。
        void scan_external_changes();

        // request to reload a module,
        // will reload until next load.
        ModuleReloadResult::Type mark_as_reloading(const StringName& p_name);

        // 开调试口，用的就是 node 自带的调试器（前端是 DevTools）。
        // p_port 的取值与设置项一致：-1 不开，0 让引擎自己挑一个空闲端口，其他数字就用这个端口。
        // 真开成了才把地址记下来，供 get_debugger_url() 读。
        void start_debugger(int32_t p_port);

        // whether it's called from the same thread as the environment spawned
        jsb_force_inline bool is_caller_thread() const { return thread_id_ == Thread::UNASSIGNED_ID || Thread::get_caller_id() == thread_id_; }
        jsb_force_inline Thread::ID get_thread_id() const { return thread_id_; }

        // ensure it's called from the same thread as the environment spawned
        jsb_force_inline void check_internal_state() const
        {
            jsb_checkf(is_caller_thread(), "multi-threaded call not supported yet");
        }

        jsb_force_inline internal::SourceMapCache& get_source_map_cache() { return source_map_cache_; }

        jsb_force_inline void notify_microtasks_run() { flags_ |= EF_MicrotaskCheckpoint; }
        jsb_force_inline bool is_disposing() const { return (flags_ & EF_PreDispose) != 0; }

        jsb_force_inline Variant* alloc_variant(const Variant& p_templet) { jsb_check(p_templet.get_type() != Variant::OBJECT); return variant_allocator_.alloc(p_templet); }
        jsb_force_inline Variant* alloc_variant() { return variant_allocator_.alloc(); }
        jsb_force_inline void dealloc_variant(Variant* p_var) { variant_allocator_.free(p_var); }

#if JSB_WITH_ESSENTIALS
        jsb_force_inline internal::TTimerManager<JavaScriptTimerAction>& get_timer_manager() { return timer_manager_; }
        jsb_force_inline JSTimerTags<uint64_t>& get_timer_tags() { return timer_tags_; }
#endif

        jsb_force_inline StringNameCache& get_string_name_cache() { return string_name_cache_; }
        jsb_force_inline v8::Local<v8::String> get_string_value(const StringName& p_name) { return string_name_cache_.get_string_value(isolate_, p_name); }
        jsb_force_inline StringName get_string_name(const v8::Local<v8::String>& p_value) { return string_name_cache_.get_string_name(isolate_, p_value); }

        jsb_force_inline v8::Local<v8::Symbol> get_symbol(Symbols::Type p_type) const { return symbols_[p_type].Get(isolate_); }

        NativeObjectID bind_godot_object(NativeClassID p_class_id, Object* p_pointer, const v8::Local<v8::Object>& p_object, bool p_js_owned_non_ref = false);

        // [low level binding] bind a C++ `p_pointer` with a JS `p_object`
        // p_type is redundant (could retrieve from class registry with p_class_id), but it's faster to pass it directly
        // p_pointer must be 2-byte aligned (v8 requirement)
        NativeObjectID bind_pointer(NativeClassID p_class_id, NativeClassType::Type p_type, void* p_pointer, const v8::Local<v8::Object>& p_object, int p_external_rc, bool p_js_owned_non_ref = false);

        // An optimized binder for Variant. All variant values are not registered in `env`, and completely managed by JS.
        // The real `p_class_id` of `p_pointer` is unnecessary as an input parameter since `Variant` is used as the underlying type for any `TStruct` (primitive type).
        // May change in the future.
        jsb_force_inline void bind_valuetype(Variant* p_pointer, const v8::Local<v8::Object>& p_object)
        {
            p_object->SetAlignedPointerInInternalField(IF_Pointer, p_pointer, v8::kEmbedderDataTypeTagDefault);
            p_object->SetAlignedPointerInInternalField(IF_ClassType, (void*) (uintptr_t) IF_VariantClassTag, v8::kEmbedderDataTypeTagDefault);
            impl::Helper::SetDeleter(isolate_, p_pointer, p_object, _valuetype_deleter, this);
        }

        jsb_force_inline NativeObjectID try_get_object_id(void* p_pointer) const { return object_db_.try_get_object_id(p_pointer); }

        // whether the `p_pointer` registered in the object binding map
        // return true, and the corresponding JS value if `p_pointer` is valid
        template <typename T>
        jsb_force_inline bool try_get_object(T p_key, v8::Local<v8::Object>& r_unwrap) const
        {
            if (const ObjectHandleConstPtr ptr = object_db_.try_get_object(p_key))
            {
                if (jsb_unlikely(ptr->ref_.IsEmpty()))
                {
                    return false;
                }
                r_unwrap = ptr->ref_.Get(isolate_);
                return !r_unwrap.IsEmpty();
            }
            return false;
        }

        // Get JS object, will crash if object_id is invalid
        jsb_force_inline v8::Local<v8::Object> get_object(const NativeObjectID& p_object_id) const
        {
            const ObjectHandleConstPtr ptr = object_db_.get_object(p_object_id);
            jsb_check(native_classes_.get_value(ptr->class_id).type != NativeClassType::GodotPrimitive);
            return ptr->ref_.Get(isolate_);
        }

        jsb_force_inline const NativeClassInfo* find_object_class(void* p_pointer) const
        {
            if (const ObjectHandleConstPtr ptr = object_db_.try_get_object(p_pointer))
            {
                return &native_classes_.get_value(ptr->class_id);
            }
            return nullptr;
        }

        // whether the pointer registered in the object binding map
        jsb_force_inline bool verify_object(void* p_pointer) const
        {
            return jsb_likely(p_pointer) && object_db_.has_object(p_pointer);
        }

        void* get_verified_object(const v8::Local<v8::Object>& p_obj, NativeClassType::Type p_type) const;

        // return true if operation is successful
        bool reference_object(void* p_pointer, bool p_is_inc);
        void mark_as_persistent_object(void* p_pointer);

        // request a full garbage collection
        static void gc();
        void set_battery_save_mode(bool p_enabled) { isolate_->SetBatterySaverMode(p_enabled); }

        /// 推进 JS 定时器时钟并派发到期回调。时钟走的是墙上时钟（OS::get_ticks_usec），
        /// 调用方只决定「什么时候推进一次」，不再负责算这一帧过了多久。
        void update();

        /// 替这个环境走一帧：把排着的东西全清一遍（node 的 libuv 循环与线程池任务、微任务、
        /// process 的 tick 队列、到期的定时器）。哪条 Promise 拒结到最终都没人接，由 node 在
        /// 这一帧里自己判、自己发 process 事件，这里不再管。
        /// 主环境每帧由 ScriptLanguage 叫一次；Shadow 跑在编辑器后台线程上，没有帧循环，
        /// 由调用方每用完一次叫一次（见 jsb::JSEnvironment）；环境收摊前也要再叫一次，
        /// 把最后一批拒结交出去。
        void advance_one_frame();

        /// 已经流逝、但还没喂进定时器轮的时间（毫秒）。武装定时器时用它补首次延时。
        uint64_t timer_clock_pending_msec() const;

        class IModuleLoader* find_module_loader(const StringName& p_module_id) const
        {
            const HashMap<StringName, class IModuleLoader*>::ConstIterator it = module_loaders_.find(p_module_id);
            if (it != module_loaders_.end())
            {
                return it->value;
            }
            return nullptr;
        }

        /**
         * 引擎自带模块（`godot`、`godot-jsb` 这些不靠文件的模块）的导出对象。
         *
         * Node 的加载钩子在 load 一侧调它，这是这类模块进到 Node 的 require 里的唯一入口
         * （见 bridge/jsb_node_module_hooks.cpp 里的 `godotjs:engine/`）。
         */
        bool load_engine_module(const StringName& p_module_id, v8::Local<v8::Value>& r_exports);

#if JSB_WITH_NODE
        /**
         * 把 TypeScript 的类型记号去掉，留下能直接跑的 JavaScript（Node 自带的那份剥类型实现，
         * 只会去掉类型，不会改写语义，行号也不变）。
         *
         * 导出发浏览器的包时要用：浏览器只认 JavaScript，`.ts` 必须在导出这一步就变成 `.js`。
         */
        bool strip_types(const String& p_source, String& r_stripped);
#endif

        /// 名为 p_module_id 的引擎模块在，且它的导出名列得出来（能给 ES 模块的具名 import 用）。
        bool module_has_named_exports(const StringName& p_module_id) const
        {
            const class IModuleLoader* loader = find_module_loader(p_module_id);
            return loader != nullptr && loader->has_named_exports();
        }

        /**
         * rief
         * \param p_type category of the class, a GodotObject class is also registered in `godot_classes_index` map
         * \param p_class_name class_name must be unique if it's a GodotObject class
         * \return
         */
        NativeClassID add_native_class(const NativeClassType::Type p_type, const StringName& p_class_name)
        {
            check_internal_state();
            const NativeClassID class_id = native_classes_.add(NativeClassInfo());
            NativeClassInfo& class_info = native_classes_.get_value(class_id);
            class_info.type = p_type;
            class_info.name = p_class_name;
            if (p_type == NativeClassType::GodotObject)
            {
                jsb_check(!godot_classes_index_.has(p_class_name));
                godot_classes_index_.insert(p_class_name, class_id);
            }
            JSB_LOG(VeryVerbose, "new class %s (%d)", p_class_name, class_id);
            return class_id;
        }

        // [unsafe, lowlevel, experimental] call a tweak function on the class
        void on_class_post_bind(const StringName& p_class_name, const v8::Local<v8::Function>& p_class);

        // [unsafe]
        // It's dangerous to hold the `NativeClassInfo` reference/pointer because the address is not ensured stable.
        // All `get_` methods will crash if `p_class_id` is invalid
        jsb_force_inline NativeClassInfoPtr get_native_class(const NativeClassID p_class_id) { return native_classes_.get_value_scoped(p_class_id); }
        jsb_force_inline NativeClassInfoConstPtr get_native_class(const NativeClassID p_class_id) const { return native_classes_.get_value_scoped(p_class_id); }

        jsb_force_inline ScriptClassInfoPtr add_script_class(ScriptClassID& r_class_id)
        {
            r_class_id = script_classes_.add({});
            return script_classes_.get_value_scoped(r_class_id);
        }
        jsb_force_inline ScriptClassInfoPtr get_script_class(const ScriptClassID p_class_id) { return script_classes_.get_value_scoped(p_class_id); }
        jsb_force_inline ScriptClassInfoConstPtr get_script_class(const ScriptClassID p_class_id) const { return script_classes_.get_value_scoped(p_class_id); }
        jsb_force_inline ScriptClassInfoPtr find_script_class(const ScriptClassID p_class_id) { return script_classes_.is_valid_index(p_class_id) ? script_classes_.get_value_scoped(p_class_id) : nullptr; }
        jsb_force_inline const ScriptClassInfoArray& get_script_classes() { return script_classes_; }

        void get_statistics(Statistics& r_stats) const;

        static std::shared_ptr<Environment> _access(void* p_runtime);

        // [unsafe] get the environment from the current thread
        // NOTE: you can't get a shadow environment with this method
        static std::shared_ptr<Environment> _access();

    private:
        bool runtime_entry_modules_loaded_ = false;

        void exec_async_calls();
        void exec_async_call(AsyncCall::Type p_type, void* p_binding);

        void _on_gc_request();

        /**
         * @note execution order is not guaranteed
         */
        bool add_async_call(AsyncCall::Type p_type, void* p_binding);

        void _rebind(v8::Isolate* isolate, const v8::Local<v8::Context> context, Object* p_this, ScriptClassID p_class_id);

        void _execute_class_post_bind(const StringName& p_class_name, const v8::Local<v8::Function>& p_class);
        void _execute_deferred();

        Variant _call(v8::Isolate* isolate, const v8::Local<v8::Context>& context, const v8::Local<v8::Function>& p_func,
            const v8::Local<v8::Value>& p_self, const Variant** p_args, int p_argcount, Callable::CallError& r_error);

        /**
         * Setup `onready` fields (this method must be called before `_ready`).
         * This method will not throw any JS exception.
         */
        void call_script_prelude(ScriptClassID p_script_class_id, NativeObjectID p_object_id);

        // NOTE: First-pass weak callbacks are very restricted in V8. Do not do heavy work there.
        jsb_force_inline static void object_gc_callback(const v8::WeakCallbackInfo<void>& info)
        {
            if (Environment* env = wrap(info.GetIsolate()))
            {
                // V8 requires clearing the weak handle in first-pass callbacks.
                if (ObjectHandlePtr object_handle = env->object_db_.try_get_object(info.GetParameter()))
                {
                    object_handle->ref_.Reset();
                }

                if (!env->is_disposing())
                {
#if JSB_WITH_NODE
                    info.SetSecondPassCallback(&object_gc_callback_second_pass);
#else
                    object_gc_callback_second_pass(info);
#endif
                }
            }
        }

        static void object_gc_callback_second_pass(const v8::WeakCallbackInfo<void>& info)
        {
            if (Environment* env = wrap(info.GetIsolate()))
            {
                // During shutdown we explicitly drain object_db_ in dispose(); skip GC callback work.
                if (env->is_disposing())
                {
                    return;
                }

                env->add_async_call(AsyncCall::TYPE_GC_FREE, info.GetParameter());
            }
        }

        // a forward method for non-v8 implementations
        static void _valuetype_deleter(const v8::WeakCallbackInfo<void>& info)
        {
            _valuetype_deleter(info.GetInternalField(IF_Pointer), sizeof(Variant), info.GetParameter());
        }

        static void _valuetype_deleter(void* data, size_t length, void* deleter_data)
        {
            Variant* variant = (Variant*) data;

            // we directly use the bare pointer without check it from EnvironmentStore
            // because of an assumption that the deleter is never called if a JS runtime is already released (~Environment)
            Environment* env = (Environment*) deleter_data;

            // valuetype deleter is run in a background thread in v8.impl
#if JSB_WITH_NODE
            // `Callable/Array/Dictionary` may contain reference-based objects.
            // executing the destructor of a reference-based object may cause crash (not thread-safe),
            // release them in main thread for simplicity.
            if (const Variant::Type type = variant->get_type();
                type == Variant::CALLABLE || type == Variant::ARRAY || type == Variant::DICTIONARY)
            {
                env->variant_allocator_.free_safe(variant);
                JSB_LOG(VeryVerbose, "deleting possibly reference-based variant (%s:%d) thread:%s",
                    Variant::get_type_name(type), (uintptr_t) variant,
                    uitos(Thread::get_caller_id()));
                return;
            }
            else
            {
                // JSB_LOG(VeryVerbose, "deleting valuetype variant (%s:%d)", Variant::get_type_name(type), (uintptr_t) variant);
                jsb_check(type != Variant::OBJECT);
            }
#endif
            env->dealloc_variant(variant);
        }

        void free_object(void* p_pointer, FinalizationType p_finalize);
    };

    /**
     * 给全局装 `__jsbLoadEngineModule`：不要文件的那批模块（`godot`、`godot-jsb`）在生成的
     * `godot.js` / `godot-jsb.js` 里就是叫它取自自己。Node 的加载钩子与浏览器构建共用这一份实现。
     */
    void install_engine_module_loader_global(class Environment* p_env);

}

#endif
