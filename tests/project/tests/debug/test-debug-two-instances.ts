import gd from "godot";
import jsb from "godot-jsb";
import { reportTestCompleted, reportTestFailure } from "../test-status";

const fs = require("node:fs") as typeof import("node:fs");
const path = require("node:path") as typeof import("node:path");

/**
 * 两份引擎同时在跑，各自开调试口，互不干扰。
 *
 * 业务场景：一台机器上同时开着好几份引擎是常态（改代码的一份、跑测试的一份，或者就是多开了几个项目窗口）。
 * 调试口要是写死一个端口号，谁先起来谁占走，后起的那份要么报错要么装成自己开好了，连上去才发现调试的是别人。
 * 端口填 0（现在两份端口设置的默认值）就是让引擎自己挑一个当下空闲的端口，多开谁也不拦谁。
 *
 * 这份用例钉住「多开真的各开各的」。两份引擎由测试矩阵同时起来（见 scripts/test/run-runtime-matrix.mts
 * 的 debug two instances 那一步），两边都在跑的时候才问得出问题：一份先跑完退掉了，另一份再去问它的调试口
 * 只会问出一句连不上。每份都核这四件事：
 * 1. 引擎把实际开起来的地址交了出来（jsb.get_debugger_url()，端口填 0 时这里就是引擎挑的那个号）；
 * 2. 这个地址上的调试口读回的暗号是本进程这份环境的（暗号里带进程号与随机数，每进程换一个）；
 * 3. 另一份引擎的调试口读回的是另一份的暗号，两边端口号不同；
 * 4. 两边互相等到对方核完才退（等不到就判负），所以两边都过了就说明核对真是「同时开着」时做的。
 */

/** 写进全局的暗号：只有本进程这份环境里有它，别的引擎读不到 */
const DEBUG_MARKER = `godotjs-two-instances-${String(process.pid)}-${Math.random().toString(36).slice(2, 10)}`;

/** 本份引擎在这轮里的代号（A / B），由测试矩阵指定 */
const instanceTag = String(process.env.JSB_DEBUG_INSTANCE ?? "");

/** 两边碰头用的目录，由测试矩阵建好并指进来 */
const rendezvousDir = String(process.env.JSB_DEBUG_RENDEZVOUS ?? "");

/** 两边都到齐了才能碰头、也才能退场 */
const barrierReady = instanceTag.length > 0 && rendezvousDir.length > 0 && fs.existsSync(rendezvousDir);

const ownReportPath = path.join(rendezvousDir, `${instanceTag}.port.json`);
const ownOutcomePath = path.join(rendezvousDir, `${instanceTag}.outcome.json`);

/** 等对方到场 / 等对方核完的时间上限（另一份引擎这会儿正在启动，或者正在跑它自己的核对） */
const PEER_WAIT_MS = 60000;

/** 一次网络往来的等待上限 */
const REQUEST_TIMEOUT_MS = 5000;

/** 整份用例的看门狗上限（要盖住两边互相等的那两段时间） */
const WATCHDOG_MS = 150000;

/** 一份引擎报给对方的东西 */
interface InstanceReport {
	tag: string;
	pid: number;
	port: number;
	marker: string;
}

interface DebugTarget {
	webSocketDebuggerUrl?: string;
}

interface ProtocolReply {
	id?: number;
	result?: { result?: { value?: unknown } };
	error?: { message?: string };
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
 * 问一个调试口要暗号与本进程进程号。地址上问不出东西就抛出去（连不上、读不到值都算）；
 * 命令报错了把报错原文当结果交出去，让调用处去比内容 —— 「读不回这个暗号」本身就是要问的事。
 */
async function askDebugger(port: number): Promise<{ marker: string; pid: string }> {
	const hint = `端口 ${String(port)} 上问不出调试目标`;
	const targets = (await fetchJson(`http://127.0.0.1:${String(port)}/json/list`, hint)) as DebugTarget[];
	if (!Array.isArray(targets) || targets.length === 0) {
		throw new Error(hint);
	}

	const wsUrl = targets[0].webSocketDebuggerUrl ?? "";
	if (!wsUrl.startsWith("ws://")) {
		throw new Error(`端口 ${String(port)} 上的调试目标没给出可连的地址：${wsUrl}`);
	}

	const replies = await runDebugCommands(wsUrl, [
		{ method: "Runtime.evaluate", params: { expression: "globalThis.__jsbTwoInstancesMarker", returnByValue: true } },
		{ method: "Runtime.evaluate", params: { expression: "process.pid", returnByValue: true } },
	]);

	const markerReply = replies.get(1);
	if (markerReply === undefined) {
		throw new Error(`端口 ${String(port)} 上的调试口没回这条命令`);
	}

	return {
		marker: markerReply.error !== undefined ? `（命令报错：${String(markerReply.error.message)}）` : String(markerReply.result?.result?.value),
		pid: replies.get(2)?.result?.result?.value === undefined ? "（读不到进程号）" : String(replies.get(2)?.result?.result?.value),
	};
}

/** 碰头目录里报结果用的三个状态：“还在核对”不是结果，对方要接着等 */
const OUTCOME_CHECKING = "还在核对";
const OUTCOME_OK = "ok";

/** 把自己的报告（端口与暗号）写进碰头目录，让对方认得出 */
function writeOwnReport(report: InstanceReport): void {
	fs.writeFileSync(ownReportPath, JSON.stringify(report), "utf-8");
}

/** 把自己的核对结果写进碰头目录。 */
function writeOwnOutcome(outcome: string): void {
	fs.writeFileSync(ownOutcomePath, JSON.stringify({ tag: instanceTag, outcome }), "utf-8");
}

/** 每回隔 200ms 问一遍，不去干等 */
async function waitABit(): Promise<void> {
	await new Promise((resolve) => setTimeout(resolve, 200));
}

/**
 * 等对方到场：碰头目录里出现另一份报告就交出来。
 *
 * 等不到对方有两种可能，都要报出来：矩阵只起来了一份引擎，或者另一份在启动阶段就退了
 * （端口拿不到时引擎不会硬撑，那份报告根本不会写出来）。
 */
async function waitForPeer(): Promise<InstanceReport> {
	const deadline = Date.now() + PEER_WAIT_MS;

	for (;;) {
		for (const name of fs.readdirSync(rendezvousDir) as string[]) {
			if (!name.endsWith(".port.json")) {
				continue;
			}

			const report = JSON.parse(String(fs.readFileSync(path.join(rendezvousDir, name), "utf-8"))) as InstanceReport;
			if (report.tag !== instanceTag) {
				return report;
			}
		}

		if (Date.now() >= deadline) {
			throw new Error(
				`${String(PEER_WAIT_MS)}ms 没等到另一份引擎到场（碰头目录 ${rendezvousDir} 里只有自己这份）——` +
				"另一份没起来，或者起不来（多半是调试端口拿不到）",
			);
		}

		await waitABit();
	}
}

/**
 * 等对方把核对做到个结果（ok 或者失败原因），“还在核对”不算结果。
 *
 * 为什么要等：一份先退了，另一份再去问它的调试口就只会问出一句连不上，而那个连不上根本不是两边要查的事。
 * 对方把失败原因写进来了就马上判负，不必等到超时。
 */
async function waitForPeerOutcome(peerTag: string): Promise<void> {
	const peerOutcomePath = path.join(rendezvousDir, `${peerTag}.outcome.json`);
	const deadline = Date.now() + PEER_WAIT_MS;

	for (;;) {
		if (fs.existsSync(peerOutcomePath)) {
			const outcome = String((JSON.parse(String(fs.readFileSync(peerOutcomePath, "utf-8"))) as { outcome: string }).outcome);

			if (outcome === OUTCOME_OK) {
				return;
			}
			if (outcome !== OUTCOME_CHECKING) {
				throw new Error(`${peerTag} 那份没能完成核对：${outcome}`);
			}
		}

		if (Date.now() >= deadline) {
			throw new Error(
				`${String(PEER_WAIT_MS)}ms 没等到 ${peerTag} 那份给出核对结果（碰头目录 ${rendezvousDir}）——它多半是半路退了，` +
				"去查它那一份的输出",
			);
		}

		await waitABit();
	}
}

function check(label: string, actual: unknown, expected: unknown): void {
	if (actual === expected) {
		console.log(`debug ok: ${label} -> ${String(actual)}`);
		return;
	}
	throw new Error(`${label}：期望 ${String(expected)}，实际 ${String(actual)}`);
}

export default class TestDebugTwoInstances extends gd.Node {
	async _ready() {
		const watchdog = setTimeout(() => {
			reportTestFailure("debug-two-instances", new Error(`${String(WATCHDOG_MS)}ms 内没走完「两份引擎各自开调试口」检查`));
			this.get_tree()?.quit();
		}, WATCHDOG_MS);

		let ownOutcome = "还没跑到核对";
		let peerTag = "";

		try {
			(globalThis as Record<string, unknown>).__jsbTwoInstancesMarker = DEBUG_MARKER;

			if (!barrierReady) {
				throw new Error(
					"这份用例要测试矩阵同时起两份引擎，并指定各自的代号与碰头目录" +
					"（JSB_DEBUG_INSTANCE / JSB_DEBUG_RENDEZVOUS），见 scripts/test/run-runtime-matrix.mts",
				);
			}

			// 引擎自己挑的端口只能从这里问出来，问不出来就是没开成。
			const url = jsb.get_debugger_url();
			if (url.length === 0) {
				throw new Error(
					"jsb.get_debugger_url() 给不出地址：本进程没把调试口开起来。" +
					"端口填 0 时只有一种情况会这样 —— 引擎连着试了几回都没拿到空闲端口（去看引擎日志里那句 the debugger did not start）",
				);
			}

			const ownPort = Number(new URL(url).port);
			if (!(ownPort > 0)) {
				throw new Error(`引擎报出来的调试口地址读不出端口号：${url}`);
			}

			console.log(`debug ok: 本进程（${instanceTag}，pid ${String(process.pid)}）的调试口开在 ${String(ownPort)}，地址 ${url}`);

			writeOwnReport({ tag: instanceTag, pid: process.pid, port: ownPort, marker: DEBUG_MARKER });
			writeOwnOutcome(OUTCOME_CHECKING);

			// 到这里两份引擎都还活着，下面的核对才是「同时开着」的时候做的。
			const peer = await waitForPeer();
			peerTag = peer.tag;
			console.log(`debug ok: 另一份引擎到场（${peer.tag}，pid ${String(peer.pid)}），它的调试口在 ${String(peer.port)}`);

			if (peer.port === ownPort) {
				throw new Error(`两份引擎的调试口开在同一个端口 ${String(ownPort)}：引擎挑端口时没躲开已经在用的端口`);
			}
			console.log(`debug ok: 两份引擎的调试端口不同 -> ${String(ownPort)} / ${String(peer.port)}`);

			// 各自端口上读回各自的暗号与进程号：端口没串，连上的也确实是自己那份环境。
			const ownChannel = await askDebugger(ownPort);
			check("本进程端口上读回的暗号", ownChannel.marker, DEBUG_MARKER);
			check("本进程端口上读回的进程号", ownChannel.pid, String(process.pid));

			const peerChannel = await askDebugger(peer.port);
			check("另一进程端口上读回的暗号", peerChannel.marker, peer.marker);
			check("另一进程端口上读回的进程号", peerChannel.pid, String(peer.pid));

			console.log(
				`TWO-INSTANCE ${instanceTag} pid=${String(process.pid)} port=${String(ownPort)} peer=${peer.tag} peer_port=${String(peer.port)}`,
			);

			ownOutcome = OUTCOME_OK;
			reportTestCompleted();
		} catch (error) {
			ownOutcome = `没完成：${error instanceof Error ? error.message : String(error)}`;
			reportTestFailure("debug-two-instances", error);
		} finally {
			// 先把结果写出去，再等对方，两份才不会互相干等到超时。
			if (barrierReady) {
				writeOwnOutcome(ownOutcome);
				if (peerTag.length > 0) {
					try {
						await waitForPeerOutcome(peerTag);
					} catch (error) {
						reportTestFailure("debug-two-instances", error);
					}
				}
			}

			clearTimeout(watchdog);
			this.get_tree()?.quit();
		}
	}
}
