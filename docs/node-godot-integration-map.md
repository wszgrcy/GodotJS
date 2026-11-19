# GodotJS 里 Node.js 与 Godot 的全部接点

本文只干一件事：把「Node.js 到底在哪些地方接进了 Godot 引擎」逐个列出来，每条都给出
**位置（文件:行）**、**做什么**、**什么时候跑**、**坏了会怎样**，方便改代码前先定位影响面。

- 代码基准：`GodotJS/` 当前分支 `v8.15-native-esm`，HEAD = `6fbe299`
  （"调试桥的预编译库在 macOS x86_64 与 iOS 上一直没被链进来"）。
  模块目录是通过符号链接 `godot-4.7.2/modules/GodotJS` → `/workspace/godot-test/GodotJS` 挂在引擎源码树里的，
  引擎侧调用点都按这个布局给（例如 `godot-4.7.2/main/main.cpp:5108`）。
- 关键前置事实：这个分支**没有独立 V8 后端**（去掉它的是提交 `7aa30eb`）。V8 引擎、ICU 语言数据、
  libuv 事件循环、内置模块全部来自 Node 的编译产物（SCsub 称它 "Node 包"）。
  编译器如果漏配 `-DJSB_WITH_NODE=1`，直接编译期报错（`impl/v8/jsb_v8_global_init.h:9`、`:10`）。
- 本文全部行号都用脚本逐条对过工作区当前文件（425 条全命中），核对方式见第 0 节标题行里的命令。

其它文档现状：`docs/` 下只有一张交接稿 `HANDOFF-WORKER-MESSAGE-RACE.md`（未纳入版本库，内容描述的是
已被删除的自定义 Worker 实现），`README.md`、`CONTRIBUTING.md` 一次都没提 Node 包怎么准备。
也就是说 **本文是这套接点的第一份成文说明**。

---

## 0. 数字总表

| # | 维度 | 数量 | 是什么 | 怎么核对（在 `GodotJS/` 目录下执行） |
|---|---|---|---|---|
| 1 | Node 版本 | 1 | 写死的 Node 版本 `26.13.1`（`SCsub:134`），Node 包目录名必须与它一致 | `grep -n 'node_version = ' SCsub` |
| 2 | `JSB_WITH_NODE` 条件编译处 | 15 | 代码里所有「有 Node 才编译」的分支 | `grep -rnE "^[[:space:]]*#[[:space:]]*(if\|elif).*JSB_WITH_NODE" --include=*.cpp --include=*.h bridge compat impl internal tests weaver weaver-editor jsb.config.h \| wc -l` |
| 3 | `JSB_WITH_V8` 条件编译处 | 26 | 「用 V8 而不是浏览器 JS 运行时」的分支；其中 10 处是和 `JSB_NATIVE_ESM` 一起写的组合判断（两个数里都算了一次） | `grep -rnE "^[[:space:]]*#[[:space:]]*(if\|elif).*JSB_WITH_V8" --include=*.cpp --include=*.h bridge compat impl internal tests weaver weaver-editor jsb.config.h \| wc -l` |
| 4 | `node::` C++ API 使用 | 36 行 / 20 个不同名字 | 全部集中在 `impl/node/jsb_node.cpp`、`.h`，是模块唯一直接调用 Node C++ 接口的地方 | `grep -rn "node::" --include=*.cpp --include=*.h impl internal bridge weaver weaver-editor \| wc -l` |
| 5 | `uv_*` libuv 符号 | 11 行 / 5 个符号 | `uv_loop_t`、`uv_default_loop`、`uv_loop_init`、`uv_loop_close`、`uv_run` | `grep -rhoE "uv_[a-z_]+" --include=*.cpp --include=*.h impl internal bridge weaver weaver-editor \| sort \| uniq -c` |
| 6 | `impl::Node::` 调用点 | 8 处（另有同命名空间内的 2 处） | Node 包装层的对外入口被谁调用：`bridge/jsb_environment.cpp` ×7、`bridge/jsb_node_module_resolver.cpp` ×1。`impl/v8/jsb_v8_global_init.h:21`、`:28` 那两处写在 `impl` 命名空间里，所以是 `Node::initialize()` / `Node::platform()` 没有前缀 | `grep -rn "impl::Node::" --include=*.cpp --include=*.h bridge internal weaver weaver-editor \| wc -l` |
| 7 | 直接读写 Node 的源文件 | 6 个 | `impl/node/jsb_node.h`、`impl/node/jsb_node.cpp`、`bridge/jsb_environment.h`、`bridge/jsb_environment.cpp`、`bridge/jsb_node_module_resolver.cpp`、`impl/v8/jsb_v8_global_init.h`。改 Node 交互只需要看这 6 个文件 | `grep -rl "JSB_WITH_NODE\|impl::Node::\|node/env.h" --include=*.cpp --include=*.h bridge impl internal weaver weaver-editor` |
| 8 | Node 内置模块白名单 | 44 项 | `bridge/jsb_node_module_resolver.cpp:23` 的 `kBuiltins` 数组：允许 `require("fs")` 这类裸名字命中 Node 的内置模块 | `sed -n '/kBuiltins\[\]/,/};/p' bridge/jsb_node_module_resolver.cpp \| grep -oE '"[a-z_0-9]+"' \| wc -l` |
| 9 | 业务代码显式用到的 `node:` 模块 | 6 个 | `node:fs`、`node:path`、`node:http`、`node:url`、`node:child_process`、`node:worker_threads`（只在测试脚本和构建脚本里） | `grep -rhoE "['\"]node:[a-z_]+" --include=*.ts --include=*.mts --include=*.js --include=*.mjs --exclude-dir=node_modules --exclude-dir=node --exclude-dir=out . \| sort -u` |
| 10 | 新增设置 | 12 条项目级 + 8 条编辑器 | `internal/jsb_settings.cpp`：12 条 `kRt*`（8 条运行期 + 4 条导出期，都用 `_GLOBAL_DEF`），8 条 `kEd*`（用 `_EDITOR_DEF`）；调试器端口在两边各一份（运行期 9229 / 编辑器 9230） | `grep -c "static constexpr char kRt" internal/jsb_settings.cpp`；`grep -c "static constexpr char kEd" internal/jsb_settings.cpp` |
| 11 | 平台差异开关 | 3 组 | `JSB_WITH_NODE`（桌面/移动）、`JSB_WITH_WEB`（浏览器导出）、`JSB_WITH_LWS`（调试桥，跟着 Node 包是否存在走） | `grep -n "JSB_WITH_NODE\|JSB_WITH_WEB\|JSB_WITH_LWS" SCsub` |
| 12 | Node 包内 C++ 单测 | 7 个文件 / 54 个 TEST_CASE | `tests/jsb/`：`test_jsb_esm_runtime.h` 24、`test_jsb_script_class_name.h` 13、`test_jsb_any_runtime.h` 14、`test_jsb_sarray.h` 3。这些用例拿到的 Environment 就是真的 Node 环境 | `for f in tests/jsb/*.h; do printf "%s %s\n" "$f" "$(grep -c TEST_CASE $f)"; done` |
| 13 | 集成测试脚本 | 22 个（`.ts`/`.js`） | `tests/project/tests/**`，由 `scripts/test/run-runtime-matrix.mts` 驱动，断言靠输出里的 sentinel 字符串 | `find tests/project/tests -name "*.ts" -o -name "*.js" \| grep -v node_modules \| wc -l` |
| 14 | CI 运行期验收 | 3 个平台的编译 job | CI 只在 linux / macos / windows 三个 job 里跑 `[jsb]*` 单测（linux 跑两遍：普通构建 + ASan 构建） | `grep -rn "test-case=\"\[jsb\]\*\"" .github/workflows/*.yml` |
| 15 | 运行时矩阵 | 2 种 | `.github/workflows/test_runtime_matrix.yml:14` = `[host-v8, web-browser]`，都由 `scripts/test/run-runtime-matrix.mts` 执行 | `grep -n "runtime:" .github/workflows/test_runtime_matrix.yml` |

---

## 1. 构建期：Node 怎么被塞进引擎

这一层的产物只有两样：**编译参数**（宏、头文件路径、C++ 标准）和**链接参数**。
所有代码集中在 `SCsub` 的 Node 段落（`SCsub:132-524`、`:761-790`）。

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `SCsub:134` `node_version = "26.13.1"` | 唯一的 Node 版本真值；目录名按 `node/<平台>.<架构>.release` 拼 | scons 解析 SCsub 时 | 版本号与磁盘上的包不一致 → `link.txt` 找不到，构建中止 |
| `config.py:19` `jsb_node_dir` | 让用户用 scons 参数指定 Node 包位置 | 同上 | — |
| `SCsub:221` `find_node_bundle()`，`:223` 读参数，`:224` 环境变量 `GODOTJS_NODE_DIR` | 查找顺序：scons 参数 → 环境变量 → 模块内 `node/` 目录 | 同上 | 三处都没指到 → 走下载分支 |
| `SCsub:242` `read_node_bundle()` | 解析 `lib/Link/**/link.txt`（链接闭包）与 `lib/Link/config.gypi`（V8 特性开关） | 同上 | `link.txt` 缺行 → `SCsub:300` 的 `check(not missing ...)` 报 "link.txt names libs absent from lib/" |
| `SCsub:140` `node_skip_libs_default` | 跳过 4 个库：Godot 自己已经链了 `zlib`/`zstd`（还列了 `icu`、`v8_zstd`），重复链会 duplicate symbol | 同上 | 改错这里 → 链接期大量重复定义，或者 Node 少库变成运行时崩溃 |
| `SCsub:256` `GODOTJS_NODE_SKIP_LIBS` | 上面那份跳过表的命令行出口 | 同上 | — |
| `SCsub:302` 读 `config.gypi`、`:309` 查 `node_v8_feature_macros`（表在 `:144`） | 把 Node 编译 V8 时的 10 个开关（`v8_enable_sandbox` 等）翻译成模块自己的 C++ 宏（`JSB_V8_SANDBOX` 等）。漏了会静默 ABI 不匹配 | 同上 | 宏没对上 → V8 头文件里的结构体布局与库内实现不一致，表现是莫名其妙的崩溃 |
| `SCsub:165` `node_archive_localizations` + `:178` `localize_archive_symbols()` + `:290` 使用点 | 把静态库里没加下划线前缀的 `dl*` 符号改名（当前只有 `libffi.a`，产物改名成 `.fixed`），避开与 Godot 冲突 | 同上 | 符号冲突 → 链接期重复定义 |
| `SCsub:319` `download_node_bundle()`，`:331` 包名、`:332` URL、`:347` `tar --zstd` 解压 | 包不在 `node/` 里就下载。包名 `node_<版本>_<平台>.<架构>.tar.zst`，从 `deps_url`（`:44` = `github.com/wszgrcy/GodotJS-Dependencies/releases`）的 `download/node-<版本>/` 取。下载前会先在本地目录找现成的包：`GODOTJS_DEPS_DIR`，或者与仓库同级的 `GodotJS-Dependencies/dist`（`:48`-`:56`、`:66`） | 本地首次构建、CI | 没有外网 / 没有 zstd / 平台不在发布清单里 → 构建中止 |
| `SCsub:362`、`:365`、`:371` | 检测并拒绝已经废弃的参数（`jsb_use_node` 之类），给出「该怎么改」的报错文案 | 同上 | — |
| `SCsub:477` `lws_support = validate_library_support(lws_prebuilt_libs) if node_link_plan is not None else None`（清单在 `:75`-`:90`，`:474` 先问本平台有没有） | **调试桥（libwebsockets）能不能用，先取决于有没有 Node 包**；本平台没命中清单就直接算 None，命中了但库文件不在磁盘上则构建中止（`:794`） | 同上 | 平台目录名/分隔符对不上时只让 `JSB_WITH_LWS` 静默变成 0（`:74` 的注释写得很明白：引擎照编，调试桥没了）。`6fbe299` 修的就是 macOS x86_64 与 iOS 名单写错导致的一直没链进来 |
| `SCsub:481`/`:485`/`:490`/`:499`/`:504` | 生成 `jsb.gen.h` 的开关：`JSB_WITH_V8`、`JSB_WITH_NODE`、`JSB_WITH_WEB`、`JSB_WITH_LWS`、`JSB_NATIVE_ESM`（非 web 平台强制 1） | 同上 | 宏漏配 → 编译期 `#error`（`impl/v8/jsb_v8_global_init.h:10`）或者运行期功能整块消失 |
| `SCsub:521`、`:522` | scons 启动信息里打印用的 JS 运行时与 websocket 库 | 同上 | — |
| `SCsub:761` `use_cxx20_for_v8_headers()` + `:772` `-std=gnu++20` | 只在链接了 Node 包时把本模块的 C++ 标准提到 20（Godot 本体仍是 17）。原因是 Node 自带的 V8 头文件对 C++17 直接 `#error` | 同上 | 不加 → 编 V8 头文件时报 `#error` |
| `SCsub:775`-`:786` | 加入 `node/include`、`node/include/node`；把 `config.gypi` 的宏塞进 `CPPDEFINES`（`:783`）；源码集只加 `impl/v8/*.cpp`（`:784`）和 `impl/node/*.cpp`（`:785`）并额外定义 `JSB_WITH_NODE=1`（`:786`） | 同上 | `impl/node/*.cpp` 漏加 → 链接期找不到 `jsb::impl::Node::` 符号 |
| `SCsub:387` `node_link_flags()`（MSVC `/WHOLEARCHIVE` `:397`、macOS `-Wl,-force_load` `:401`、GNU `-Wl,--whole-archive` `:405`）+ `:414` `append_to_link_command` + `:790` 调用 | 按 `link.txt` 原样回灌链接参数，并且**整包**塞进去。理由写在 `link.txt` 的性质上：Node 的内置模块靠静态库里的自注册初始化器，普通链接会把没被直接引用的目标文件丢掉，变成"模块找不到"或启动即崩 | 链接阶段 | 不加 whole-archive → `--help` 都能跑，但 `require("node:fs")` 之类当场炸 |
| `SCsub:822` `check(os.path.exists("scripts/out"))` | 要求前端产物已生成（TS 打包结果） | 同上 | 没跑 `pnpm build` 就编引擎 → 明确报错，而不是后面某个 `.js` 加载失败 |
| `SCsub:824`-`:843` `generate_code()` | 把前端产物内嵌进引擎：运行期只内嵌 `scripts/out/jsb.runtime.bundle.js`，编辑器构建再追加 `jsb.editor.bundle.js`、各份 `.d.ts`/`.js.map`，以及给新项目铺的 `package.json`/`tsconfig.json`/`.gdignore` 模板 | 同上 | preset 生成失败 → 引擎里没有 runtime bundle，脚本一行都跑不了 |
| `SCsub:846`、`:853`、`:857`、`:859`、`:865` | `register_types.cpp` + `jsb_project_preset.gen.cpp` 是公共源文件（`:846`）；`tests=yes` 时编入 `tests/jsb_tests.cpp` 并定义 `TESTS_ENABLED`（`:853`）；`env.editor_build` 时才编 `weaver-editor/*.cpp`（`:857`、`:859`）；最后 `generate_jsb_gen_header()` 落地 `jsb.gen.h`（`:865`，函数体在 `:481`-`:522`） | 同上 | 编辑器源码集漏掉 → 没有插件、没有代码生成 |
| `SCsub:496` | `JSB_WITH_EDITOR_UTILITY_FUNCS`：非 web 且 editor build 才开，注释直接写着 "Enables 'jsb.editor'" | 同上 | 关了 JS 侧拿不到 `jsb.editor.*` |
| `jsb.gen.h:13`/`:18`/`:24`/`:32`/`:37`、`jsb.config.h:20`/`:25`/`:71`/`:114`/`:118`/`:124`/`:145`/`:149` | 最终落到头文件里的开关清单：`JSB_WITH_V8`、`JSB_WITH_NODE`、`JSB_WITH_WEB`、`JSB_WITH_LWS`、`JSB_NATIVE_ESM`、`JSB_WITH_ESSENTIALS`、`JSB_WITH_DEBUGGER`、`JSB_SUPPORT_ASYNC_MODULE_LOADER`、`JSB_THREADING`、`JSB_V8_CPPGC`、`JSB_V8_JITLESS`、`.worker.js`/`.test.js` 不进资源系统的开关 | 编译期常量 | — |

---

## 2. 运行期启动与关闭：Node 环境的生死

调用链（按执行顺序）：

```
Godot 启动
 └─ jsb_initialize_module()                        register_types.cpp:34
     └─ impl::GlobalInitialize::init()            impl/v8/jsb_v8_global_init.h:21
         └─ Node::initialize()                    impl/node/jsb_node.cpp:107
             ├─ node::InitializeOncePerProcess()  impl/node/jsb_node.cpp:129
             ├─ MultiIsolatePlatform::Create()    impl/node/jsb_node.cpp:147
             └─ v8::V8::InitializePlatform()      impl/node/jsb_node.cpp:156
 └─ ScriptServer::init_languages() → GodotJSScriptLanguage::init()   weaver/jsb_script_language.cpp:79
     └─ new Environment(...)                      bridge/jsb_environment.cpp:266
         ├─ Node::create_main_isolate()           impl/node/jsb_node.cpp:175
         ├─ Node::create_context()                impl/node/jsb_node.cpp:194
         ├─ Node::start_main()                    impl/node/jsb_node.cpp:199
         └─ Environment::init()                   bridge/jsb_environment.cpp:495
Godot 退出
 └─ jsb_uninitialize_module()                     register_types.cpp:52
     └─ GodotJSScriptLanguage::finish()           weaver/jsb_script_language.cpp:110
         └─ Environment::dispose()                bridge/jsb_environment.cpp:540
             └─ Node::stop_main()                 impl/node/jsb_node.cpp:266
```

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `register_types.cpp:28`、`:30`、`:31`、`:34`、`:37`、`:38`、`:52` | SERVERS 初始化阶段：`:28` 注册 `GodotJSScript`（`:30`/`:31` 是编辑器侧的进度反馈与代码生成辅助类）→ `:34` 做 V8 全局初始化 → `:37`/`:38` 创建并注册脚本语言；`:52` 是关闭入口 | 引擎启动/关闭 | 顺序错了就是"V8 还没初始化就建 isolate"这种断言 |
| `impl/v8/jsb_v8_global_init.h:9`/`:10` | 编译期护栏：没定义 `JSB_WITH_NODE` 直接 `#error`，并把原因写在报错里（platform/ICU/`V8::Initialize` 都归 Node 所有） | 编译期 | — |
| `impl/v8/jsb_v8_global_init.h:21`、`:28` | 运行期把 `Node::initialize()` 与 `Node::platform()` 当成自己的实现；`:16` 的注释说明"ICU 编在 Node 里，运行时不需要 icudtl.dat" | 启动 | `Node::initialize()` 失败时 release 构建只留一条错误日志（见第 13 节第 1 条） |
| `impl/node/jsb_node.cpp:107`、`:119`、`:124`、`:127`、`:129` | `node::InitializeOncePerProcess`：关掉 stdio 初始化（`kNoStdioInitialization`）、关掉 `NODE_OPTIONS` 环境变量注入（`kDisableNodeOptionsEnv`），只用 `kDefaultFlags` | 进程内仅一次 | Node 全局初始化没做 → 后面 `NewIsolate`/`CreateEnvironment` 全崩 |
| `impl/node/jsb_node.cpp:144`、`:147` | 按 CPU 核数创建 `node::MultiIsolatePlatform`（libuv 线程池 + V8 platform） | 同上 | 线程数取不到时兜底 1 |
| `impl/node/jsb_node.cpp:156`、`:160`、`:164`、`:166`、`:170` | 把 platform 交给 V8；打印 `NODE_VERSION`；对外暴露 `platform()`、`main_loop()`（`:172` = `uv_default_loop()`） | 同上 | `platform()` 内部是 `jsb_ensure(g_platform)`（`:166`），release 下失败只返回空指针继续跑 |
| `bridge/jsb_environment.cpp:266`、`:285`、`:291`、`:296` | 构造函数：主环境用 `Node::create_main_isolate()`；Shadow 环境（编辑器工具脚本等）用 `Node::attach()`，只登记 isolate 不建 `node::Environment` | 创建环境时 | Shadow 走错分支就会去建第二个 `node::Environment`（Node 不支持） |
| `bridge/jsb_environment.cpp:302`、`:330`、`:340`、`:346`、`:347` | 主环境：`Node::start_main()` 之后**重新**装一次 Promise 拒绝回调 | 同上 | 回调被 Node 引导流程顶掉 → 未处理的 Promise 拒绝变成进程级终止 |
| `bridge/jsb_environment.cpp:354` | 在 globalThis 上装自己的 `require`（实现在 `bridge/jsb_builtins.cpp:59`），覆盖 Node 放的那一份 | 同上 | 用 Node 的全局 `require` 会绕过 GodotJS 的解析器，`res://` 路径直接找不到模块 |
| `impl/node/jsb_node.cpp:175`、`:179`、`:181` | 建 isolate：ArrayBufferAllocator 由 Node 给，isolate 挂在 `uv_default_loop()` 上 | 同上 | — |
| `impl/node/jsb_node.cpp:194`、`:199`、`:203`、`:223`-`:228`、`:233`、`:243`、`:248` | `start_main()`：`CreateIsolateData` → `CreateEnvironment`（关掉 ESM 加载器 `kNoRegisterESMLoader`、关掉全局搜索路径 `kNoGlobalSearchPaths`、不建 inspector、只跟踪非 stdio 的 fd）→ `LoadEnvironment(main_eval = undefined)` → 把 Node 原生 `require` 存进 `node_state->require` | 同上 | `kNoRegisterESMLoader` 是刻意的：ESM 由 GodotJS 自己的解析器接管，避免 Node 去磁盘上找 `node_modules` |
| `impl/node/jsb_node.cpp:259` | 装全局未捕获异常处理器（见第 6 节） | 同上 | 不装 → 任何未接住的 JS 异常直接终止引擎进程 |
| `bridge/jsb_environment.cpp:540`、`:546`、`:554`；`impl/node/jsb_node.cpp:266`、`:279`、`:281`、`:288` | 关闭：`Node::stop_main()` 用 `node::Stop(kDoNotTerminateIsolate)` 跑完 JS 侧退出钩子，再 `FreeEnvironment`、`FreeIsolateData` | 引擎退出 | 退出钩子里访问已被 Godot 释放的单例 → 关闭阶段崩溃 |
| `bridge/jsb_environment.cpp:484`、`:486`；`impl/node/jsb_node.cpp:317`、`:323` | Shadow 环境析构走 `Node::dispose_isolate()`（从 platform 注销 isolate） | 关编辑器 | 漏注销 → V8 断言"isolate 没登记" |
| `weaver/jsb_script_language.cpp:79`、`:85`、`:99`、`:102`、`:110` | 语言初始化：`:85` 打印用的 V8 版本（`impl/v8/jsb_v8_typedef.h:5` = `"v8-" + Node 自带的 V8 版本`），`:99`/`:102` 按设置项 `entry_script_path` 决定启动时跑不跑主脚本；产物目录的路径映射在 `internal/jsb_path_util.cpp:97`、`:115`、`:121`；`:110` 是 finish | 编辑器/游戏启动 | `Runtime: v8-...` 这行日志是"当前跑的是哪份 V8"的唯一现场证据 |

---

## 3. 主循环与定时器：Godot 每帧怎么推 Node 的事件循环

Godot 每帧调用所有脚本语言的 `frame()`。GodotJS 在这一帧里干四件事：泵 libuv、跑微任务、
推自己的定时器轮、把其它线程排队的对象引用/释放搬回主线程。

```
Godot 主循环（每帧）Main::iteration()
 └─ ScriptServer::get_language(i)->frame()      godot-4.7.2/main/main.cpp:5108
     └─ GodotJSScriptLanguage::frame()          weaver/jsb_script_language.cpp:134
         └─ Environment::update()               bridge/jsb_environment.cpp:610
             ├─ impl::Node::pump()              bridge/jsb_environment.cpp:614 → impl/node/jsb_node.cpp:342
             │   ├─ uv_run(UV_RUN_NOWAIT)       impl/node/jsb_node.cpp:355
             │   ├─ platform()->DrainTasks()    impl/node/jsb_node.cpp:356
             │   └─ PerformMicrotaskCheckpoint()impl/node/jsb_node.cpp:360
             ├─ timer_manager_.tick / invoke_timers  bridge/jsb_environment.cpp:633 / :641
             ├─ exec_async_calls()              bridge/jsb_environment.cpp:648
             ├─ PerformMicrotaskCheckpoint()    bridge/jsb_environment.cpp:660
             └─ debugger_.update()              bridge/jsb_environment.cpp:665
```

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `godot-4.7.2/main/main.cpp:5108` → `weaver/jsb_script_language.cpp:134`、`:137` | 引擎给的唯一驱动点（对所有已注册脚本语言调 `frame()`），GodotJS 侧注释写明"定时器时钟由 Environment 自己按墙上时钟推进，这里只负责每帧推一次" | 每帧 | `frame()` 被漏掉 → 所有 JS 定时器、Promise、`fs.readFile` 回调全停 |
| `bridge/jsb_environment.cpp:614`；`impl/node/jsb_node.h:65` | 只有 `node_state()->env` 存在（主环境）才泵 uv；Shadow 环境跳过 | 每帧 | 多泵或漏泵都会让 `fs`/`http`/worker 的回调时机漂 |
| `impl/node/jsb_node.cpp:342`、`:355`、`:356`、`:360` | `pump()`：先 `uv_run(NOWAIT)` 再 `DrainTasks` 再跑微任务，顺序固定。非主线程直接返回（`:333` 的 `drain()` 同理）——`uv_run` 只归 worker 自己的线程泵，主线程替它泵会让 worker 线程卡在 `uv_run` 里出不来 | 每帧 | 顺序颠倒 → 微任务里读到的 IO 结果还没落地；跨线程误泵 → 双向死锁 |
| `internal/jsb_timer_manager.h:48`、`:43`-`:46` | GodotJS 自己的定时器轮模板：`kWheelNum = 12`（12 层轮）、`kWheelSlotNum = 6`（每轮 6 槽）、`kJiffies = 1`（1ms 粒度）。注释直接写了为什么必须是 1ms：粒度粗于 1ms 时 `WheelState::add` 的向下取整会把延时改小，定时器提前触发 | 由 `tick()` 驱动 | 粒度取大（曾是 10ms）会把 16ms 向下压成 10ms，定时器提前触发 —— `4360417`/`0f73e31` 两个提交修的就是这个 |
| `bridge/jsb_essentials.cpp:246`、`:271`、`:281`、`:282`、`:283` | `setTimeout`/`setInterval`/`setImmediate` 用 `bind_timer_if_missing` 注册：**globalThis 上已有同名属性就不覆盖**（Node 的引导流程可能已经放好一份）。对比 `:253` 的 `console` 是无条件覆盖 | 环境初始化 | 两套定时器实现同时在跑，最终哪套生效取决于"谁最后写这个名字"（仓库里没有测试锁住这点，见第 13 节） |
| `bridge/jsb_essentials.cpp:160`、`:161`、`:172`、`:177`；`bridge/jsb_environment.h:185` | 卡顿补偿：主线程被占住期间 `update()` 不跑，这段真实时间不进定时器轮；注册定时器时把它补进首次延时。`setImmediate` 不参与补偿（`TimerType != Immediate`） | 注册定时器时 | 不补 → 卡顿 1.2s 后 `setTimeout(500)` 当场兑现，看门狗报出比设定值更短的超时 |
| `bridge/jsb_environment.cpp:670` | `timer_clock_pending_msec()`：算出"时钟欠了多少毫秒" | 注册定时器时 | — |
| `bridge/jsb_environment.cpp:633`、`:641` | 推进定时器轮 + 触发到期回调 | 每帧 | — |
| `bridge/jsb_timer_action.cpp:7`、`:55` | 定时器回调的调用点，异常在这里接住并写成 `timer error` 日志 | 定时器到期 | 不接 → 进程终止 |
| `bridge/jsb_environment.cpp:660` | 跑微任务前自己套一层 ContextScope（V8 要求已进入上下文，`async` 函数 await 之后那一半靠微任务接上） | 每帧 | 没进上下文 → await 之后拿到空上下文，表现为 await 永久挂起 |

---

## 4. 模块加载与解析：两套解析器怎么分工

`Environment::init()`（`bridge/jsb_environment.cpp:495`）按固定顺序注册解析器：

```
 bridge/jsb_environment.cpp:495  Environment::init()
   :499  NodeModuleResolver(prefix_only = true)   只接 "node:xxx"
   :504  NativeESMModuleResolver()                JSB_NATIVE_ESM && JSB_WITH_V8
   :509    install_host_callbacks()               给 V8 装动态 import 回调
   :512  DefaultModuleResolver()                  搜索路径：构建产物目录 / res:// / res://node_modules
   :520  NodeModuleResolver()                     裸名 "fs"、"@scope/pkg"
```

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `bridge/jsb_environment.cpp:499` | 第一层：只处理 `node:` 前缀，直接交给 Node 的内置模块表 | 每次 require/import | 前缀过滤写坏 → 所有 `node:fs` 变成"找不到模块" |
| `bridge/jsb_node_module_resolver.cpp:23`、`:46`、`:57`、`:70`、`:74`、`:80` | 内置模块：`kBuiltins` 44 个裸名白名单 + `node:` 前缀（`:46`）；真实加载动作是调 Node 原生 `require`（`impl::Node::get_require` → `node_require->Call`）。Shadow 环境没有 `node::Environment`，返回 `null` 并提示"只在主环境可用" | require 内置模块 | `kBuiltins` 与 V8 版本对不上 → 裸名 require 掉到文件解析层，变成找不到模块 |
| `bridge/jsb_environment.cpp:512`、`:515`；`bridge/jsb_module_resolver.cpp:438`、`:454`、`:482`、`:518`、`:274`、`:303`、`:315`、`:330` | 文件解析（注释自称"simplified implementation of the Node.js module resolution"）：搜索路径 → 目录里的 `index.js` → `package.json` 的 `main` | require 相对/裸路径 | 路径解析顺序变了 → 同名模块被错的先命中 |
| `bridge/jsb_module_resolver.cpp:112`、`:120`、`:128`、`:136` | 一个 `.js` 请求会依次探测 `.js` → `.cjs` → `.mjs` → `.json` | 每个模块请求 | 探测顺序变了 → `.mjs` 的包在引擎里被判成 CommonJS，加载直接失败（`.mjs`/`.js` 判定差异见 `internal/jsb_path_util.cpp:99`、`:102`、`:115`、`:117`） |
| `bridge/jsb_environment.cpp:504`、`:509`；`bridge/jsb_native_esm_resolver.cpp:164`、`:172`、`:182`、`:206`、`:209`、`:220` | 原生 ESM 解析器：只有 `.mjs` 走这条路（或最近的 `package.json` 写着 `"type": "module"`）；`:209` 特意跳过项目根的 `package.json`（GodotJS 自己是 CommonJS） | 每次 ESM import | 判定错 → `.js` 里写 `import` 时要么报"无法在 CommonJS 里使用"，要么包语义整体错 |
| `bridge/jsb_native_esm_resolver.cpp:591`、`:594`、`:597`、`:486`、`:497`、`:514` | 给 V8 装动态 `import()` 回调，**连"带 phase"的那个变体一起装**：Node 引导时自己装过带 phase 的回调，V8 两个都装了的时候只走新的那个（连普通 `import()` 也算），只装旧的就变成"没提供动态 import 回调"。`:514` 只接受 `kEvaluation` 阶段 | 环境初始化 | 少装一个 → `await import()` 直接失败（`5f5a8d8` 修的就是这个） |
| `bridge/jsb_native_esm_resolver.cpp:87`、`:368`、`:392`、`:414`、`:425`、`:556` | 编译模块、检查顶层 await、V8 回调里禁止同步加载、ESM→CommonJS 桥接模块、`import.meta` | import 时 | 顶层 await 检测被去掉 → 表现是 `unhandled rejection: top-level await is not available`（不是明确报错） |
| `bridge/jsb_environment.cpp:524`、`:527`、`:529`、`:534`；`bridge/jsb_amd_module_loader.cpp:77` | 解析器建好之先加载内嵌的前端产物：运行期只必须要 `jsb.runtime.bundle.js`（`:524`）；编辑器构建再加载 `jsb.editor.bundle.js`（`:527`、`:529`），非编辑器构建会塞一个同名的空壳模块（`:534`）让 `import "jsb.editor.codegen"` 不报错但用不了 | 环境初始化 | 产物没生成 → 报错直接写着 "the embedded 'jsb.runtime.bundle.js' not found, run 'scons' again" |
| `bridge/jsb_godot_module_loader.cpp:141`、`:177`；`bridge/jsb_async_module_manager.cpp:68`；`jsb.config.h:71` | `godot` 命名空间的内建模块与异步 import 支持（异步加载器只有在 web 路线才开） | 模块加载 | — |
| `package.json:6`-`:13` | 只有 `install`/`build`/`test` 三个脚本，**没有 `postinstall`**：新克隆的仓库不会自动装项目自己的 `node_modules` | 手工执行时 | 忘了 `pnpm install` → 引擎起不来但报的是模块解析失败，现场不好读 |

---

## 5. 线程与并发

自定义 Worker 已在 `c11496a`（"删掉 GodotJS 自己的 Worker，并发一律用 node 的 worker_threads"）里删除。
现在的并发只有三条路：Node 的 `worker_threads`、Shadow 环境、V8 GC 线程回抛的对象生命周期操作。

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `impl/node/jsb_node.cpp:293`、`:301`、`:311`、`:312`、`:313` | `Node::attach()`：给"不是主环境"的 isolate 建一份自己的 `uv_loop`（`uv_loop_init`）并向 Node platform 登记（登记必须落在 `Allocate` 与 `Initialize` 之间，否则 V8 初始化时报"isolate 没登记"） | 建 Shadow 环境时 | 漏登记 → 用到 platform 时断言 |
| `impl/node/jsb_node.cpp:333`、`:334` | 释放 Shadow 环境：`uv_run(NOWAIT)` 收尾 + `uv_loop_close` | 环境析构 | 没关闭 → 句柄泄漏 |
| `weaver/jsb_script_language.cpp:588`、`:608` | Shadow 环境创建入口（`Type::Shadow`），每个环境跑在自己的线程上 | 编辑器加载工具脚本 | — |
| `impl/node/jsb_node.cpp:342` 的非主线程守卫；`impl/node/jsb_node.h:65` 的注释 | `pump()`/`drain()` 在非主线程直接返回；回调不得在 `pump()` 里卡住主线程，否则 worker 线程卡在 `uv_run` | 每帧 | 死锁，表现是整引擎冻结 |
| `impl/node/jsb_node.cpp:144`、`:147` | libuv 线程池大小 = CPU 核数；Node 的异步 API 一律交给它，GodotJS 不自建线程池 | 启动 | 线程数与 Godot 的线程池抢核，只影响性能 |
| `bridge/jsb_environment.cpp:686`、`:713`；`jsb.config.h:114` | 跨线程的引用/解除引用/GC 释放请求先排队（`Thread::get_caller_id() != thread_id_` 时），主线程每帧 `exec_async_calls()` 搬运 | 任何线程动 JS 侧对象时 | 队列漏搬 → 对象引用计数不回收（泄漏）或提前释放（野指针） |
| `internal/jsb_variant_allocator.h:21`、`:25` | V8 路线下 `Variant` 的释放器可能被 JS 的 GC 线程调用，所以用线程安全的 `PagedAllocator<Variant, true>`；web 路线用非线程安全版 | 每次 Variant 进出 JS | 选错版本 → 并发下堆破坏 |
| `bridge/jsb_environment.cpp:605` | 每帧 `variant_allocator_.drain()` 把攒下的 Variant 统一释放 | 每帧 | — |
| `bridge/jsb_thread_safe_for_nodes_scope.h:15`、`:18` | 一个 RAII 包装，切 isolate 的"thread safe for nodes"标记 | **没有任何调用点**（只被 `bridge/jsb_environment.cpp:15` include，从未实例化）——见第 13 节 |
| `internal/jsb_thread_util.cpp:28` | `ThreadUtil::set_name()`：Windows 上要自己 `GetProcAddress` 拿 `SetThreadDescription` 才能给线程命名（旧 Windows SDK 没这个符号），其它平台走 Godot 自己的命名；由 `internal/jsb_process.cpp:147`、`:290` 的后台读管道线程调用 | 起后台线程时 | 命名失败只影响调试时看线程，不影响逻辑。真正的主线程判断在 `bridge/jsb_environment.cpp:716`（`Thread::get_caller_id() != thread_id_`） |
| `tests/project/tests/worker/test-worker.ts:2`、`:48`；`tests/project/tests/worker/compute.worker.js:5` | 现存的并发验收：主脚本 `import { Worker } from "node:worker_threads"`，用 `ProjectSettings.globalize_path` 把 `res://` 换成真实路径喂给 `new Worker()`（Node 只认文件路径），worker 侧用 `parentPort` 回消息 | `pnpm test` 的 project 阶段 | 这是唯一能证明"Node worker 在本引擎里活着"的自动化用例 |

---

## 6. 异常与日志：Node 的错误怎么落进引擎的日志

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `impl/node/jsb_node.cpp:41`、`:69`、`:92` | `ReportUncaughtException`：只把堆栈写进日志，**不终止进程**（`db6c6bd` 的行为）；只在 OS 单例存在时打，Node 全局初始化早于 OS 单例创建 | Node 的 fatal error handler | 不接 → 未捕获异常把整个引擎进程干掉 |
| `bridge/jsb_environment.cpp:241`、`:249` | Promise 拒绝回调：无人处理的 rejection 写日志 | 任何 promise | 不装 → Node 默认策略是终止进程 |
| `bridge/jsb_environment.cpp:1647`、`:1672` | 所有 JS 函数调用的收口 `_call()`：异常转成 `exception thrown in function` 日志 | 每次从 Godot 侧调 JS | — |
| `bridge/jsb_timer_action.cpp:55`、`bridge/jsb_environment.cpp:640` | 定时器回调里的异常被就地接住写日志；`:640` 的 TODO 说要把它转给 `onerror`，注释里还留着"worker master"这种已不存在的概念（见第 13 节） | 定时器回调抛异常 | 只丢日志，Godot 侧的调用方看到的是"什么都没发生" |
| `bridge/jsb_essentials.cpp:27`、`:113`、`:114`、`:84`、`:85`；`internal/jsb_console_output.cpp:28` | `console` 由 GodotJS 无条件覆盖，每一档先 `IConsoleOutput::internal_write` 分发给已注册的输出（编辑器 REPL 就是其中一个），再走引擎日志：log/info 用 `print_line`（`:114`），error/warn 用 `_err_print_error`（`:85`，带源文件位置） | 每次 console 调用 | Node 自己的 console 依赖 stdio，而 stdio 被 `impl/node/jsb_node.cpp:124` 关掉了 |
| `weaver/jsb_monitor.cpp:39` | 把 V8 堆用量导出成 Godot 的 monitor（`heap_size`），`--verbose`/Monitors 里能看 | 每帧 | — |
| `impl/v8/jsb_v8_typedef.h:5` + `weaver/jsb_script_language.cpp:85` | 启动日志 `Runtime: v8-<版本>` 里的版本号就是 Node 自带 V8 的版本（`V8_VERSION_STRING` 来自 `node/include/node/v8-version.h`，当前 14.6.x）——这是"当前跑的哪份 V8"的现场证据 | 启动 | — |

---

## 7. 类型与对象桥：Node/V8 版本相关的地方

这一层大部分与 Node 无关，但有 4 处会被 Node 带的 V8 版本/编译选项牵住。

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `bridge/jsb_environment.cpp:47`、`:49`、`:52`、`:431`；`jsb.config.h:83` | 基础类型绑定有两份实现（反射 `bridge/jsb_primitive_bindings_reflect.cpp` / 静态 `bridge/jsb_primitive_bindings_static.cpp`），编译期由 `JSB_WITH_STATIC_BINDINGS` 决定（当前默认 0 = 反射） | 环境初始化 | 选了静态但产物没同步生成 → 编译期就报错 |
| `bridge/jsb_type_convert.cpp:147`、`:307`、`:420`、`:468`、`:663`、`:294`、`:400` | Variant ↔ `v8::Value` 双向转换；对象解包用指针标记（`impl/shared/jsb_v8_pointer_tags.h`），值类型靠 `alloc_variant` + `bind_valuetype` | 每次跨边界传参 | V8 API 行为变化（版本升级）→ 类型静默转错，不报错 |
| `bridge/jsb_object_bindings.cpp:20`；`bridge/jsb_object_db.h:131` | 反射方式把 Godot 的 `ClassDB` 类挂到 JS 原型链上，对象生命周期由 ObjectDB 管 | 类注册、对象创建/释放 | 生命周期错 → 已释放对象被访问（V8 GC 与 Godot 引用计数打架） |
| `bridge/jsb_callable.cpp:22` | 把 JS 函数包成 Godot `Callable`（信号、`Connect` 用它） | 每次把 JS 函数交给引擎 | 包错 → 信号触发时调用失败 |
| `bridge/jsb_bridge_module_loader.cpp:584`、`:587`、`:627` | 给 JS 暴露 `jsb` 内部对象：`callable`、`$import`（动态 import 入口），编辑器下再挂 `EditorUtilityFuncs`（定义 `bridge/jsb_editor_utility_funcs.cpp:1341`，禁用时 `:1376` 空实现） | 环境初始化 | — |
| `jsb.config.h:118`、`:124`、`:145`、`:149` | V8 编译期特性开关：`JSB_V8_CPPGC`、`JSB_V8_JITLESS`（iOS 用）、`.worker.js`/`.test.js` 不进资源系统 | 编译期 | `JSB_V8_JITLESS` 目前没有任何代码读它（见第 13 节） |
| `weaver/jsb_script_instance.cpp:133`、`:143` | Godot 调脚本方法的入口，转发进 `env_->call_script_method` | 每次脚本方法调用 | — |

---

## 8. 编辑器集成

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `SCsub:496`、`:857`-`:860` | 编辑器功能门：`JSB_WITH_EDITOR_UTILITY_FUNCS`（注释：Enables `jsb.editor`）+ `env.editor_build` 才编 `weaver-editor/*.cpp` | 构建期 | 关掉就没有编辑器插件、没有代码生成 |
| `weaver-editor/jsb_editor_plugin.cpp:1041`、`:1048`、`:1065` | 启动 `tsc -w` 常驻编译：用 `internal::Process` 拉起 `<项目>/node_modules/typescript/bin/tsc`，日志写 `user://jsb-tsc.log` | 编辑器启动 | 编译没起来 → 改了 TS 但产物没更新，表现是"改了没生效" |
| `weaver-editor/jsb_editor_plugin.cpp:1059` | 找 node 可执行文件：Windows 固定用 `node.exe`，其它平台先用裸 `"node"`（代码里留了 TODO：非 Windows 上 node 不在 PATH 时会静默起不来，提示去设置里填路径） | 同上 | 编辑器日志里只有一句 `Cannot run program 'node'` |
| `weaver-editor/jsb_editor_plugin.cpp:157` | 把 `node:worker_threads` 的 `Worker`、`isThread` 注入编辑器脚本的全局对象（编辑器脚本里拿不到 Node 的全局 `require`，所以要显式补） | 编辑器初始化 | 编辑器脚本里 `new Worker()` 报未定义 |
| `internal/jsb_settings.cpp:105`；`weaver/jsb_script_language.cpp:99`；`internal/jsb_path_util.cpp:121` | `entry_script_path`（空则启动时不跑主脚本）与产物目录映射（`scripts/out`，导出包改到别处） | 启动 | 指错 → 引擎加载到旧的/别人的产物 |
| `weaver-editor/jsb_export_plugin.cpp:29`、`:34`、`:162` | 导出：`export_raw_files` 开关（因为 worker 脚本没法当资源直接加载，只能按原始文件导出）；按设置的 `referenced_node_modules` 把依赖拷进导出包 | 导出 | 漏拷 → 导出包运行时报模块找不到 |
| `weaver/jsb_resource_loader.cpp:8`、`:84` | `.worker.js`、`.test.js`、`.d.ts` 被资源加载器排除（它们由 Node 的 `fs` 读，不走 Godot 资源系统） | 加载资源 | 没排除 → 打包时资源系统尝试解析这些脚本，导入阶段报错 |
| `register_types.cpp:30`、`:31`；`weaver-editor/jsb_editor_helper.cpp`、`jsb_editor_progress.cpp`、`jsb_docked_panel.cpp`、`jsb_statistics_viewer.cpp`、`jsb_repl.cpp` | 注册编辑器侧类与 UI：进度反馈、底部面板、统计查看器、REPL（`weaver-editor/jsb_repl.h:5` 实现 `IConsoleOutput`） | 编辑器 | — |
| `scripts/test/run-runtime-matrix.mts:283` | `generate-types` 步骤：用引擎自带的 `--generate-types` 命令行参数（`godot --headless --editor --generate-types`）先把声明文件重生成再跑测试；结果就是 `scripts/typings/godot.generated.d.ts`（68KB，跟版本库走） | 运行时矩阵 | 生成失败 → TS 类型全崩 |
| `jsb_project_preset.h`、`SCsub:824`、`SCsub:865` | 编译期内嵌的 JS 产物清单（生成代码在 `jsb_project_preset.gen.cpp`，读取在 `internal/jsb_preset_source.h`） | 构建/编辑器 | 产物缺 → 启动时报 `Preset file not found` |

---

## 9. 调试器（Inspector）

| 位置 | 做什么 | 什么时候跑 | 坏了会怎样 |
|---|---|---|---|
| `bridge/jsb_debugger.cpp:8`、`jsb.config.h:25` | 整块功能受 `JSB_WITH_LWS && JSB_WITH_V8 && JSB_DEBUG` 三重限制 | 编译期 | release 构建根本没有调试器（`:548`-`:560` 是禁用分支，整套接口是空实现） |
| `bridge/jsb_debugger.cpp:261`、`:262`、`:271`、`:273`、`:274`、`:169` | 建 `v8_inspector::V8Inspector` + libwebsockets 服务；前端通道用 `v8_inspector::StringBuffer` 协议（`sendResponse`/`sendNotification`）把消息原样转给 DevTools | 启动调试 | lws 库没链进来 → 构建期就报缺库（第 1 节 `SCsub:477`） |
| `bridge/jsb_debugger.cpp:283`、`:287`；`bridge/jsb_environment.cpp:665`、`:434`、`:977` | `update()` 里 `lws_service(wss_, -1)` 处理连接；由 `Environment::update()` 每帧驱动 | 每帧 | 不驱动 → Chrome DevTools 连上就断 |
| `bridge/jsb_debugger.cpp:416`、`:442`、`:467` | 自己实现 DevTools 需要的 `/json/list`、`/json/version` 与 source map 的 `.map` 请求 | 前端连入时 | 少了这些端点，DevTools 只会显示"无目标" |
| `bridge/jsb_debugger.cpp:291`、`:325`、`bridge/jsb_environment.cpp:1459` | 断点暂停时在本线程里跑消息循环；`get_wait_for_debugger()` 决定是否开局就等调试器（编辑器里不等） | 命中断点 | 暂停时不泵 → 断点直接卡死整个引擎 |
| `internal/jsb_settings.cpp:92`、`:28`、`:15`、`:214` | 端口来自项目设置 `jsb/runtime/debugger/debugger_port`（默认 9229），编辑器侧另有一份 `jsb/debugger/editor_port`（`:15`）；读取集中在 `Settings::get_debugger_port()`（`:214`） | 启动 | 端口被占 → 调试器静默不可用 |
| `internal/jsb_source_map.cpp`、`jsb_source_map_cache.cpp` | source map 解析与缓存，配合设置 `source_map_enabled`、`debugger_source_map_base_url` | 断点定位 | 关了就只能看编译后的 JS |

---

## 10. 项目设置：新增的运行时设置项

全部注册在 `internal/jsb_settings.cpp`。前缀 `jsb/`，共 **8 条运行期设置 + 4 条打包期设置 + 8 条编辑器设置**。
注意：打包期那 4 条名字里的前缀是 `editor/packaging/`，但它们是项目级设置（代码注释解释了为什么：
要按项目配而不是按编辑器全局配）。

| 设置（完整键名） | 声明 / 注册行 | 什么时候读 | 改了会怎样 |
|---|---|---|---|
| `jsb/runtime/bridge_logging_enabled` | `internal/jsb_settings.cpp:27` / `:129` | 每条日志输出时 | 开了才写 bridge 级详细日志 |
| `jsb/runtime/debugger/debugger_port` | `:28` / `:92`（`RESTART(true)`） | 启动调试器（`bridge/jsb_environment.cpp:977`） | 不重启不生效；端口被占 → 调试器静默不可用 |
| `jsb/runtime/debugger/source_map_base_url` | `:29` / `:93` | source map 映射时 | 错了 DevTools 下载不到 map |
| `jsb/runtime/debugger/wait_for_debugger` | `:30` / `:94` | 环境初始化（`bridge/jsb_debugger.cpp:325`） | 开了但不连调试器 → 引擎开局卡住 |
| `jsb/runtime/logger/source_map_enabled` | `:31` / `:95` | 报错定位时 | 关了只能看编译后的 JS |
| `jsb/runtime/core/additional_search_paths` | `:32` / `:96` | 解析器初始化（`bridge/jsb_module_resolver.cpp:14`、`:16`） | 填错 → 工程外的模块目录读不到 |
| `jsb/runtime/core/entry_script_path` | `:33` / `:99`-`:105`（带文件选择提示） | 语言初始化（`weaver/jsb_script_language.cpp:99`） | 填错 → 主脚本不跑，**不报错** |
| `jsb/runtime/core/camel_case_bindings_enabled` | `:34` / `:97`（`RESTART(true)`） | 类注册时（`bridge/jsb_bridge_module_loader.cpp:581`） | 改了不重启 → API 命名风格一半新一旧 |
| `jsb/editor/packaging/source_map_included` | `:37` / `:108` | 导出时 | — |
| `jsb/editor/packaging/include_files` | `:38` / `:116` | 导出时 | 漏配 → 导出包缺脚本 |
| `jsb/editor/packaging/include_directories` | `:39` / `:125` | 导出时 | 同上 |
| `jsb/editor/packaging/referenced_node_modules` | `:40` / `:128` | 导出时（`weaver-editor/jsb_export_plugin.cpp:162`） | 关掉 → `node_modules` 不装包，运行时模块找不到 |
| 编辑器设置 `jsb/debugger/editor_port`、`jsb/codegen/ignored_classes`、`autogen_path`、`generate_scene_dts`、`autogen_scene_dts_on_save`、`generate_resource_dts`、`autogen_resource_dts_on_save`、`use_project_settings` | 键名 `internal/jsb_settings.cpp:15`-`:22`，注册在 `init_editor_settings()`（`:44`）的 `:66`-`:73` | 代码生成 / 启动调试 | 影响 `generate-types`、产物目录，以及编辑器里用哪个调试端口（默认 9230） |

除了标了 `RESTART(true)` 的两条（`debugger_port`、`camel_case_bindings_enabled`）有重启提示，
其余设置都是启动时读一次，没有变更回调。`Settings::get_debugger_port()`（`internal/jsb_settings.cpp:214`、`:220`）
负责在两份端口之间选：编辑器里用 `jsb/debugger/editor_port`，跑游戏时用 `jsb/runtime/debugger/debugger_port`。业务代码里的 `custom.godotjs.*` 不属于 GodotJS，只是示例
（`tests/project/tests/custom-setting/`）。

---

## 11. 平台差异

| 平台 | 用 JS 运行时 | 位置 | 说明 |
|---|---|---|---|
| linux / macos / windows | Node 包（V8 + ICU + libuv + 内置模块） | `SCsub:775`-`:790`、`impl/node/jsb_node.cpp` | 三个平台各自一份 Node 包（`node/linux.x86_64.release` 等），构建时链接 |
| android / ios | 同上，但要额外补 libc++ 符号 | `impl/v8/jsb_libcxx_hash_compat.cpp:21`（`ANDROID_ENABLED`） | Node 静态库按非 libc++ 编的，缺 `__hash_memory` 之类符号；缺了就是链接期 undefined symbol。iOS 还要 `JSB_V8_JITLESS`（`jsb.config.h:124`） |
| web（浏览器导出） | **完全没有 Node**，走浏览器 JS 引擎 | `impl/web/`（40 个文件）、`impl/web/jsb_web_global_init.cpp:9` | `SCsub:490` 把 `JSB_WITH_WEB` 置 1、`JSB_WITH_NODE` 不定义；浏览器侧还需要额外编译的 `impl/web/js/*.js` glue（`SCsub:819`、`:820`）。web 导出与 Node 相关的代码全部走 `#if !JSB_WITH_NODE` 分支 |
| 调试桥（lws） | 跟 Node 包走 | `SCsub:75`-`:90`（支持的平台架构清单）、`:474`、`:477`、`:499` | 清单里的分隔符必须与依赖包里的目录名逐字一致（`:73` 注释：统一用下划线）。对不上不会报错，只会静默把 `JSB_WITH_LWS` 置 0，该平台就没有调试器（`6fbe299` 修的就是这个） |
| Windows 专项 | 线程命名与子进程 | `internal/jsb_thread_util.cpp:28`、`internal/jsb_process.cpp:6`、`weaver-editor/jsb_editor_plugin.cpp:1059` | Windows 要动态取 `SetThreadDescription` 才能给线程命名；子进程实现有 Windows 分支；tsc 写死用 `node.exe` |
| CI 覆盖 | linux/macos/windows 跑单测 | 见第 12 节 | android/ios/web 只编不跑 |

---

## 12. 测试覆盖：Node 接点被谁验收过

| 层 | 位置 | 覆盖什么 | 怎么跑 |
|---|---|---|---|
| C++ 单测 | `tests/jsb/test_jsb_esm_runtime.h:21`（每个用例都取 `GodotJSScriptLanguage::get_singleton()->get_environment()`）、`tests/jsb/jsb_test_helpers.h:83` | 拿到的就是真 Node 环境。24 个 ESM 用例（含 `:412`、`:436` 的 `package.json` 包边界：明确要求不得越到 GodotJS 自己的 `package.json`）、14 个 runtime 用例、13 个类名用例、3 个 SArray 用例 | `godot --headless --test --test-case="[jsb]*"` |
| CI 单测 | `.github/workflows/build_linux.yml:172`、`:327`（ASan 版）、`build_macos.yml:200`、`build_windows.yml:185` | 三个平台的构建 job 里跑，linux 还额外在 ASan 下跑一遍 | CI |
| 运行时矩阵 | `.github/workflows/test_runtime_matrix.yml:14`、`:106`；`scripts/test/run-runtime-matrix.mts` | 两种运行时：`host-v8`（引擎直跑 `tests/project`）、`web-browser`（同一份引擎做 web 导出 + Chrome headless）。`--keep-engine` / `--skip-builds` / `--runtimes` 控制复用 | `pnpm test` |
| 定时器时钟 | `tests/project/tests/timer/test-timer-clock.ts:21`（文件头写明"必须跑在 `run-runtime-matrix.mts` 标了 timer clock 的那一步"）、`:158`（重复定时器）、`:178`（卡顿后注册的定时器） | 首帧不把引擎启动耗时灌进定时器轮、延时不提前、`setImmediate` 语义、卡顿后注册的定时器不提前响。裁判是 `Date.now()`，与被测的定时器轮无关 | 矩阵脚本单列一步（`scripts/test/run-runtime-matrix.mts:307`） |
| worker | `tests/project/tests/worker/test-worker.ts:2`、`:48` | `node:worker_threads` + `parentPort`（`compute.worker.js:5`）真能收发 | project 测试 |
| ICU / Intl | `tests/project/tests/intl/test-intl.ts:1` | `Intl.*`、`Date.prototype.toLocale*`、`\p{...}` Unicode 正则，逐项 try 包住（ICU 缺失时抛异常不该带走后面的项） | project 测试 |
| 外部进程 | `tests/project/tests/os-executor/test-os-executor.ts:6` | `OS.execute("node", ["-v"])`：把 Node 当**外部命令**调用（跟引擎内置的 Node 运行时无关，只验证宿主上有 node） | project 测试 |
| 结果判定 | `scripts/test/run-runtime-matrix.mts` + 各测试脚本的 sentinel（如 `tests/project/tests/timer/test-timer-clock.ts:2` 的 `reportTestCompleted`/`reportTestFailure`） | 判成功要 sentinel + 没有 FAILED 行 + 退出码，不是"没报错就算过" | — |
| 未覆盖 | — | `process.exit()` 与退出钩子、`NODE_OPTIONS` 注入、node 包缺版本/缺符号的失败路径、`process.stdout`、定时器最终由哪套实现兑现 | 无测试 |

---

## 13. 缺口与风险

按"最可能造成生产事故 / 最难排查"排序。

1. **Node 初始化失败在 release 构建里几乎查不出来。**
   `impl/v8/jsb_v8_global_init.h:21` 用 `jsb_ensure` 包住 `Node::initialize()`，而 `jsb_ensure`
   在 release 下是空操作（`internal/jsb_macros.h:56`）。初始化失败后只留下一条错误日志，
   `Node::platform()` 仍然返回空指针（`impl/node/jsb_node.cpp:166`）继续往下建 isolate。
   建议改成启动即明确报错并退出。
2. **`process.exit()` / 退出钩子的行为没有定义，也没有测试。**
   关闭只调 `node::Stop(kDoNotTerminateIsolate)`（`impl/node/jsb_node.cpp:279`）后立刻
   `FreeEnvironment`，没有跑 Node 的 exiting 阶段。用户脚本在 `exit` 钩子里调 Godot API
   时，Godot 侧对象可能已经先释放了 —— 这是"只在关窗口时崩"的典型来源。
3. **定时器最终由哪套实现兑现，代码里没有确定答案。**
   `bridge/jsb_essentials.cpp:271` 的 `bind_timer_if_missing` 只在 globalThis 上还没有同名属性时才注册
   GodotJS 的定时器轮；Node 引导是否会先放一份 `setTimeout`，从 Node 包里看不出来（快照 JS 是压缩的）。
   测试只断言外部行为（延时准、不提前），没有断言用的是哪一套，
   所以改坏其中一套不一定被测试抓到。建议加一条断言（例如比较 `setTimeout.toString()` 或挂标记）。
4. **`node_skip_libs_default`（`SCsub:140`）写死 4 个库名。**
   依据是"Godot 本体已经链了 zlib/zstd"。Node 包换依赖版本（换压缩库、换 ICU 布局）就会撞
   duplicate symbol，而 `link.txt` 只在**整份缺失**时报错（`SCsub:300`），少一两个库不会报。
   建议把"跳过表"与"link.txt 实际内容"做一次交叉校验并打印结论。
5. **符号改名只覆盖 `libffi.a`。**
   `SCsub:165` 的 `node_archive_localizations` 只有一项（把没下划线前缀的 `dl*` 改名）。
   Node 静态库与 Godot 之间任何其它同名符号都要靠链接器报错才发现，而且是链接期一大片重复定义。
6. **Node 包只有一个来源，产出过程也不在这个仓库里。**
   依赖包只发布在 `https://github.com/wszgrcy/GodotJS-Dependencies/releases`（`SCsub:44`），
   包名固定 `node_<版本>_<平台>.<架构>.tar.zst`（`SCsub:331`、`:332`），解压固定 `tar --zstd`（`:347`），
   版本号必须逐字对上（`:134`）。想绕开下载有两条路：`GODOTJS_DEPS_DIR` 指到一个 dist 目录，
   或者把 GodotJS-Dependencies 的 checkout 放旁边（`SCsub:48`-`:56`、`:66` 自动扫），
   也可以用 `jsb_node_dir` / `GODOTJS_NODE_DIR` 直接指已解包的目录。
   缺的是：这些包怎么产出来的不在本仓库（没有 `tools/`，`refresh_node_bundle` 一类脚本全部在另一个仓），
   `README.md`、`CONTRIBUTING.md` 也没指路，新人只能从 SCsub 的注释里读。
7. **新克隆的仓库必须手动装依赖，但报错现场看不出来。**
   `node_modules` 全在 `.gitignore` 里（`.gitignore:39`；顶层当前 49M，`tests/project` 再占 27M），
   `package.json:6`-`:13` 也没有 `postinstall`/`prepare`。忘了 `pnpm install` 时，
   引擎侧只表现为模块解析失败（`res://node_modules` 下没人），看不出是依赖没装。
8. **`node_modules` 只认一个位置，且包边界规则靠手写补丁维持。**
   `bridge/jsb_environment.cpp:515` 的注释写明 `res://node_modules` 是目前唯一受支持的位置。
   判断一个 `.js` 是不是 ES 模块，靠从模块目录往上找最近的 `package.json` 读 `"type"`
   （`bridge/jsb_native_esm_resolver.cpp:197`、`:206`），但 `res://package.json` 与
   `user://package.json` 被特判为"不算包边界"（`:209`、`:210`）——因为 GodotJS 自己那份是
   CommonJS，不跳过的话业务工程根目录一个 `"type": "module"` 就把所有 `.js` 全变成 ES 模块。
   这条规则只由 `tests/jsb/test_jsb_esm_runtime.h:412`（自带的 package.json 声明 module）与
   `:436`（工程根模块的相对 import）两条用例兜着。
9. **`ICU` 归谁，代码与 CI 的说法不一致。**
   代码注释说 Node 的 ICU 编在库里、运行时不需要 `icudtl.dat`（`impl/v8/jsb_v8_global_init.h:16`），
   但 CI 仍然把 `icudtl.dat` 拷到二进制旁边，注释写的是"引擎启动时在自己旁边找 icudtl.dat，
   Intl.* 与 Date.prototype.toLocale* 要用"（`.github/workflows/test_runtime_matrix.yml:66`）。
   两处必有一处过时；改 Intl/本地化相关行为前，先跑 `tests/project/tests/intl` 实测，别信注释。
10. **并发辅助类是死代码。**
    `bridge/jsb_thread_safe_for_nodes_scope.h` 只被 include（`bridge/jsb_environment.cpp:15`），
    从未实例化，V8 的 "thread safe for nodes" 标记实际从未被设置。要么补上使用点，要么删掉，
    否则读代码的人会以为已有这层保护。
11. **`kNoStdioInitialization` 下 `process.stdout`/`stderr` 的行为没有测试。**
    `impl/node/jsb_node.cpp:124` 关掉了 stdio 初始化，`console` 也被换成引擎日志实现
    （`bridge/jsb_essentials.cpp:253`），但业务代码一旦直接写 `process.stdout.write`
    或用 `node:child_process` 的 `inherit`，行为未定义。建议加用例或直接封掉。
12. **`NODE_OPTIONS` 被显式屏蔽，用户无法注入 Node 参数。**
    `impl/node/jsb_node.cpp:127` 用 `kDisableNodeOptionsEnv`。这是有意的（避免宿主环境变量影响引擎），
    但也意味着没有官方通道调 Node 行为（例如 GC 相关参数）。
13. **调试器在 release 完全不存在。**
    `jsb.config.h:25` 把 `JSB_WITH_DEBUGGER` 绑在 `JSB_DEBUG` 上，`bridge/jsb_debugger.cpp:548`
    是禁用分支。发布版想远程排障没有手段。
14. **android / ios / web 没有运行时验收。**
    CI 里带 `[jsb]*` 的只有 linux/macos/windows（见第 12 节）。android/ios 只保证编过，
    Node 相关行为（尤其 worker、ICU、JIT-less）要在真机验证。
15. **Node 包的版本验收只有一条日志。**
    目前唯一现场证据是启动时的 `NODE_VERSION` 与 `Runtime: v8-...`
    （`impl/node/jsb_node.cpp:160`、`weaver/jsb_script_language.cpp:85`）。
    `jsb_version.h:6`-`:8` 里的 GodotJS 版本号（1.4.5）与 `package.json:3` 一致，但它是手工维护的，
    不能用来核对 Node/V8 层。
16. **两处过时注释会误导人。**
    `docs/HANDOFF-WORKER-MESSAGE-RACE.md`（未纳入版本库）整篇描述已删除的自定义 Worker 实现
    （`_on_worker_message` 之类在代码里已不存在），文件里的行号与路径全部对不上；
    `weaver/jsb_script.cpp:558` 的 TODO 仍在说 "reloading script instances in worker threads"。
17. **`reload_tool_script` 是空实现。**
    `weaver/jsb_script_language.cpp:305`、`:308` 直接忽略并打 TODO。编辑器里热重载工具脚本不会生效。
18. **依赖包名单写错是静默失效，不报错。**
    `SCsub:74` 自己就写着：名字对不上只让 `JSB_WITH_LWS` 变 0，引擎照编。
    `6fbe299` 修的是已经写错的两个平台，但机制没变：新增平台或者依赖包改目录名，
    现象只是“调试器连不上”，没有任何日志提示。建议名单没命中时至少打一条 WARNING。
