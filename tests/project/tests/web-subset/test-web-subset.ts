import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestFailure } from "../test-status";
import helper from "./web-helper";

/**
 * 浏览器档只保证原生 ES 模块那一套子集，其余写法必须明确报错。
 *
 * 浏览器里模块由浏览器自己取，引擎里没有第二套模块执行器，所以：
 * - `require` 什么都不读，报错要指路到 import（不能静默返回 undefined）；
 * - Node 的内置模块（node:fs 那种）在浏览器里不存在，取它要失败；
 * - 相对路径不写后缀、引擎风格说明符（res://...）走导出器写的导入映射，要能取到；
 * - CommonJS 写法的模块由导出器套壳：浏览器 import 它拿到的默认导出就是那层壳，
 *   真正的 module.exports 由壳上的 exports() 交出来（引擎自己装载脚本时也按同一个约定解开，
 *   见 impl/web/js/jsb_module_preload.js 的 asExports）；壳里的 `require` 由引擎的预载表回答，
 *   能取到同目录里另一份 CommonJS 的导出；
 * - 取不到的模块要报错，不能给个空对象糊过去；
 * - run-profile.json 的分档在导出时就要落地：只在 Node 档成立的脚本不进预载清单，npm 包不写进浏览器包。
 *
 * 这套断言只在浏览器档成立：Node 档有真正的 require，也直接拿到 module.exports，
 * 所以这份用例在 run-profile.json 里登记成只跑浏览器档。
 */

// 动态 import 的说明符写成变量：写成字面量时 tsc 会去解析它，而 res:// 这种写法只有引擎认得。
const HELPER_BY_RES_PATH = "res://tests/web-subset/web-helper.ts";
const MISSING_MODULE = "./web-no-such-module.mjs";
const NODE_ONLY_MODULE = "res://tests/node-loader/fx-book.js";
/** npm 包只进桌面档：导出器碰到 node_modules 里的文件就明确跳过，浏览器包里根本没有它 */
const NPM_PACKAGE_MODULE = "papaparse";
/** 预载表：引擎启动时按发布目录里的清单把模块取好，就存在这张表里 */
const PRELOAD_TABLE = "__jsbWebModules";
const CJS_MODULE_PATH = "./web-cjs.js";
const CJS_USER_MODULE_PATH = "./web-cjs-user.js";

/** 一份 CommonJS 模块在浏览器里的默认导出：导出器套的那层壳 */
interface CommonJSWrapper {
	exports(): Record<string, unknown>;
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

/** 等一次动态 import 的结果：成功交回模块，失败交回错误 */
async function captureImport(modulePath: string): Promise<{ ok: boolean; detail: string }> {
	try {
		const module = (await import(modulePath)) as Record<string, unknown> | null;
		return { ok: true, detail: module === null ? "null" : Object.keys(module).join(",") };
	} catch (error) {
		return { ok: false, detail: error instanceof Error ? error.message : String(error) };
	}
}

/** 取一份 CommonJS 模块的 module.exports 内容：浏览器里 import 它拿到的是壳，内容要从壳上拿 */
async function commonExports(modulePath: string): Promise<Record<string, unknown>> {
	const loaded = (await import(modulePath)) as { default: CommonJSWrapper };
	return loaded.default.exports();
}

/** 预载表里有没有这份模块（只查已经预载好的，不会临时去取） */
function preloaded(modulePath: string): boolean {
	const table = (globalThis as unknown as Record<string, { require(spec: string, referrerURL?: string): unknown } | undefined>)[PRELOAD_TABLE];
	if (table === undefined) {
		throw new Error(`${PRELOAD_TABLE} 不在，浏览器档的预载表没装起来`);
	}
	try {
		return table.require(modulePath) !== undefined;
	} catch {
		return false;
	}
}

export default class TestWebSubset extends gd.Node {
	async _ready() {
		beginAsyncTest();
		try {
			// ---- 1. require 在浏览器档里什么都不读，但要报得清楚 ----
			const builtinError = captureError(() => require("node:fs"));
			this.check("require 内置模块要报错", builtinError !== null, true);
			this.check("报错说清这份构建没有 Node 的模块系统", String(builtinError?.message).includes("no Node module system"), true);
			this.check("报错指路到 import", String(builtinError?.message).includes("import"), true);

			const relativeError = captureError(() => require("./web-helper"));
			this.check("require 本地模块也报错（不静默返回 undefined）", relativeError !== null, true);
			this.check("本地模块的报错与内置模块同一套说法", String(relativeError?.message).includes("no Node module system"), true);

			// ---- 2. 浏览器取得到的模块：相对路径不写后缀、res:// 说明符走导入映射 ----
			this.check("顶层静态 import（相对路径不写后缀）取到了内容", helper.tag, "web-helper");
			this.check("动态 import 相对路径不写后缀能成", (await captureImport("./web-helper")).ok, true);
			this.check(
				"动态 import 写成 .js 也能命中（引擎按 Node 的后缀猜测把 .js 认到 .ts 上）",
				(await captureImport("./web-helper.js")).ok,
				true,
			);
			this.check(
				"res:// 说明符经导入映射取到同一个模块",
				(await captureImport(HELPER_BY_RES_PATH)).ok && ((await import(HELPER_BY_RES_PATH)) as { default: unknown }).default === helper,
				true,
			);

			// ---- 3. CommonJS 写法的模块：导出器套壳，壳交出 module.exports ----
			const cjs = await commonExports(CJS_MODULE_PATH);
			this.check("CommonJS 模块的 module.exports 交得出来", String(cjs.tag), "web-cjs");
			this.check("CommonJS 模块里的函数可用", Number((cjs.twice as (n: number) => number)(21)), 42);
			const cjsUser = await commonExports(CJS_USER_MODULE_PATH);
			this.check("CommonJS 里的 require 取到了同目录的另一份 CommonJS", String(cjsUser.fromHelper), "web-cjs");
			this.check("require 取到的那份导出可以直接用", Number(cjsUser.twice21), 42);

			// ---- 4. 分档在浏览器包里落在哪：只在 Node 档成立的脚本不预载，npm 包根本进不来 ----
			// run-profile.json 的 nodeOnlyPaths 決定了哪些脚本不进预载清单（它们写的就是 Node 那套，
			// 预载了反而会在浏览器里报错）。
			this.check("浏览器档把该预载的模块预载了", preloaded("res://tests/web-subset/web-cjs.js"), true);
			this.check("只在 Node 档成立的脚本没有被预载", preloaded(NODE_ONLY_MODULE), false);
			this.check("动态 import Node 内置模块要失败", (await captureImport("node:fs")).ok, false);
			this.check("动态 import 不存在的模块要失败", (await captureImport(MISSING_MODULE)).ok, false);
			this.check("npm 包在浏览器包里取不到", (await captureImport(NPM_PACKAGE_MODULE)).ok, false);
		} catch (error) {
			reportTestFailure("web-subset", error);
		} finally {
			endAsyncTest();
		}
	}

	private check(label: string, actual: unknown, expected: unknown): void {
		if (actual === expected) {
			console.log(`web-subset ok: ${label} -> ${String(actual)}`);
			return;
		}
		reportTestFailure(`web-subset: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
	}
}
