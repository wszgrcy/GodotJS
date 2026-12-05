#include "jsb_node.h"

#if JSB_WITH_NODE

#include "../../internal/jsb_logger.h"
#include "../v8/jsb_v8_helper.h"

#include "core/os/os.h"
#include "core/os/thread.h"

#include <memory>
#include <vector>

namespace jsb
{
    namespace impl
    {
        struct NodeState
        {
            node::Environment* env = nullptr;
            node::IsolateData* isolate_data = nullptr;
            node::ArrayBufferAllocator* allocator = nullptr;

            // 这个 isolate 的 libuv 循环：主环境用进程共用的，跑在别的线程上的环境自带一个
            uv_loop_t* loop = nullptr;
            bool loop_owned = false;

            v8::Global<v8::Function> require;
        };

        namespace
        {
            bool g_initialized = false;
            std::unique_ptr<node::MultiIsolatePlatform> g_platform;

            // 进程共用的 libuv 循环（就是 uv_default_loop），只有主线程用得上
            uv_loop_t* shared_loop() { return uv_default_loop(); }

            // 报错文本：递过来的一般是个 Error，能拿到 stack 就报 stack，信息量更大
            String describe_error(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> p_value)
            {
                v8::Local<v8::Value> stack;
                if (p_value->IsObject() &&
                        p_value.As<v8::Object>()->Get(context, Helper::new_string_ascii(isolate, "stack")).ToLocal(&stack) &&
                        !stack->IsUndefined())
                {
                    return Helper::to_string_without_side_effect(isolate, stack);
                }
                return Helper::to_string_without_side_effect(isolate, p_value);
            }

            // 这个事件上有几方在听（含 GodotJS 自己挂的那一份）。读不到就按 1 处理：
            // 宁可多报一条，也不能把错吞掉。
            int count_process_listeners(v8::Isolate* isolate, v8::Local<v8::Context> context, const char* p_event)
            {
                v8::Local<v8::Value> process_value;
                v8::Local<v8::Value> listener_count;
                v8::Local<v8::Value> result;
                v8::Local<v8::Value> event_name = Helper::new_string_ascii(isolate, p_event);

                if (!context->Global()->Get(context, Helper::new_string_ascii(isolate, "process")).ToLocal(&process_value) ||
                        !process_value->IsObject() ||
                        !process_value.As<v8::Object>()->Get(context, Helper::new_string_ascii(isolate, "listenerCount")).ToLocal(&listener_count) ||
                        !listener_count->IsFunction() ||
                        !listener_count.As<v8::Function>()->Call(context, process_value, 1, &event_name).ToLocal(&result) ||
                        !result->IsNumber())
                {
                    return 1;
                }
                return (int) result.As<v8::Number>()->Value();
            }

            // Node 默认把“没接住的异常”直接当成结杛：写一段报错然后把进程结束掉。游艺不该被
            // 一个回调里抛出的小错误带走，所以这里挂一个只写日志的处理：错误还是进引擎日志，
            // 进程继续跑（跟 V8 模式下“报错不杀进程”的表现一致）。
            // 用户想自己接管，再挂一个 process.on('uncaughtException', ...) 就行，node 会挨个调。
            void ReportUncaughtException(const v8::FunctionCallbackInfo<v8::Value>& p_info)
            {
                v8::Isolate* isolate = p_info.GetIsolate();
                v8::HandleScope scope(isolate);
                v8::Local<v8::Context> context = isolate->GetCurrentContext();

                if (context.IsEmpty() || p_info.Length() == 0)
                {
                    JSB_LOG(Error, "node: an exception was thrown with no value attached");
                    return;
                }

                JSB_LOG(Error,
                    "node: an exception was not caught by any callback; it was logged instead of ending the process: %s",
                    describe_error(isolate, context, p_info[0]));
            }

            // Node 判定出“这条 Promise 拒结到这一步还是没人接”之后，会在 process 上发 unhandledRejection。
            // GodotJS 挂这一份只管两件事：
            // - 事件有人听，Node 就不走它默认那条“打 warning + 升级成未捕获异常”的路，游戏进程不会被一条
            //   没人接的拒结带走；拒结的判定时机、算不算未处理、rejectionHandled 这些仍旧全部由 Node 决定。
            // - 用户没挂自己的监听器时，把原因写进引擎的错误日志。用户挂了就是它自己在处理这件事，这里让位不刷。
            void ReportUnhandledRejection(const v8::FunctionCallbackInfo<v8::Value>& p_info)
            {
                v8::Isolate* isolate = p_info.GetIsolate();
                const v8::HandleScope scope(isolate);
                const v8::Local<v8::Context> context = isolate->GetCurrentContext();

                if (context.IsEmpty() || p_info.Length() == 0)
                {
                    return;
                }
                if (count_process_listeners(isolate, context, "unhandledRejection") > 1)
                {
                    return;
                }

                JSB_LOG(Error, "node: unhandled promise rejection: %s",
                    describe_error(isolate, context, p_info[0]));
            }

            // Node 发现“一条拒结后来才被接住”时，没人听 rejectionHandled 就自己往标准错误上补一句
            // PromiseRejectionHandledWarning，那句绕开了引擎的日志通道。这里挂一份监听把它接住，
            // 只在详细日志里记一笔；要不要把它当成一件事报告，由用户脚本自己挂监听决定。
            void ReportLateHandledRejection(const v8::FunctionCallbackInfo<v8::Value>& p_info)
            {
                v8::Isolate* isolate = p_info.GetIsolate();
                const v8::HandleScope scope(isolate);
                const v8::Local<v8::Context> context = isolate->GetCurrentContext();

                if (context.IsEmpty() || p_info.Length() == 0)
                {
                    return;
                }

                JSB_LOG(Debug, "node: a promise rejection was handled only after it was reported: %s",
                    describe_error(isolate, context, p_info[0]));
            }

            // 把一个原生函数挂成 process 上的事件监听器。挂不上就当没这事（Node 自己的默认行为还在）。
            void add_process_listener(v8::Isolate* isolate, v8::Local<v8::Context> context, const char* p_event,
                v8::FunctionCallback p_callback)
            {
                v8::Local<v8::Value> process_value;
                v8::Local<v8::Value> on_value;
                v8::Local<v8::Function> handler;

                if (!context->Global()->Get(context, Helper::new_string_ascii(isolate, "process")).ToLocal(&process_value) ||
                        !process_value->IsObject() ||
                        !process_value.As<v8::Object>()->Get(context, Helper::new_string_ascii(isolate, "on")).ToLocal(&on_value) ||
                        !on_value->IsFunction() ||
                        !v8::Function::New(context, p_callback).ToLocal(&handler))
                {
                    JSB_LOG(Verbose, "node: the '%s' listener was not installed", p_event);
                    return;
                }

                v8::Local<v8::Value> argv[] = { Helper::new_string_ascii(isolate, p_event), handler.As<v8::Value>() };
                v8::Local<v8::Value> ignored;
                on_value.As<v8::Function>()->Call(context, process_value, 2, argv).ToLocal(&ignored);
            }

            String executable_path()
            {
                const OS* os = OS::get_singleton();
                const String path = os ? os->get_executable_path() : String();
                return path.is_empty() ? String("godot") : path;
            }

            /**
             * 把 node 的 worker_threads 里“我是什么线程”那一组值改成报错（读一下就抛）。
             *
             * 只对跑在 Godot 后台线程上的那份环境（Shadow）做。node 的 worker_threads 不按线程区分：
             * isMainThread / threadId 是它按整个进程算出来的，一个进程里嵌的第二份、第三份 node 环境
             * 拿到的都是“我就是主线程”，与这份代码实际跑在哪条线程上无关。node 也没给嵌入方留改写
             * 这份身份的入口，所以这里给不出真值，只能让它干脆问不出来：把 isMainThread 改成 false
             * 同样不准，还会让包以为自己在 worker 里，去读只有 node 真的起过 worker 才可能有的
             * parentPort / workerData。
             */
            void make_thread_identity_unanswerable(v8::Isolate* isolate, v8::Local<v8::Context> context)
            {
                constexpr char source[] = R"JS(
(() => {
	const workerThreads = process.getBuiltinModule("node:worker_threads");
	for (const name of ["isMainThread", "threadId", "parentPort", "workerData", "resourceLimits", "threadName"]) {
		Object.defineProperty(workerThreads, name, {
			configurable: true,
			enumerable: true,
			get() {
				throw new Error("GodotJS: worker_threads." + name + " cannot be answered in this environment. " +
					"This GodotJS environment runs on a Godot background thread, which is neither Node's main thread " +
					"nor a thread started by worker_threads, so Node reports '" + name + "' from the whole process and " +
					"any value it gives would be wrong. Ask the engine which thread this is: OS.get_thread_caller_id()");
			},
		});
	}
})();
)JS";

                const v8::TryCatch try_catch(isolate);
                const v8::MaybeLocal<v8::Value> result = Helper::eval(isolate, context,
                        source, static_cast<int>(sizeof(source) - 1), "jsb.node.thread-identity.js");
                if (result.IsEmpty())
                {
                    const CharString detail = describe_error(isolate, context, try_catch.Exception()).utf8();
                    JSB_LOG(Warning, "node: this background environment could not be marked as such: %s", detail.get_data());
                }
            }

            // 转 libuv 与 node 线程池的任务，直到这一轮没有事情可做。收尾时用，上限只是防止转不干净时挂死。
            void drain(NodeState* state, v8::Isolate* isolate)
            {
                for (int index = 0; index < 64 && uv_run(state->loop, UV_RUN_NOWAIT) != 0; index++)
                {
                    Node::platform()->DrainTasks(isolate);
                }
            }
        }

        bool Node::initialize()
        {
            if (g_initialized)
            {
                return g_platform != nullptr;
            }

            const CharString exe = executable_path().utf8();
            const std::vector<std::string> args { std::string(exe.get_data() ? exe.get_data() : "godot") };

            // 每一条都是在说“别碰宿主”：信号、资源上限、stdio 都由 Godot 管着，
            // NODE_OPTIONS 这类环境变量也不该从外面渗进引擎（会把引擎的行为改掉）。
            const node::ProcessInitializationFlags::Flags process_flags = static_cast<node::ProcessInitializationFlags::Flags>(
                node::ProcessInitializationFlags::kNoInitializeV8 |
                node::ProcessInitializationFlags::kNoInitializeNodeV8Platform |
                node::ProcessInitializationFlags::kNoInitializeCppgc |
                node::ProcessInitializationFlags::kNoDefaultSignalHandling |
                node::ProcessInitializationFlags::kNoStdioInitialization |
                node::ProcessInitializationFlags::kNoAdjustResourceLimits |
                node::ProcessInitializationFlags::kNoParseGlobalDebugVariables |
                node::ProcessInitializationFlags::kDisableNodeOptionsEnv);

            const std::shared_ptr<node::InitializationResult> result = node::InitializeOncePerProcess(args, process_flags);

            for (const std::string& error : result->errors())
            {
                JSB_LOG(Warning, "node: %s", error.c_str());
            }

            if (result->early_return())
            {
                JSB_LOG(Error, "node: initialization failed (exit code %d)", result->exit_code());
                g_initialized = true;
                return false;
            }

            // V8 的后台编译任务丢给这个线程池；再多也没意义，Godot 主线程才是瓶颈
            int pool_size = OS::get_singleton() ? OS::get_singleton()->get_processor_count() : 1;
            pool_size = pool_size < 1 ? 1 : (pool_size > 8 ? 8 : pool_size);

            g_platform = node::MultiIsolatePlatform::Create(pool_size);

            if (!g_platform)
            {
                JSB_LOG(Error, "node: cannot create the V8 platform");
                g_initialized = true;
                return false;
            }

            v8::V8::InitializePlatform(g_platform.get());
            v8::V8::Initialize();

            g_initialized = true;
            JSB_LOG(Verbose, "node: v8 %s, node %s, thread pool %d", v8::V8::GetVersion(), NODE_VERSION, pool_size);
            return true;
        }

        node::MultiIsolatePlatform* Node::platform()
        {
            jsb_ensure(g_platform);
            return g_platform.get();
        }

        NodeState* Node::create_isolate(v8::Isolate*& r_isolate, bool dedicated_loop)
        {
            NodeState* state = new NodeState();
            state->allocator = node::CreateArrayBufferAllocator();

            if (dedicated_loop)
            {
                // 这个环境跑在别的线程上，不能跟主线程共用一个 libuv 循环
                state->loop = memnew(uv_loop_t);
                const int err = uv_loop_init(state->loop);
                if (err != 0)
                {
                    JSB_LOG(Error, "node: cannot initialize the libuv loop: %s", uv_strerror(err));
                    memdelete(state->loop);
                    node::FreeArrayBufferAllocator(state->allocator);
                    delete state;
                    return nullptr;
                }
                state->loop_owned = true;
            }
            else
            {
                state->loop = shared_loop();
            }

            r_isolate = node::NewIsolate(state->allocator, state->loop, platform());

            if (!r_isolate)
            {
                JSB_LOG(Error, "node: cannot create the isolate");
                if (state->loop_owned)
                {
                    uv_loop_close(state->loop);
                    memdelete(state->loop);
                }
                node::FreeArrayBufferAllocator(state->allocator);
                delete state;
                return nullptr;
            }

            return state;
        }

        v8::Local<v8::Context> Node::create_context(NodeState* state, v8::Isolate* isolate)
        {
            return node::NewContext(isolate);
        }

        bool Node::start(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context, bool p_background_thread)
        {
            jsb_check(!state->env);

            state->isolate_data = node::CreateIsolateData(isolate, state->loop, platform(), state->allocator);

            if (!state->isolate_data)
            {
                JSB_LOG(Error, "node: cannot create the isolate data");
                return false;
            }

            const CharString exe = executable_path().utf8();
            const std::string argv0(exe.get_data() ? exe.get_data() : "godot");

            // 这里的开关都是给“引擎里跑 Node”这件事定规矩的（每份环境都按同一套规矩跑）：
            // - kNoRegisterESMLoader: import 由 GodotJS 自己的解析器负责（res:// 只有引擎读得到），
            //   两边都挂钩子会互相覆盖。
            // - kNoGlobalSearchPaths: 不去 $HOME/.node_modules 和 NODE_PATH 里找模块，
            //   打出来的游戏不该被玩家机器上装了什么影响。
            // - kNoStartDebugSignalHandler: 不去占 SIGUSR1。调试口另说，见 open_devtools。
            // - kTrackUnmanagedFds: fs.open 打开的 fd 在收摊时一并关掉。
            // - 故意不给 kOwnsProcessState: 这个进程是 Godot 的，JS 不该能改它的工作目录、进程标题这些。
            const node::EnvironmentFlags::Flags env_flags = static_cast<node::EnvironmentFlags::Flags>(
                node::EnvironmentFlags::kNoRegisterESMLoader |
                node::EnvironmentFlags::kNoGlobalSearchPaths |
                node::EnvironmentFlags::kNoStartDebugSignalHandler |
                node::EnvironmentFlags::kTrackUnmanagedFds);

            {
                v8::Context::Scope context_scope(context);

                state->env = node::CreateEnvironment(state->isolate_data, context, { argv0 }, { argv0 }, env_flags);

                if (!state->env)
                {
                    JSB_LOG(Error, "node: cannot create the environment");
                    return false;
                }

                // 不跑用户的主脚本，只把 node 的 require 抄下来：res:// 之外的模块（node: 内置模块、
                // 磁盘上的 node_modules）都从它走。给个空的 main 让 node 把自举跑完。
                const v8::MaybeLocal<v8::Value> loaded = node::LoadEnvironment(state->env,
                    [state, isolate](const node::StartExecutionCallbackInfo& info) -> v8::MaybeLocal<v8::Value>
                    {
                        if (!info.native_require.IsEmpty())
                        {
                            state->require.Reset(isolate, info.native_require.As<v8::Function>());
                        }
                        return v8::MaybeLocal<v8::Value>(v8::Undefined(isolate));
                    });

                if (loaded.IsEmpty())
                {
                    JSB_LOG(Error, "node: the bootstrap did not finish");
                    return false;
                }

                add_process_listener(isolate, context, "uncaughtException", ReportUncaughtException);
                add_process_listener(isolate, context, "unhandledRejection", ReportUnhandledRejection);
                add_process_listener(isolate, context, "rejectionHandled", ReportLateHandledRejection);

                if (p_background_thread)
                {
                    make_thread_identity_unanswerable(isolate, context);
                }
            }

            drain(state, isolate);
            return true;
        }

        void Node::stop(NodeState* state, v8::Isolate* isolate)
        {
            if (!state)
            {
                return;
            }

            state->require.Reset();

            if (state->env)
            {
                // 只停，不让它顺手 terminate isolate：isolate 还要留给后面的收尾用。
                // 这一段跑在 isolate 还进入着的时候：process 的 exit 钩子要执行 JS。
                node::Stop(state->env, node::StopFlags::kDoNotTerminateIsolate);
                drain(state, isolate);
                node::FreeEnvironment(state->env);
                state->env = nullptr;
                drain(state, isolate);
            }

            if (state->isolate_data)
            {
                node::FreeIsolateData(state->isolate_data);
                state->isolate_data = nullptr;
            }
        }

        void Node::dispose_isolate(NodeState* state, v8::Isolate* isolate)
        {
            if (!state)
            {
                return;
            }

            state->require.Reset();

            // 登记过的 isolate 只能这么放：先解除登记再释放，否则下一个 isolate 拿到同一个地址时
            // 会撞上上一个留下的记录。它内部已经包含了 isolate 自身的释放，不要再 Dispose()。
            if (isolate)
            {
                platform()->DisposeIsolate(isolate);
            }

            if (state->allocator)
            {
                node::FreeArrayBufferAllocator(state->allocator);
                state->allocator = nullptr;
            }

            if (state->loop_owned)
            {
                // 句柄的关闭要再转几圈循环才落定（libuv 的 close 是在循环里做的），上限只是防止转不干净时挂死。
                for (int index = 0; index < 64 && uv_run(state->loop, UV_RUN_NOWAIT) != 0; index++) {}

                const int err = uv_loop_close(state->loop);
                if (err != 0)
                {
                    JSB_LOG(Warning, "node: the libuv loop still has handles pending: %s", uv_strerror(err));
                }
                memdelete(state->loop);
                state->loop = nullptr;
            }

            delete state;
        }

        void Node::pump(NodeState* state, v8::Isolate* isolate, const v8::Global<v8::Context>& context)
        {
            if (!state || !state->env || context.IsEmpty())
            {
                return;
            }

            v8::Isolate::Scope isolate_scope(isolate);
            v8::HandleScope handle_scope(isolate);
            v8::Context::Scope context_scope(context.Get(isolate));

            // Node 没有“只跑一轮就返回”的官方接口，这里是自己拼的。外面套的这层回调作用域是重点：
            // Node 把“清微任务、把 process 的 tick 队列跑一遍（未处理拒结的判定就排在里面）”都放在
            // 一次回调结束时的收尾里（node::CallbackScope 析构时做的）。这一步平时是 node 自己的定时器、
            // setImmediate 的回调顺手带出来的，一份环境当时并没有 node 定时器在跑就永远轮不到它：
            // 后台线程上那份 Shadow 环境、或者一时没人起定时器的空闲环境，await 之后的那半段与
            // 到最终没人接的拒结就会一直压着不出声。套上这层，每轮都把这两样收干净。
            {
                const node::CallbackScope turn(state->env, context.Get(isolate)->Global(), { 0, 0 });

                // libuv 转一轮：node 的定时器、异步 IO 排在它那一轮里；再把线程池做完的后台任务取回来。
                uv_run(state->loop, UV_RUN_NOWAIT);
                platform()->DrainTasks(isolate);

                // Node 把微任务改成了“只有显式喊一声才跑”，await 之后的那半段就排在微任务队列里。
                // 所以每轮必须自己清一次队列，否则 await 永远接不上。
                isolate->PerformMicrotaskCheckpoint();
            }
        }

        v8::Local<v8::Function> Node::get_require(NodeState* state, v8::Isolate* isolate)
        {
            if (!state || state->require.IsEmpty())
            {
                return v8::Local<v8::Function>();
            }
            return state->require.Get(isolate);
        }

        bool Node::open_devtools(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context,
            uint16_t p_port, bool p_wait)
        {
            if (state == nullptr || state->env == nullptr)
            {
                return false;
            }

            v8::HandleScope handle_scope(isolate);
            v8::Context::Scope context_scope(context);
            v8::TryCatch try_catch(isolate);

            // process.getBuiltinModule 是 node 公开的拿内置模块的入口，不要求当前在模块作用域里。
            const String code = String("process.getBuiltinModule('node:inspector').open(") + itos((int) p_port) +
                String(", '127.0.0.1', ") + (p_wait ? "true" : "false") + String(");");

            v8::Local<v8::String> source;
            if (v8::String::NewFromUtf8(isolate, code.utf8().get_data()).ToLocal(&source) == false)
            {
                return false;
            }

            v8::Local<v8::Script> script;
            if (v8::Script::Compile(context, source).ToLocal(&script) == false)
            {
                JSB_LOG(Error, "node: cannot compile the debugger switch");
                return false;
            }

            v8::Local<v8::Value> ignored;
            if (script->Run(context).ToLocal(&ignored) == false)
            {
                String message = "(unknown error)";
                if (!try_catch.Message().IsEmpty())
                {
                    v8::Local<v8::Message> detail = try_catch.Message();
                    v8::String::Utf8Value utf8(isolate, detail->Get());
                    message = String::utf8(*utf8);
                }
                JSB_LOG(Error, "node: cannot open the debugger port %d: %s", (int) p_port, message.utf8().get_data());
                return false;
            }

            JSB_LOG(Log, "node: DevTools listens on ws://127.0.0.1:%d", (int) p_port);
            return true;
        }
    }
}

#endif
