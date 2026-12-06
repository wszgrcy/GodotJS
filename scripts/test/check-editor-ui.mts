/**
 * GodotJS 编辑器插件 UI 的自动化检查：真窗口编辑器 + 真鼠标键盘。
 *
 * 要解决的问题：GodotJS 往编辑器里加的那些入口（底部面板的 GodotJS 面板、REPL 工具条上的
 * 清屏/显式 GC/生成类型声明/安装工程文件、REPL 输入框与代码补全、面板里的 Statistics 页、
 * 项目设置页里的 GodotJS 设置项），以前只能人工点，没有自动化看着；改坏了要等人在编辑器里手点才发现。
 *
 * 做法：tests/editor-probe 是一份只装了一个探针插件的空工程。探针在编辑器进程里
 * 把每个入口的屏幕坐标打印出来，外部脚本用 xdotool 把鼠标点过去（REPL 那一格还真的把
 * 表达式敲进去回车，Project 菜单弹出来后改用方向键选中项目设置页），再由探针检查引擎内部的
 * 状态有没有按预期变化：面板是否显示、当前标签页、REPL 输出文本与清屏后的空输出、补全候选列表、
 * 磁盘上重新生成的类型声明与装好的工程文件、项目设置页的分类与设置项、改完值后 ProjectSettings
 * 里的读数。判定全部基于引擎内部状态与磁盘文件，不读截图。
 *
 * 用法：node scripts/test/check-editor-ui.mts [--editor <编辑器二进制>] [--timeout <秒>] [--keep]
 * 需要 X 显示（默认用环境变量 DISPLAY，没有就按 :1 试）。
 */
import { appendFileSync, cpSync, existsSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { spawn, execFile } from "node:child_process";
import { fileURLToPath } from "node:url";

import { pickFreeDebuggerPort } from "./debugger-port.mts";

const moduleRoot = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..");
const fixtureDir = join(moduleRoot, "tests", "editor-probe");

interface MarkAction {
	name: string;
	x: number;
	y: number;
}

/** 探针要求“先激活坐标所在窗口、再依次按这几个键”（菜单项没有可用坐标，只能用键盘） */
interface KeysAction {
	name: string;
	x: number;
	y: number;
	keys: string[];
}

const args = process.argv.slice(2);
function readOption(flag: string): string | undefined {
	const i = args.indexOf(flag);
	return i >= 0 && i + 1 < args.length ? args[i + 1] : undefined;
}
const keepTemp = args.includes("--keep");
// 下面三个常量要和 tests/editor-probe/addons/probe/probe.gd 里的同名常量保持一致。
const REPL_EXPR = 'console.log("JSB_PROBE_EVAL=" + (6*7))';
const COMPLETE_PREFIX = "jsb";
/** 点完某些坐标之后还要往那里敲的内容（探针打的 PROBE_MARK 名字 -> 要敲的东西） */
const TYPED_TEXT: Record<string, { text: string; submit: boolean }> = {
	repl_input: { text: REPL_EXPR, submit: true },
	repl_input_complete: { text: COMPLETE_PREFIX, submit: false },
	// 接着在 jsb 后面补一个点，输入变成 "jsb."，让探针验成员补全
	repl_input_complete_member: { text: ".", submit: false },
};
const timeoutSeconds = Number(readOption("--timeout") ?? "900");
const editorBin =
	readOption("--editor") ?? process.env.GODOTJS_EDITOR ?? join(moduleRoot, "tests", "bin", "godot-host-node");

if (!existsSync(editorBin)) {
	console.error(`找不到编辑器二进制：${editorBin}`);
	console.error("用 --editor <路径> 指定，或者先构建一份编辑器版（含 jsb 模块）。");
	process.exit(1);
}
const display = process.env.DISPLAY ?? ":1";
const xdotoolPath = process.env.XDOTOOL ?? "xdotool";

const workRoot = mkdtempSync(join(tmpdir(), "jsb-editor-ui-"));
const projectDir = join(workRoot, "proj");
const logPath = join(workRoot, "probe.log");
cpSync(fixtureDir, projectDir, { recursive: true });
writeFileSync(logPath, "");

// 调试端口：起编辑器前先在临时工程的 project.godot 里把编辑器那份调试口
// （`GodotJS/debugger/editor_port`）定到现挑的一个空闲端口上，再从引擎日志核一遍实际开的就是这个端口。
// 写的是拷到临时目录的那份工程，仓库里的 tests/editor-probe 不动。
// 为什么写 project.godot 而不是 override.cfg：引擎在编辑器档里故意不读 override.cfg，递不进去。
// 不固定端口的话，同时开着两份编辑器就必然有一份抢不到调试口。
const debuggerPort = await pickFreeDebuggerPort("编辑器界面自动化");
writeProjectDebuggerPort(join(projectDir, "project.godot"), debuggerPort);

console.log(`编辑器二进制：${editorBin}`);
console.log(`DISPLAY=${display}`);
console.log(`临时工程：${projectDir}`);
console.log(`调试端口：${String(debuggerPort)}（写进了临时工程的 project.godot）`);
console.log(`完整日志：${logPath}`);

const steps: string[] = [];
const problems: string[] = [];
let probeDone = false;
let logCarry = "";

/** 引擎报出来的调试口地址（实际端口是不是现挑的那一个，最后一条核对就盯它） */
let devtoolsListen = "";
const DEVTOOLS_LISTEN_MARK = "node: DevTools listens on ";

function note(message: string): void {
	console.log(message);
}

function fail(message: string): void {
	problems.push(message);
	note(`PROBLEM ${message}`);
}

function runTool(file: string, toolArgs: string[]): Promise<void> {
	return new Promise((ok, bad) => {
		execFile(file, toolArgs, (error) => {
			if (error) {
				bad(new Error(`${file} ${toolArgs.join(" ")} 失败：${error.message}`));
				return;
			}
			ok();
		});
	});
}

function runToolText(file: string, toolArgs: string[]): Promise<string> {
	return new Promise((ok, bad) => {
		execFile(file, toolArgs, (error, stdout) => {
			if (error) {
				bad(new Error(`${file} ${toolArgs.join(" ")} 失败：${error.message}`));
				return;
			}
			ok(stdout);
		});
	});
}

const sleep = (ms: number) => new Promise((ok) => setTimeout(ok, ms));

/**
 * 把编辑器调试口的端口写进工程的 project.godot（只改临时副本）。
 *
 * 这项不是登记过的项目设置，这里只多一个 [GodotJS/debugger] 段，引擎那边问的就是“工程里写没写”，
 * 写了就以它为准。
 */
function writeProjectDebuggerPort(projectConfigPath: string, port: number): void {
	appendFileSync(projectConfigPath, `\n[GodotJS/debugger]\n\neditor_port=${String(port)}\n`, "utf-8");
}

/** 一次只处理一个点击，避免鼠标动作互相打断 */
let actions: Promise<void> = Promise.resolve();
function enqueue(action: () => Promise<void>): Promise<void> {
	actions = actions.then(action, action);
	return actions;
}

let findMainWindow: Promise<string> | null = null;

/** 主编辑器窗口要等进程跑起来一会儿才存在，这里有限次重试。 */
async function searchMainWindow(): Promise<string> {
	for (let attempt = 0; attempt < 60; attempt++) {
		// xdotool search 找不到窗口时非 0 退出，在这里只意味着“窗口还没开出来”。
		const found = await runToolText(xdotoolPath, ["search", "--name", "Godot Engine"]).catch(() => "");
		const ids = found.trim().split("\n").filter((id) => id !== "");
		if (ids.length > 0) {
			const id = ids[ids.length - 1] as string;
			note(`  主编辑器窗口 ${id}`);
			return id;
		}
		await sleep(1000);
	}
	throw new Error("xdotool 等了 60 秒也没找到编辑器窗口");
}

function mainWindow(): Promise<string> {
	if (findMainWindow === null) {
		findMainWindow = searchMainWindow();
	}
	return findMainWindow;
}

/**
 * 找出坐标所在的那个 Godot 窗口：主窗口之外还可能开着独立的弹窗（安装确认对话框就是），
 * 几个窗口重叠时取最小的那个——能套住这个点的最小的窗口才是真正挨着的一点。
 */
async function windowAtPoint(x: number, y: number): Promise<string> {
	const main = await mainWindow();
	const found = await runToolText(xdotoolPath, ["search", "--class", "godot"]).catch(() => "");
	const ids = found.trim().split("\n").filter((id) => id !== "");
	let best = main;
	let bestArea = Number.MAX_SAFE_INTEGER;
	for (const id of ids) {
		const info = await runToolText("xwininfo", ["-id", id]).catch(() => "");
		const geom = /Absolute upper-left X:\s*(-?\d+)[\s\S]*Absolute upper-left Y:\s*(-?\d+)[\s\S]*Width:\s*(\d+)[\s\S]*Height:\s*(\d+)/.exec(info);
		if (geom === null) {
			continue;
		}
		const px = Number(geom[1]);
		const py = Number(geom[2]);
		const w = Number(geom[3]);
		const h = Number(geom[4]);
		if (x < px || x >= px + w || y < py || y >= py + h) {
			continue;
		}
		if (w * h < bestArea) {
			best = id;
			bestArea = w * h;
		}
	}
	return best;
}

/**
 * 点击前先把目标窗口置为活动窗口：非活动窗口收不到鼠标的移动/悬停事件，
 * 坐标算得再准也点不中（在探针的悬停输出里能直接看出来）。
 */
async function activateWindow(x: number, y: number): Promise<void> {
	const id = await windowAtPoint(x, y);
	await runTool(xdotoolPath, ["windowactivate", "--sync", id]);
}

async function click(mark: MarkAction): Promise<void> {
	await activateWindow(mark.x, mark.y);
	await runTool(xdotoolPath, ["mousemove", "--sync", String(mark.x), String(mark.y), "click", "1"]);
	const typed = TYPED_TEXT[mark.name];
	if (typed === undefined) {
		return;
	}
	// 输入框：点上去拿到焦点，把内容真敲进去。
	await sleep(500);
	await runTool(xdotoolPath, ["type", "--delay", "15", typed.text]);
	if (!typed.submit) {
		return;
	}
	// 每敲一个字符 REPL 都要跑一次补全求值，回车要等它跑完再按。
	// 按两次是防着第一次被补全候选表吃掉：真提交成功时输入框已经清空，第二次不会做任何事。
	await sleep(700);
	await runTool(xdotoolPath, ["key", "Return"]);
	await sleep(700);
	await runTool(xdotoolPath, ["key", "Return"]);
}

/**
 * 把键送到当前拿到键盘焦点的窗口。弹在屏幕上的菜单由引擎自己抢焦点，
 * 这种窗口不是窗口管理器管的普通窗口（windowactivate 对它没用），只能顺它已有的焦点。
 */
async function sendKeys(action: KeysAction): Promise<void> {
	const focused = await runToolText(xdotoolPath, ["getwindowfocus", "getwindowname"]);
	note(`  键盘焦点所在窗口：${focused.trim()}`);
	for (const key of action.keys) {
		await sleep(250);
		await runTool(xdotoolPath, ["key", "--clearmodifiers", key]);
		note(`  按键 ${key}`);
	}
}

function handleLine(line: string): void {
	writeFileSync(logPath, line + "\n", { flag: "a" });
	const listen = line.indexOf(DEVTOOLS_LISTEN_MARK);
	if (listen >= 0) {
		devtoolsListen = line.slice(listen + DEVTOOLS_LISTEN_MARK.length).trim();
		note(`  ${line.trim()}`);
	}
	if (line.startsWith("PROBE_OK ") || line.startsWith("PROBE_BAD ") || line.startsWith("PROBE_DONE")) {
		note(line);
	} else if (line.startsWith("PROBE_ENV ")) {
		note(`  ${line}`);
	}
	if (line.startsWith("PROBE_OK ")) {
		steps.push(line.slice("PROBE_OK ".length));
		return;
	}
	if (line.startsWith("PROBE_BAD ")) {
		fail(`探针判负：${line.slice("PROBE_BAD ".length)}`);
		return;
	}
	if (line === "PROBE_DONE") {
		probeDone = true;
		return;
	}
	const mark = /^PROBE_MARK (\S+) (-?\d+) (-?\d+)$/.exec(line);
	if (mark) {
		const action: MarkAction = { name: mark[1], x: Number(mark[2]), y: Number(mark[3]) };
		note(`  点击 ${action.name} @ ${action.x},${action.y}`);
		enqueue(async () => {
			await sleep(150);
			await click(action);
		}).catch((error: Error) => fail(`点击 ${action.name} 时 xdotool 出错：${error.message}`));
		return;
	}
	const keys = /^PROBE_KEYS (\S+) (-?\d+) (-?\d+) (.+)$/.exec(line);
	if (keys) {
		const action: KeysAction = {
			name: keys[1],
			x: Number(keys[2]),
			y: Number(keys[3]),
			keys: keys[4].trim().split(/\s+/).filter((key) => key !== ""),
		};
		note(`  按键序列 ${action.name}：${action.keys.join(" → ")}`);
		enqueue(async () => {
			await sleep(150);
			await sendKeys(action);
		}).catch((error: Error) => fail(`按键 ${action.name} 时 xdotool 出错：${error.message}`));
		return;
	}
	if (/SCRIPT ERROR|handle_crash|SIGSEGV|Segmentation fault/.test(line)) {
		fail(`日志里出现引擎级错误：${line}`);
	}
}

function feed(chunk: string): void {
	logCarry += chunk;
	for (;;) {
		const nl = logCarry.indexOf("\n");
		if (nl < 0) {
			return;
		}
		const line = logCarry.slice(0, nl).replace(/\r$/, "");
		logCarry = logCarry.slice(nl + 1);
		if (line !== "") {
			handleLine(line);
		}
	}
}

note(`启动编辑器：${editorBin} --editor --path ${projectDir}`);
const child = spawn(editorBin, ["--editor", "--path", projectDir, "--audio-driver", "Dummy"], {
	env: { ...process.env, DISPLAY: display },
	stdio: ["ignore", "pipe", "pipe"],
});
child.stdout.setEncoding("utf8");
child.stderr.setEncoding("utf8");
child.stdout.on("data", feed);
child.stderr.on("data", feed);
mainWindow().catch((error: Error) => fail(`找不到编辑器窗口：${error.message}`));

const exitInfo = new Promise<{ code: number | null; signal: string | null }>((ok) => {
	child.on("exit", (code, signal) => ok({ code, signal }));
	child.on("error", (error) => {
		fail(`编辑器进程起不来：${error.message}`);
		ok({ code: -1, signal: null });
	});
});

const deadline = Date.now() + timeoutSeconds * 1000;
let timedOut = false;
while (!probeDone && problems.length === 0) {
	if (Date.now() > deadline) {
		timedOut = true;
		fail(`整体超时（${timeoutSeconds} 秒）：已通过的步骤 ${steps.length} 个，最后一条日志见 ${logPath}`);
		break;
	}
	const raced = await Promise.race([
		exitInfo.then(() => "exit" as const),
		new Promise<"tick">((ok) => setTimeout(() => ok("tick"), 1000)),
	]);
	if (raced === "exit") {
		break;
	}
}

await actions.catch(() => undefined);
if (!probeDone && problems.length === 0) {
	child.kill("SIGKILL");
}

// 探针跑完最后一步会让编辑器自己退出。退出不干净（崩掉、被信号打断、非 0 退出）就是故阵：
// 乙定到这一步之前，退出阶段崩了也会因为所有步骤都已打印而被当成通过。
let exit: { code: number | null; signal: string | null } = { code: null, signal: "not-exited" };
let exited = false;
void exitInfo.then((info) => {
	exit = info;
	exited = true;
});
for (let i = 0; i < 600 && !exited; i++) {
	await Promise.race([
		exitInfo.then(() => "exit" as const),
		new Promise<"tick">((ok) => setTimeout(() => ok("tick"), 100)),
	]);
}
child.kill("SIGKILL");

if (timedOut) {
	// 已经判负或超时，不用再重复记账
} else if (!exited) {
	fail("探针跑完后编辑器没在 60 秒内自己退出");
} else if (!probeDone && problems.length === 0) {
	fail(`编辑器进程退出了但没跑完（退出码 ${exit.code}，信号 ${exit.signal}）`);
} else if (probeDone && (exit.signal !== null || exit.code !== 0)) {
	fail(`编辑器退出不干净（退出码 ${exit.code}，信号 ${exit.signal}），崩溃转存与日志在 ${workRoot}`);
}

const crashDumps = existsSync(projectDir)
	? readdirSync(projectDir).filter((name) => name.startsWith("core."))
	: [];
if (crashDumps.length > 0) {
	fail(`过程里引擎崩了，留下转存文件：${crashDumps.join("、")}（在 ${projectDir}）`);
}

const expected: Array<[string, () => boolean, string]> = [
	[
		"REPL 求值结果出现在引擎日志里",
		() => readFileSync(logPath, "utf8").includes("JSB_PROBE_EVAL=42"),
		"缺少 JSB_PROBE_EVAL=42，说明敲进 REPL 的表达式没被 V8 执行",
	],
	[
		"安装入口把工程文件装进了目录",
		() => existsSync(join(projectDir, "tsconfig.json")),
		"tsconfig.json 没装上",
	],
	[
		"编辑器调试口开的就是 project.godot 里递进去的那个端口",
		() => devtoolsListen.includes(`127.0.0.1:${String(debuggerPort)}/`),
		`引擎报的调试口是「${devtoolsListen || "（日志里没有 DevTools listens 这句）"}」，不是递给它的 ${String(debuggerPort)}`,
	],
];
for (const [label, check, why] of expected) {
	if (!check()) {
		fail(`${label} —— ${why}`);
	}
}

note("");
note(`通过项：${steps.length} 个`);
if (problems.length === 0 && !keepTemp) {
	rmSync(workRoot, { recursive: true, force: true });
} else {
	note(`临时目录保留在 ${workRoot}（查完自行删除）`);
}
if (problems.length > 0) {
	note(`结果：FAIL（${problems.length} 个问题）`);
	for (const p of problems) {
		note(` - ${p}`);
	}
	process.exit(1);
}
note("结果：PASS");
process.exit(0);
