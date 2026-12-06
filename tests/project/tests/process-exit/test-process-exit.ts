import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestCompleted, reportTestFailure } from "../test-status";

/**
 * 脚本不能把游戏进程结束掉；引擎收摊时脚本侧的退出钩子要跑到。
 *
 * 为什么要钉住这两件事：进程是引擎的，脚本只是住在里面的玩家代码。任何从命令行世界抄来的
 * 一段逻辑、或某个 npm 包里的「出错就退」分支，只要能真的把进程结掉，玩家的游戏就会毫无
 * 征兆地关掉，而且绕开了引擎的收尾（存档、音频、退出钩子）。所以这里定死：
 *
 * 1. `process.exit()`、`process.reallyExit()`、以及冲着自己来的 `process.kill()` 一律当场拒绝：
 *    报出「谁想退、想退成什么码、正确的收摊路是哪条」，并抛出异常 —— 调用方写这一句时认定自己
 *    后面不会再跑了，悄悄让它继续跑反而更难查。
 * 2. 引擎退出时把 `process` 上的 `exit` 钩子跑掉；钩子里刚造出来的未处理拒结也照报，不丢。
 *
 * 退出钩子那部分要等进程收摊之后才看得见，所以测试矩阵单独起一个进程把本场景当主场景跑
 * （`run-runtime-matrix.mts` 里标了 `process exit` 的那一步）：钩子打印一行 `PROCESS-EXIT-HOOK`，
 * 矩阵在那份进程的完整输出里认这一行，以及钩子里造出来的那条拒结有没有报出来。
 */

/** 引擎本次运行的日志；错误行写下来时会 flush，所以能在跑的过程中读到 */
const LOG_PATH = "user://logs/godot.log";
/** 拒绝退出那句话里的固定片段（改了措辞就得同时改这里与矩阵那一步） */
const REFUSAL = "cannot end the game process";
/** 退出钩子的标记行，矩阵在进程输出里认它 */
export const EXIT_HOOK_MARKER = "PROCESS-EXIT-HOOK";
/** 退出钩子里造出来的那条未处理拒结 */
const EXIT_HOOK_REJECTION = "jsbexit-in-exit-hook";

function engineLogCount(...needles: string[]): number {
	const text = String(gd.FileAccess.get_file_as_string(LOG_PATH));
	return text.split("\n").filter((line) => needles.every((needle) => line.includes(needle))).length;
}

function sleep(ms: number): Promise<void> {
	return new Promise((resolve) => setTimeout(resolve, ms));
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

export default class TestProcessExit extends gd.Node {
	async _ready() {
		beginAsyncTest();
		// 树要在开头就拿住：被 start.ts 从场景树上移走之后，节点上的 get_tree() 已经是空的了
		const tree = this.get_tree();
		try {
			const expect = (label: string, actual: unknown, expected: unknown): void => {
				if (actual === expected) {
					console.log(`process-exit ok: ${label} -> ${String(actual)}`);
					return;
				}
				reportTestFailure(`process-exit: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
			};

			/** 抛了异常、异常文本里有指定片段、引擎日志里也记了一行 */
			const refused = (label: string, run: () => unknown, ...needles: string[]): void => {
				const error = captureError(run);
				expect(`${label}：调用被拒绝（抛了异常）`, error !== null, true);
				for (const needle of needles) {
					expect(`${label}：异常里说清了原因（${needle}）`, String(error?.message).includes(needle), true);
				}
				expect(`${label}：拒绝的话写进了引擎日志`, engineLogCount(REFUSAL, ...needles) >= 1, true);
			};

			const refusalAtStart = engineLogCount(REFUSAL);

			// ---- 1. exit / reallyExit：不能真的把进程结掉 ----
			refused("process.exit(7)", () => process.exit(7), "process.exit()", "7");
			// reallyExit 在 @types/node 里没收（Node 自己也没当公开接口写），但引擎里确实存在，而且是最容易绕过
			// exit 的一手，按它实际的样子取来测。
			const reallyExit = (process as unknown as { reallyExit(code: number): void }).reallyExit;
			refused("process.reallyExit(5)", () => reallyExit.call(process, 5), "process.reallyExit()", "5");

			// ---- 2. 冲着自己来的 kill：一发 SIGTERM 就能带走进程，同样要挡 ----
			refused("process.kill(自己的 pid)", () => process.kill(process.pid), "process.kill()", `pid ${String(process.pid)}`, "signal 15");
			refused("process.kill(自己的 pid, 9)", () => process.kill(process.pid, 9), "process.kill()", "signal 9");
			refused("process.kill(0)（整个进程组）", () => process.kill(0), "process.kill()", "pid 0");

			// ---- 3. 该放行的还得放行：信号 0 只是探活，别人的 pid 交给 node 处理 ----
			expect("process.kill(自己的 pid, 0) 只是探活，照常放行", captureError(() => process.kill(process.pid, 0)), null);
			// 不存在的进程：报错该由 node 自己给（ESRCH），说明守卫把这一发转发了出去，没当成“冲着自己来”挡下
			const otherTarget = captureError(() => process.kill(999999, 0)) as (NodeJS.ErrnoException | null);
			expect("发给别的 pid 时转给 node 原件（不存在的进程报出 node 自己的 ESRCH）", otherTarget?.code, "ESRCH");

			// ---- 4. 走到这里进程还在，说明上面那几次都没真的退 ----
			expect("拒绝退出没有把进程标记成要退出（process.exitCode 仍然没设）", process.exitCode, undefined);
			const frameBefore = tree ? tree.get_frame() : -1;
			await sleep(120);
			expect("拒绝退出之后引擎还在推进帧", tree !== null && tree.get_frame() > frameBefore, true);

			// ---- 5. 退出钩子：引擎收摊时要跑到，钩子里造的未处理拒结也要报出来 ----
			process.on("exit", (code: number) => {
				console.log(`${EXIT_HOOK_MARKER} ran with exit code ${String(code)}`);
				Promise.reject(new Error(EXIT_HOOK_REJECTION));
			});

			await sleep(120);
			expect("拒绝退出的那五条各报了一次", engineLogCount(REFUSAL) - refusalAtStart, 5);
			this.finishStandaloneRun(tree);
		} catch (error) {
			reportTestFailure("process-exit", error);
			if (tree !== null && tree.current_scene === this) {
				tree.quit();
			}
		} finally {
			endAsyncTest();
		}
	}

	/**
	 * 只有本场景自己被当主场景跑（测试矩阵为退出钩子单独起的那一步）才由本场景收摊：
	 * 打印完成哨兵、退出引擎。被 start.ts 收进套件时，这两件事都归 start.ts，这里抢着做会多打一个哨兵。
	 */
	private finishStandaloneRun(tree: gd.SceneTree | null): void {
		if (tree === null || tree.current_scene !== this) {
			return;
		}
		reportTestCompleted();
		tree.quit();
	}
}
