import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestCompleted, reportTestFailure } from "../test-status";

const http = require("node:http") as typeof import("node:http");

/**
 * 引擎不读 `NODE_OPTIONS`：那个环境变量里写的 Node 启动参数，一份都不生效。
 *
 * 为什么钉住：`NODE_OPTIONS` 是命令行 node 用来给所有进程统一加参数的手感（改内存上限、
 * 开调试、换 TLS 配置）。嵌进引擎之后这条路是关掉的 —— 创建 Node 环境时明确传了
 * “不要读 NODE_OPTIONS”。这件事得钉死，因为两种走偏都很难查：
 *
 * - 有人把那一项去掉：宿主进程会在启动阶段被 node 自己拒绝（参数不认识就不许启动），
 *   表现为“引擎打不开”，而报错藏在很前面的一行里。本场景在这种情况下连哨兵都印不出来。
 * - 参数被读进来但和引擎打架：比如 `--title=...` 会把进程名改掉，`--max-http-header-size`
 *   会改网络模块的默认值。这里各挑一个能读回来的量看住，值一动就报。
 *
 * 环境变量本身没被抹掉，脚本还读得到自己传了什么，只是引擎不理它。收进套件跑时这个变量
 * 是没设的，那些值就是 node 的默认值，断言照过。真正设着变量跑的是测试矩阵里标
 * `node options` 的那一步（见 run-runtime-matrix.mts），它把三个故意捣乱的参数一起传进来。
 */

/** 矩阵那一步设进来的三个参数：一个改网络默认值、一个改进程名、一个是 node 不认识的参数 */
const FORCED_HEADER_SIZE = "12345";
const FORCED_TITLE = "jsb-node-options-title";
const BOGUS_FLAG = "--not-a-real-flag-jsb";
/** node 自己 --max-http-header-size 的默认值 */
const DEFAULT_MAX_HEADER_SIZE = 16384;

export default class TestNodeOptions extends gd.Node {
	async _ready() {
		beginAsyncTest();
		try {
			const expect = (label: string, actual: unknown, expected: unknown): void => {
				if (actual === expected) {
					console.log(`node-options ok: ${label} -> ${String(actual)}`);
					return;
				}
				reportTestFailure(`node-options: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
			};
			const nodeOptions = process.env.NODE_OPTIONS;
			const forced = typeof nodeOptions === "string" && nodeOptions.includes(BOGUS_FLAG);

			console.log(`node-options: NODE_OPTIONS=${nodeOptions === undefined ? "<没设>" : nodeOptions}`);

			// ---- 1. 网络默认值没被 --max-http-header-size 改走 ----
			expect("http.maxHeaderSize 还是 node 的默认值", http.maxHeaderSize, DEFAULT_MAX_HEADER_SIZE);

			// ---- 2. 进程名没被 --title 改走 ----
			expect("process.title 没有被 --title 改掉", process.title.includes(FORCED_TITLE), false);
			expect("启动参数没有混进 process.execArgv", process.execArgv.join(" ").includes("--max-http-header-size"), false);

			// ---- 3. 设着变量跑时（矩阵那一步）：三个捣乱参数一个都没生效，但变量本身还在 ----
			if (forced) {
				expect("NODE_OPTIONS 里写了非法参数，引擎照样跑起来了", true, true);
				expect("NODE_OPTIONS 本身没被抹掉", String(process.env.NODE_OPTIONS).includes(BOGUS_FLAG), true);
			}

			this.finishStandaloneRun();
		} catch (error) {
			reportTestFailure("node-options", error);
			const tree = this.get_tree();
			if (tree !== null && tree.current_scene === this) {
				tree.quit();
			}
		} finally {
			endAsyncTest();
		}
	}

	/**
	 * 只有本场景自己被当主场景跑（测试矩阵设着 NODE_OPTIONS 起的那一步）才由本场景收摊：
	 * 打印完成哨兵、退出引擎。被 start.ts 收进套件时，这两件事都归 start.ts，这里抢着做会多打一个哨兵。
	 */
	private finishStandaloneRun(): void {
		const tree = this.get_tree();
		if (tree === null || tree.current_scene !== this) {
			return;
		}
		reportTestCompleted();
		tree.quit();
	}
}
