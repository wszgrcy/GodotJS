import gd from "godot";
import jsb from "godot-jsb";

// 这份脚本专门用来回答一个问题：它到底是在哪份环境里跑的、那份环境是不是一份完整的 Node 环境。
// 它在主环境里跑一遍、在后台线程的 Shadow 环境里再跑一遍，两遍的结论都走能跨线程读回来的通道：
//   - 同步查到的 Node 特征：登记成 ShadowProbe 的导出属性名，GDScript 用 get_script_property_list() 读
//   - 动态 import 的结果：等它兑现后用 Node 的 fs 写成 user:// 下的一份 JSON
//     （Shadow 环境没有逐帧回调，能跑到这一步就说明它的队列被清过；哪一遍跑的由读文件的一方区分）
//   - 结论同时记在 globalThis 上：两份环境各记各的，主线程据此确认两边没有互相污染

export default class ShadowProbe extends gd.Node {
	speed = 1.5;
}

const fs = require("node:fs");

function exportProperty(name: string, type: number) {
	jsb.internal.add_script_property(ShadowProbe.prototype, { name, type });
}

exportProperty("speed", gd.Variant.Type.TYPE_FLOAT);

// 在哪个环境里跑，这份记录就只存在于那个环境的 globalThis 里。
const facts = ((globalThis as any).__jsbShadowProbe ??= {}) as Record<string, unknown>;

facts.processIsObject = typeof process === "object";
facts.typescriptStrip = process.features.typescript === "strip";
facts.createRequire = typeof require("node:module").createRequire === "function";
facts.threadIdentity = readThreadIdentity();

/**
 * 逐条记下 worker_threads 里“我是什么线程”那一组值答不答得出来。
 *
 * Node 的 worker_threads 按整个进程算这份身份，认不出 GodotJS 开在后台线程上的 Shadow 环境，
 * 在那份环境里这些值被做成了“问不出来”（读一下就报错）。详见 impl/node/jsb_node.cpp。
 */
function readThreadIdentity(): Record<string, string> {
	const workerThreads = require("node:worker_threads");
	const answers: Record<string, string> = {};
	for (const name of ["isMainThread", "threadId", "parentPort", "workerData", "resourceLimits"]) {
		try {
			answers[name] = JSON.stringify(workerThreads[name]) ?? "undefined";
		} catch {
			answers[name] = "unanswerable";
		}
	}
	return answers;
}

// 登记导出属性这件事本身也是在这份环境里执行脚本，登记得动就说明脚本类这套接好了。
function exportFact(factName: string) {
	exportProperty(factName, gd.Variant.Type.TYPE_BOOL);
}

exportFact(typeof process === "object" ? "processIsNodeJSObject" : "processIsNotNodeJSObject");
exportFact(process.features.typescript === "strip" ? "typescriptIsStripped" : "typescriptIsNotStripped");
exportFact(typeof require("node:module").createRequire === "function" ? "createRequireAvailable" : "createRequireMissing");

// 结果文件写成 user:// 下的固定名字，每遍扫描各读各的、读完就删。
// 路径先换成操作系统路径，Node 的 fs 只认这种路径。
const resultFile = gd.ProjectSettings.globalize_path("user://shadow-probe.json") as string;

function writeResultFile() {
	const text = JSON.stringify({ ...facts, writtenWithNodeFs: true });
	try {
		fs.writeFileSync(resultFile, text);
	} catch {
		// Node 的 fs 写不动就退回引擎的文件接口，并在文件里报清楚：测试要区分“没写到”与“不是 Node 写的”
		const handle = gd.FileAccess.open(resultFile, gd.FileAccess.ModeFlags.WRITE);
		handle?.store_string(JSON.stringify({ ...facts, writtenWithNodeFs: false }));
	}
}

// 动态 import 的说明符写成变量：写成字面量时 tsc 会去解析它，还要一份类型声明才肯放行。
// 这里要验的是运行时能不能把 res:// 下的相对说明符找成文件，所以不给它静态解析的机会。
const targetSpecifier = "./shadow-target.mjs";

import(targetSpecifier).then(
	(target: { marker: string }) => {
		facts.dynamicImport = target.marker;
	},
	(error: unknown) => {
		facts.dynamicImport = `failed: ${String(error)}`;
	},
).then(writeResultFile); // 排在上面那条承诺之后，跑到的时候 facts.dynamicImport 已经是结果了
