import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestFailure } from "../test-status";

/**
 * 后台线程读脚本时，GodotJS 开的是 Shadow 环境。这里要盯的是那份环境到底是不是一份完整的
 * Node 环境，以及它有没有渗到主环境里去。
 *
 * 分工：
 * - probe 脚本（shadow-probe.ts）在"当前这份环境"里查 Node 特征；
 * - scan.gd 在后台线程 / 主线程各读一遍 probe 脚本，把读到的脚本元信息交回来；
 * - 本文件把两边的结果对齐核对。
 *
 * 动态 import 的承诺要等环境的队列清一次才兑现：Shadow 环境没有逐帧回调，靠脚本装载收尾时
 * 清一次；主环境靠引擎每帧清。两种情况都会兑现，所以同一套断言在两边都要成立。
 */

const TYPE_FLOAT = 3;

/** 一份采样：在哪个线程上读的、读出什么类、什么属性。
 * caller_thread_id 走 JSON 交回来，线程号在引擎里是整数，读出来可能是字符串，比较时两边都转成文本 */
interface ProbeScan {
	caller_thread_id: string | number;
	global_name: string;
	base_type: string;
	properties: Record<string, number>;
	error?: string;
}

/** probe 用 Node 的 fs 写在 user:// 下的结果文件 */
interface ProbeResult {
	processIsObject: boolean;
	typescriptStrip: boolean;
	createRequire: boolean;
	/** worker_threads 里“我是什么线程”那一组值，每条要么是该值的 JSON，要么是 "unanswerable" */
	threadIdentity: Record<string, string>;
	dynamicImport: string;
	writtenWithNodeFs: boolean;
}

/** Scanner 节点上的脚本是 GDScript（scan.gd），没有类型信息可用，只能走 Object.callv 调它 */
interface ShadowScanner {
	callv(method: string, args: unknown): unknown;
}

// 一项一行：对不上就把差异打出来，通过了也打一行，好从日志里确认哪几项真的跑了。
function expect(label: string, actual: unknown, expected: unknown): void {
	if (actual === expected) {
		console.log(`shadow ok: ${label} -> ${String(actual)}`);
		return;
	}
	reportTestFailure(`shadow: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

function callv(scanner: ShadowScanner, method: string, args: unknown[] = []): string {
	// callv 的第二个参数就是实参列表，每一项对应一个形参
	return String(scanner.callv(method, gd.GArray.create(args)));
}

function scan(scanner: ShadowScanner, method: string): ProbeScan {
	return JSON.parse(callv(scanner, method)) as ProbeScan;
}

/** 采样里读出来的属性名就是 probe 在那份环境里查到的结论；两边的属性表应当一模一样 */
function checkFacts(label: string, report: ProbeScan) {
	if (report.error) {
		throw new Error(`${label} 采样失败：${report.error}`);
	}
	const names = Object.keys(report.properties);
	expect(`${label} typeof process === "object"`, names.includes("processIsNodeJSObject"), true);
	expect(`${label} process.features.typescript === "strip"`, names.includes("typescriptIsStripped"), true);
	expect(`${label} require("node:module").createRequire`, names.includes("createRequireAvailable"), true);
	expect(`${label} 读到了类名`, report.global_name, "ShadowProbe");
	expect(`${label} 读到了基类`, report.base_type, "Node");
	expect(`${label} speed 的属性类型`, report.properties.speed, TYPE_FLOAT);
}

/**
 * 动态 import 的结果由 probe 用 Node 的 fs 写成 user:// 下的一份 JSON。
 * 读不到这份文件就是那份环境的队列没清过——动态 import 的后续还压着，没兑现。
 *
 * onMainThread 说清这份结果是在哪一份环境里采的：worker_threads 的线程身份只在那份真的
 * 主线程上才答得出来。
 */
function checkDynamicImport(label: string, text: string, onMainThread: boolean): ProbeResult {
	expect(`${label} 写了结果文件`, text !== "", true);
	const result = JSON.parse(text) as ProbeResult;
	expect(`${label} 动态 import 拿到的模块内容`, result.dynamicImport, "shadow-target-ok");
	expect(`${label} 结果文件是 Node 的 fs 写的`, result.writtenWithNodeFs, true);
	expect(`${label} 结果文件里的 process`, result.processIsObject, true);
	expect(`${label} 结果文件里的 TypeScript 转译`, result.typescriptStrip, true);
	expect(`${label} 结果文件里的 createRequire`, result.createRequire, true);
	if (onMainThread) {
		// 主环境就是 Node 所在的那条线程，这几个值答得出来，而且与线程号断言对得上
		expect(`${label} isMainThread 答得出来`, result.threadIdentity.isMainThread, "true");
	} else {
		// Shadow 环境既不是 Node 的主线程，也不是 worker_threads 开的线程，Node 给的任何值都是谎话，
		// 所以这几条一律问不出来（读一下就报错）。线程真的换过，由上面那条线程号断言负责。
		for (const name of ["isMainThread", "threadId", "parentPort", "workerData", "resourceLimits"]) {
			expect(`${label} ${name} 不报假值`, result.threadIdentity[name], "unanswerable");
		}
	}
	return result;
}

export default class TestShadow extends gd.Node {
	async _ready() {
		// 后台线程那一份采样要等引擎的线程跑完才交回来，登记成异步测试，收尾的汇总会等它
		beginAsyncTest();
		try {
			const node = this.get_node_or_null("Scanner");
			if (node === null) {
				throw new Error("找不到负责采样的子节点 Scanner");
			}
			const scanner = node as unknown as ShadowScanner;
			callv(scanner, "clean_result_file");
			// 开跑前主环境里还没有这份记录：probe 还没被任何环境执行过
			expect("主环境里还没有 __jsbShadowProbe 这份记录", (globalThis as any).__jsbShadowProbe, undefined);

			// ---- 后台线程（读脚本的是 Shadow 环境）----
			const mainThreadId = String(gd.OS.get_thread_caller_id());
			const background = scan(scanner, "read_in_background_thread");
			expect("后台线程真的换了线程", String(background.caller_thread_id) !== mainThreadId, true);
			checkFacts("后台线程(Shadow)", background);
			// Shadow 环境没有逐帧回调，它那份队列在脚本装载收尾时被清了一次，到这里已经写好了
			const shadowResult = checkDynamicImport("后台线程(Shadow)", callv(scanner, "probe_result_text"), false);

			// Shadow 里执行脚本不能把它的 globalThis 渗到主环境来
			expect("Shadow 没有把 __jsbShadowProbe 写进主环境", (globalThis as any).__jsbShadowProbe, undefined);

			// ---- 主线程（读脚本的是主环境）----
			callv(scanner, "clean_result_file");
			const mainThread = scan(scanner, "read_in_main_thread");
			expect("主线程读到的就是主线程", String(mainThread.caller_thread_id) === mainThreadId, true);
			checkFacts("主环境", mainThread);
			expect("主环境执行脚本后才写下自己的记录", typeof (globalThis as any).__jsbShadowProbe, "object");

			// 主环境的队列由引擎每帧清一次，动态 import 的后续要等下一帧才兑现
			await new Promise((resolve) => setTimeout(resolve, 100));
			const mainResult = checkDynamicImport("主环境", callv(scanner, "probe_result_text"), true);

			console.log("Shadow 环境读到的 Node 特征:", JSON.stringify(shadowResult));
			console.log("主环境读到的 Node 特征:", JSON.stringify(mainResult));
		} catch (error) {
			reportTestFailure("shadow", error);
		} finally {
			endAsyncTest();
		}
	}
}
