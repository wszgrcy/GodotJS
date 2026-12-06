import gd from "godot";
import { reportTestCompleted, reportTestFailure } from "../test-status";

/**
 * 调试通道：Node 自带的调试器（Chrome DevTools 协议）能不能起、能不能连。
 *
 * GodotJS 不再自己实现调试协议，直接把 Node 的调试器开起来。这条用例钉住三件事：
 * 1. 端口跟着项目设置走：设置里写哪个端口，调试器就监听哪个端口；
 * 2. 调试口真的在监听，也真的允许连接（按 DevTools 协议握手、收发命令）；
 * 3. 连上来调试的是「正在跑项目脚本的那份 JS 环境」——用只写在这份环境里的全局变量当暗号，
 *    调试器读回来是同一个值才算数。
 *
 * 这份用例由测试矩阵单独起一个进程跑（见 scripts/test/run-runtime-matrix.mts 的调试通道那一步），
 * 不在 tests/start.ts 的套件清单里：连上调试客户端会让别处正在进行的脚本装载变慢，
 * 而 shadow / top-level 那些套件正好在后台线程上装载脚本，两件事挤在一个进程里同时跑会互相拖累。
 *
 * 跑之前矩阵会为这个进程现挑一个空闲端口（写进测试工程的 override.cfg），这里只认项目设置里的值；
 * 端口拿不到、或者连上的不是本进程，下面每一项都是当场判负，不靠“上一个进程碰巧退干净”。
 */

/**
 * 写进全局的暗号：调试器读回来是它，才说明连的是跑项目脚本的那份环境。
 *
 * 暗号每起一个进程都换一个（带进程号与一份随机数）：另一份也在跑这份用例的引擎进程，
 * 手里的暗号跟这里不一样，连错了立刻对不上。写死一个字做不到这一点——
 * 同时跑的两个引擎进程会互相顶包，端口被占时也能“连对了”。
 */
const DEBUG_MARKER = `godotjs-debug-channel-ok-${String(process.pid)}-${Math.random().toString(36).slice(2, 10)}`;

/** 单次网络往来的等待上限：调试口没起来时不要白等 */
const REQUEST_TIMEOUT_MS = 5000;

/** 整份用例的看门狗上限 */
const WATCHDOG_MS = 30000;

interface DebugTarget {
	webSocketDebuggerUrl?: string;
}

/** DevTools 协议的一条应答 */
interface ProtocolReply {
	id?: number;
	result?: { result?: { value?: unknown } };
	error?: { message?: string };
}

function debuggerPort(): number {
	return Number(gd.ProjectSettings.get_setting("GodotJS/runtime/debugger/debugger_port"));
}

async function fetchJson(url: string, whatFailedMeans?: string): Promise<unknown> {
	let response: Response;

	try {
		response = await fetch(url);
	} catch (error) {
		throw new Error(`${url} 取不到：${String(error)}${whatFailedMeans ? `（${whatFailedMeans}）` : ""}`);
	}

	if (response.status !== 200) {
		throw new Error(`${url} 返回 ${String(response.status)}`);
	}

	return await response.json();
}

/** 连上调试口，一次把命令发出去，等每条命令都回音 */
function runDebugCommands(wsUrl: string, commands: Array<{ method: string; params?: Record<string, unknown> }>): Promise<Map<number, ProtocolReply>> {
	return new Promise<Map<number, ProtocolReply>>((resolve, reject) => {
		const replies = new Map<number, ProtocolReply>();
		const socket = new WebSocket(wsUrl);

		const timer = setTimeout(() => {
			socket.close();
			reject(new Error(`调试口在 ${String(REQUEST_TIMEOUT_MS)}ms 内没有回全部命令（已回 ${String(replies.size)}/${String(commands.length)}）`));
		}, REQUEST_TIMEOUT_MS);

		socket.onopen = () => {
			for (const [index, command] of commands.entries()) {
				socket.send(JSON.stringify({ id: index + 1, method: command.method, params: command.params ?? {} }));
			}
		};
		socket.onmessage = (event) => {
			const reply = JSON.parse(String(event.data)) as ProtocolReply;
			if (typeof reply.id === "number") {
				replies.set(reply.id, reply);
				if (replies.size === commands.length) {
					clearTimeout(timer);
					socket.close();
					resolve(replies);
				}
			}
		};
		socket.onerror = () => {
			clearTimeout(timer);
			reject(new Error("调试口拒绝连接或连接中断"));
		};
	});
}

/** 取 Runtime.evaluate 的返回值；命令本身报错就抛出去 */
function evaluated(reply: ProtocolReply | undefined): unknown {	if (reply === undefined) {
		throw new Error("调试口没回这条命令");
	}
	if (reply.error !== undefined) {
		throw new Error(`调试命令报错：${String(reply.error.message)}`);
	}
	return reply.result?.result?.value;
}

function check(label: string, actual: unknown, expected: unknown): void {
	if (actual === expected) {
		console.log(`debug ok: ${label} -> ${String(actual)}`);
		return;
	}
	throw new Error(`${label}：期望 ${String(expected)}，实际 ${String(actual)}`);
}

export default class TestDebug extends gd.Node {
	async _ready() {
		// 看门狗：调试口没起来时，取 /json/version 的请求可能一直挂着，那时这份用例会一声不响地卡住。
		const watchdog = setTimeout(() => {
			reportTestFailure("debug", new Error(`${String(WATCHDOG_MS)}ms 内没走完调试通道检查`));
			this.get_tree()?.quit();
		}, WATCHDOG_MS);

		try {
			(globalThis as Record<string, unknown>).__jsbDebugMarker = DEBUG_MARKER;

			const port = debuggerPort();
			if (!(port > 0)) {
				throw new Error(`项目设置里的调试端口不可用：${String(port)}`);
			}

			// 端口是测试矩阵为这个进程现挑的（见 scripts/test/run-runtime-matrix.mts 的调试端口那一段）。
			// 本进程没能把它拿下来的时候，这里要么根本连不上，要么连上的是别人的调试口——
			// 下面两次核对（地址必须是本进程这个端口、暗号必须读得回来）就是用来当场把它兑掉的。
			const portHint = `调试口没在 ${String(port)} 上监听：多半是这个端口已被别的进程占住，或者引擎没拿到测试写下的端口`;
			const version = (await fetchJson(`http://127.0.0.1:${String(port)}/json/version`, portHint)) as { Browser?: string };
			if (typeof version.Browser !== "string" || version.Browser.length === 0) {
				throw new Error("调试口的 /json/version 没报出 Browser");
			}
			console.log(`debug ok: 调试口按项目设置监听在 ${String(port)}，${version.Browser}`);

			const targets = (await fetchJson(`http://127.0.0.1:${String(port)}/json/list`, portHint)) as DebugTarget[];
			if (!Array.isArray(targets) || targets.length === 0) {
				throw new Error("调试口的 /json/list 里没有可连的目标");
			}
			const wsUrl = targets[0].webSocketDebuggerUrl ?? "";
			if (!wsUrl.startsWith("ws://")) {
				throw new Error(`目标没给出可连的地址：${wsUrl}`);
			}
			// 可连目标报回来的地址必须就是本进程这个端口，不然这份目标就是别人家的调试口。
			if (new URL(wsUrl).port !== String(port)) {
				throw new Error(`调试目标报回的端口不是 ${String(port)}，连上的不是本进程的调试口：${wsUrl}`);
			}
			console.log(`debug ok: /json/list 给出 ${String(targets.length)} 个可连目标，地址就在 ${String(port)}`);

			const replies = await runDebugCommands(wsUrl, [
				{ method: "Runtime.enable" },
				{ method: "Debugger.enable" },
				{ method: "Runtime.evaluate", params: { expression: "globalThis.__jsbDebugMarker", returnByValue: true } },
				{ method: "Runtime.evaluate", params: { expression: "typeof require", returnByValue: true } },
			]);

			check("Runtime.enable 应答没有报错", replies.get(1)?.error === undefined, true);
			check("Debugger.enable 应答没有报错（打断点用的就是这一族命令）", replies.get(2)?.error === undefined, true);
			check("调试器读到的暗号与跑项目脚本的那份环境一致", evaluated(replies.get(3)), DEBUG_MARKER);
			check("调试器里 require 也可用（证明确实是 Node 撑着的这份环境）", evaluated(replies.get(4)), "function");

			reportTestCompleted();
		} catch (error) {
			reportTestFailure("debug", error);
		} finally {
			clearTimeout(watchdog);
			this.get_tree()?.quit();
		}
	}
}
