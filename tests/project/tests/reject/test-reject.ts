import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestFailure } from "../test-status";

// 内置模块用 require 取（跟仓库里其它测试脚本一致）：写成 `import { x } from "node:..."` 时，
// 这份 .ts 会被当成 ES 模块去读，具名导出在 res:// 这条路上对不上。
const nodeModule = require("node:module") as typeof import("node:module");
const fs = require("node:fs") as typeof import("node:fs");
const os = require("node:os") as typeof import("node:os");
const path = require("node:path") as typeof import("node:path");

/**
 * 未处理 Promise 拒结：判定交给 Node，GodotJS 只负责「不退出进程」和「写进引擎的错误日志」。
 *
 * 判据分两条通道：
 * - 引擎日志（user://logs/godot.log）：验「没人监听时报了几次、报的是谁」。错误行是当场落盘的，
 *   读文件就能数出来，不用去翻 stdout。
 * - process 上的事件：验 Node 把判定结果交回了谁（用户挂的监听器收没收到）。
 * 两条通道互补：Node 先有判定，才谈得上事件与日志。
 */

/** 引擎本次运行的日志；错误行写下来时会 flush，所以能在跑的过程中读到 */
const LOG_PATH = "user://logs/godot.log";
/** Node 写的未处理拒结日志、GodotJS 自己那句未捕获异常日志的识别词 */
const UNHANDLED = "unhandled promise rejection";
const UNCAUGHT = "not caught by any callback";

/** 负责在后台线程里读脚本的节点（那份环境是 Shadow）。它的脚本是 GDScript，
 * 没有类型信息可用，只能走 Object.callv 调 */
interface ShadowLoader {
	callv(method: string, args: unknown): unknown;
}

function loadInBackgroundThread(loader: ShadowLoader, scriptPath: string): string {
	return String(loader.callv("load_in_background_thread", gd.GArray.create([scriptPath])));
}

function engineLogLines(needles: string[]): string[] {
	const text = String(gd.FileAccess.get_file_as_string(LOG_PATH));
	return text.split("\n").filter((line) => needles.every((needle) => line.includes(needle)));
}

function countEngineLog(...needles: string[]): number {
	return engineLogLines(needles).length;
}

function sleep(ms: number): Promise<void> {
	return new Promise((resolve) => setTimeout(resolve, ms));
}

/** 一轮一轮等条件成立；等满了也不报错，把结果交给调用方去断言 */
async function waitUntil(predicate: () => boolean, timeoutMs = 4000): Promise<boolean> {
	const deadline = Date.now() + timeoutMs;
	for (;;) {
		if (predicate()) {
			return true;
		}
		if (Date.now() > deadline) {
			return predicate();
		}
		await sleep(20);
	}
}

/** 跑一遍并把抛出来的异常接住（没抛就返回 null） */
function captureError(run: () => unknown): Error | null {
	try {
		run();
		return null;
	} catch (error) {
		return error instanceof Error ? error : new Error(String(error));
	}
}

export default class TestReject extends gd.Node {
	async _ready() {
		beginAsyncTest();

		const scanner = this.get_node_or_null("Scanner") as unknown as ShadowLoader | null;
		const tree = this.get_tree();
		const frameAtStart = tree ? tree.get_frame() : 0;

		const expect = (label: string, actual: unknown, expected: unknown): void => {
			if (actual === expected) {
				console.log(`reject ok: ${label} -> ${String(actual)}`);
				return;
			}
			reportTestFailure(`reject: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
		};

		try {
			// ---- 1. require 一个顶层就抛错的 ES 模块：错误已经交给脚本了，不该再算一条未处理拒结 ----
			// 这是过去最容易误报的一条：Node 读 ES 模块时先把求值失败做成一个被 reject 的 promise，
			// 再由 require 把它换成异常交回来，中间那一瞬间「没人接」，判得早就会多报一条。
			const resError = captureError(() => require("res://tests/esm/boom.mjs"));
			expect("require res:// 里顶层抛错的 ES 模块：异常交回脚本", String(resError?.message).includes("esm-boom"), true);
			await sleep(300);
			expect("require res:// 里顶层抛错的 ES 模块：不再多报未处理拒结", countEngineLog(UNHANDLED, "esm-boom"), 0);

			// 同一件事用 Node 自己的 require 从磁盘再做一遍：绕开 GodotJS 的全部钩子，剩下的差别只可能是判定本身
			const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "jsb-reject-"));
			const diskFile = path.join(tmpDir, "disk-boom.mjs");
			fs.writeFileSync(diskFile, 'throw new Error("jsbrej-disk-esm-boom");\n');
			const diskError = captureError(() => nodeModule.createRequire(path.join(tmpDir, "index.cjs"))(diskFile));
			expect("require 磁盘上顶层抛错的 ES 模块：异常交回脚本", String(diskError?.message).includes("jsbrej-disk-esm-boom"), true);
			await sleep(300);
			expect("require 磁盘上顶层抛错的 ES 模块：不再多报未处理拒结", countEngineLog(UNHANDLED, "jsbrej-disk-esm-boom"), 0);
			fs.rmSync(tmpDir, { recursive: true, force: true });

			// ---- 2. 完全没人接的拒结：必须报，而且只报一次 ----
			Promise.reject(new Error("jsbrej-nobody"));
			expect("没人接的拒结报进了引擎日志", await waitUntil(() => countEngineLog(UNHANDLED, "jsbrej-nobody") >= 1), true);
			await sleep(300);
			expect("没人接的拒结只报一次", countEngineLog(UNHANDLED, "jsbrej-nobody"), 1);

			// ---- 3. 定时器回调里造的拒结 ----
			setTimeout(() => {
				Promise.reject(new Error("jsbrej-in-timer"));
			}, 100);
			expect("定时器里的拒结报得出来", await waitUntil(() => countEngineLog(UNHANDLED, "jsbrej-in-timer") >= 1), true);
			expect("定时器里的拒结只报一次", countEngineLog(UNHANDLED, "jsbrej-in-timer"), 1);

			// ---- 4. 定时器回调里同步 throw：照旧走未捕获异常那条路 ----
			setTimeout(() => {
				throw new Error("jsbrej-timer-throw");
			}, 100);
			expect("定时器里同步 throw 仍然报得出来", await waitUntil(() => countEngineLog(UNCAUGHT, "jsbrej-timer-throw") >= 1), true);

			// ---- 5. reject 之后过一会儿才补 .catch：跟 Node 一致（当帧接上的不报，隔了一轮的照报）----
			const caughtAtOnce = Promise.reject(new Error("jsbrej-same-frame"));
			caughtAtOnce.catch(() => {});
			const caughtLate = Promise.reject(new Error("jsbrej-late-catch"));
			setTimeout(() => caughtLate.catch(() => {}), 60);
			expect("隔了一轮才补上 .catch 的拒结照报", await waitUntil(() => countEngineLog(UNHANDLED, "jsbrej-late-catch") >= 1), true);
			await sleep(200);
			expect("隔了一轮才补上 .catch 的也只报一次", countEngineLog(UNHANDLED, "jsbrej-late-catch"), 1);
			expect("延迟接上处理时 Node 没有绕开引擎日志自己打 warning", countEngineLog("PromiseRejectionHandledWarning"), 0);
			expect("当帧就补上 .catch 的拒结不报", countEngineLog(UNHANDLED, "jsbrej-same-frame"), 0);

			// ---- 6. 用户自己挂了监听器：事件要送到位，引擎日志不再重复刷 ----
			const received: string[] = [];
			const handledLater: number[] = [];
			const onRejection = (reason: unknown) => {
				received.push(String((reason as Error | undefined)?.message ?? reason));
			};
			const onHandled = () => {
				handledLater.push(1);
			};
			process.on("unhandledRejection", onRejection);
			process.on("rejectionHandled", onHandled);

			const userLeak = Promise.reject(new Error("jsbrej-user-listener"));
			setTimeout(() => userLeak.catch(() => {}), 60);
			expect("用户监听器收到了未处理拒结", await waitUntil(() => received.length >= 1), true);
			expect("用户监听器收到的是原来那个原因", received.join(","), "jsbrej-user-listener");
			expect("延迟接上处理时 rejectionHandled 也发给了用户", await waitUntil(() => handledLater.length >= 1), true);
			await sleep(300);
			expect("有人监听时引擎日志不重复刷", countEngineLog(UNHANDLED, "jsbrej-user-listener"), 0);

			process.off("unhandledRejection", onRejection);
			process.off("rejectionHandled", onHandled);

			// ---- 7. Shadow 环境（编辑器后台线程那种，没有帧循环）里造的漏结 ----
			if (scanner === null) {
				reportTestFailure("reject: Shadow", "找不到负责在后台线程读脚本的子节点 Scanner");
			} else {
				const topWhere = loadInBackgroundThread(scanner, "res://tests/reject/shadow-top-leak.ts");
				expect("Shadow 那次确实在别的线程上读脚本", topWhere.startsWith("loaded on thread "), true);
				expect("Shadow 环境里的漏结报得出来", await waitUntil(() => countEngineLog(UNHANDLED, "jsbrej-shadow-top") >= 1), true);
				await sleep(300);
				expect("Shadow 环境里的漏结也只报一次", countEngineLog(UNHANDLED, "jsbrej-shadow-top"), 1);

				// ---- 8. 收尾那几轮不能省：漏结是在收尾的第一轮里才造出来的，也要报出来 ----
				const microWhere = loadInBackgroundThread(scanner, "res://tests/reject/shadow-micro-leak.ts");
				expect("收尾第一轮里造出来的那条确实是在别的线程上读的", microWhere.startsWith("loaded on thread "), true);
				expect("收尾第一轮里造出来的漏结报得出来", await waitUntil(() => countEngineLog(UNHANDLED, "jsbrej-shadow-micro") >= 1), true);
				await sleep(300);
				expect("收尾第一轮里造出来的漏结也只报一次", countEngineLog(UNHANDLED, "jsbrej-shadow-micro"), 1);
			}
		} catch (error) {
			reportTestFailure("reject", error);
		} finally {
			endAsyncTest();
		}

		// 一路 reject 过来进程照常跑完：帧还在推进就说明没被哪一条未处理拒结带走
		expect("跑完全部用例后引擎还在推进帧", tree !== null && tree.get_frame() > frameAtStart, true);
	}
}
