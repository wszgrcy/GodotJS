import gd from "godot";
import { reportTestCompleted, reportTestFailure } from "../test-status";

/**
 * 多人远程调用（RPC）：两份引擎进程用 ENet 在 127.0.0.1 上联机，双向调用，核对注册配置语义。
 *
 * 钉住的行为（与 GDScript 原版 @rpc 逐条对齐）：
 * 1. 四项配置全写的调用双向送达，参数按原类型到达；
 * 2. 只写模式（其余字段全省略）的调用可用 —— 这是核心回归用例：以前 JS 侧把用户没写的字段
 *    也以「键存在、值为 undefined」的形式传给引擎，对端拿到非法值把整条调用丢掉；
 * 3. 裸写 @rpc（一个参数都不给）等价 authority：权威方（服务器，peer 1）调用正常送达，
 *    非权威方（客户端）调用不送达 —— 用「有界等待内没收到确认」判定；
 * 4. rpcId 驼峰别名可调用，行为与 rpc_id 一致。
 *
 * 两份引擎由测试矩阵同时起来（见 scripts/test/run-runtime-matrix.mts 的 rpc 那一步），
 * 角色与端口用环境变量指定：JSB_RPC_ROLE=server|client、JSB_RPC_PORT=<端口>。
 * 没有这两个环境变量时（比如被 start.ts 当普通套件加载）这份场景直接跳过，什么都不做。
 */

const { createClassBinder, rpc: legacyRpc } = require("godot.annotations") as typeof import("godot.annotations");
const jsb = require("godot-jsb") as typeof import("godot-jsb");

const role = String(process.env.JSB_RPC_ROLE ?? "");
const rpcPort = Number(process.env.JSB_RPC_PORT ?? "");
const dualMode = (role === "server" || role === "client") && Number.isInteger(rpcPort) && rpcPort > 0;

/** 等一条确认的最长时间 */
const ACK_TIMEOUT_MS = 10000;
/** 等对端建立连接的最长时间（ENet 客户端会自动重连，服务器起得晚一点也能连上） */
const PEER_CONNECT_TIMEOUT_MS = 30000;
/** 等对端发来的收尾握手的最长时间 */
const FINISH_TIMEOUT_MS = 15000;
/** 「不送达」判定窗口：发起调用后这段时间里没收到确认，就判定没有送达 */
const DENIED_OBSERVE_MS = 2000;
/** 整份用例的看门狗上限 */
const WATCHDOG_MS = 120000;

/** fullEcho 的参数载荷（值都是二进制精确的，收到后逐字段比对） */
const PAYLOAD_TEXT = "RPC-PAYLOAD-TEXT";
const PAYLOAD_COUNT = 7;

const bind = createClassBinder();

/** 脚本方法名到 rpc 注册配置的登记表走 binder 需要的方法装饰上下文，这里手工构造 */
function methodContext(name: string): ClassMethodDecoratorContext {
	return { kind: "method", name } as unknown as ClassMethodDecoratorContext;
}

/** 走 rpc/rpc_id/rpcId 时绕开按类推导的方法名类型检查（这些用例里方法名本来就是动态传的） */
interface RpcCaller {
	rpc(method: string, ...args: unknown[]): number;
	rpc_id(peer: number, method: string, ...args: unknown[]): number;
	rpcId?: (peer: number, method: string, ...args: unknown[]) => number;
}

class RpcPeer extends gd.Node {
	private acks = new Set<string>();
	private peerDone = false;
	private peerLost = false;
	private caseFailures: string[] = [];
	private finished = false;

	_ready(): void {
		if (!dualMode) {
			console.log("RPC SKIP 未设 JSB_RPC_ROLE / JSB_RPC_PORT，双进程联机用例跳过（起法见 scripts/test/run-runtime-matrix.mts）");
			return;
		}

		const watchdog = setTimeout(() => {
			this.failCase("watchdog", new Error(`${String(WATCHDOG_MS)}ms 内没走完联机 RPC 用例`));
			this.finishRun();
		}, WATCHDOG_MS);

		const peer = new gd.ENetMultiplayerPeer();
		const err = role === "server" ? peer.create_server(rpcPort, 4) : peer.create_client("127.0.0.1", rpcPort);
		if (err !== gd.Error.OK) {
			this.failCase("enet_setup", new Error(`ENet ${role} 起不来，错误码 ${String(err)}（端口 ${String(rpcPort)} 可能被占了）`));
			this.finishRun();
			return;
		}

		const multiplayer = this.mp();
		multiplayer.multiplayer_peer = peer;

		multiplayer.peer_connected.connect(new gd.Callable(this, "onPeerConnected"));
		multiplayer.peer_disconnected.connect(new gd.Callable(this, "onPeerDisconnected"));
		multiplayer.server_disconnected.connect(new gd.Callable(this, "onServerDisconnected"));

		void this.runFlow()
			.catch((error) => this.failCase("flow", error))
			.finally(() => {
				clearTimeout(watchdog);
				this.finishRun();
			});
	}

	private onPeerConnected(id: number): void {
		console.log(`RPC event ${role}: peer_connected id=${String(id)}`);
	}

	private onPeerDisconnected(id: number): void {
		console.log(`RPC event ${role}: peer_disconnected id=${String(id)}`);
		this.peerLost = true;
	}

	private onServerDisconnected(): void {
		console.log(`RPC event ${role}: server_disconnected`);
		this.peerLost = true;
	}

	// ---------------------------------------------------------------- 用例主体

	private async runFlow(): Promise<void> {
		console.log(`RPC start ${role}（ENet 端口 ${String(rpcPort)}）`);

		await this.waitUntil("对端连接", () => this.peerId() > 0, PEER_CONNECT_TIMEOUT_MS);
		const ownId = this.mp().get_unique_id();
		console.log(`RPC-CASE ok role_ids ${role} own=${String(ownId)} peer=${String(this.peerId())}`);

		if (role === "server") {
			await this.runServerCases();
		} else {
			await this.runClientCases();
		}

		// 收尾握手：两边都跑完自己那份才退，免得一份先退了另一份的调用没人接。
		try {
			const err = this.rpcApi().rpc_id(this.peerId(), "finish", role);
			if (err !== gd.Error.OK) {
				this.failCase("finish_send", new Error(`rpc_id finish 返回错误码 ${String(err)}`));
			}
			await this.waitUntil("对端收尾握手", () => this.peerDone || this.peerLost, FINISH_TIMEOUT_MS);
			if (!this.peerDone) {
				this.failCase("finish", new Error("对端在收尾握手前就断开了"));
			} else {
				console.log("RPC-CASE ok finish");
			}
		} catch (error) {
			this.failCase("finish", error);
		}
	}

	private async runServerCases(): Promise<void> {
		const client = this.peerId();

		await this.caseWithAck("full_s2c", () =>
			this.rpcApi().rpc_id(client, "fullEcho", "full_s2c", PAYLOAD_TEXT, PAYLOAD_COUNT, new gd.Vector2(1.5, -2.25), gd.GArray.create([10, 20, 30])),
		);
		await this.caseWithAck("mode_s2c", () => this.rpcApi().rpc_id(client, "modeOnlyEcho", "mode_s2c"));
		// 裸写 @rpc 的权威方：服务器就是 peer 1（默认权威），这一发必须送达。
		await this.caseWithAck("bare_s2c", () => this.rpcApi().rpc_id(client, "bareEcho", "bare_s2c"));
	}

	private async runClientCases(): Promise<void> {
		const server = this.peerId();

		await this.caseWithAck("full_c2s", () =>
			this.rpcApi().rpc_id(server, "fullEcho", "full_c2s", PAYLOAD_TEXT, PAYLOAD_COUNT, new gd.Vector2(1.5, -2.25), gd.GArray.create([10, 20, 30])),
		);
		await this.caseWithAck("mode_c2s", () => this.rpcApi().rpc_id(server, "modeOnlyEcho", "mode_c2s"));
		await this.caseWithAck("legacy_c2s", () => this.rpcApi().rpc_id(server, "legacyModeOnlyEcho", "legacy_c2s"));
		await this.caseWithAck("bad_fields_c2s", () => this.rpcApi().rpc_id(server, "badFieldsEcho", "bad_fields_c2s"));

		// 裸写 @rpc 的非权威方：客户端不是权威，这一发不该送达。
		// 判定方式：发起调用后观察 DENIED_OBSERVE_MS，确认没收到对应确认才算过。
		try {
			this.rpcApi().rpc_id(server, "bareDeniedEcho", "bare_denied");
			await this.sleep(DENIED_OBSERVE_MS);
			if (this.acks.has("bare_denied")) {
				this.failCase("bare_denied", new Error("非权威方的裸写 RPC 竟然送达了（裸写应等价 authority）"));
			} else {
				console.log("RPC-CASE ok bare_denied");
			}
		} catch (error) {
			this.failCase("bare_denied", error);
		}

		// rpcId 驼峰别名：行为必须与 rpc_id 完全一致。
		try {
			const rpcId = this.rpcApi().rpcId;
			if (typeof rpcId !== "function") {
				throw new Error("this.rpcId 不是函数：驼峰别名没挂上");
			}
			const err = rpcId.call(this, server, "aliasEcho", "alias_c2s");
			if (err !== gd.Error.OK) {
				throw new Error(`rpcId 返回错误码 ${String(err)}`);
			}
			await this.waitUntil("alias_c2s 的确认", () => this.acks.has("alias_c2s"), ACK_TIMEOUT_MS);
			console.log("RPC-CASE ok alias_c2s");
		} catch (error) {
			this.failCase("alias_c2s", error);
		}
	}

	// ---------------------------------------------------------------- 用例工具

	private rpcApi(): RpcCaller {
		return this as unknown as RpcCaller;
	}

	/** 类型声明里 Node.multiplayer 可空；本用例用到它时都应当已配好，没配好就该当场报出来 */
	private mp(): gd.MultiplayerAPI {
		const api = this.multiplayer;
		if (api === null) {
			throw new Error("multiplayer 还没配好");
		}
		return api;
	}

	private peerId(): number {
		const peers = this.mp().get_peers();
		return peers.size() > 0 ? Number(peers.get(0)) : 0;
	}

	/** 发一条调用并等它的确认；确认里的名字就是用例名 */
	private async caseWithAck(name: string, invoke: () => number): Promise<void> {
		try {
			const err = invoke();
			if (err !== gd.Error.OK) {
				throw new Error(`rpc_id 返回错误码 ${String(err)}（多半是本机就没把这条 RPC 注册上）`);
			}
			await this.waitUntil(`${name} 的确认`, () => this.acks.has(name), ACK_TIMEOUT_MS);
			console.log(`RPC-CASE ok ${name}`);
		} catch (error) {
			this.failCase(name, error);
		}
	}

	private async waitUntil(what: string, condition: () => boolean, timeoutMs: number): Promise<void> {
		const deadline = Date.now() + timeoutMs;
		for (;;) {
			if (condition()) {
				return;
			}
			if (Date.now() >= deadline) {
				throw new Error(`${what}：等 ${String(timeoutMs)}ms 没等到`);
			}
			await this.sleep(50);
		}
	}

	private sleep(ms: number): Promise<void> {
		return new Promise((resolve) => setTimeout(resolve, ms));
	}

	private failCase(name: string, error: unknown): void {
		const message = error instanceof Error ? error.message : String(error);
		this.caseFailures.push(`${name}: ${message}`);
		console.log(`RPC-CASE FAIL ${name}: ${message}`);
	}

	private finishRun(): void {
		if (this.finished) {
			return;
		}
		this.finished = true;
		if (this.caseFailures.length === 0) {
			reportTestCompleted();
			this.get_tree()?.quit(0);
			return;
		}
		reportTestFailure("rpc", this.caseFailures.join(" | "));
		this.get_tree()?.quit(1);
	}

	// ---------------------------------------------------------------- RPC 方法本体

	/** 四项配置全写（见文件末尾登记）：参数按原类型到达 */
	public fullEcho(caseName: string, text: string, count: number, vec: gd.Vector2, nums: gd.GArray<number>): void {
		const ok =
			typeof text === "string" && text === PAYLOAD_TEXT &&
			Number(count) === PAYLOAD_COUNT &&
			Number(vec.x) === 1.5 && Number(vec.y) === -2.25 &&
			Number(nums.size()) === 3 && Number(nums.get(0)) === 10 && Number(nums.get(1)) === 20 && Number(nums.get(2)) === 30;
		if (ok) {
			console.log(`RPC-CASE ok param_${caseName}`);
		} else {
			this.failCase(`param_${caseName}`, new Error(`参数没按原类型到达 text=${String(text)} count=${String(count)} vec=(${String(vec.x)},${String(vec.y)}) size=${String(nums.size())}`));
		}
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/** 只写模式（any_peer），其余字段全省略：核心回归用例 */
	public modeOnlyEcho(caseName: string): void {
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/** 只写模式，走旧版 rpc() 装饰器那条注册路径 */
	public legacyModeOnlyEcho(caseName: string): void {
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/** 裸写 @rpc（不给任何配置）：等价 authority，权威方调用应送达 */
	public bareEcho(caseName: string): void {
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/** 裸写 @rpc：非权威方调用不该送达，收到确认就说明权限语义错了 */
	public bareDeniedEcho(caseName: string): void {
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/** rpcId 别名的调用入口（只写模式） */
	public aliasEcho(caseName: string): void {
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/**
	 * C++ 读取层加固的入口：登记时 call_local 故意写成字符串、transfer_mode 与 channel 故意给 undefined，
	 * 引擎侧要跳过这三个字段并记日志（不该静默强转），rpc_mode 保留有效值，调用照常送达。
	 */
	public badFieldsEcho(caseName: string): void {
		this.rpcApi().rpc_id(this.mp().get_remote_sender_id(), "ack", caseName);
	}

	/** 双向都有的确认通道（只写模式） */
	public ack(caseName: string): void {
		this.acks.add(caseName);
	}

	/** 收尾握手 */
	public finish(from: string): void {
		console.log(`RPC event ${role}: finish from ${from}`);
		this.peerDone = true;
	}
}

const ANY_PEER = { mode: gd.MultiplayerAPI.RPCMode.RPC_MODE_ANY_PEER };

bind.rpc({
	mode: gd.MultiplayerAPI.RPCMode.RPC_MODE_ANY_PEER,
	sync: "call_remote",
	transfer_mode: gd.MultiplayerPeer.TransferMode.TRANSFER_MODE_RELIABLE,
	transfer_channel: 2,
})(RpcPeer, methodContext("fullEcho"));
bind.rpc(ANY_PEER)(RpcPeer, methodContext("modeOnlyEcho"));
bind.rpc(ANY_PEER)(RpcPeer, methodContext("aliasEcho"));
bind.rpc(ANY_PEER)(RpcPeer, methodContext("ack"));
bind.rpc(ANY_PEER)(RpcPeer, methodContext("finish"));

// 旧版 rpc() 装饰器的运行期调用，逐字一致：只写模式，以及一个裸写（不传配置）。
legacyRpc({ mode: gd.MultiplayerAPI.RPCMode.RPC_MODE_ANY_PEER })(RpcPeer.prototype, "legacyModeOnlyEcho");
legacyRpc()(RpcPeer.prototype, "bareEcho");
legacyRpc()(RpcPeer.prototype, "bareDeniedEcho");

// C++ 读取层加固的素材：坏字段直接递进登记接口（正常情况下 JS 层不会生成这种值）。
jsb.internal.add_script_rpc(RpcPeer.prototype, "badFieldsEcho", {
	rpc_mode: gd.MultiplayerAPI.RPCMode.RPC_MODE_ANY_PEER,
	call_local: "yes",
	transfer_mode: undefined,
	channel: undefined,
} as unknown as Parameters<typeof jsb.internal.add_script_rpc>[2]);

bind()(RpcPeer, { kind: "class", name: "RpcPeer" } as unknown as ClassDecoratorContext);

export default RpcPeer;
