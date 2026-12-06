import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestFailure } from "../test-status";

/**
 * 一份脚本在一次装载里，顶层代码只应当被执行一遍。
 *
 * 装载脚本连着有两步：把模块读进来，再重算一遍导出属性表（编辑器那种构建才会做后一步）。
 * 两步都得在同一份 JS 环境里做：中途另要一份环境，那份环境没见过这个模块，顶层代码就又被跑了
 * 一遍——顶层的副作用做了两次，登记在两份环境里的类也不是同一个。主线程上两次要到的都是主环境，
 * 所以只有后台线程（编辑器后台装载脚本用的那种 Shadow 环境）才试得出来。
 *
 * 环境池里的每份环境都记着是哪条线程建的，同一条线程接着用自已那份，换线程时才要换一份；
 * 所以用例先用一条后台线程把环境领出来交回池子，再换一条线程装载探针，让它领到一份
 * "登记在别人名下"的环境——这才是编辑器后台装载脚本时的实际情况。
 */

/** 打点文件的行数就是顶层代码执行的遍数，这个数只在编辑器那种构建里才可能超过 1 */
const EXPECTED_TOP_LEVEL_RUNS = 1;

interface Scanner {
	callv(method: string, args: unknown): unknown;
}

interface LoadReport {
	thread_id: string | number;
	global_name?: string;
	properties?: Record<string, number>;
	error?: string;
}

function callv(scanner: Scanner, method: string): string {
	return String(scanner.callv(method, gd.GArray.create([])));
}

function loadReport(scanner: Scanner, method: string): LoadReport {
	const report = JSON.parse(callv(scanner, method)) as LoadReport;
	if (report.error) {
		throw new Error(`${method} 装载失败：${report.error}`);
	}
	return report;
}

function sleep(ms: number): Promise<void> {
	return new Promise((resolve) => setTimeout(resolve, ms));
}

function expect(label: string, actual: unknown, expected: unknown): void {
	if (actual === expected) {
		console.log(`top-level ok: ${label} -> ${String(actual)}`);
		return;
	}
	reportTestFailure(`top-level: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

export default class TestTopLevel extends gd.Node {
	async _ready() {
		beginAsyncTest();
		try {
			const node = this.get_node_or_null("Scanner");
			if (node === null) {
				throw new Error("找不到负责装载脚本的子节点 Scanner");
			}
			const scanner = node as unknown as Scanner;
			callv(scanner, "clean_marks");

			// ---- 第一条后台线程：把一份 Shadow 环境领出来，用完交回环境池 ----
			const seeded = loadReport(scanner, "seed_in_background_thread");

			// ---- 第二条后台线程：装载探针脚本 ----
			const probe = loadReport(scanner, "read_probe_in_background_thread");
			expect("两次装载发生在两条不同的后台线程上", String(seeded.thread_id) !== String(probe.thread_id), true);
			expect("探针装出来的是脚本类", probe.global_name, "TopLevelProbe");
			expect(
				"探针登记的导出属性读得到（重算属性表那一步确实跑了）",
				Object.keys(probe.properties ?? {}).includes("speed"),
				true,
			);

			// ---- 关键那条：顶层代码执行了几遍 ----
			const marks = Number(callv(scanner, "mark_count"));
			expect("后台线程装载探针时，顶层代码只执行了一遍", marks, EXPECTED_TOP_LEVEL_RUNS);

			// 再等一会儿重新数一遍：晚到的那次求值（换个环境重跑一遍）也是这一轮里发生的，
			// 数出来还是同一个数才算稳定
			await sleep(300);
			expect("过一会儿再数，顶层代码没有多出第二遍", Number(callv(scanner, "mark_count")), EXPECTED_TOP_LEVEL_RUNS);
		} catch (error) {
			reportTestFailure("top-level", error);
		} finally {
			endAsyncTest();
		}
	}
}
