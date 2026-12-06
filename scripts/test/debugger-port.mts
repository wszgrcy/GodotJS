/**
 * 调试端口：每起一个引擎进程，现挑一个当下空闲的端口给它。
 *
 * 为什么要现挑：调试口的默认端口要是写死一个数，谁先起来谁占走，抢不到的那份引擎测的其实是别人那份
 * 调试口（同一个端口上站着的可能是上一个还没退干净的引擎、同事自己开的调试器，或者机器上随便一个占着
 * 这个端口的服务）。引擎那边现在支持端口填 0 让自己挑一个空闲端口，测试这一侧仍然自己挑一个具体号码
 * 递进去，为的是把“端口号本身”也纳入核对：递进去的号码与引擎报出来的号码必须对得上。
 *
 * 两处用着它：测试矩阵（run-runtime-matrix.mts）与编辑器界面自动化（check-editor-ui.mts）。
 * 挑端口的手法两边必须一模一样，所以只写这一份。
 */
import { existsSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { connect as openTcpConnection, createServer as createTcpServer } from "node:net";

/** 一轮最多问几次端口，问满就判负（不去猜一个端口硬跑） */
const FREE_PORT_ATTEMPTS = 6;

/** 等一个端口上真有人监听，最多问这么多回（每回隔 500ms，不去干等） */
const LISTENER_READY_TRIES = 20;

/** 问操作系统要一个当下空闲的端口号：占住它再放开，只取号码 */
function probeFreePortOnce(): Promise<number | null> {
	return new Promise((resolve) => {
		const server = createTcpServer();

		server.once("error", () => resolve(null));
		server.listen(0, "127.0.0.1", () => {
			const address = server.address();
			const port = address !== null && typeof address !== "string" ? address.port : 0;
			server.close(() => resolve(port > 0 ? port : null));
		});
	});
}

/** 放手之后再确认一次这个端口确实没人监听（能连上就是有人占着） */
export function portIsIdle(port: number): Promise<boolean> {
	return new Promise((resolve) => {
		const socket = openTcpConnection({ host: "127.0.0.1", port });
		let settled = false;

		const finish = (idle: boolean) => {
			if (settled) {
				return;
			}
			settled = true;
			socket.destroy();
			resolve(idle);
		};

		socket.setTimeout(300, () => finish(false));
		socket.once("connect", () => finish(false));
		socket.once("error", () => finish(true));
	});
}

/** 挑一个空闲端口：要号 -> 放手 -> 复查还空着，最多问 FREE_PORT_ATTEMPTS 次，每次都打出来 */
export async function pickFreeDebuggerPort(label: string): Promise<number> {
	const tried: number[] = [];

	for (let attempt = 1; attempt <= FREE_PORT_ATTEMPTS; attempt++) {
		const port = await probeFreePortOnce();

		if (port === null) {
			console.log(`[调试端口] ${label}：第 ${String(attempt)} 次没问到空闲端口`);
			continue;
		}

		tried.push(port);

		if (await portIsIdle(port)) {
			console.log(`[调试端口] ${label}：用 ${String(port)}（问了 ${String(tried.length)} 次：${tried.join(", ")}）`);
			return port;
		}

		console.log(`[调试端口] ${label}：第 ${String(attempt)} 次问到的 ${String(port)} 转手又被人占了，换一个`);
	}

	throw new Error(
		`${label}：问满 ${String(FREE_PORT_ATTEMPTS)} 次都没拿到空闲端口（试过 ${tried.join(", ") || "一个都没有"}），` +
		"不再猜端口硬跑，先查这台机器上是谁把端口占满了",
	);
}

/**
 * 把一段设置写进工程的 override.cfg（引擎启动时排在 project.godot 之后合并，同名以它为准），
 * 交回一个“还原”函数：原来没有这个文件就删掉，原来有就写回去。
 *
 * 为什么走 override.cfg：端口这类要按进程临时改的值，不该写进仓库里跟踪的 project.godot。
 */
export function writeOverrideSettings(configPath: string, body: string): () => void {
	const previous = existsSync(configPath) ? readFileSync(configPath, "utf-8") : null;

	writeFileSync(configPath, body, "utf-8");

	return () => {
		if (previous === null) {
			rmSync(configPath, { force: true });
		} else {
			writeFileSync(configPath, previous, "utf-8");
		}
	};
}

/** 等端口上真有人监听（用来确认“别人家的调试口”已经起来了），问满就报错 */
export async function waitForListener(port: number, label: string): Promise<void> {
	for (let attempt = 1; attempt <= LISTENER_READY_TRIES; attempt++) {
		if (!(await portIsIdle(port))) {
			return;
		}
		await new Promise((resolve) => setTimeout(resolve, 500));
	}

	throw new Error(`${label}：问了 ${String(LISTENER_READY_TRIES)} 回，端口 ${String(port)} 上还是没人监听`);
}
