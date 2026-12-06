import gd from "godot";
import { reportTestCompleted, reportTestFailure } from "../test-status";

/**
 * 调试口被别的进程占住时的表现：引擎不能装成「调试口已经开好了」。
 *
 * 业务场景：调试口是在引擎启动、项目脚本还没加载那一段时间里开的，开在哪个端口由项目设置
 * `GodotJS/runtime/debugger/debugger_port` 说了算。那个端口很可能已经被别的进程占着
 * （上一个还没退干净的引擎、同事自己开的调试器、机器上任意一个占着这个端口的服务）。
 * Node 那边碰到这种情况只往标准错误打一行「Starting inspector on 127.0.0.1:<端口> failed:
 * address already in use」就继续跑：open 调用本身不报错，inspector.url() 也照样给得出地址。
 * 引擎要是照单全收，日志就会说「DevTools 在这个端口监听」，而这个端口上站着的是别人 ——
 * 用户按日志连上去，调试的是别人那份环境（报回来的现象是 Runtime.evaluate 说
 * "Cannot find default execution context"，或者读到的是别人的变量）。
 *
 * 这份用例钉住「没真绑上就别装成功」这一半：
 * 1. 端口上确实有调试口（占位进程在那儿），但本进程没把它当成已经开启（inspector.url() 是 undefined）；
 * 2. 那个端口上的调试口确实不是本进程的：暗号读不回来、进程号也不是本进程这个。
 * 「日志里不许出现那句谎报」由测试矩阵读引擎的输出核对（见 scripts/test/run-runtime-matrix.mts 的 debug port busy 那一步）。
 *
 * 跟 test-debug.ts 一样，这份用例由测试矩阵单独起一个进程跑，而且要先由矩阵把一个「别人的调试器」
 * 起在这个端口上：占位必须赶在引擎启动之前，脚本在自己的进程里做不到这件事。
 * 占位没到位时下面第一项就当场判负，不放行 —— 那份用例就没意义了。
 */

/**
 * 写进全局的暗号：端口上那份调试口读不回它，才证明「连上去的不是本进程」。
 * 每起一个进程换一个，避免同时跑的两份引擎互相顶包。
 */
const DEBUG_MARKER = `godotjs-debug-port-busy-${String(process.pid)}-${Math.random().toString(36).slice(2, 10)}`;

/** 单次网络往来的等待上限：端口上没人理我们时不要白等 */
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

/** 连上某个调试口，一次把命令发出去，等每条命令都回音 */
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

/**
 * 取 Runtime.evaluate 的结果。命令本身报错就把报错原文当结果交出去：
 * 这份用例要的就是「读不回本进程的暗号」，读不回的原因（报错、返回 undefined）都只是旁证，别把它当成用例失败。
 */
function evaluatedText(reply: ProtocolReply | undefined): string {
	if (reply === undefined) {
		return "（这条命令没有回音）";
	}
	if (reply.error !== undefined) {
		return `（命令报错：${String(reply.error.message)}）`;
	}
	return String(reply.result?.result?.value);
}

export default class TestDebugPortBusy extends gd.Node {
	async _ready() {
		// 看门狗：端口上没人理我们时，某个请求可能一直挂着，那时这份用例会一声不响地卡住。
		const watchdog = setTimeout(() => {
			reportTestFailure("debug-port-busy", new Error(`${String(WATCHDOG_MS)}ms 内没走完「调试口被占」检查`));
			this.get_tree()?.quit();
		}, WATCHDOG_MS);

		try {
			(globalThis as Record<string, unknown>).__jsbDebugMarkerBusy = DEBUG_MARKER;

			const port = debuggerPort();
			if (!(port > 0)) {
				throw new Error(`项目设置里的调试端口不可用：${String(port)}`);
			}

			// 第一项先确认占位到位。引擎这时已经判定「这个端口我拿不到」，所以端口上有调试口可问，
			// 只能是占位那份的；端口空着就说明矩阵没把占位起来，这份用例问不出任何东西。
			const occupantHint = "端口上没有可问的调试口：占位的那份调试器没起来，这份用例问不出问题，先去查矩阵那一步";
			const version = (await fetchJson(`http://127.0.0.1:${String(port)}/json/version`, occupantHint)) as { Browser?: string };
			if (typeof version.Browser !== "string" || version.Browser.length === 0) {
				throw new Error("占位那份调试口的 /json/version 没报出 Browser");
			}
			console.log(`debug ok: 端口 ${String(port)} 上有调试口在应答 /json/version（${version.Browser}），下面确认它不是本进程开的`);

			// 引擎没真绑上这个端口，本进程的 Node 就该完全不知道有调试口这回事。
			// 这一步盯的就是修掉的那个谎报：端口被占时 Node 的 inspector.open() 其实照样不报错、
			// inspector.url() 也照样给得出地址，引擎必须先判定失败、别去叫 Node 开。
			const ownUrl = process.getBuiltinModule("node:inspector").url();
			if (ownUrl !== undefined) {
				throw new Error(`端口 ${String(port)} 是别人的，本进程却说自己已经开了调试口：${String(ownUrl)}`);
			}
			console.log("debug ok: 本进程没把调试口当成已开启（inspector.url() 是 undefined）");

			// 端口上那份调试口读不回本进程的东西：暗号读不回、进程号也不是本进程这个。
			// 老版本的引擎就是在这里被糊过去的 —— 它照样报「在监听」，而这里连上的是别人的环境。
			const targets = (await fetchJson(`http://127.0.0.1:${String(port)}/json/list`, occupantHint)) as DebugTarget[];
			if (!Array.isArray(targets) || targets.length === 0) {
				throw new Error("占位那份调试口的 /json/list 里没有可连的目标");
			}
			const wsUrl = targets[0].webSocketDebuggerUrl ?? "";
			if (!wsUrl.startsWith("ws://")) {
				throw new Error(`占位那份调试口没给出可连的地址：${wsUrl}`);
			}

			const replies = await runDebugCommands(wsUrl, [
				{ method: "Runtime.enable" },
				{ method: "Runtime.evaluate", params: { expression: "globalThis.__jsbDebugMarkerBusy", returnByValue: true } },
				{ method: "Runtime.evaluate", params: { expression: "process.pid", returnByValue: true } },
			]);

			const remoteMarker = evaluatedText(replies.get(2));
			if (remoteMarker === DEBUG_MARKER) {
				throw new Error("从端口上那份调试口读回了本进程的暗号：本进程其实开着调试口，跟「端口被占」这个前提对不上");
			}

			const remotePid = evaluatedText(replies.get(3));
			if (remotePid === String(process.pid)) {
				throw new Error(`端口上那份调试口的进程号与本进程相同（${remotePid}）：本进程其实开着调试口，跟「端口被占」这个前提对不上`);
			}

			console.log(
				`debug ok: 端口 ${String(port)} 上那份调试口不是本进程 —— 暗号读回「${remoteMarker}」（本进程是 ${DEBUG_MARKER}），` +
				`进程号 ${remotePid}（本进程 ${String(process.pid)}）`,
			);

			reportTestCompleted();
		} catch (error) {
			reportTestFailure("debug-port-busy", error);
		} finally {
			clearTimeout(watchdog);
			this.get_tree()?.quit();
		}
	}
}
