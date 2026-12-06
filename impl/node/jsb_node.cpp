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

            // 报错文本：日志里那一行与抛给脚本的异常用同一句，免得两边说法不一致。
            String termination_refusal_message(const String& p_api, const String& p_wanted)
            {
                return String("GodotJS: ") + p_api +
                    String(" cannot end the game process. The process belongs to the engine, so no script is allowed to shut it down") +
                    (p_wanted.is_empty() ? String() : String(" (requested: ") + p_wanted + String(")")) +
                    String(". To close the game, call get_tree().quit() instead; the engine then runs the scripts' exit handlers on its way out.");
            }

            void refuse_termination(v8::Isolate* isolate, const String& p_api, const String& p_wanted)
            {
                const String message = termination_refusal_message(p_api, p_wanted);
                JSB_LOG(Error, "node: %s", message.utf8().get_data());
                isolate->ThrowError(Helper::new_string(isolate, message));
            }

            /**
             * “把进程结束掉”这一类调用的挡箭牌：直接拒绝并抛出异常。
             *
             * 这个进程是 Godot 的，不是 node 的。脚本里一句 `process.exit()` 就把玩家的游戏关掉，
             * 是嵌了 node 之后最坏的一种可能：任何一份从命令行世界抄来的代码、任何一个 npm 包里
             * 的“出错就退”分支，都能在玩家毫无防备的时候把游戏关掉。所以这里一律挡下，
             * 并且把话说明白：谁想退、想退成什么码、正确的收摊路是哪一条。
             *
             * 挡下之后抛异常，不是静悄悄返回：调用方写 `process.exit()` 的时候，它认定自己后面
             * 的代码不会再跑了，让它继续往下跑反而更难查。
             */
            void RefuseTermination(const v8::FunctionCallbackInfo<v8::Value>& p_info)
            {
                v8::Isolate* isolate = p_info.GetIsolate();
                const v8::HandleScope scope(isolate);

                if (isolate->GetCurrentContext().IsEmpty())
                {
                    return;
                }

                const String api = p_info.Data()->IsString()
                    ? Helper::to_string(isolate, p_info.Data())
                    : String("process.exit()");
                const String wanted = p_info.Length() > 0
                    ? Helper::to_string_without_side_effect(isolate, p_info[0])
                    : String();

                refuse_termination(isolate, api, wanted);
            }

            /**
             * `process.kill` 只对“冲着自己来的”那一次挡下，发给子进程的信号照旧放行。
             *
             * 不挡的话 `process.kill(process.pid)` 一发 SIGTERM 就把游戏带走了，和 `process.exit()`
             * 是同一个洞。信号传 0 只是在探活（不会真的送信号），不在被挡的范围里。
             * Data 里带的是 `process.kill` 的原件，放行时转发给它。
             */
            void GuardOwnProcessKill(const v8::FunctionCallbackInfo<v8::Value>& p_info)
            {
                v8::Isolate* isolate = p_info.GetIsolate();
                const v8::HandleScope scope(isolate);
                const v8::Local<v8::Context> context = isolate->GetCurrentContext();

                if (context.IsEmpty() || !p_info.Data()->IsFunction())
                {
                    return;
                }

                // 没传目标就没什么可判的，交给 node 自己报参数错。
                if (p_info.Length() < 1 || !p_info[0]->IsNumber())
                {
                    return;
                }

                v8::Local<v8::Value> process_value;
                v8::Local<v8::Value> own_pid_value;
                if (!context->Global()->Get(context, Helper::new_string_ascii(isolate, "process")).ToLocal(&process_value) ||
                        !process_value->IsObject() ||
                        !process_value.As<v8::Object>()
                             ->Get(context, Helper::new_string_ascii(isolate, "pid"))
                             .ToLocal(&own_pid_value) ||
                        !own_pid_value->IsNumber())
                {
                    return;
                }

                const double own_pid = own_pid_value.As<v8::Number>()->Value();
                const double target = p_info[0].As<v8::Number>()->Value();
                // 不传信号就是 SIGTERM(15)，node 自己的默认值
                const int64_t signum = p_info.Length() > 1 ? p_info[1]->Int32Value(context).FromMaybe(15) : 15;

                // 目标是自己、是 0（本进程组）或者负数（某个进程组）时，这一发都够得着游戏进程，挡下。
                // 信号 0 不送信号，只是在问“这个进程在不在”，放行。
                if ((target == own_pid || target <= 0) && signum != 0)
                {
                    const String wanted = String("pid ") + itos(static_cast<int64_t>(target)) +
                        String(" with signal ") + itos(signum);
                    refuse_termination(isolate, "process.kill()", wanted);
                    return;
                }

                const v8::Local<v8::Function> original = p_info.Data().As<v8::Function>();
                std::vector<v8::Local<v8::Value>> args;
                for (int index = 0; index < p_info.Length(); index++)
                {
                    args.push_back(p_info[index]);
                }

                v8::Local<v8::Value> result;
                if (original->Call(context, process_value, static_cast<int>(args.size()), args.empty() ? nullptr : args.data())
                            .ToLocal(&result))
                {
                    p_info.GetReturnValue().Set(result);
                }
            }

            // 把“结束进程”那几个口子堵上：exit / reallyExit / 冲着自己来的 kill。
            // （process.abort 不用挡：这份 node 环境本来就把它的调用判成不支持。）
            void install_process_guards(v8::Isolate* isolate, v8::Local<v8::Context> context)
            {
                v8::Local<v8::Value> process_value;
                if (!context->Global()->Get(context, Helper::new_string_ascii(isolate, "process")).ToLocal(&process_value) ||
                        !process_value->IsObject())
                {
                    JSB_LOG(Warning, "node: no process object found, so the game process is not protected against scripts");
                    return;
                }
                const v8::Local<v8::Object> process = process_value.As<v8::Object>();

                for (const char* name : { "exit", "reallyExit" })
                {
                    // 只堵 node 自己确实有的那个口子，不给它凭空造一个出来。
                    v8::Local<v8::Value> original;
                    if (!process->Get(context, Helper::new_string_ascii(isolate, name)).ToLocal(&original) ||
                            !original->IsFunction())
                    {
                        continue;
                    }

                    v8::Local<v8::Function> guard;
                    if (v8::Function::New(context, RefuseTermination,
                                Helper::new_string_ascii(isolate, String("process.") + name + "()"))
                                .ToLocal(&guard))
                    {
                        process->Set(context, Helper::new_string_ascii(isolate, name), guard).Check();
                    }
                }

                v8::Local<v8::Value> kill_value;
                if (process->Get(context, Helper::new_string_ascii(isolate, "kill")).ToLocal(&kill_value) && kill_value->IsFunction())
                {
                    // 原件当 Data 递给自己的守卫，放行时转发，C++ 这边不留长期引用
                    v8::Local<v8::Function> guard;
                    if (v8::Function::New(context, GuardOwnProcessKill, kill_value).ToLocal(&guard))
                    {
                        process->Set(context, Helper::new_string_ascii(isolate, "kill"), guard).Check();
                    }
                }
            }

            /**
             * 引擎收摊时把脚本侧的退出钩子跑掉。
             *
             * node 自己是在 `node::Start` 那条路的末尾发 `exit` 事件的（跑完主循环 → 发 exit → 拆环境）。
             * 嵌在引擎里没有“跑完主循环”那一刻：主循环是 Godot 的，引擎说退就退。不补这一脚，
             * 用户脚本里 `process.on('exit', ...)` 写得再好也永远不会响，收尾该落盘的东西一声不响地丢了。
             *
             * 要在 `node::Stop` 之前发：node 一进入 stopping 就不再跑 process 的 tick 队列，
             * 钩子里刚造出来的未处理拒结会被吐掉。外层那个回调作用域就是 node 跑 tick 的地方，
             * 跟着 `Node::pump` 每帧的做法一致。
             */
            void emit_process_exit(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context)
            {
                constexpr char source[] = R"JS(
(() => {
	// node 用它防止 exit 钩子被套第二遍，这里照它的做法先立牌子。
	process._exiting = true;
	process.emit("exit", process.exitCode >>> 0);
})();
)JS";

                const node::CallbackScope turn(state->env, context->Global(), { 0, 0 });
                const v8::TryCatch try_catch(isolate);
                const v8::MaybeLocal<v8::Value> result = Helper::eval(isolate, context,
                        source, static_cast<int>(sizeof(source) - 1), "jsb.node.exit-hooks.js");
                isolate->PerformMicrotaskCheckpoint();

                if (result.IsEmpty())
                {
                    const CharString detail = describe_error(isolate, context, try_catch.Exception()).utf8();
                    JSB_LOG(Error, "node: a script's exit handler failed and the rest of it was skipped: %s", detail.get_data());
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

            // uv_listen 需要一个“有人连进来”的回调；探测用不上它（探完就关），给个空的。
            void ignore_incoming(uv_stream_t* p_stream, int p_status)
            {
                jsb_unused(p_stream);
                jsb_unused(p_status);
            }

            // 试一下 127.0.0.1:<p_port> 能不能被本进程拿来监听。返回 0 = 端口空着；返回负的 libuv
            // 错误码 = 绑不上（端口已被别人占住）。做法与 Node 开调试口时完全一致：uv_tcp_bind 不带
            // 端口复用标记，然同 backlog(511) 走一次 uv_listen。
            // 这一步为什么必须 listen：libuv 把 bind 碰到的 EADDRINUSE 先存在句柄上（delayed_error）、
            // 到 uv_listen 时才交出（uv 1.52.1，deps/uv/src/unix/tcp.c 的 uv__tcp_bind），只绑一下是问不出来的。
            // Node 的 inspector.open() 不把这个失败带回来：端口被占时它只往 stderr 打一行
            // 「Starting inspector on ... failed」就继续跑，isListening() 与 url() 照样报“开着”，
            // 调试口其实不在。要判断有没有真绑上，只能自己从端口这一侧确认。
            int try_debugger_port(uint16_t p_port)
            {
                uv_loop_t loop;
                if (uv_loop_init(&loop) != 0)
                {
                    // 连循环都建不出来就没法判断，当端口空着放行：下面“开完之后再看一眼端口”会兜住。
                    return 0;
                }

                uv_tcp_t probe;
                if (uv_tcp_init(&loop, &probe) != 0)
                {
                    uv_loop_close(&loop);
                    return 0;
                }

                sockaddr_in address;
                uv_ip4_addr("127.0.0.1", (int) p_port, &address);
                int err = uv_tcp_bind(&probe, reinterpret_cast<const sockaddr*>(&address), 0);
                if (err == 0)
                {
                    // 511 就是 Node 开调试口时用的 backlog。
                    err = uv_listen(reinterpret_cast<uv_stream_t*>(&probe), 511, ignore_incoming);
                }

                // 句柄要等循环转一轮才真正释放，不然 uv_loop_close 会失败（与 pump() 收尾同样的写法）。
                uv_close(reinterpret_cast<uv_handle_t*>(&probe), [](uv_handle_t* p_handle) { jsb_unused(p_handle); });
                for (int index = 0; index < 16 && uv_run(&loop, UV_RUN_NOWAIT) != 0; index++) {}
                uv_loop_close(&loop);

                return err;
            }

            // 端口交给引擎挑时最多试几回（见 Node::open_devtools）。正常第一回就成了，这里只是保证
            // 端口问不出结果时能把失败说清楚，而不是没完没了地问下去。
            constexpr int AUTO_DEBUGGER_PORT_ATTEMPTS = 8;

            // 问操作系统要一个当下空闲的端口号：绑 127.0.0.1:0 时操作系统会直接分一个真端口并替我们占住，
            // 把号码读出来再松手。松手到调试口真开上去之间有一小段空档，可能被人抢走，所以这里松手后
            // 立刻用 try_debugger_port 再确认一次端口还空着；真被抢了也不算错，叫上面再问一个。
            bool pick_free_debugger_port(uint16_t& r_port)
            {
                r_port = 0;

                uv_loop_t loop;
                if (uv_loop_init(&loop) != 0)
                {
                    return false;
                }

                uv_tcp_t probe;
                if (uv_tcp_init(&loop, &probe) != 0)
                {
                    uv_loop_close(&loop);
                    return false;
                }

                sockaddr_in address;
                uv_ip4_addr("127.0.0.1", 0, &address);
                int err = uv_tcp_bind(&probe, reinterpret_cast<const sockaddr*>(&address), 0);
                if (err == 0)
                {
                    err = uv_listen(reinterpret_cast<uv_stream_t*>(&probe), 511, ignore_incoming);
                }

                sockaddr_in bound;
                int name_len = sizeof(bound);
                if (err == 0)
                {
                    err = uv_tcp_getsockname(&probe, reinterpret_cast<sockaddr*>(&bound), &name_len);
                }
                if (err == 0)
                {
                    r_port = ntohs(bound.sin_port);
                }

                uv_close(reinterpret_cast<uv_handle_t*>(&probe), [](uv_handle_t* p_handle) { jsb_unused(p_handle); });
                for (int index = 0; index < 16 && uv_run(&loop, UV_RUN_NOWAIT) != 0; index++) {}
                uv_loop_close(&loop);

                return err == 0 && r_port != 0 && try_debugger_port(r_port) == 0;
            }

            // 跑一段脚本并把结果当字符串取回来（脚本返回 undefined 或 null 时给空串）。跑不起来返回 false。
            bool run_script_as_string(v8::Isolate* isolate, v8::Local<v8::Context> context, const char* p_code,
                String& r_result)
            {
                v8::Local<v8::String> source;
                if (v8::String::NewFromUtf8(isolate, p_code).ToLocal(&source) == false)
                {
                    return false;
                }

                v8::Local<v8::Script> script;
                if (v8::Script::Compile(context, source).ToLocal(&script) == false)
                {
                    return false;
                }

                v8::Local<v8::Value> result;
                if (script->Run(context).ToLocal(&result) == false)
                {
                    return false;
                }

                r_result = (result->IsUndefined() || result->IsNull())
                    ? String()
                    : Helper::to_string_without_side_effect(isolate, result);
                return true;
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
            // - kNoRegisterESMLoader: 不让 Node 在建环境时预先注册它那套只认磁盘路径的 ES 模块加载器；
            //   res:// 下的模块由后面装的加载钩子负责（见 bridge/jsb_node_module_hooks.cpp），两边都挂钩子会互相覆盖。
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

                // 给个空的 main 让 node 把自举跑完（不跑用户的主脚本：项目的主脚本由引擎自己按阅读节奏跑）。
                const v8::MaybeLocal<v8::Value> loaded = node::LoadEnvironment(state->env,
                    [isolate](const node::StartExecutionCallbackInfo& info) -> v8::MaybeLocal<v8::Value>
                    {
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
                install_process_guards(isolate, context);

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

            if (state->env)
            {
                {
                    v8::HandleScope handle_scope(isolate);
                    const v8::Local<v8::Context> context = isolate->GetCurrentContext();
                    if (!context.IsEmpty())
                    {
                        emit_process_exit(state, isolate, context);
                    }
                }

                // 只停，不让它顺手 terminate isolate：isolate 还要留给后面的收尾用。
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

        // 把调试口开在指定的那一个端口上。开之前先从端口这一侧确认它现在归本进程，开完再从端口这一侧
        // 确认真有人监听，两次都认账才算开成；Node 自己那边分不出真假（见 try_debugger_port 的说明）。
        static bool open_devtools_on_port(NodeState* state, v8::Isolate* isolate,
            v8::Local<v8::Context> context, uint16_t p_port, bool p_wait, String& r_url, String& r_error)
        {
            r_url.clear();
            r_error.clear();

            // 先确认端口现在归本进程用。端口已被别的进程占住时根本不要去叫 Node 开：那样 Node 只会
            // 打一行自己的失败信息然后当没事发生，这个端口上监听的是别人的调试口。
            const int busy = try_debugger_port(p_port);
            if (busy != 0)
            {
                r_error = vformat("127.0.0.1:%d is already in use by another process (%s), the debugger is not started",
                    (int) p_port, String::utf8(uv_strerror(busy)));
                return false;
            }

            v8::HandleScope handle_scope(isolate);
            v8::Context::Scope context_scope(context);
            v8::TryCatch try_catch(isolate);

            // process.getBuiltinModule 是 node 公开的拿内置模块的入口，不要求当前在模块作用域里。
            // 这里只叫 open，不等前端连上来（p_wait 那一步挪到端口核对之后），否则核对要等到前端连上才做得完。
            const String code = String("process.getBuiltinModule('node:inspector').open(") + itos((int) p_port) +
                String(", '127.0.0.1');");

            v8::Local<v8::String> source;
            if (v8::String::NewFromUtf8(isolate, code.utf8().get_data()).ToLocal(&source) == false)
            {
                r_error = vformat("cannot compile the debugger switch for port %d", (int) p_port);
                return false;
            }

            v8::Local<v8::Script> script;
            if (v8::Script::Compile(context, source).ToLocal(&script) == false)
            {
                r_error = vformat("cannot compile the debugger switch for port %d", (int) p_port);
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
                r_error = vformat("node refused to open the debugger port %d: %s", (int) p_port, message.utf8().get_data());
                return false;
            }

            // Node 说它开了，还得端口这一侧认账：这回必须绑不上（说明端口上真有人在监听）。
            // Node 那份 io_ 在绑定失败时也照样建得出来，open() 与 url() 都分不出真假，只有端口骗不了人。
            if (try_debugger_port(p_port) == 0)
            {
                r_error = vformat("node reported the debugger as open, but nothing is listening on 127.0.0.1:%d", (int) p_port);
                return false;
            }

            // 日志里的地址取 Node 自己报的那一份：它才是实际生效的地址（可能带调试目标编号，端口也可能被 Node 换掉）。
            String ws_url;
            if (!run_script_as_string(isolate, context,
                    "process.getBuiltinModule('node:inspector').url() || ''", ws_url) ||
                    ws_url.is_empty())
            {
                r_error = vformat("the debugger on 127.0.0.1:%d did not report its own address", (int) p_port);
                return false;
            }

            if (p_wait)
            {
                // 等到前端连上来才往下走：这是项目设置里 wait_for_debugger 的语义。
                String ignored_result;
                if (!run_script_as_string(isolate, context,
                        "process.getBuiltinModule('node:inspector').waitForDebugger(); ''", ignored_result))
                {
                    r_error = vformat("the debugger on 127.0.0.1:%d did not wait for a client as requested", (int) p_port);
                    return false;
                }
            }

            JSB_LOG(Log, "node: DevTools listens on %s", ws_url.utf8().get_data());
            r_url = ws_url;
            return true;
        }

        bool Node::open_devtools(NodeState* state, v8::Isolate* isolate, v8::Local<v8::Context> context,
            int32_t p_port, bool p_wait, String& r_url, String& r_error)
        {
            r_url.clear();
            r_error.clear();

            if (state == nullptr || state->env == nullptr)
            {
                r_error = "this environment has no Node runtime, there is no debugger to open";
                return false;
            }

            if (p_port > 0)
            {
                return open_devtools_on_port(state, isolate, context, (uint16_t) p_port, p_wait, r_url, r_error);
            }

            if (p_port < 0)
            {
                r_error = vformat("%d is not a debugger port", (int) p_port);
                return false;
            }

            // 端口交给引擎挑。一台机器上同时开着几份引擎（编辑器开着、游戏也开着、CI 上还并行跑）时，
            // 写死的端口一定撞车，所以这里每回问操作系统要一个当下空闲的端口试一次，没成就换一个再来。
            // 上限只是防着端口被这台机器耗干之类的情形一直问下去，每一次尝试都打进日志。
            uint16_t last_candidate = 0;
            for (int attempt = 1; attempt <= AUTO_DEBUGGER_PORT_ATTEMPTS; attempt++)
            {
                uint16_t candidate = 0;
                if (!pick_free_debugger_port(candidate))
                {
                    JSB_LOG(Warning, "node: debugger port attempt %d/%d: the operating system handed out no free port",
                        attempt, AUTO_DEBUGGER_PORT_ATTEMPTS);
                    r_error = "the operating system handed out no free port";
                    continue;
                }

                last_candidate = candidate;
                JSB_LOG(Log, "node: the debugger port was left to the engine, trying 127.0.0.1:%d (attempt %d/%d)",
                    (int) candidate, attempt, AUTO_DEBUGGER_PORT_ATTEMPTS);

                String attempt_error;
                if (open_devtools_on_port(state, isolate, context, candidate, p_wait, r_url, attempt_error))
                {
                    return true;
                }

                JSB_LOG(Warning, "node: debugger port attempt %d/%d on 127.0.0.1:%d did not work: %s",
                    attempt, AUTO_DEBUGGER_PORT_ATTEMPTS, (int) candidate, attempt_error.utf8().get_data());
                r_error = attempt_error;
            }

            r_url.clear();
            r_error = vformat("asked for a free port %d times and none of them could be used (last one 127.0.0.1:%d: %s)",
                AUTO_DEBUGGER_PORT_ATTEMPTS, (int) last_candidate, r_error.utf8().get_data());
            return false;
        }
    }
}

#endif
