# 交接：worker 消息撞上"已回收的 JS 包装对象"会把整个引擎进程打死

## 0. 这份文档给谁看，要它做什么

给接下来改 `GodotJS/` 这个模块的人（也包括下一个 AI 会话）。

任务一句话：**`Environment::_on_worker_message` 里那句 `jsb_check(!obj.IsEmpty())` 会在
"worker 的 JS 包装对象已被回收、但引擎侧表项还在"的时候把进程直接 abort 掉，要改成丢消息 + 报错。**

现象是 affix-world 跑测试时随机整个引擎进程崩掉（约每 8 次跑 1 次），不是测试逻辑写错。
完整排查过程与实测数据都写在这里，接手的人不用重新查一遍。

## 1. 业务场景：为什么跑测试会碰到 worker

affix-world 把地形建块（密度场采样 + 对偶构造网格，单块实测 42ms）搬到了
`JSWorker` 线程上跑（提交 `69682f2`，源码 `src/terrain/terrain-world.ts` 的 `initWorkers`，
worker 入口 `src/terrain/build.worker.ts`）。每建一个 `World` 节点就起 6 个 worker 线程。

它的测试里有几条路径会反复建 `World`：`tests/engine/terrain-real.spec.ts` 一条用例建一台，
一个文件建 13 台，也就是 **78 个 worker 建了拆、拆了建**。worker 在
`World._exit_tree()` 里 `terminate()`，然后主线程上那几个 `JSWorker` JS 对象就没有任何引用了。

这个"高频创建 + 高频丢弃 worker"的用法就是撞车的场合。跑游戏（一局只建一次 World）
几乎碰不到，跑测试几乎必然碰到。

## 2. 现象（先看这个确认是不是同一个问题）

日志最后长这样，**没有任何一条测试用例是红的**：

```
ERROR: [JSWorker][Error]
   at: _on_message (modules/GodotJS/bridge/jsb_worker.cpp:581)
[JSWorker][Debug] worker is not explicitly terminated before garbage collected
ERROR: FATAL: Condition "!(!obj.IsEmpty())" is true.
   at: _on_worker_message (modules/GodotJS/bridge/jsb_environment.cpp:809)
================================================================
handle_crash: Program crashed with signal 4
Engine version: Godot Engine v4.7.2.stable.gh (ed1daf0bf...)
```

然后 `ng test` 那边只多一行 `[cuj-vitest] 引擎进程已退出（退出码 null）` 就没有下文了：
vitest 的宿主在引擎进程退出时**只打印一行，不会把剩下的测试标失败**，所以它会一直等。
表现是 `npm test` 卡住、永远不出现 `Test Files ...` 汇总行。
`affix-world/tools/run-tests.mjs` 要求汇总行必须存在，所以最终判定为失败。

崩掉时用例一条都没红，这一条很重要：**看到"用例失败"先别去改用例。**

### 实测崩溃率（本环境，16 核，真窗口模式）

| 跑法 | 机器状态 | 结果 |
| --- | --- | --- |
| `npm test`（整套 170 文件 / 1972 用例） | 空闲 | 2 次全绿（约 175s） |
| `npm test`（整套） | 另有 Godot 进程在跑 | 约 2 分钟后崩 |
| `terrain-real` 单文件 × 40 次 | **空闲** | **崩 5 次（12.5%）** |
| `terrain-real` 单文件 × 12 次 | 14 个 CPU 满载 | 崩 3 次（25%） |

结论：CPU 被抢只是把概率推高，**空闲机器上也一样崩**，这是竞态不是负载问题。
`terrain-real` 一次建 78 个 worker 命中 12.5%，整套约 190 次"丢弃 worker"的机会，
所以整套跑一次崩掉的概率粗估在四分之一到三分之一之间，与观测（3 次整套崩 1 次）量级吻合。

### 复现命令（超时按"实测 × 1.3"给，别放大）

单文件正常跑完实测 6.8s，所以 `timeout 12`：崩掉的运行会挂住，被 12s 切掉，
这样"卡住"和"正常跑完"能干净地区分开。

```bash
cd /workspace/godot-test/affix-world
npx ng test --watch=false --file-filters=terrain-real   # 先不带 --skip-build 构建一次
for i in $(seq 1 40); do
  timeout 12 npx ng test --watch=false --skip-build --file-filters=terrain-real > /tmp/w_$i.log 2>&1
  grep -q handle_crash /tmp/w_$i.log && echo "第 $i 次崩"
done
```

## 3. 根因：JS 包装对象先空、引擎表项后删，中间那一帧的消息必炸

### 3.1 崩溃点

`bridge/jsb_environment.cpp`（1.3.8 tag 第 809 行 = 与线上二进制日志里的行号逐字对上）：

```cpp
void Environment::_on_worker_message(const v8::Local<v8::Context>& p_context, const Message& p_message)
{
    jsb_check(p_message.get_id());
    ObjectHandleConstPtr handle = object_db_.try_get_object(p_message.get_id());
    if (!handle) { JSB_LOG(Error, "invalid worker"); return; }      // 表项没了 → 好好返回

    const v8::Local<v8::Object> obj = handle->ref_.Get(isolate_).As<v8::Object>();
    jsb_check(!obj.IsEmpty());      // ← 表项还在但 JS 对象已回收：整个进程 abort
    handle = nullptr;
    ...
}
```

`jsb_check` 失败走的是 Godot 的 `ERR_PRINT` + abort，不是抛异常，所以没有任何挽救机会。

**同样的写法还有一处**：`Environment::_on_worker_transfer`（HEAD 约第 713 行，
`jsb_check(!worker.IsEmpty());`）。这条走 `ontransfer`（transfer 列表传 Godot 对象时触发），
affix-world 没用 transfer 所以没炸过，但它是同一个洞，必须一起改。

### 3.2 为什么"表项还在、JS 对象已经空了"

三个事实拼起来：

1. **ObjectDB 里存的是弱引用。** `Environment::bind_pointer` / `bind_godot_object` 里
   `handle->ref_.SetWeak(p_pointer, &object_gc_callback, v8::WeakCallbackType::kInternalFields)`
   （`bridge/jsb_environment.cpp` 约 932 行、1009 行）。JS 对象一旦被 V8 回收，这个 Global 就空了。

2. **回收时先 Reset，删表项要晚一段。** V8 第一段弱回调
   （`bridge/jsb_environment.h` 的 `object_gc_callback`）当场就 `object_handle->ref_.Reset()`，
   然后用 `SetSecondPassCallback` 安排第二段 `object_gc_callback_second_pass` →
   `add_async_call(AsyncCall::TYPE_GC_FREE, ...)` → `free_object()` 才删表项。

3. **第二段什么时候跑，由 V8 定，不由我们的帧顺序定。** V8 对第二段的说明是
   "will be called **some time after** all the initial callbacks are processed"
   （`v8/include/v8-weak-callback-info.h` 里 `SetSecondPassCallback` 的注释）。
   而 `Environment::add_async_call`（`bridge/jsb_environment.cpp`）在同一线程上是
   **不排队、直接执行**的（主环境的 `thread_id_` 就是主线程，见 `weaver/jsb_script_language.cpp`
   里的 `params.thread_id`），所以删表项实际就发生在第二段回调里。
   因此窗口 = 第一段与第二段之间，**长度不在我们手里**。
   （这个说法纠正了本文早期版本里"窗口来自 `Environment::frame()` 里 `exec_async_calls()`
   与 worker 消息的先后顺序"归因：那个函数现在叫 `Environment::update()`，而且重排或多加
   `exec_async_calls()` 都消不掉窗口，不要往这个方向修。）

所以窗口是实打实存在的：**GC 发生 → `ref_` 被第一段回调清空 → 第二段还没跑 → 这期间进来的
worker 消息读到空的 `ref_` → FATAL**。下一段回调才会把表项摘掉，但那时进程已经没了。

`free_object` 里那段注释（"erase from ObjectDB before clearing the ref to avoid exposing a
transient state with an empty `ref_`"）说明作者知道这类瞬时状态，但那挡的是 `free_object`
自己的顺序问题，挡不住 V8 第一段回调先 Reset 这条路。

### 3.3 为什么消息会来自一个正在死的 worker

`Worker::terminate(id)` 只做 `impl->finish()`，**id 要等工作线程自己退出才从 `worker_list_` 里摘掉**
（见 `Worker::terminate` / `Worker::finalizer` / `worker_list_.remove_at`）。
线程收摊时环境正在被拆，这期间在途消息照样能投递到主线程的 `inbox_`。
只要这条消息落在上面那个窗口里，就是 FATAL。

### 3.4 附带：日志里那条 message 为空的 `ERROR: [JSWorker][Error]`

崩溃前总会成批出现（一次测试跑能刷出几十条），形如：

```
ERROR: [JSWorker][Error]
   at: _on_message (modules/GodotJS/bridge/jsb_worker.cpp:581)
```

1.3.8 的 581 行是 worker 线程里调用 `onmessage` 回调外面那圈 `try_catch`。
排查时在 JS 侧把 worker 的 `onmessage` 和主线程的 `onmessage` 都包了 try/catch，**一条都没抓到**，
所以异常不是项目 JS 抛的。

真正来源：worker 线程被终止时走 `isolate->TerminateExecution()`
（`jsb_worker.cpp` 里 "worker is terminating" 那段）。V8 的执行终止异常 **JS 层 try/catch 抓不到**，
在 C++ 层 `has_caught()` 为真但 `Message()` 是空的，于是 `BridgeHelper::get_exception()`
返回空串，日志就成了一条什么都没有的 ERROR。

这条本身不崩，但它有两重害处：把真正的问题埋在一堆空行里；以及让人误以为是业务 JS 抛的异常。

## 4. 要改什么

> 状态：**4.1 已经落地**（`bridge/jsb_environment.cpp` 的两处 `jsb_check` 已换成"丢消息 + Debug 日志"）。
> 4.2 与 4.3 是两个独立症状（空 message 的 ERROR、误报的 Debug 行），尚未处理，可以单独决定做不做。
> 下面 4.1 的示意代码保留原始思路，但里面两处写法编译不过，实际落地写法见该节末尾。

### 4.1 主修：worker 消息路径不许 abort（必做）

**位置**：`Environment::_on_worker_message`、`Environment::_on_worker_transfer`。

**做法**：把 `jsb_check(!obj.IsEmpty())` 换成"表项在但包装对象已回收"的正常返回分支。
仓库里已经有现成的正确写法可以照抄 —— `Environment::try_get_object(T p_key, v8::Local<v8::Object>& r_unwrap)`
（`bridge/jsb_environment.h` 约 482 行）就是先 `ptr->ref_.IsEmpty()` 判断再取。

形状（示意，别照抄缩进）：

```cpp
ObjectHandleConstPtr handle = object_db_.try_get_object(p_message.get_id());
if (!handle) { JSB_LOG(Error, "invalid worker"); return; }

if (jsb_unlikely(handle->ref_.IsEmpty()))
{
    // worker 的 JS 包装对象已被 V8 回收，删表项的异步回调还没跑到。
    // 这条消息的接收方已经不在了，丢掉即可：worker 侧本来也不该再给死掉的 owner 发消息。
    handle = nullptr;
    JSB_LOG(Debug, "the JS object of worker %d is already collected, the message is dropped",
        p_message.get_id());
    return;
}
const v8::Local<v8::Object> obj = handle->ref_.Get(isolate_).As<v8::Object>();
handle = nullptr;
```

**两条必须注意**（不然会引入新 bug）：

- `handle = nullptr;` 不是可有可无的。`ObjectHandleConstPtr` 是个带读写锁的 scoped 句柄，
  解引用完就要放锁，后面的代码不能持锁跨 `callback->Call()`。上面 `return` 前也要放锁。
- 日志里那个 id 只能打主环境侧的对象 id，且不能写 `(int) p_message.get_id()`
  （`NativeObjectID` 是 `internal::Index64`，只有 `explicit operator bool`）；直接把它当 `%d`
  的参数传进去即可，`jsb::internal::format` 里有 `TFormat<Index64>` 专责转换。
  `Message` 本身不带 worker id，想打 worker id 得先给 `bridge/jsb_message.h` 的 `Message` 加字段。
- 等级定在 `Debug` 而不是 `Error`：这条状态是应用丢掉 `JSWorker` 引用后的正常结果（引擎自己在
  `Worker::finalizer` 里也会把那个 worker 关掉，只是时机不确定），且 affix-world 一次测试能刷出几十条。
  `JSB_MIN_LOG_LEVEL` 在发布构建是 `Warning`，所以 `Debug` 行在发布构建里被 `if constexpr` 整条去掉。

**验收**：`terrain-real` 循环 40 次 0 崩；日志里最多出现新的 "message dropped"，不再出现 FATAL。

### 4.2 配套一：让 worker 终止期的异常不再打空消息（建议一起做）

`impl/v8/jsb_v8_catch.h` 的 `impl::TryCatch` 只暴露了 `has_caught()` 和 `get_message()`。
加一个 `bool has_terminated() const { return try_catch_.HasTerminated(); }`
（**方法名是 `HasTerminated()`**，`v8/include/v8-exception.h`；`impl/web/jsb_web_catch.h` 那份补一个返回 false 的桩），
然后在 worker 调回调的那几处 catch（1.3.8 的 `jsb_worker.cpp:581` 的同类位置）先判终止：

```cpp
if (try_catch.has_caught())
{
    if (try_catch.has_terminated())
        JSB_WORKER_LOG(Info, "worker is terminating, the in-flight message callback was aborted");
    else
        JSB_WORKER_LOG(Error, "%s", BridgeHelper::get_exception(try_catch));
}
```

更划算的位置是 `BridgeHelper::get_exception`（`bridge/jsb_bridge_helper.cpp:68`）自己兜底：
全仓约 20 处 `JSB_LOG(..., "%s", BridgeHelper::get_exception(...))` 都会吐空串，在那里统一给文案更省事。

**验收**：跑上面那个复现循环，不再出现 message 为空的 `ERROR: [JSWorker][Error]`。

### 4.3 配套二：`Worker::finalizer` 那条 Debug 是误报（建议一起做）

`Worker::finalizer`（1.3.8 的 `jsb_worker.cpp:1122`）打
`worker is not explicitly terminated before garbage collected`，判据是 `Worker::is_valid(id_)`。
但 `Worker::terminate(id)` 只 `impl->finish()`，id 要等线程退出才摘，所以
**就算应用老老实实调了 `terminate()`，这条照样打**，把排查引到"应用没关 worker"上去。

affix-world 已实测：`World._exit_tree()` 里对全部 6 个 worker 都调了 `terminate()`（加探针验证过确实执行），
一次 `terrain-real` 仍然刷出 72 条这条 Debug。

改法：给 `WorkerImpl`（或 `Worker`）加一个 `terminated_` 标志，`terminate()` 里置位，
finalizer 里用它判断是否显式关过；或者让 `terminate()` 同步把 id 从 `worker_list_` 摘掉
（**注意**：那样要一并处理在途消息，见 4.1，两件事有依赖，别只动 `terminate`）。

**验收**：应用显式 `terminate()` 之后不再出现这条 Debug。

### 4.4 建议加的回归用例

GodotJS 自带的 worker 用例在 `tests/project/tests/worker/test-worker.ts`（配套 `test.worker.ts`），
跑法见第 5 节。建议加一条**修复前必红、修复后必绿**的用例，形状：

1. 主线程 `new JSWorker(...)`，发一条消息让 worker 回一条长消息（或几轮往返，制造在途消息）；
2. 主线程丢掉对该 `JSWorker` 的所有引用（不放进任何数组/字段），触发 GC 回收它
   （GodotJS 侧有没有暴露强制 GC 就用，没有就循环分配大对象把 young gen 挤爆）；
3. **不要 `terminate()`**，让 worker 继续活着再发一条消息 —— 这条消息就是"owner 已回收"的消息；
4. 等几帧。用例成功的判据是**进程还活着**并且打出一条可识别的日志（例如 `message dropped`）。
   改之前这一步直接 crash，整个 test project 挂掉。

## 5. 改完怎么验

### 5.1 源码位置与构建

`/workspace/godot-test/GodotJS` 是模块源码（独立 git 仓库，当前 `jsb_version.h` = 1.4.4），
已经通过软链接挂进两份引擎源码树：

```
/workspace/godot-test/godot-4.7.2/modules/GodotJS -> /workspace/godot-test/GodotJS
/workspace/godot-test/godot-4.6/modules/GodotJS   -> /workspace/godot-test/GodotJS
```

V8 预编译库在 `GodotJS/v8/linux.x86_64.release`，不用另外编 V8。

```bash
cd /workspace/godot-test/godot-4.7.2
# 日常改代码验证（增量）：产物 bin/godot.linuxbsd.editor.x86_64
# 全量编很久，放后台写日志再轮询，不要在前台挂满超时
nohup scons -j14 platform=linuxbsd target=editor jsb_native_esm=yes > /tmp/scons.log 2>&1 &
tail -3 /tmp/scons.log
# 要跑 GodotJS 自己的 C++ 单测再加 tests=true，然后用 ./bin/godot.linuxbsd.editor.x86_64 --test
```

`jsb_native_esm=yes` 不能省：release 包是按这个开的，而 affix-world / control-ui-js 的构建产物
全是 `.mjs`，关掉它模块解析行为不一样（`GodotJS/config.py` 里默认值仍是 `no`）。
SCons 全量编很久，放后台把日志写文件再轮询，别在前台挂满超时。

### 5.2 GodotJS 自带的测试

```bash
cd /workspace/godot-test/GodotJS
pnpm test                 # 跑 runtime matrix（会自己编 host）
pnpm run test:skip-builds # 已经有 tests/bin/godot-host-{v8,qjs} 时跳过重编
```

worker 相关：`tests/project/tests/worker/test-worker.ts`、`test.worker.ts`；
测试脚本 `scripts/test/run-runtime-matrix.mts` 靠 `GODOTJS_TEST_PROJECT_COMPLETED` /
`GODOTJS_TEST_PROJECT_FAILED:` 两个哨兵判成败，另外会把
`Uncaught Error:`、`[jsb][Error] exception thrown in function:` 当失败信号。
**加日志时别撞上这两个 pattern。**

### 5.3 affix-world 侧验收（真正的使用场景）

两套入口认的环境变量不一样，别搞混（都**不要覆盖 `affix-world/bin/` 里那份**，那是线上基准，见第 6 节）：

| 入口 | 认哪个 | 解析代码 |
| --- | --- | --- |
| `ng test` / `ng build`（vitest 走的这条） | **`angular.json` 里的 `engine.godotBin`**；它写了值就顶掉 `GODOT_BIN`，没写才轮到环境变量 | `node_modules/godot-angular/builder/shared/godot-bin.mjs` 的 `resolveGodotBin`（`explicit || process.env.GODOT_BIN`） |
| `affix-world/tools/*.mjs`（门禁、截图等） | `AFFIX_GODOT_BIN` | `affix-world/tools/lib/godot-bin.mjs` 的 `godotBin` |

**坑：`affix-world/angular.json` 的 test target 写了 `"godotBin": "bin"`，所以 `export GODOT_BIN=...` 对 `ng test` 完全不生效**（命令行 `--engine.godotBin=` / `--engine='{...}'` 也会被 Angular CLI 拒：`Unknown argument`）。临时把测试指到自编构建，只有一条路：把 `angular.json` 里的 `engine.godotBin` 改成绝对路径，跑完立即还原并校 md5。无论怎么改，**先看测试日志开头的引擎横幅确认跑的是哪份**：自编构建是 `Godot Engine v4.7.2.stable.custom_build`，release 包是 `...stable.gh`。

```bash
cd /workspace/godot-test/affix-world
# 只影响 tools/*.mjs（门禁、截图）；ng test 不看它，见上面的坑
export AFFIX_GODOT_BIN=/workspace/godot-test/godot-4.7.2/bin/godot.linuxbsd.editor.x86_64
# 单文件回归，正常 6.8s，超时给 12s（实测 ×1.3）
timeout 12 npx ng test --watch=false --skip-build --file-filters=terrain-real
# 整套，实测约 175s，超时给 240s
timeout 240 npm test
```

通过标准：`terrain-real` 连跑 40 次 0 次 `handle_crash`；整套 `npm test` 连跑 3 次都出汇总行。
`angular.json` 改回去之后，下一次跑的又是工程 `bin/` 里那份基准引擎，不需要额外"取消变量"。

## 6. 版本与发布约束（很容易踩）

- 线上工程跑的引擎是 **wszgrcy/GodotJS 1.3.8 release**（Godot 4.7.2 + V8 12.6），
  认的是 md5 不是版本号：`affix-world/bin/linux-v8/godot.linuxbsd.editor.x86_64`
  = `77117cac35e7ab534f9feb0451605d79`。`--version` 只报 Godot 内核版本，看不出 GodotJS 版次。
- 本文所有行号都用 `git show 1.3.8:...` 逐行核对过，与线上二进制日志里的文件/行号**完全一致**；
  HEAD(1.4.4) 只是行号偏移几行，代码是同一份，改 HEAD 就能覆盖。
- 本地源码树 1.4.4 与线上 1.3.8 版次不同：改完要出正式 release，或者明确换版，
  不能只改源码就宣布"修好了"。换掉 `bin/` 里的二进制时，**`icudtl.dat` 要一并放**（缺了
  `Intl.*` 会抛 `Icu error`，`toLocaleDateString` 直接终止进程），并且要同步更新
  `.pi/SYSTEM.md` 里那份 md5 清单，Windows 侧 `control-ui-js/bin/windows-v8/` 也要跟上。
- 工程只认自己 `bin/` 里那份引擎，别拿别的构建下结论（不同构建对同一份脚本可能给出不同节点类型）。

## 7. 已经排除的嫌疑（别重查）

| 嫌疑 | 排除依据 |
| --- | --- |
| "测试是不是并行跑的" | `node_modules/godot-angular/builder/vitest/node/plugin.mjs` 写死 `maxWorkers = 1` / `isolate = false`，只 `spawn` 一个引擎进程，WebSocket 端口固定 18781，同目录不可能同时跑两个 `ng test`。一个 `npm test` 内部完全串行。 |
| "别的进程抢 CPU 才崩" | 空闲机器上 `terrain-real` 跑 40 次崩 5 次。抢核只放大概率。 |
| "是项目 worker 的 JS 抛异常" | 在 `src/terrain/build.worker.ts` 的 `onmessage` 外层和 `terrain-world.ts` 的 `onWorkerMessage` 都加了 try/catch，一条都没抓到（异常来自 V8 执行终止，JS 层抓不到）。 |
| "`_exit_tree` 没调到，worker 没关" | 加探针实测 `_exit_tree` 每个 World 都走，`terminate()` 对 6 个 worker 都调了。仍然刷 Debug 行 → Debug 行本身是误报（见 4.3）。 |
| "空 message 的 ERROR 是序列化失败" | 那些分支（`failed to parse message header/value`）都有自己的文字。空串来自 `get_exception` 拿不到 Message（见 4.2）。 |

## 8. 应用侧可以并行做的缓解（不等引擎发版）

引擎改动要走 release，期间可以让 affix-world 少撞这个窗口：

1. `World._exit_tree()` 里 `terminate()` 之后，把 `this.workers` 里的引用**多留几帧**再清空
   （例如存进一个模块级数组，下一次 `_process` 再丢），让 JS 包装对象活过在途消息；
2. 或者让测试共用一个常驻 worker 池，不要每台 World 建拆 6 个线程。

这两条只降概率，不解决根因，做完仍然要合第 4 节的改动。

## 9. 相关文件速查

| 内容 | 位置 |
| --- | --- |
| 崩溃点（worker → 主线程消息） | `bridge/jsb_environment.cpp` → `Environment::_on_worker_message`（1.3.8:799，`jsb_check` 在 809） |
| 同一个洞（transfer） | `bridge/jsb_environment.cpp` → `Environment::_on_worker_transfer`（HEAD:713 附近） |
| 正确写法参考 | `bridge/jsb_environment.h` → `Environment::try_get_object(key, r_unwrap)`（先 `ref_.IsEmpty()`） |
| 弱引用与两段式 GC 回调 | `bridge/jsb_environment.cpp` → `bind_pointer` / `bind_godot_object` 的 `ref_.SetWeak(...)`；`bridge/jsb_environment.h` → `object_gc_callback` / `object_gc_callback_second_pass` |
| 表项删除时机 | `bridge/jsb_environment.cpp` → `free_object`、`exec_async_calls` 的 `case AsyncCall::TYPE_GC_FREE` |
| 一帧内的先后顺序 | `bridge/jsb_environment.cpp` → `Environment::frame()`（`exec_async_calls` → worker 消息 → `exec_async_calls`） |
| worker 终止与 finalizer | `bridge/jsb_worker.cpp` → `Worker::terminate`、`Worker::finalizer`、`Worker::is_valid` |
| 空 message 的异常日志 | `bridge/jsb_worker.cpp` → worker 侧 `_on_message` 的 `try_catch`（1.3.8:581）；`impl/v8/jsb_v8_catch.h` → `impl::TryCatch` |
| GodotJS worker 测试 | `tests/project/tests/worker/test-worker.ts`、`test.worker.ts`；跑法 `pnpm test` |
| 触发场景（应用侧） | `affix-world/src/terrain/terrain-world.ts` → `initWorkers` / `_exit_tree`；`affix-world/src/terrain/build.worker.ts`；`affix-world/tests/engine/terrain-real.spec.ts` |
