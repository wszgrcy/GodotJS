import { spawn, spawnSync } from "node:child_process";
import { createSocket } from "node:dgram";
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { createServer, Server as HttpServer } from "node:http";
import { basename, dirname, extname, join, relative, resolve } from "node:path";
import { tmpdir } from "node:os";
import { fileURLToPath } from "node:url";

import { pickFreeDebuggerPort, waitForListener, writeOverrideSettings } from "./debugger-port.mts";

const __filename: string = fileURLToPath(import.meta.url);
const __dirname: string = dirname(__filename);

const moduleRoot: string = resolve(__dirname, "../..");
const projectPath: string = join(moduleRoot, "tests/project");
const testsBinDir: string = join(moduleRoot, "tests/bin");

/** 这个目录看着像引擎源码树吗（现场编引擎要在它底下跑 scons） */
function looksLikeGodotRoot(candidate: string) {
    return existsSync(join(candidate, "SConstruct"));
}

/**
 * 引擎源码树在哪。
 *
 * 仓库通常被符号链接到 `<引擎根>/modules/GodotJS`，但 Node 读自身路径时会先把符号链接换成真实路径，
 * 所以「从本模块往上退两级」这条老规则在符号链接的布局下会算到别处去。按这三条依次试：
 * 1. `GODOT_ROOT` 显式指定的目录；
 * 2. `GODOT` 那份引擎二进制通常就编在引擎树里（`<引擎根>/bin/`），从它往上退两级；
 * 3. 老规则：本模块的上一级的上一级（仓库直接 clone 成 `modules/GodotJS` 时成立）。
 */
function resolveGodotRoot(): string {
    const candidates: string[] = [];

    if (process.env.GODOT_ROOT) {
        candidates.push(resolve(process.env.GODOT_ROOT));
    }

    if (process.env.GODOT) {
        candidates.push(resolve(process.env.GODOT, "..", ".."));
    }

    candidates.push(resolve(moduleRoot, "..", ".."));

    for (const candidate of candidates) {
        if (looksLikeGodotRoot(candidate)) {
            return candidate;
        }
    }

    throw new Error(
        `cannot find the godot source tree (no SConstruct under any of: ${candidates.join(", ")}). ` +
        "Set GODOT_ROOT to the engine checkout, or point GODOTJS_WEB_TEMPLATE at a built web template.",
    );
}

// 只有现场编引擎时才需要引擎树，用现成产物跑的时候别在启动路上就把人拦下。
let godotRootCache: string | null = null;
function godotRoot(): string {
    if (godotRootCache === null) {
        godotRootCache = resolveGodotRoot();
    }
    return godotRootCache;
}

/**
 * 不报错的版次：没引擎树就返回 null。
 *
 * 找“手头哪个二进制能用”这类候选扫描，找不到引擎树只能算少一个来源；CI 只下载构建产物
 * 跑测时就没有引擎源码，拿它当必须存在的东西会把已经备好的产物一起否掉。
 * 真需要现场编引擎的那几处仍然用 godotRoot()，让它照原样报错。
 */
function godotRootOrNull(): string | null {
    try {
        return godotRoot();
    } catch {
        return null;
    }
}

function godotBinDir(): string {
    const root = godotRoot();
    return join(root, "bin");
}

function godotBinDirOrNull(): string | null {
    const root = godotRootOrNull();
    return root === null ? null : join(root, "bin");
}
const testSentinel: string = "GODOTJS_TEST_PROJECT_COMPLETED";
const testFailureSentinelPrefix: string = "GODOTJS_TEST_PROJECT_FAILED:";
// 浏览器刚起来时第一条 CDP 请求的等待上限（毫秒）
const browserHandshakeTimeoutMs: number = 60000;
const hostFailurePatterns: RegExp[] = [
    /\[jsb]\[Error]\s+exception thrown in function:/i,
    /^Uncaught\s+Error:/im,
    // 脚本类装载时“从默认对象读/翻译属性初值”失败就会刷这两行。
    // 只登记了属性、类上没给初值是合法用法（引擎静默按该类型的空值处理），
    // 真出问题时这里必须响，不然默认值错了也没人知道。
    /failed to (read|translate) the default value of/i,
];

const hostPlatform: string = process.platform;
const hostArch: string = process.arch === "arm64" ? "arm64" : "x86_64";

const isWindows: boolean = hostPlatform === "win32";
const isLinux: boolean = hostPlatform === "linux";
const isMac: boolean = hostPlatform === "darwin";

const hostSconsPlatform: string | null = isMac ? "macos" : isLinux ? "linuxbsd" : isWindows ? "windows" : null;

if (!hostSconsPlatform) {
    throw new Error(`Unsupported host platform: ${hostPlatform}`);
}

const hostVulkanArgs: string[] = [];

if (process.env.VULKAN_SDK_PATH) {
    const vulkanSdkPath = process.env.VULKAN_SDK_PATH;

    if (!existsSync(vulkanSdkPath)) {
        throw new Error(`specified VULKAN_SDK_PATH does not exist: ${vulkanSdkPath}`);
    }

    hostVulkanArgs.push(`vulkan_sdk_path=${vulkanSdkPath}`);
}

const webBootstrapFailurePatterns = [
    /features required to run Godot projects on the Web are missing/i,
    /WebGL2 - Check web browser configuration and hardware support/i,
];

const runtimeAliasMap = new Map<string, string[]>([
    ["all", ["host-node", "web-browser"]],
    ["host", ["host-node"]],
    ["web", ["web-browser"]],
]);
const selectableRuntimeNames = new Set<string>(runtimeAliasMap.get("all"));

interface RunCommandOptions {
    cwd?: string;
    env?: NodeJS.ProcessEnv;
}

interface StaticServer {
    server: HttpServer;
    port: number;
    close: () => Promise<void>;
}

interface TestResult {
    runtime: string;
    status: "PASS" | "FAIL";
    error?: string;
}

function readCliArgValue(flagName: string) {
    const inlinePrefix = `${flagName}=`;

    for (let i = 0; i < process.argv.length; i++) {
        const token = process.argv[i];

        if (token === flagName) {
            const next = process.argv[i + 1];

            if (typeof next === "string" && !next.startsWith("--")) {
                return next;
            }

            return "";
        }

        if (token?.startsWith(inlinePrefix)) {
            return token.slice(inlinePrefix.length);
        }
    }

    return null;
}

function parseRuntimeFilterArg() {
    const raw = readCliArgValue("--runtimes") ?? readCliArgValue("--runtime-whitelist") ?? readCliArgValue("--runtime");

    if (raw === null) {
        return null;
    }

    const requested = raw
        .split(",")
        .map((token) => token.trim())
        .filter((token) => token.length > 0);

    if (requested.length === 0) {
        throw new Error("--runtimes was provided but no runtime names were supplied");
    }

    const expanded = new Set<string>();

    for (const token of requested) {
        if (runtimeAliasMap.has(token)) {
            for (const aliasTarget of runtimeAliasMap.get(token)!) {
                expanded.add(aliasTarget);
            }
            continue;
        }

        if (!selectableRuntimeNames.has(token)) {
            throw new Error(`unknown runtime selector: ${token}`);
        }

        expanded.add(token);
    }

    return expanded;
}

function collectFailureSentinelLines(output: string) {
    return output
        .split(/\r?\n/)
        .filter((line) => line.includes(testFailureSentinelPrefix));
}

function runCommand(label: string, command: string, args: string[], options: RunCommandOptions = {}) {
    const commandLine = [command, ...args].join(" ");

    console.log(`\n[run] ${label}`);
    console.log(commandLine);

    const result = spawnSync(command, args, {
        cwd: options.cwd ?? moduleRoot,
        env: { ...process.env, ...(options.env ?? {}) },
        stdio: "pipe",
        encoding: "utf-8",
        shell: false,
    });

    const combinedOutput = `${result.stdout ?? ""}${result.stderr ?? ""}`;

    if (combinedOutput.trim().length > 0) {
        console.log(combinedOutput.trimEnd());
    }

    if (result.status !== 0) {
        throw new Error(`${label} failed with exit code ${String(result.status)}`, {
            cause: combinedOutput,
        });
    }

    return combinedOutput;
}

/**
 * 调试端口：每起一个引擎进程，现挑一个空闲端口给它。挑端口、写 override.cfg 这些手法
 * 在 scripts/test/debugger-port.mts，跟编辑器界面自动化用的是同一份。
 *
 * 端口由项目设置 `GodotJS/runtime/debugger/debugger_port` 说了算（默认 0 = 引擎自己挑一个空闲端口）。
 * 测试这边仍然自己挑一个具体号码递进去，为的是把“端口号本身”也纳入核对：递进去的号码与引擎
 * 日志报出来的号码必须对得上。上一个进程还没退干净、同机器上别的引擎已经开着调试口这类事，
 * 在写死端口（以前是 9229）的时候会让这份引擎测到别人那份调试口，读回来的东西对不上（表现是
 * 「Cannot find default execution context」）。
 */
const projectOverrideConfigPath: string = join(projectPath, "override.cfg");

/**
 * 把端口递给引擎：引擎只从项目设置读这个值，所以临时写一份测试工程的 override.cfg。
 *
 * `override.cfg` 是引擎自带的机制，启动时排在 project.godot 之后合并，同名设置以它为准，
 * 于是不必去改仓库里跟踪的 project.godot。
 */
function writeDebuggerPortOverride(port: number): () => void {
    return writeOverrideSettings(
        projectOverrideConfigPath,
        `[GodotJS]\n\nruntime/debugger/debugger_port=${String(port)}\n`,
    );
}

/**
 * 起一个会拉起引擎的进程，先给它挑一个空闲调试端口。
 *
 * 直接跑引擎、还是像 `pnpm build` 那样由脚本间接把引擎拉起来，都从这儿走。
 * 要把端口号本身也纳入核对的用例（调试通道那两步）走 `withFreeDebuggerPort`。
 */
async function runWithFreeDebuggerPort(
    label: string,
    command: string,
    args: string[],
    options: RunCommandOptions = {},
): Promise<string> {
    return withFreeDebuggerPort(label, (port) => runCommand(label, command, args, options));
}

/** 挑一个空闲端口交给 `use`，用完（哪怕出了错）把 override.cfg 改回去 */
async function withFreeDebuggerPort<T>(label: string, use: (port: number) => T | Promise<T>): Promise<T> {
    const port = await pickFreeDebuggerPort(label);
    const restore = writeDebuggerPortOverride(port);

    try {
        return await use(port);
    } finally {
        restore();
    }
}

/**
 * 用另一个进程把调试端口占住，交回一个“收摊”的函数。
 *
 * 占位用的是真的 Node 调试器（--inspect）：它报的 /json/version 与 /json/list 跟引擎那份长得
 * 一模一样，只有里面的暗号与进程号对不上 —— 就是“上一个调试口还没退干净”那个现场。
 * 收摊函数必须在 finally 里叫上，别把占位的进程留在机器上。
 */
function startForeignDebuggerOn(port: number): () => void {
    const child = spawn(process.execPath, ["--inspect=127.0.0.1:" + String(port), "-e", "setInterval(() => {}, 1000);"], {
        stdio: "ignore",
    });

    // 拉不起来就先把错留到下面“等端口上有人监听”那一步报，那里说得清是哪个端口、等了多久。
    child.on("error", () => {});

    return () => {
        if (child.exitCode === null && child.signalCode === null) {
            child.kill("SIGKILL");
        }
    };
}

/**
 * 起一个引擎进程并收齐它的输出，给需要同时跑好几个引擎的用例用（runCommand 是等一个跑完才走下一个）。
 *
 * 退出码非 0 不在这里直接判死：输出一照样交回去，让调用处去读两边报的端口，否则一份出点事只能看到一个尾巴。
 */
function startEngineInstance(label: string, command: string, args: string[], options: RunCommandOptions = {}): Promise<{ output: string; status: number | null }> {
    return new Promise((resolve, reject) => {
        console.log(`\n[run] ${label}`);
        console.log([command, ...args].join(" "));

        const child = spawn(command, args, {
            cwd: options.cwd ?? moduleRoot,
            env: { ...process.env, ...(options.env ?? {}) },
            stdio: ["ignore", "pipe", "pipe"],
        });

        let output = "";
        child.stdout.setEncoding("utf-8");
        child.stderr.setEncoding("utf-8");
        child.stdout.on("data", (chunk: string) => {
            output += chunk;
        });
        child.stderr.on("data", (chunk: string) => {
            output += chunk;
        });

        child.on("error", (error) => reject(new Error(`${label} 没起起来：${String(error)}`)));
        child.on("close", (status) => {
            console.log(output.trimEnd());
            resolve({ output, status });
        });
    });
}

/** 现抓一个空闲的 UDP 端口给 ENet 用（占用与释放都在毫秒级，留给双进程自己绑） */
function pickFreeUdpPort(): Promise<number> {
    return new Promise((resolvePromise, rejectPromise) => {
        const socket = createSocket("udp4");
        socket.on("error", rejectPromise);
        socket.bind(0, "127.0.0.1", () => {
            const port = (socket.address() as { port: number }).port;
            socket.close(() => resolvePromise(port));
        });
    });
}

function listBinFiles() {
    const binDir = godotBinDirOrNull();

    if (binDir === null || !existsSync(binDir)) {
        return [];
    }

    return readdirSync(binDir).map((name) => join(binDir, name));
}

function findNewestFile(predicate: (filePath: string) => boolean) {
    const files = listBinFiles();
    let newest: null | { filePath: string; mtimeMs: number } = null;

    for (const filePath of files) {
        if (!predicate(filePath)) {
            continue;
        }

        const mtimeMs = statSync(filePath).mtimeMs;

        if (newest === null || mtimeMs > newest.mtimeMs) {
            newest = { filePath, mtimeMs };
        }
    }

    return newest?.filePath ?? null;
}

function hostBinaryPredicate(filePath: string) {
    const name = basename(filePath);

    if (isMac) {
        return /^godot\.macos\.editor/.test(name) && !name.endsWith(".app");
    }

    if (isLinux) {
        return /^godot\.linuxbsd\.editor/.test(name);
    }

    return /^godot\.windows\.editor/.test(name) && name.endsWith(".exe");
}

/**
 * 这份引擎能导包吗（是 editor 构建吗）。
 *
 * 导出（`--export-debug`）只在 editor 构建里存在：拿 template_debug 那份去导出，引擎会把这个参数当
 * 不认识，转身把项目当游戏跑一遍然后退出码 0 —— 发布目录里一个文件都没有，测试只能等到超时。
 * `--version` 两种构建一模一样，只有 `--help` 的选项图例写着这份构建是什么。
 */
function isEditorBuild(binaryPath: string): boolean {
    const result = spawnSync(binaryPath, ["--help"], { encoding: "utf-8" });
    const output = `${result.stdout ?? ""}${result.stderr ?? ""}`;
    return /this build =\s*editor/i.test(output);
}

/**
 * 找出那份能导包的引擎。导出浏览器包要先在主机上跑一遍导出，这一步必须要 editor 构建。
 *
 * 依次试：`GODOTJS_EDITOR` 显式指定的 → `GODOT` 指的那份（它本身是 editor 构建时）→
 * 引擎产物目录里的 editor 构建 → `tests/bin` 下拷来的主机档宿主。
 */
function resolveExportBinary(hostBinaryPath: string | null): string {
    const candidates: { path: string; why: string }[] = [];

    if (process.env.GODOTJS_EDITOR) {
        candidates.push({ path: resolve(process.env.GODOTJS_EDITOR), why: "GODOTJS_EDITOR" });
    }

    if (hostBinaryPath) {
        candidates.push({ path: hostBinaryPath, why: "the host runtime binary" });
    }

    if (process.env.GODOT) {
        const sibling = findNewestFile(hostBinaryPredicate);
        const siblingDir = godotBinDirOrNull();

        if (sibling && siblingDir !== null) {
            candidates.push({ path: sibling, why: `the editor build next to GODOT (${siblingDir})` });
        }
    }

    if (existsSync(testsBinDir)) {
        const copied = readdirSync(testsBinDir).find((name) => name.startsWith("godot-host-"));

        if (copied) {
            candidates.push({ path: join(testsBinDir, copied), why: "the host runtime binary copied into tests/bin" });
        }
    }

    const tried: string[] = [];

    for (const candidate of candidates) {
        if (!existsSync(candidate.path)) {
            tried.push(`${candidate.path} (${candidate.why}) — 文件不在`);
            continue;
        }

        if (!isEditorBuild(candidate.path)) {
            tried.push(`${candidate.path} (${candidate.why}) — 不是 editor 构建，导不了包`);
            continue;
        }

        return candidate.path;
    }

    throw new Error(
        "web export needs an editor build of the engine (a template build silently ignores --export-debug and \n" +
        `exports nothing). tried:\n  ${tried.join("\n  ") || "nothing"}\n` +
        "Set GODOTJS_EDITOR to an editor build, or build one: scons platform=<platform> target=editor dev_build=yes",
    );
}

function expectedWebTemplateNameForRuntime(runtimeName: string) {
    return `godot.web.template_debug.wasm32.dlink.${webBuildSuffix}.zip`;
}

/** web 模板的 extra_suffix：模板文件名里那一段，也是重编命令里的那一个参数 */
const webBuildSuffix = "web-browser";

/**
 * 现场编 web 模板的 scons 参数。
 *
 * 抽成一个函数是为了“报错里写的命令”与“真去编的时候用的命令”不会写成两份、然后互相跑偏。
 */
function webTemplateSconsArgs(): string[] {
    return [
        "platform=web",
        "target=template_debug",
        // dlink 必须开：浏览器那侧的桥靠 wasm 函数表拿 C++ 函数地址（Godot 只在 dlink 这档开
        // -sLINKABLE/EXPORT_ALL），不开的话 jsbi_init 递过去的是普通地址，取函数会直接报错。
        "dlink_enabled=yes",
        // 调试符号关掉（与 CI 的 build_web.yml 一致）：开着符号编出的主 wasm V8 验证不过，
        // 产物也从 10MB 跑到 500MB。
        "debug_symbols=no",
        "threads=yes",
        `extra_suffix=${webBuildSuffix}`,
        ...hostVulkanArgs,
    ];
}

/** 会编进 web 模板的源码后缀：只比这些，比扫整棵树准，也不会被无关文件弄得天天“过期” */
const webTemplateSourceExtensions = new Set([".cpp", ".h", ".hpp", ".c", ".cc", ".inl", ".js", ".py"]);

/** 扫源码时跳过的目录：构建产物、依赖、文档与测试素材都不编进模板 */
const webTemplateScanSkips = new Set([
    ".git",
    ".godot",
    "bin",
    "node_modules",
    "__pycache__",
    "tests",
    "test",
    "docs",
    "doc",
    "typings",
    "out",
    "dist",
    "imported",
]);

/**
 * 找出一个目录树里改动时间最晚的那个源码文件。
 *
 * scons 每编一次都会重写 `*.gen.*`（像 jsb.gen.h、register_module_types.gen.cpp），
 * 那些是产物不是源码，跟着比会把“只是重编过一次主机引擎”误判成模板过期，所以跳过。
 */
function newestSourceUnder(root: string): { file: string; mtimeMs: number } | null {
    let newest: { file: string; mtimeMs: number } | null = null;

    const walk = (dir: string) => {
        for (const entry of readdirSync(dir, { withFileTypes: true })) {
            if (entry.name.startsWith(".") || webTemplateScanSkips.has(entry.name)) {
                continue;
            }

            const fullPath = join(dir, entry.name);

            if (entry.isDirectory()) {
                walk(fullPath);
                continue;
            }

            if (!entry.isFile() || entry.name.includes(".gen.")) {
                continue;
            }

            const dot = entry.name.lastIndexOf(".");

            if (dot < 0 || !webTemplateSourceExtensions.has(entry.name.slice(dot))) {
                continue;
            }

            const mtimeMs = statSync(fullPath).mtimeMs;

            if (newest === null || mtimeMs > newest.mtimeMs) {
                newest = { file: fullPath, mtimeMs };
            }
        }
    };

    walk(root);

    return newest;
}

function formatMtime(mtimeMs: number): string {
    return new Date(mtimeMs).toISOString().replace("T", " ").slice(0, 19);
}

/** emsdk 的激活命令：能找到就写原文，找不到就让人自己按本机方式把 emcc 放进 PATH */
function emsdkSetupHint(): string {
    const candidates = [process.env.EMSDK ? join(process.env.EMSDK, "emsdk_env.sh") : "", "/opt/emsdk/emsdk_env.sh"];

    for (const candidate of candidates) {
        if (candidate.length > 0 && existsSync(candidate)) {
            return `source ${candidate} && `;
        }
    }

    return "（先把 emsdk 激活、让 emcc 在 PATH 里，再跑） ";
}

/**
 * 模板过期就当场停手，不拿旧 wasm 继续跑。
 *
 * 浏览器档跑的是模板包里那份 wasm。模板比源码旧，跑的就是上一版引擎：新写的断言在旧 wasm
 * 上失败，报出来的是一个根本不存在的问题（真踩过的坑：script-property 那条被旧模板判负，
 * 手工重编模板才过）。自动重编没放进矩阵的理由有两个：一是 `--skip-builds` 的本意就是“不要编”，
 * 把它变成“可能编上半小时”会把矩阵的超时撞穿；二是没装 emsdk 的机器（包括 CI 只跑产物那一步）
 * 会因为重编多出一个看机器脸色的失败。所以这里只做一个判断：源码里只要有一个文件比模板新，
 * 就直接报错退出，并把重编命令原文写上去。
 */
function assertWebTemplateFresh(templatePath: string): void {
    const templateMtimeMs = statSync(templatePath).mtimeMs;
    const roots: string[] = [moduleRoot];
    let engineRoot: string | null = null;
    let scanNote = "";

    try {
        engineRoot = godotRoot();
        roots.push(engineRoot);
    } catch {
        scanNote = "（没找到引擎源码树，这一轮只按 GodotJS 模块的源码比；要一并比引擎源码就设 GODOT_ROOT）";
    }

    let newest: { file: string; mtimeMs: number } | null = null;

    for (const root of roots) {
        const found = newestSourceUnder(root);

        if (found !== null && (newest === null || found.mtimeMs > newest.mtimeMs)) {
            newest = found;
        }
    }

    if (newest === null) {
        throw new Error(
            `${templatePath}：在 ${roots.join("、")} 里没找到一个可比较的源码文件，` +
            "这条保质期核对没法放行（扫的是会编进模板的 .cpp/.h/.js/.py）",
        );
    }

    if (newest.mtimeMs <= templateMtimeMs) {
        console.log(
            `[web template] 保质期核对通过：模板（${formatMtime(templateMtimeMs)}）不比源码里改动最晚的那一处旧` +
            `（${newest.file}，${formatMtime(newest.mtimeMs)}）${scanNote}`,
        );
        return;
    }

    const whereToBuild = engineRoot !== null ? `在引擎源码树 ${engineRoot} 下跑` : "在引擎源码树下跑";
    const templateLandsIn = godotBinDirOrNull() ?? "<引擎产物目录 bin>";

    throw new Error(
        `web 模板过期，不能拿它跑浏览器档：\n` +
        `  模板  ${templatePath}，改动时间 ${formatMtime(templateMtimeMs)}\n` +
        `  源码  ${newest.file}，改动时间 ${formatMtime(newest.mtimeMs)}，比模板新\n` +
        `拿旧 wasm 跑新断言，测的是上一版引擎，报出来的问题当不得真。重编一份（下面这条参数与矩阵 build web 那一步同源）：\n` +
        `  ${whereToBuild}：${emsdkSetupHint()}scons ${webTemplateSconsArgs().join(" ")}\n` +
        `编完的模板在 ${join(templateLandsIn, expectedWebTemplateNameForRuntime("browser"))}；` +
        `去掉 --skip-builds 重跑矩阵会自己编并拷到 tests/bin，也可以拿 GODOTJS_WEB_TEMPLATE 指向一份已经编好的新模板（它同样要过这条核对）。`,
    );
}

function ensureDir(path: string) {
    mkdirSync(path, { recursive: true });
}

function copyArtifact(sourcePath: string, targetName: string) {
    ensureDir(testsBinDir);
    const targetPath = join(testsBinDir, targetName);
    copyFileSync(sourcePath, targetPath);
    return targetPath;
}

function detectBrowserExecutable() {
    if (process.env.GODOTJS_TEST_BROWSER) {
        return process.env.GODOTJS_TEST_BROWSER;
    }

    const candidates: string[] = [];

    if (isMac) {
        candidates.push(
            "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
            "/Applications/Chromium.app/Contents/MacOS/Chromium"
        );
    } else if (isLinux) {
        candidates.push("google-chrome", "chromium-browser", "chromium");
    } else if (isWindows) {
        candidates.push(
            "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
            "C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe"
        );
    }

    for (const candidate of candidates) {
        if (candidate.includes("/") || candidate.includes("\\")) {
            if (existsSync(candidate)) {
                return candidate;
            }
            continue;
        }

        const check = spawnSync(isWindows ? "where" : "which", [candidate], { encoding: "utf-8" });

        if (check.status === 0) {
            const match = check.stdout.trim().split(/\r?\n/)[0];

            if (match) {
                return match;
            }
        }
    }
    return null;
}

/** 跑完一个引擎进程后，用项目统一的 sentinel 定成败。 */
function assertProjectRunPassed(label: string, output: string) {
    if (!output.includes(testSentinel)) {
        throw new Error(`${label} did not reach sentinel log: ${testSentinel}`);
    }

    const failureLines = collectFailureSentinelLines(output);
    if (failureLines.length > 0) {
        throw new Error(`${label} reported failure sentinel(s): ${failureLines.join(" | ")}`);
    }
}

async function runHostProject(label: string, binaryPath: string) {
    await runWithFreeDebuggerPort(`${label} generate-types`, binaryPath, ["--headless", "--editor", "--generate-types", "--path", projectPath], {
        cwd: projectPath,
    });

    checkGeneratedTypeScriptDeclarations(`${label} generate-types`);

    const output = await runWithFreeDebuggerPort(
        `${label} run`,
        binaryPath,
        ["--audio-driver", "Dummy", "--headless", "--path", projectPath],
        { cwd: projectPath }
    );

    assertProjectRunPassed(`${label} run`, output);

    const matchedFailurePatterns = hostFailurePatterns
        .filter((pattern) => pattern.test(output))
        .map((pattern) => String(pattern));

    if (matchedFailurePatterns.length > 0) {
        throw new Error(`${label} matched host failure pattern(s): ${matchedFailurePatterns.join(", ")}`);
    }

    // 定时器时钟：把定时器场景当主场景单独起一个进程。首帧猛推只在进程的第一帧看得见，
    // 挂在 start.ts 的场景清单里测不到（带 bug 的引擎跑完整套清单是过的）。
    const timerOutput = await runWithFreeDebuggerPort(
        `${label} timer clock`,
        binaryPath,
        ["--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/timer/TimerClock.tscn"],
        { cwd: projectPath }
    );

    assertProjectRunPassed(`${label} timer clock`, timerOutput);

    // 调试通道：调试客户端一连上就会拖慢同进程里的脚本装载，而后台线程装载脚本的用例（top-level、
    // reject）也在同一轮里跑，两件事挤一个进程会互相拖累，所以单独起一个进程测。
    const debugOutput = await withFreeDebuggerPort(`${label} debug channel`, (port) => {
        const output = runCommand(
            `${label} debug channel`,
            binaryPath,
            ["--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/debug/Debug.tscn"],
            { cwd: projectPath }
        );

        // 端口空着那一路：引擎报的监听地址必须就是给它的这个端口，而且是 Node 自己报的那份地址
        // （带调试目标编号），不是引擎拼一个字符串糊上去的。
        const listenLine = `node: DevTools listens on ws://127.0.0.1:${String(port)}/`;
        if (!output.includes(listenLine)) {
            throw new Error(
                `${label} debug channel: 输出里找不到「${listenLine}」——引擎没把“调试口真的开了”报出来，` +
                "或者报的地址不是给它的这个端口",
            );
        }

        return output;
    });

    assertProjectRunPassed(`${label} debug channel`, debugOutput);

    // 调试口被别的进程占住：引擎不能装成“调试口已经开好了”。
    // 先拿一个空闲端口，用一个真的 Node 调试器把它占走，再拿同一个端口起引擎：引擎那边必须
    // 判失败、把哪个端口与原因写进日志，日志里不许出现那句“在监听”的谎报；场景那一边
    // （res://tests/debug/DebugPortBusy.tscn）核对端口上那份调试口确实不是本进程的。
    let busyPort = 0;
    const busyOutput = await withFreeDebuggerPort(`${label} debug port busy`, async (port) => {
        busyPort = port;
        const stopOccupant = startForeignDebuggerOn(port);

        try {
            await waitForListener(port, `${label} debug port busy`);

            return runCommand(
                `${label} debug port busy`,
                binaryPath,
                ["--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/debug/DebugPortBusy.tscn"],
                { cwd: projectPath }
            );
        } finally {
            stopOccupant();
        }
    });

    assertProjectRunPassed(`${label} debug port busy`, busyOutput);

    // 谎报（“DevTools 在这个端口监听”）一旦出现，就说明引擎又回到“没绑上也报成功”的老毛病。
    if (busyOutput.includes("DevTools listens on")) {
        throw new Error(
            `${label} debug port busy: 调试端口 ${String(busyPort)} 明明被别的进程占着，` +
            "引擎的输出里却出现了「DevTools listens on」——调试口没真绑上，不该报这句",
        );
    }

    // 失败原因得把“哪个端口、为什么”说全，只说一句“开不了”不够用。
    const busyReasonLine = `node: the debugger did not start: 127.0.0.1:${String(busyPort)} is already in use`;
    if (!busyOutput.includes(busyReasonLine)) {
        throw new Error(
            `${label} debug port busy: 输出里找不到「${busyReasonLine}」——引擎没把“这个端口拿不到、调试口没开成”报出来`,
        );
    }

    // 多开引擎：同一台机器上同时开着两份引擎是常态（改代码的一份、跑测试的一份），两边的调试口
    // 都得开起来，而且各开各的。这一步不写 override.cfg，端口就是默认的 0，让引擎自己挑。
    // 两份进程在脚本里互相等到对方到场（等不到就判负），所以两边都跑过了就说明它们真的同时开着；
    // 端口写死时这一步必红：后起的那份拿不到端口，调试口开不起来，也等不到对方。
    const rendezvousDir = mkdtempSync(join(tmpdir(), "jsb-debug-two-"));
    const twoInstancesArgs = [
        "--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/debug/DebugTwoInstances.tscn",
    ];

    const twoInstances = await Promise.all([
        startEngineInstance(`${label} debug two instances A`, binaryPath, twoInstancesArgs, {
            cwd: projectPath,
            env: { JSB_DEBUG_INSTANCE: "A", JSB_DEBUG_RENDEZVOUS: rendezvousDir },
        }),
        startEngineInstance(`${label} debug two instances B`, binaryPath, twoInstancesArgs, {
            cwd: projectPath,
            env: { JSB_DEBUG_INSTANCE: "B", JSB_DEBUG_RENDEZVOUS: rendezvousDir },
        }),
    ]);
    rmSync(rendezvousDir, { recursive: true, force: true });

    const twoInstancesReports: Array<{ tag: string; port: number; peerTag: string; peerPort: number }> = [];

    for (const [index, instance] of twoInstances.entries()) {
        const name = index === 0 ? "A" : "B";

        if (instance.status !== 0) {
            throw new Error(
                `${label} debug two instances ${name}: 退出码 ${String(instance.status)}——多开引擎时这一份没能把自己的调试口开起来（见上面它的输出）`,
            );
        }

        assertProjectRunPassed(`${label} debug two instances ${name}`, instance.output);

        const report = /TWO-INSTANCE (\S+) pid=\d+ port=(\d+) peer=(\S+) peer_port=(\d+)/.exec(instance.output);
        if (report === null) {
            throw new Error(`${label} debug two instances ${name}: 输出里找不到「TWO-INSTANCE ... port=... peer_port=...」那行，两边没把各自的端口报出来`);
        }

        twoInstancesReports.push({ tag: report[1], port: Number(report[2]), peerTag: report[3], peerPort: Number(report[4]) });
    }

    const [reportA, reportB] = twoInstancesReports;
    if (reportA.port === reportB.port) {
        throw new Error(`${label} debug two instances: 两份引擎的调试口开在同一个端口 ${String(reportA.port)}，引擎挑端口时没躲开已经在用的端口`);
    }
    // 两边看到的对方端口必须是对方自己报的那个号，认错了人（比如都连到了自己）就不算数。
    if (reportA.peerTag === reportA.tag || reportA.peerPort !== reportB.port || reportB.peerTag === reportB.tag || reportB.peerPort !== reportA.port) {
        throw new Error(
            `${label} debug two instances: 两份引擎没认对对方 —— A(${String(reportA.port)}) 说对方是 ${reportA.peerTag}:${String(reportA.peerPort)}，` +
            `B(${String(reportB.port)}) 说对方是 ${reportB.peerTag}:${String(reportB.peerPort)}`,
        );
    }
    console.log(`${label} debug two instances: 两份引擎各自开到 ${String(reportA.port)} / ${String(reportB.port)}，互相也只认得对方的那个端口`);

    // 联机 RPC 注册语义（res://tests/rpc/Rpc.tscn）：同时起两份引擎，用 ENet 在 127.0.0.1 联机，
    // 双向调用核对注册配置语义（只写模式的调用、裸写等价 authority、rpcId 驼峰别名等，
    // 用例细节在场景脚本里）。两边都跑完全部用例并做完收尾握手才算过；任何一边判负这一步就红。
    // 服务器先起、隔一会儿客户端再来，避免客户端在服务器还没开始监听前就把重试窗口耗掉；
    // 端口现抓空闲号码，两份进程用同一个。
    const rpcPort = await pickFreeUdpPort();
    const rpcArgs = [
        "--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/rpc/Rpc.tscn",
    ];

    const rpcServerPromise = startEngineInstance(`${label} rpc server`, binaryPath, rpcArgs, {
        cwd: projectPath,
        env: { JSB_RPC_ROLE: "server", JSB_RPC_PORT: String(rpcPort) },
    });
    await new Promise((sleepResolve) => setTimeout(sleepResolve, 1500));
    const [rpcServerInstance, rpcClientInstance] = await Promise.all([
        rpcServerPromise,
        startEngineInstance(`${label} rpc client`, binaryPath, rpcArgs, {
            cwd: projectPath,
            env: { JSB_RPC_ROLE: "client", JSB_RPC_PORT: String(rpcPort) },
        }),
    ]);

    for (const [roleName, instance] of [["server", rpcServerInstance], ["client", rpcClientInstance]] as const) {
        if (instance.status !== 0) {
            throw new Error(`${label} rpc ${roleName}: 退出码 ${String(instance.status)}——双进程联机 RPC 用例这半边没跑过（见上面它的输出）`);
        }
        // 场景单进程（没拿到环境变量）时会打一行 SKIP 后直接报成功，这里要排除那种空跑：
        // 环境变量没传到进程就当场报，免得两个 SKIP 冒充一份通过的联机用例。
        if (instance.output.includes("RPC SKIP")) {
            throw new Error(`${label} rpc ${roleName}: 场景报的是跳过（RPC SKIP），环境变量 JSB_RPC_ROLE / JSB_RPC_PORT 没生效`);
        }
        assertProjectRunPassed(`${label} rpc ${roleName}`, instance.output);
    }
    console.log(`${label} rpc: 双进程在 127.0.0.1:${String(rpcPort)} 上联机，两边的联机 RPC 用例全部跑过`);

    // 退出钩子：要验的是“引擎收摊之后发生了什么”（process.on('exit') 跑没跑、钩子里造的未处理
    // 拒结报没报出来），这些行在哨兵之后，只有把本场景当主场景单独起一个进程才看得见。
    const processExitOutput = await runWithFreeDebuggerPort(
        `${label} process exit`,
        binaryPath,
        ["--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/process-exit/ProcessExit.tscn"],
        { cwd: projectPath }
    );

    assertProjectRunPassed(`${label} process exit`, processExitOutput);

    for (const [needle, missingMeans] of [
        ["PROCESS-EXIT-HOOK ran with exit code 0", "引擎收摊时没把脚本的 process.on('exit') 钩子跑掉"],
        ["unhandled promise rejection: Error: jsbexit-in-exit-hook", "退出钩子里刚造出来的未处理拒结被吐掉了"],
    ] as Array<[string, string]>) {
        if (!processExitOutput.includes(needle)) {
            throw new Error(`${label} process exit: 输出里找不到「${needle}」——${missingMeans}`);
        }
    }

    // NODE_OPTIONS：引擎创建 Node 环境时明确不读这个环境变量，要验就只能从进程外面把它设进去。
    // 三个参数都是故意捣乱的：--max-http-header-size 与 --title 都能从脚本里读回效果，
    // --not-a-real-flag-jsb 是 node 不认识的参数（真读了，进程根本启动不了，哨兵就印不出来）。
    const nodeOptionsOutput = await runWithFreeDebuggerPort(
        `${label} node options`,
        binaryPath,
        ["--audio-driver", "Dummy", "--headless", "--path", projectPath, "res://tests/node-options/NodeOptions.tscn"],
        {
            cwd: projectPath,
            env: { NODE_OPTIONS: "--max-http-header-size=12345 --title=jsb-node-options-title --not-a-real-flag-jsb" },
        }
    );

    assertProjectRunPassed(`${label} node options`, nodeOptionsOutput);

    for (const [needle, missingMeans] of [
        ["http.maxHeaderSize 还是 node 的默认值 -> 16384", "NODE_OPTIONS 里的 --max-http-header-size 生效了，引擎已经在读它"],
        ["process.title 没有被 --title 改掉 -> false", "NODE_OPTIONS 里的 --title 生效了，进程名被脚本环境改掉了"],
    ] as Array<[string, string]>) {
        if (!nodeOptionsOutput.includes(needle)) {
            throw new Error(`${label} node options: 输出里找不到「${needle}」——${missingMeans}`);
        }
    }
}

/**
 * 类型生成：`--generate-types` 真把引擎的 API 声明写出来了没有。
 *
 * 只看退出码不够：写不出文件引擎也不报错，工程里只会被一份空声明坑到编译阶段。
 * 声明按大小拆成好几份 godotN.gen.d.ts，再加上 jsb.runtime.gen.d.ts，所以把生成的几份合起来查。
 */
function checkGeneratedTypeScriptDeclarations(label: string) {
    const typingsDir = join(projectPath, "typings");
    const generated = existsSync(typingsDir)
        ? readdirSync(typingsDir).filter((name) => name.endsWith(".gen.d.ts"))
        : [];

    if (generated.length === 0) {
        throw new Error(`${label} 没在 ${typingsDir} 里留下任何 .gen.d.ts 声明文件`);
    }

    const text = generated.map((name) => readFileSync(join(typingsDir, name), "utf-8")).join("\n");

    for (const needle of [
        'declare module "godot"',
        "class SceneTree extends",
        'declare module "godot.annotations"',
    ]) {
        if (!text.includes(needle)) {
            throw new Error(`${label} 生成的声明里找不到 ${needle}（生成文件：${generated.join(", ")}）`);
        }
    }

    console.log(`${label}: 生成了 ${String(generated.length)} 份类型声明`);
}

/** 桌面导出用的预设：只要一个 .pck，不需要装导出模板（模板是拿来生成可执行文件的） */
function generateDesktopExportPreset(exportPath: string) {
    const presetPath = join(projectPath, "export_presets.cfg");
    const previous = existsSync(presetPath) ? readFileSync(presetPath, "utf-8") : null;
    const normalizedExportPath = exportPath.replaceAll("\\", "/");
    const content = `[preset.0]

name="DesktopPack"
platform="Linux"
runnable=true
export_filter="all_resources"
include_filter=""
exclude_filter=""
export_path="${normalizedExportPath}"
script_export_mode=2
encryption_include_filters=""
encryption_exclude_filters=""
encrypt_pck=false
encrypt_directory=false

[preset.0.options]

binary_format/architecture="x86_64"
`;

    writeFileSync(presetPath, content, "utf-8");

    return () => {
        if (previous === null) {
            rmSync(presetPath, { force: true });
        } else {
            writeFileSync(presetPath, previous, "utf-8");
        }
    };
}

/**
 * 读 .pck 里的文件清单。
 *
 * Godot 4 的包布局是「文件头 + 数据 + 目录」：目录位置写在文件头里，进去先是一个条目数，
 * 然后逐条是「路径长度 + 路径 + 数据偏移 + 大小 + MD5 + 标志」，全是小端。
 * 路径存的是工程内路径（不带 res://），条目末尾可能多一个结束符，读到就剔掉。
 */
function readPackFilePaths(packPath: string): string[] {
    const pack = readFileSync(packPath);

    if (pack.toString("ascii", 0, 4) !== "GDPC") {
        throw new Error(`${packPath} 不是 Godot 的包（文件头不对）`);
    }

    const version = pack.readUInt32LE(4);
    if (version !== 4) {
        throw new Error(`${packPath} 是 v${String(version)} 的包，这段解析只按 v4 的布局读`);
    }

    let offset = Number(pack.readBigUInt64LE(32));
    const fileCount = pack.readUInt32LE(offset);
    offset += 4;

    const paths: string[] = [];
    for (let index = 0; index < fileCount; index++) {
        const length = pack.readUInt32LE(offset);
        offset += 4;
        paths.push(pack.toString("utf8", offset, offset + length).replace(/\0+$/, ""));
        offset += length + 8 + 8 + 16 + 4;
    }

    return paths;
}

/**
 * 浏览器发布目录核对。
 *
 * 浏览器读不到 .pck，也读不到引擎二进制，导出器得把引擎要的模块一份份写到发布目录，
 * 再写一份预载清单（godotjs/modules.json）和导入映射。这一步钉住：
 * - 预载清单覆盖工程里的脚本（node_modules 与 .d.ts 不算，run-profile.json 登记的只在 Node 档成立的那些也不算）；
 * - 只能从 package.json 的 exports / imports 走到的文件照样被收进来（依赖是按 Node 的模块图收的）；
 * - JSON 被包成只导出默认值的模块，浏览器里 `import x from "res://...json"` 才取到对象；
 * - CommonJS 写法的文件带上了外壳；引擎自带的运行期模块在清单里；npm 包没写进发布目录。
 */
function checkWebExportOutput(label: string, exportDir: string) {
    const manifest = JSON.parse(readFileSync(join(exportDir, "godotjs", "modules.json"), "utf-8")) as {
        modules?: Array<{ spec: string; url: string; preset?: boolean }>;
    };
    const modules = manifest.modules ?? [];

    if (modules.length === 0) {
        throw new Error(`${label}：godotjs/modules.json 里一条模块都没有`);
    }

    const specs = new Set(modules.map((entry) => entry.spec));

    for (const builtin of ["godot.lib.api", "godot.typeloader", "godot.annotations", "jsb.core", "jsb.inject"]) {
        const entry = modules.find((candidate) => candidate.spec === builtin);
        if (entry === undefined || entry.preset !== true) {
            throw new Error(`${label}：引擎自带的运行期模块 ${builtin} 没在预载清单里（或者没被标成自带模块）`);
        }
    }

    const profile = JSON.parse(readFileSync(join(projectPath, "run-profile.json"), "utf-8")) as {
        nodeOnlyPaths?: Array<{ path: string }>;
    };
    const nodeOnlyPaths = (profile.nodeOnlyPaths ?? []).map((entry) => entry.path);
    const scriptExtensions = [".ts", ".js", ".mjs", ".cjs"];

    const collectProjectScripts = (directory: string): string[] => {
        const found: string[] = [];
        for (const entry of readdirSync(directory, { withFileTypes: true })) {
            const child = join(directory, entry.name);
            if (entry.isDirectory()) {
                if (entry.name !== "node_modules") {
                    found.push(...collectProjectScripts(child));
                }
                continue;
            }
            if (entry.name.endsWith(".d.ts") || !scriptExtensions.includes(extname(entry.name))) {
                continue;
            }
            found.push(child);
        }
        return found;
    };

    const expected: string[] = [];
    const skipped: string[] = [];

    for (const directory of [join(projectPath, "tests"), join(projectPath, "libs"), join(projectPath, "pkg-fixtures")]) {
        for (const filePath of collectProjectScripts(directory)) {
            const spec = `res://${relative(projectPath, filePath).replaceAll("\\", "/")}`;
            if (nodeOnlyPaths.some((nodeOnly) => spec.startsWith(nodeOnly))) {
                skipped.push(spec);
                continue;
            }
            expected.push(spec);
        }
    }

    if (expected.length < 8 || skipped.length < 8) {
        throw new Error(
            `${label}：该预载 ${String(expected.length)} 条、按分档跳过 ${String(skipped.length)} 条，这两个数字不对，扫目录的逻辑要查`
        );
    }

    const missing = expected.filter((spec) => !specs.has(spec));
    if (missing.length > 0) {
        throw new Error(`${label}：这些工程脚本没写进预载清单：\n  ${missing.slice(0, 10).join("\n  ")}`);
    }

    const wronglyPreloaded = skipped.filter((spec) => specs.has(spec));
    if (wronglyPreloaded.length > 0) {
        throw new Error(
            `${label}：run-profile.json 里登记成只在 Node 档成立的脚本不该预载，清单里却有它们：${wronglyPreloaded.slice(0, 5).join(", ")}`
        );
    }

    // 只能从 package.json 的 imports 走到的文件：只认 Node 的模块图，Godot 自己的资源依赖扫描看不见
    const internalModule = join(exportDir, "godotjs", "res", "pkg-fixtures", "fx-pkg", "internal.js");
    if (!existsSync(internalModule)) {
        throw new Error(`${label}：${internalModule} 不在，只能从 package.json 的 imports 走到的文件没被收进来`);
    }

    const jsonModule = join(exportDir, "godotjs", "res", "config", "test.json.js");
    if (!readFileSync(jsonModule, "utf-8").trimStart().startsWith("export default")) {
        throw new Error(`${label}：${jsonModule} 不是只导出默认值的模块，浏览器里 import 一份 JSON 取不到对象`);
    }

    const commonjsModule = join(exportDir, "godotjs", "res", "tests", "node-loader", "fx-book.js");
    if (!readFileSync(commonjsModule, "utf-8").includes("jsbRegisterCommonJS")) {
        throw new Error(`${label}：${commonjsModule} 没带 CommonJS 外壳，浏览器把它当 ES 模块加载会报语法错`);
    }

    if (existsSync(join(exportDir, "godotjs", "res", "node_modules"))) {
        throw new Error(`${label}：node_modules 被写进了发布目录——浏览器的模块解析读不到 .pck 里的包，导出器应当跳过并把话说明白`);
    }

    if (!readFileSync(join(exportDir, "index.html"), "utf-8").includes("importmap")) {
        throw new Error(`${label}：index.html 里没有导入映射，浏览器解析不了 res:// 与工程根相对那种写法`);
    }

    console.log(
        `${label}: 预载清单 ${String(modules.length)} 条（工程脚本 ${String(expected.length)} 条、按分档跳过 ${String(skipped.length)} 条）`,
    );
}

/**
 * 桌面导包：脚本必须按源文件原路径进包，依赖得按 Node 的模块图收。
 *
 * 这一步钉住：
 * - `.ts` 源按原路径进包（引擎运行期直接读它，已经没有任何编译产物环节）；
 * - 普通 `.js`、工作线程脚本、运行期分档清单都在包里；
 * - 只能从 package.json 的 exports/imports 走到的包内文件也在包里——Godot 自己的资源依赖
 *   扫描看不见 require/import，只靠它一定会漏文件；
 * - 脚本没有被换成 `.remap` 那种编译产物（换成脚本就找不回来了）。
 */
async function runDesktopPackExport(label: string, exportBinaryPath: string) {
    const packPath = join(testsBinDir, "desktop-export", "jsb-desktop.pck");

    rmSync(dirname(packPath), { recursive: true, force: true });
    ensureDir(dirname(packPath));

    const restorePreset = generateDesktopExportPreset(packPath);

    try {
        await runWithFreeDebuggerPort(
            `${label} desktop pack`,
            exportBinaryPath,
            ["--headless", "--path", projectPath, "--export-pack", "DesktopPack", packPath],
            { cwd: projectPath }
        );

        if (!existsSync(packPath)) {
            throw new Error(`${label} desktop pack：导出没产出 ${packPath}`);
        }

        const packed = new Set(readPackFilePaths(packPath));

        if (packed.size < 100) {
            throw new Error(`${label} desktop pack：包里只认出 ${String(packed.size)} 个文件，清单解析不对`);
        }

        const expectedEntries: Array<[string, string]> = [
            ["libs/lib-probe.ts", ".ts 源按原路径进包"],
            ["tests/extend/test-extend.ts", "场景脚本的 .ts 源在包里"],
            ["tests/node-loader/fx-book.js", "被 require 引到的普通 .js 脚本在包里"],
            ["tests/worker/compute.worker.js", "工作线程脚本在包里"],
            ["run-profile.json", "运行期分档清单跟着包走"],
            ["pkg-fixtures/fx-pkg/main.js", "npm 风格包入口文件在包里"],
            ["pkg-fixtures/fx-pkg/internal.js", "只能从 package.json 的 imports 走到的文件也在包里（依赖是按 Node 的模块图收的）"],
        ];

        const missing = expectedEntries.filter(([path]) => !packed.has(path));
        if (missing.length > 0) {
            throw new Error(
                `${label} desktop pack：包里少了这些文件：\n  ${missing
                    .map(([path, why]) => `${path} —— ${why}`)
                    .join("\n  ")}`
            );
        }

        const remappedScripts = [...packed].filter((path) => /\.(ts|mts|cts|js|mjs|cjs)\.remap$/.test(path));
        if (remappedScripts.length > 0) {
            throw new Error(
                `${label} desktop pack：脚本被换成了编译产物，运行期按原路径就找不到了：${remappedScripts.slice(0, 5).join(", ")}`
            );
        }

        console.log(`${label}: 桌面包里有 ${String(packed.size)} 个文件，脚本都按原路径在包内`);
    } finally {
        restorePreset();
    }
}

function generateWebExportPreset(templatePath: string, exportPath: string) {
    const presetPath = join(projectPath, "export_presets.cfg");
    const previous = existsSync(presetPath) ? readFileSync(presetPath, "utf-8") : null;
    const normalizedTemplate = templatePath.replaceAll("\\", "/");
    const normalizedExportPath = exportPath.replaceAll("\\", "/");
    const content = `[preset.0]

name="Web"
platform="Web"
runnable=true
dedicated_server=false
custom_features=""
export_filter="all_resources"
include_filter=""
exclude_filter=""
export_path="${normalizedExportPath}"
patches=PackedStringArray()
patch_delta_encoding=false
patch_delta_compression_level_zstd=19
patch_delta_min_reduction=0.1
patch_delta_include_filters="*"
patch_delta_exclude_filters=""
encryption_include_filters=""
encryption_exclude_filters=""
seed=0
encrypt_pck=false
encrypt_directory=false
script_export_mode=2

[preset.0.options]
custom_template/debug="${normalizedTemplate}"
custom_template/release="${normalizedTemplate}"
variant/extensions_support=true
variant/thread_support=true
vram_texture_compression/for_desktop=true
vram_texture_compression/for_mobile=false
html/export_icon=true
html/custom_html_shell=""
html/head_include=""
html/canvas_resize_policy=2
html/focus_canvas_on_start=true
html/experimental_virtual_keyboard=false
progressive_web_app/enabled=false
threads/emscripten_pool_size=8
`;
    writeFileSync(presetPath, content, "utf-8");

    return () => {
        if (previous === null) {
            rmSync(presetPath, { force: true });
        } else {
            writeFileSync(presetPath, previous, "utf-8");
        }
    };
}

function startStaticServer(rootPath: string): Promise<StaticServer> {
    const server = createServer((req, res) => {
        const urlPath = req.url?.split("?")[0] ?? "/";
        const relPath = urlPath === "/" ? "/index.html" : urlPath;
        const cleanSegments = relPath.split("/").filter((segment) => segment.length > 0 && segment !== "..");
        const filePath = join(rootPath, ...cleanSegments);

        if (!existsSync(filePath)) {
            res.writeHead(404);
            res.end("Not found");
            return;
        }

        const body = readFileSync(filePath);

        res.setHeader("Cross-Origin-Opener-Policy", "same-origin");
        res.setHeader("Cross-Origin-Embedder-Policy", "require-corp");
        res.setHeader("Access-Control-Allow-Origin", "*");

        if (filePath.endsWith(".html")) {
            res.setHeader("Content-Type", "text/html");
        } else if (filePath.endsWith(".js") || filePath.endsWith(".mjs") || filePath.endsWith(".cjs")) {
            // 浏览器的模块脚本看 MIME 类型认 JavaScript，`.mjs` / `.cjs` 漏了就会被当成普通文件拒收
            res.setHeader("Content-Type", "text/javascript");
        } else if (filePath.endsWith(".json")) {
            res.setHeader("Content-Type", "application/json");
        } else if (filePath.endsWith(".wasm")) {
            res.setHeader("Content-Type", "application/wasm");
        } else if (filePath.endsWith(".pck")) {
            res.setHeader("Content-Type", "application/octet-stream");
        }

        res.writeHead(200);
        res.end(body);
    });

    return new Promise((resolve) => {
        server.listen(0, "127.0.0.1", () => {
            const address = server.address();

            if (!address || typeof address === "string") {
                throw new Error("failed to start static server");
            }

            resolve({
                server,
                port: address.port,
                close: () =>
                    new Promise((closeResolve) => {
                        server.close(() => closeResolve());
                    }),
            });
        });
    });
}

interface CdpPipeMessage {
    id?: number;
    method?: string;
    params?: Record<string, any>;
    result?: Record<string, any>;
    error?: { message?: string };
    sessionId?: string;
}

class CdpPipeClient {
    private readonly browser: ReturnType<typeof spawn>;
    private readonly requestTimeoutMs: number;
    private readonly pipeRead: NodeJS.ReadableStream;
    private readonly pipeWrite: NodeJS.WritableStream;
    private readonly pending = new Map<number, {
        resolve: (value: Record<string, any>) => void;
        reject: (error: Error) => void;
        timeout: NodeJS.Timeout;
        method: string;
    }>();
    private readonly eventListeners = new Set<(message: CdpPipeMessage) => void>();
    private nextId = 1;
    private closed = false;
    private buffered = Buffer.alloc(0);
    private closeError: Error | null = null;

    constructor(
        browser: ReturnType<typeof spawn>,
        pipeRead: NodeJS.ReadableStream,
        pipeWrite: NodeJS.WritableStream,
        requestTimeoutMs = 15000,
    ) {
        this.browser = browser;
        this.pipeRead = pipeRead;
        this.pipeWrite = pipeWrite;
        this.requestTimeoutMs = requestTimeoutMs;
        pipeRead.on("data", (chunk: Buffer | string) => {
            this.consume(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk));
        });

        pipeRead.on("error", (error: Error) => {
            this.failAll(new Error(`cdp pipe read error: ${error.message}`));
        });

        pipeWrite.on("error", (error: Error) => {
            this.failAll(new Error(`cdp pipe write error: ${error.message}`));
        });

        browser.on("exit", (code: number | null, signal: NodeJS.Signals | null) => {
            const detail = code !== null
                ? `code ${String(code)}`
                : `signal ${String(signal ?? "unknown")}`;
            this.failAll(new Error(`browser process exited (${detail})`));
        });
    }

    onEvent(listener: (message: CdpPipeMessage) => void) {
        this.eventListeners.add(listener);
        return () => {
            this.eventListeners.delete(listener);
        };
    }

    async send(
        method: string,
        params: Record<string, any> = {},
        sessionId?: string,
        timeoutMs?: number,
    ): Promise<Record<string, any>> {
        if (this.closed) {
            throw this.closeError ?? new Error(`cdp connection is closed (method: ${method})`);
        }

        const id = this.nextId++;
        const message: CdpPipeMessage = { id, method, params };
        if (typeof sessionId === "string" && sessionId.length > 0) {
            message.sessionId = sessionId;
        }
        const payload = `${JSON.stringify(message)}\0`;

        return await new Promise<Record<string, any>>((resolve, reject) => {
            const timeout = setTimeout(() => {
                this.pending.delete(id);
                reject(new Error(`cdp request timed out for method: ${method}`));
            }, timeoutMs ?? this.requestTimeoutMs);

            this.pending.set(id, { resolve, reject, timeout, method });

            this.pipeWrite.write(payload, (error?: Error | null) => {
                if (!error) {
                    return;
                }

                const pending = this.pending.get(id);
                if (!pending) {
                    return;
                }

                clearTimeout(pending.timeout);
                this.pending.delete(id);
                pending.reject(new Error(`failed to write cdp request (${method}): ${error.message}`));
            });
        });
    }

    close() {
        if (this.closed) {
            return;
        }
        this.closed = true;
        this.pipeWrite.end();
        this.failAll(new Error("cdp connection closed"));
    }

    private consume(chunk: Buffer) {
        this.buffered = Buffer.concat([this.buffered, chunk]);

        while (true) {
            const delimiterIndex = this.buffered.indexOf(0);
            if (delimiterIndex === -1) {
                return;
            }

            const frame = this.buffered.subarray(0, delimiterIndex);
            this.buffered = this.buffered.subarray(delimiterIndex + 1);

            if (frame.length === 0) {
                continue;
            }

            let message: CdpPipeMessage;
            try {
                message = JSON.parse(frame.toString("utf-8")) as CdpPipeMessage;
            } catch (error) {
                const rendered = error instanceof Error ? error.message : String(error);
                this.failAll(new Error(`failed to parse cdp pipe frame: ${rendered}`));
                return;
            }

            if (typeof message.id === "number") {
                const pending = this.pending.get(message.id);
                if (!pending) {
                    continue;
                }

                clearTimeout(pending.timeout);
                this.pending.delete(message.id);

                if (message.error) {
                    pending.reject(new Error(`cdp method failed (${pending.method}): ${message.error.message ?? "unknown error"}`));
                } else {
                    pending.resolve(message.result ?? {});
                }
                continue;
            }

            for (const listener of this.eventListeners) {
                listener(message);
            }
        }
    }

    private failAll(error: Error) {
        if (this.closeError) {
            return;
        }

        this.closeError = error;
        for (const pending of this.pending.values()) {
            clearTimeout(pending.timeout);
            pending.reject(error);
        }
        this.pending.clear();
    }
}

// 页面上出现这些字样才算“有什么东西真出事了”。普通的 console.log / 引擎自己的日志不算。
const webAccidentPatterns = [
    /^Uncaught(\s+\(in\s+promise\))?\b/i,
    /\[jsb\]\[Error\]/,
    // 脚本里抛出来、被桥接层吐掉的异常：测试工程的哨兵不会因为它而失败，
    // 所以得在这儿认下来，不然用例挂了却看起来一切正常。
    /throwing an error in native execution context/,
    /NewCFunction\.call_function error/,
    // 引擎调脚本方法调不通（Bad this / 方法不存在）
    /Failed to call: /,
];

// 浏览器自己报的取资源失败。JS 那边同样会报一次带栈的异常，这边只是浏览器的抹平报告，
// 重复统计一遍没有意义；音频 worklet 在无头环境取不到也是环境问题，不是代码问题。
const webNoisePatterns = [
    /Failed to load resource/i,
    /Access to script at/i,
    /net::ERR_/,
    /Unable to load a worklet's module/,
];

interface NodeOnlyExceptionRule {
    /** 这条路径在浏览器里会出现的两种名字：引擎风格的 res://...，和发布包里的文件地址 */
    needle: string;
    expectedBy: string;
}

/**
 * 从测试工程的分档清单生成“这些报错是预料中的”名单。两个来源：
 * - nodeOnlyPaths：只在 Node 跑的素材（比如会故意抛错的 esm/ 文件），浏览器里它们报错就是预料中的；
 * - expectedErrors：套件故意踩出来的引擎错误（跟 run 档无关）。
 * 鼓单里没登记到的报错一律当真事故处理。
 */
function readNodeOnlyExceptionRules(): NodeOnlyExceptionRule[] {
    const profilePath = join(projectPath, "run-profile.json");

    if (!existsSync(profilePath)) {
        throw new Error(`the test project has no ${profilePath}; without the run profile the browser tier cannot tell an intentional fixture error apart from a real accident`);
    }

    const profile = JSON.parse(readFileSync(profilePath, "utf-8")) as {
        nodeOnlyPaths?: { path?: string; reason?: string }[];
        expectedErrors?: { contains?: string; reason?: string }[];
    };
    const rules: NodeOnlyExceptionRule[] = [];

    for (const entry of profile.nodeOnlyPaths ?? []) {
        const path = typeof entry.path === "string" ? entry.path : "";

        if (path.length === 0) {
            continue;
        }

        const reason = typeof entry.reason === "string" && entry.reason.length > 0
            ? entry.reason
            : "(分档清单里这条没写理由)";
        const tail = path.startsWith("res://") ? path.slice("res://".length) : path;
        rules.push({ needle: path, expectedBy: `nodeOnlyPaths ${path}：${reason}` });
        rules.push({ needle: `godotjs/res/${tail}`, expectedBy: `nodeOnlyPaths ${path}：${reason}` });
    }

    for (const entry of profile.expectedErrors ?? []) {
        const contains = typeof entry.contains === "string" ? entry.contains : "";

        if (contains.length === 0) {
            continue;
        }

        const reason = typeof entry.reason === "string" && entry.reason.length > 0
            ? entry.reason
            : "(分档清单里这条没写理由)";
        rules.push({ needle: contains, expectedBy: `expectedErrors ${contains}：${reason}` });
    }

    return rules;
}

function firstLine(text: string): string {
    const line = text.split("\n")[0] ?? text;
    return line.length > 300 ? `${line.slice(0, 300)}…` : line;
}

async function runWebProject(label: string, exportBinaryPath: string, templatePath: string, runtimeName: string): Promise<void> {
    const exportDir = join(testsBinDir, `${runtimeName}-export`);

    rmSync(exportDir, { recursive: true, force: true });
    ensureDir(exportDir);

    const exportPath = join(exportDir, "index.html");
    const restorePreset = generateWebExportPreset(templatePath, exportPath);

    try {
        await runWithFreeDebuggerPort(`${label} export`, exportBinaryPath, ["--headless", "--path", projectPath, "--export-debug", "Web", exportPath], {
            cwd: projectPath,
        });
    } finally {
        restorePreset();
    }

    // 导包失败的时候引擎未必给非 0 退出码（拿错构建就是），直接查产物比信退出码可靠。
    for (const required of ["index.html", "index.js", "index.wasm", "index.pck", join("godotjs", "modules.json")]) {
        if (!existsSync(join(exportDir, required))) {
            throw new Error(`${label}: the web export did not produce ${required} — check that the export ran with an editor build`);
        }
    }

    checkWebExportOutput(`${label} 发布目录`, exportDir);

    const consoleLines: string[] = [];
    const accidents: { text: string; expectedBy: string | null }[] = [];
    const accidentRules = readNodeOnlyExceptionRules();
    let noiseCount = 0;
    let settled = false;
    let failureSentinelLine: string | null = null;
    // 这两个要在下面打开调试连接的时候填上；控制台的输出是从浏览器进程那边进来的，那边拿不到
    // promise 的 resolve/reject，所以用变量递过去。
    let resolveRun: () => void = () => {};
    let rejectRun: (message: string) => void = () => {};

    function noteAccident(text: string) {
        if (webNoisePatterns.some((pattern) => pattern.test(text))) {
            noiseCount += 1;
            return;
        }
        const rule = accidentRules.find((candidate) => text.includes(candidate.needle));
        accidents.push({ text, expectedBy: rule?.expectedBy ?? null });
    }

    // 一条报错常是多行：首行只有“exception thrown in function:”，出事的文件在后面的堆栈里。
    // 按清单对号要看整段，所以这里攒着，隔一帧再定案（下一行进来时先并进来）。
    const pendingAccidents = new Set<string>();
    let accidentTimer: ReturnType<typeof setTimeout> | null = null;
    function queueAccident(line: string) {
        pendingAccidents.add(line);
        if (accidentTimer) return;
        accidentTimer = setTimeout(() => {
            accidentTimer = null;
            for (const entry of pendingAccidents) {
                noteAccident(entry);
            }
            pendingAccidents.clear();
        }, 300);
    }

    function watchConsole(line: string) {
        // 用例自己报的失败先认（它带的标记可能在多行消息的后面几行），然后才是完成哨兵。
        if (line.includes(testFailureSentinelPrefix)) {
            if (failureSentinelLine === null) {
                failureSentinelLine = line;
                // 延迟一下再判，让后面的输出先进缓冲区，报错的时候能看到完整的上下文。
                setTimeout(() => {
                    rejectRun(`${label}: reported failure sentinel: ${failureSentinelLine}`);
                }, 250);
            }
            return;
        }

        if (line.includes(testSentinel)) {
            // 先把还在等堆栈的报错并入，再下结论。
            if (accidentTimer) {
                clearTimeout(accidentTimer);
                accidentTimer = null;
            }
            for (const entry of pendingAccidents) {
                noteAccident(entry);
            }
            pendingAccidents.clear();
            finishByAccidentVerdict();
            return;
        }

        for (const pattern of webBootstrapFailurePatterns) {
            if (pattern.test(line)) {
                rejectRun(`${label}: matched failure pattern: ${String(pattern)}`);
                return;
            }
        }

        if (webAccidentPatterns.some((pattern) => pattern.test(line))) {
            queueAccident(line);
        }
    }

    /**
     * 看到了完成哨兵不等于过了：一路上报错的东西可能不少，得先把它们全部分类。
     * 按分档清单能对上号的（测试素材故意造的异常）只统计不判负，对不上号的每一条都是真事故。
     */
    function finishByAccidentVerdict() {
        const expected = accidents.filter((entry) => entry.expectedBy !== null);
        const unexpected = accidents.filter((entry) => entry.expectedBy === null);

        for (const entry of expected) {
            console.log(`${label}: 预期异常 —— ${firstLine(entry.text)}\n    归到 ${entry.expectedBy}`);
        }

        if (noiseCount > 0) {
            console.log(`${label}: ${String(noiseCount)} 条浏览器自己报的取资源失败，不单独判定（JS 那边会报出带调用链的同一条错）`);
        }

        if (expected.length > 0 || noiseCount > 0) {
            console.log(`${label}: 共认出 ${String(expected.length)} 条预期异常`);
        }

        if (unexpected.length > 0) {
            rejectRun(`${label}: ${String(unexpected.length)} 条不在分档清单里的报错：\n${unexpected.slice(0, 20).map((entry) => `  ${firstLine(entry.text)}`).join("\n")}`);
            return;
        }

        resolveRun();
    }

    const browserExe = detectBrowserExecutable();

    if (!browserExe) {
        throw new Error(`${label}: no Chrome/Chromium browser found. Set GODOTJS_TEST_BROWSER to an executable path.`);
    }

    // 浏览器自己的页面数据放临时目录，别跟手头开着的 Chrome 抢默认个人页
    const browserProfileDir = mkdtempSync(join(tmpdir(), "godotjs-web-test-"));

    const browser = spawn(browserExe, [
        "--headless=new",
        // 容器里跑测试通常就是 root，Chrome 在 root 下不带这个参数直接拒启（crbug.com/638180）
        "--no-sandbox",
        "--enable-webgl",
        "--ignore-gpu-blocklist",
        "--use-angle=swiftshader",
        "--use-gl=angle",
        "--disable-gpu-sandbox",
        "--no-first-run",
        "--no-default-browser-check",
        // 页面里的 console 输出走这条日志通道：CDP 的 Runtime.consoleAPICalled 并不是所有构建都会送，
        // 而 stderr 这份一直在（Godot 自己的 web 测试也是这么读控制台的）。
        "--enable-logging=stderr",
        "--v=0",
        `--user-data-dir=${browserProfileDir}`,
        "--remote-debugging-pipe",
        "about:blank",
    ], {
        stdio: ["ignore", "pipe", "pipe", "pipe", "pipe"],
    });

    const staticServer = await startStaticServer(exportDir);
    const cdpWrite = browser.stdio[3];
    const cdpRead = browser.stdio[4];

    if (!cdpWrite || typeof (cdpWrite as { write?: unknown }).write !== "function") {
        throw new Error(`${label}: browser process missing writable CDP pipe fd 3`);
    }

    if (!cdpRead || typeof (cdpRead as { on?: unknown }).on !== "function") {
        throw new Error(`${label}: browser process missing readable CDP pipe fd 4`);
    }

    const cdp = new CdpPipeClient(
        browser,
        cdpRead as NodeJS.ReadableStream,
        cdpWrite as NodeJS.WritableStream,
    );
    const browserErrorTail: string[] = [];

    // Chrome 把页面里每一次 console 调用写成一行：
    //   [pid:tid:日期:INFO:CONSOLE:行号] "内容", source: <地址> (行号)
    // 内容里有换行的（比如整个错误堆栈）会被拆成好几行，只有头一行带这个前缀。
    const chromeConsoleLine = /^\[[^\]]*:(?:INFO|WARNING|ERROR):CONSOLE:\d+\] "(.*)", source: (\S+)/;

    browser.stderr?.setEncoding("utf-8");
    browser.stderr?.on("data", (chunk: string | Buffer) => {
        const text = typeof chunk === "string" ? chunk : chunk.toString("utf-8");
        for (const line of text.split(/\r?\n/)) {
            const trimmed = line.trim();
            if (!trimmed) {
                continue;
            }
            const consoleMatch = chromeConsoleLine.exec(trimmed);
            if (consoleMatch) {
                onConsoleText(consoleMatch[1]);
                continue;
            }
            browserErrorTail.push(trimmed);
            if (browserErrorTail.length > 80) {
                browserErrorTail.shift();
            }
        }
    });

    function onConsoleText(line: string) {
        if (line.length === 0) {
            return;
        }
        consoleLines.push(line);
        if (consoleLines.length > 4000) {
            consoleLines.shift();
        }
        watchConsole(line);
    }
    try {
        const targetUrl = `http://127.0.0.1:${String(staticServer.port)}/index.html`;

        await new Promise<void>((resolve, reject) => {
            const sentinelTimeout = setTimeout(() => {
                rejectWithTail(`${label}: timed out waiting for sentinel log`);
            }, 120000);

            const workerSessions = new Set<string>();
            const detachEventListener = cdp.onEvent((message: CdpPipeMessage) => {
                const method = message.method;
                if (typeof method !== "string") {
                    return;
                }

                if (method === "Target.attachedToTarget") {
                    const sessionId = message.params?.sessionId;
                    const targetType = message.params?.targetInfo?.type;
                    if (typeof sessionId === "string" && targetType === "worker") {
                        workerSessions.add(sessionId);
                        cdp.send("Runtime.enable", {}, sessionId).catch((error) => {
                            rejectWithTail(`${label}: failed to enable worker runtime domain: ${String(error)}`);
                        });
                        cdp.send("Log.enable", {}, sessionId).catch((error) => {
                            rejectWithTail(`${label}: failed to enable worker log domain: ${String(error)}`);
                        });
                    }
                    return;
                }

                if (method === "Target.detachedFromTarget") {
                    const sessionId = message.params?.sessionId;
                    if (typeof sessionId === "string") {
                        workerSessions.delete(sessionId);
                    }
                    return;
                }

                const sourcePrefix = typeof message.sessionId === "string" && workerSessions.has(message.sessionId)
                    ? "[worker] "
                    : "";

                if (method === "Runtime.exceptionThrown") {
                    const details = message.params?.exceptionDetails ?? {};
                    const exceptionDescription = details.exception?.description;
                    const exceptionText = details.text;
                    const rendered = typeof exceptionDescription === "string"
                        ? exceptionDescription
                        : typeof exceptionText === "string"
                            ? exceptionText
                            : "unknown exception";

                    // 抛出来的异常整段（连堆栈）先收着，等看到完成哨兵再一起分：故意抛错的素材
                    // 报的错不算事故，认不出来的才是。
                    noteAccident(`${sourcePrefix}${rendered}`);
                    return;
                }

                if (method === "Runtime.consoleAPICalled") {
                    const parts: string[] = [];

                    for (const arg of message.params?.args ?? []) {
                        if (typeof arg.value === "string") {
                            parts.push(arg.value);
                        } else if (typeof arg.value === "number") {
                            parts.push(String(arg.value));
                        } else if (typeof arg.description === "string") {
                            parts.push(arg.description);
                        }
                    }

                    const line = `${sourcePrefix}${parts.join(" ")}`;
                    onConsoleText(line);
                }
            });

            function rejectWithTail(message: string) {
                if (settled) {
                    return;
                }
                settled = true;
                clearTimeout(sentinelTimeout);
                cdp.close();

                const tail = consoleLines.length > 0
                    ? `\nConsole tail:\n${consoleLines.slice(-200).join("\n")}`
                    : "";
                const browserTail = browserErrorTail.length > 0
                    ? `\nBrowser stderr tail:\n${browserErrorTail.slice(-200).join("\n")}`
                    : "";
                const unexpected = accidents.filter((entry) => entry.expectedBy === null);
                const accidentPart = unexpected.length > 0
                    ? `\n没预期的报错（共 ${String(unexpected.length)} 条）:\n${unexpected.slice(0, 20).map((entry) => `  ${firstLine(entry.text)}`).join("\n")}`
                    : "";
                reject(new Error(`${message}${accidentPart}${tail}${browserTail}`));
            }

            function resolveDone() {
                if (settled) {
                    return;
                }
                settled = true;
                clearTimeout(sentinelTimeout);
                cdp.close();
                resolve();
            }

            resolveRun = resolveDone;
            rejectRun = rejectWithTail;

            (async () => {
                try {
                    // 头一条请求给的时间比别人宽：CI 那种共共享跑器上 Chrome 冷启动就要十几秒，
                    // 用 15 秒的统一预算会报“failed to initialize browser debugger pipe”，
                    // 报出来的是机器慢，不是引擎或者脚本有问题。
                    await cdp.send("Browser.getVersion", {}, undefined, browserHandshakeTimeoutMs);
                    await cdp.send(
                        "Target.setAutoAttach",
                        {
                            autoAttach: true,
                            waitForDebuggerOnStart: false,
                            flatten: true,
                        },
                        undefined,
                        browserHandshakeTimeoutMs,
                    );

                    const created = await cdp.send("Target.createTarget", { url: targetUrl });
                    const targetId = created.targetId;

                    if (typeof targetId !== "string" || targetId.length === 0) {
                        rejectWithTail(`${label}: failed to create page target via cdp pipe`);
                        return;
                    }

                    const attached = await cdp.send("Target.attachToTarget", { targetId, flatten: true });
                    const mainSessionId = attached.sessionId;

                    if (typeof mainSessionId !== "string" || mainSessionId.length === 0) {
                        rejectWithTail(`${label}: failed to attach to page target via cdp pipe`);
                        return;
                    }

                    await cdp.send("Runtime.enable", {}, mainSessionId);
                    await cdp.send("Page.enable", {}, mainSessionId);
                    await cdp.send("Log.enable", {}, mainSessionId);
                } catch (error) {
                    const rendered = error instanceof Error ? error.message : String(error);
                    rejectWithTail(`${label}: failed to initialize browser debugger pipe: ${rendered}`);
                }
            })();

            browser.once("error", (error) => {
                detachEventListener();
                rejectWithTail(`${label}: browser process error: ${error.message}`);
            });

            browser.once("exit", (code, signal) => {
                if (settled) {
                    return;
                }
                detachEventListener();
                const detail = code !== null
                    ? `code ${String(code)}`
                    : `signal ${String(signal ?? "unknown")}`;
                rejectWithTail(`${label}: browser process exited before sentinel (${detail})`);
            });
        });
    } finally {
        await staticServer.close();
        // Chrome 退干净之前它那个临时个人页里还有文件在写，这时候删目录会报 ENOTEMPTY。
        browser.kill("SIGTERM");
        await new Promise<void>((resolve) => {
            const waitExit = setTimeout(resolve, 5000);
            browser.once("exit", () => {
                clearTimeout(waitExit);
                resolve();
            });
        });
        rmSync(browserProfileDir, { recursive: true, force: true, maxRetries: 5, maxRetryTime: 3000 });
    }
}

const skipBuilds = process.argv.includes("--skip-builds");
const selectedRuntimeFilter = parseRuntimeFilterArg();

function isRuntimeSelected(runtimeName: string) {
    return selectedRuntimeFilter === null || selectedRuntimeFilter.has(runtimeName);
}

function buildHostRuntime(runtimeName: string) {
    // GODOT 指了现成的引擎就用它，不再现场编（CI 的产物、手头编好的引擎都是这么进来的）。
    if (process.env.GODOT) {
        const prebuilt = resolve(process.env.GODOT);

        if (!existsSync(prebuilt)) {
            throw new Error(`GODOT points at a missing binary: ${prebuilt}`);
        }

        return prebuilt;
    }

    if (skipBuilds) {
        const prefix = `godot-host-${runtimeName}`;
        const files = existsSync(testsBinDir) ? readdirSync(testsBinDir) : [];
        const match = files.find((name) => name === prefix || name.startsWith(`${prefix}.`));

        if (!match) {
            throw new Error(`failed to locate copied ${runtimeName} host binary`);
        }

        return join(testsBinDir, match);
    }

    const args = [
        `platform=${hostSconsPlatform}`,
        "target=editor",
        "dev_build=yes",
        "optimize=debug",
        `arch=${hostArch}`,
        "tests=yes",
        ...hostVulkanArgs,
    ];

    try {
        runCommand(`build host ${runtimeName}`, "scons", args, { cwd: godotRoot() });
    } catch (e) {
        if (e
            && typeof e === 'object'
            && 'cause' in e
            && typeof e.cause === 'string'
            && e.cause.includes('directory not found')
            && e.cause.includes('vulkan_sdk_path')) {
            throw new Error(`VULKAN_SDK_PATH environment variable must be specified`);
        } else {
            throw e;
        }
    }

    const binaryPath = findNewestFile(hostBinaryPredicate);

    if (!binaryPath) {
        throw new Error(`build host ${runtimeName}: failed to locate built host binary`);
    }

    const targetName = `godot-host-${runtimeName}${extname(binaryPath)}`;

    return copyArtifact(binaryPath, targetName);
}

function buildWebRuntime(runtimeName: string) {
    const targetName = `godot-web-${runtimeName}-template_debug.zip`;

    // 已经编好的 web 模板：浏览器测试只要一份模板包，模板从哪来不重要，但必须是手头这份代码编出来的。
    if (process.env.GODOTJS_WEB_TEMPLATE) {
        const prebuilt = resolve(process.env.GODOTJS_WEB_TEMPLATE);

        if (!existsSync(prebuilt)) {
            throw new Error(`GODOTJS_WEB_TEMPLATE points at a missing file: ${prebuilt}`);
        }

        console.log(`[web template] ${prebuilt} (GODOTJS_WEB_TEMPLATE)`);
        assertWebTemplateFresh(prebuilt);

        return prebuilt;
    }

    const binDir = godotBinDirOrNull();
    const expectedTemplatePath = binDir === null ? null : join(binDir, expectedWebTemplateNameForRuntime(runtimeName));

    if (skipBuilds) {
        // 引擎产物目录与 tests/bin 可能各有一份（CI 只往 tests/bin 放，本地两边都有）。
        // 拿错旧的那份时，测的就不是手头这份代码了，所以挑新的一份用，并且把用了哪份说出来。
        const candidates = [expectedTemplatePath, join(testsBinDir, targetName)].filter(
            (path): path is string => path !== null && existsSync(path),
        );

        if (candidates.length === 0) {
            throw new Error(`failed to locate copied ${runtimeName} web template`);
        }

        const newest = candidates.sort((a, b) => statSync(b).mtimeMs - statSync(a).mtimeMs)[0];

        if (newest === undefined) {
            throw new Error(`failed to locate copied ${runtimeName} web template`);
        }

        console.log(`[web template] ${newest}${candidates.length > 1 ? " (两份取新的，另一份在 " + candidates.find((p) => p !== newest) + ")" : ""}`);
        assertWebTemplateFresh(newest);

        return newest;
    }

    const args = webTemplateSconsArgs();

    runCommand(`build web ${runtimeName}`, "scons", args, { cwd: godotRoot() });

    const builtTemplatePath = join(godotBinDir(), expectedWebTemplateNameForRuntime(runtimeName));

    if (!existsSync(builtTemplatePath)) {
        throw new Error(`build web ${runtimeName}: expected web template not found: ${builtTemplatePath}`);
    }

    return copyArtifact(builtTemplatePath, targetName);
}

/**
 * 清掉上一轮被硬杀留下的 override.cfg。
 *
 * 正常收摊时 runWithFreeDebuggerPort 会把它删干净；进程被 SIGKILL / Ctrl-C 打掉就留在了那里。
 * 留着它，下次手工跑引擎就会用上一个莫名其妙的调试端口，所以矩阵开场先认出来删掉。
 * 只认测试自己写的那种内容；别人自己放的 override.cfg 一律不动。
 */
function dropStaleDebuggerPortOverride(): void {
    if (!existsSync(projectOverrideConfigPath)) {
        return;
    }

    const text = readFileSync(projectOverrideConfigPath, "utf-8");

    if (/^\[GodotJS\]$/m.test(text) && /^runtime\/debugger\/debugger_port=\d+$/m.test(text)) {
        rmSync(projectOverrideConfigPath, { force: true });
        console.log(`[调试端口] 清掉上一轮没收回的 ${projectOverrideConfigPath}`);
        return;
    }

    console.log(`[调试端口] ${projectOverrideConfigPath} 不是测试写的，保持不动`);
}

async function main(): Promise<void> {
    ensureDir(testsBinDir);
    dropStaleDebuggerPortOverride();
    const results: TestResult[] = [];

    // 先校能力清单：它只是些文本对应关系，几毫秒的事，但清单骗人时后面跑得再久也没意义。
    runCommand("check capability coverage", process.execPath, [join(moduleRoot, "scripts", "test", "check-capability-coverage.mts")], {
        cwd: moduleRoot,
    });

    // 类型声明核对也是纯源码比对：说明书里留着已删接口、或者漏了新接口，都在这里拦住。
    runCommand("check typings alignment", process.execPath, [join(moduleRoot, "scripts", "test", "check-typings-alignment.mts")], {
        cwd: moduleRoot,
    });

    const needsWebBrowser = isRuntimeSelected("web-browser");
    const needsAnyWeb = needsWebBrowser;
    const needsHostNode = isRuntimeSelected("host-node") || needsAnyWeb;

    await runWithFreeDebuggerPort("build tests/project TS", "pnpm", ["-C", projectPath, "build"], { cwd: moduleRoot });

    const hostNodeBinary = needsHostNode ? buildHostRuntime("node") : null;
    const webBrowserTemplate = needsWebBrowser ? buildWebRuntime("browser") : null;

    const hostRuns = [
        ...(isRuntimeSelected("host-node") && hostNodeBinary ? [{ runtime: "host-node", binary: hostNodeBinary }] : []),
    ];

    for (const run of hostRuns) {
        try {
            await runHostProject(run.runtime, run.binary);
            // 导出这一步只有 editor 构建能做，跟跑测试用的那份不一定是同一个。
            await runDesktopPackExport(run.runtime, resolveExportBinary(run.binary));
            results.push({ runtime: run.runtime, status: "PASS" });
        } catch (error) {
            results.push({ runtime: run.runtime, status: "FAIL", error: String(error) });
        }
    }

    const webRuns = [
        ...(isRuntimeSelected("web-browser") && webBrowserTemplate ? [{ runtime: "web-browser", template: webBrowserTemplate }] : []),
    ];

    for (const run of webRuns) {
        try {
            if (!hostNodeBinary) {
                results.push({ runtime: run.runtime, status: "FAIL", error: "web runtime execution requires host-node binary" });
                return;
            }

            await runWebProject(run.runtime, resolveExportBinary(hostNodeBinary), run.template, run.runtime);

            results.push({ runtime: run.runtime, status: "PASS" });
        } catch (error) {
            results.push({ runtime: run.runtime, status: "FAIL", error: String(error) });
        }
    }

    console.log("\n=== GodotJS Runtime Test Matrix Summary ===");

    for (const result of results) {
        console.log(`${result.runtime}: ${result.status}`);

        if (result.error) {
            console.log(`  ${result.error}`);
        }
    }

    const failed = results.filter((entry) => entry.status !== "PASS");

    if (failed.length > 0) {
        process.exit(1);
    }
}

main().catch((error) => {
    console.error(error);
    process.exit(1);
});
