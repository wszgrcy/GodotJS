// 一个文件内部引用别的模块时，说明符能怎么写。
//
// 引擎把 res:// / user:// 接进了 Node 的模块加载器（bridge/jsb_node_module_hooks.cpp）。
// 这里分三块验：
//   零、ES 模块脚本里的 require 能用成什么样
//   一、GodotJS 自己那一层：res:// / user:// / 磁盘绝对路径 / 从工程根起算的说明符，各认什么
//   二、被 require 进来的普通模块文件里再写说明符：这一层是 Node 的解析器在管，
//       期望值取自 Node 24 自己跑同一批夹具的答案（复现办法写在文件末尾）
//   三、协议根那份 package.json 不参与格式判定
// 夹具每次跑都重建，放在 user:// 而不是 res://：解析要向上走目录找 node_modules 和
// package.json，放在工程里会被工程自己的那份 package.json 与 node_modules 干扰。
import gd from "godot";
import { reportTestFailure, beginAsyncTest, endAsyncTest } from "../test-status";

const FIXTURES = "user://module-resolution-fixtures";
const ABS = gd.ProjectSettings.globalize_path(FIXTURES).replace(/\/$/, "");

let checked = 0;
let failures = 0;

function check(label: string, actual: unknown, expected: unknown): void {
	checked++;
	if (actual === expected) {
		console.log(`module-resolution ok: ${label} -> ${String(actual)}`);
		return;
	}
	failures++;
	console.error(`module-resolution FAIL: ${label} -> 期望 ${String(expected)}，实际 ${String(actual)}`);
	reportTestFailure(`module-resolution: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

/** require 一个说明符；出错时把错误码当结果交回去，好两边对比 */
function engineRequire(spec: string): string {
	try {
		const value = require(spec) as { kind?: unknown };
		return `kind:${value && value.kind}`;
	} catch (error) {
		const e = error as { code?: string; message?: string };
		return `code:${e.code ?? `Error: ${String(e.message ?? e).split("\n")[0]}`}`;
	}
}

function writeFixture(rel: string, text: string): void {
	const path = `${FIXTURES}/${rel}`;
	const dir = path.slice(0, path.lastIndexOf("/"));
	if (!gd.DirAccess.dir_exists_absolute(dir)) {
		gd.DirAccess.make_dir_recursive_absolute(dir);
	}
	const file = gd.FileAccess.open(path, gd.FileAccess.ModeFlags.WRITE);
	if (file === null) {
		throw new Error(`夹具写不出来：${path}`);
	}
	file.store_string(text);
	file.close();
}

const mod = (kind: string): string => `module.exports = { kind: ${JSON.stringify(kind)} };\n`;
/** 引用另一个模块的夹具：跑它的人只看到结果或者错误码 */
const refs = (spec: string): string => `module.exports = require(${JSON.stringify(spec)});\n`;

function buildFixtures(): void {
	gd.DirAccess.remove_absolute(ABS);
	gd.DirAccess.make_dir_recursive_absolute(ABS);

	// 被引用的文件
	writeFixture("proj/package.json", JSON.stringify({ name: "proj" }));
	writeFixture("proj/impl.ts", mod("impl"));
	writeFixture("proj/typed.ts", 'interface P { kind: string }\nconst p: P = { kind: "typed" };\nmodule.exports = p;\n');
	writeFixture("proj/indexed/index.ts", mod("indexed"));
	writeFixture("proj/self-ref.js", `const self = require('./self-ref.js');\n${mod("self")}`);
	writeFixture("dot/package.json", JSON.stringify({ name: "dot" }));
	writeFixture("dot/x.ts", mod("ts"));
	writeFixture("dot/x.js", mod("js"));
	writeFixture("dot/only-ts.ts", mod("only-ts"));
	writeFixture("dot/x.mjs", 'export const kind = "mjs";\n');
	writeFixture("dot/x.cjs", mod("cjs"));
	writeFixture("dot/x.json", JSON.stringify({ kind: "json" }));
	writeFixture("dot/only-dts.d.ts", "export declare const d: number;\n");
	writeFixture("dot/jsdir/index.js", mod("jsdir"));
	writeFixture("dot/r-jsdir.js", refs("./jsdir"));

	// 裸说明符要用的包：装在 node_modules 里，入口由 exports 表指出去
	writeFixture("node_modules/cap-pkg/package.json", JSON.stringify({
		name: "cap-pkg",
		main: "./index.js",
		exports: { ".": "./index.js", "./sub/x": "./sub/x.js" },
	}));
	writeFixture("node_modules/cap-pkg/index.js", refs("./impl.js"));
	writeFixture("node_modules/cap-pkg/impl.js", mod("pkg"));
	writeFixture("node_modules/cap-pkg/sub/x.js", mod("sub"));
	writeFixture("node_modules/cap-dep/package.json", JSON.stringify({ name: "cap-dep", exports: { ".": "./index.js" } }));
	writeFixture("node_modules/cap-dep/index.js", mod("dep"));
	writeFixture("declared/package.json", JSON.stringify({ name: "declared", dependencies: { "cap-dep": "0.0.0" } }));

	// 引用方（每个都待在它自己的目录里，向上查找才有意义）
	writeFixture("proj/r-impl.ts", refs("./impl.ts"));
	writeFixture("proj/r-typed.js", refs("./typed"));
	writeFixture("proj/r-indexed.js", refs("./indexed"));
	writeFixture("proj/r-self.js", refs("./self-ref.js"));
	writeFixture("proj/r-to-js.js", refs("../dot/x.js"));
	writeFixture("proj/r-tssuffix.js", refs("./impl.js"));
	writeFixture("proj/r-bare.js", refs("cap-pkg"));
	writeFixture("proj/r-bare-sub.js", refs("cap-pkg/sub/x"));
	writeFixture("proj/r-hidden.js", refs("cap-pkg/hidden.js"));
	writeFixture("proj/r-undeclared.js", refs("cap-dep"));
	writeFixture("dot/r-noext.js", refs("./x"));
	writeFixture("dot/r-only-ts.js", refs("./only-ts"));
	writeFixture("dot/r-dts.js", refs("./only-dts"));
	writeFixture("dot/r-cjs.js", refs("./x.cjs"));
	writeFixture("dot/r-json.js", refs("./x.json"));
	writeFixture("dot/r-mjs.js", refs("./x.mjs"));
	writeFixture("deep/tree/r-up.js", refs("cap-pkg"));
	writeFixture("declared/r-dep.js", refs("cap-dep"));

	// 协议根（user:// 那一层）那份 package.json 不参与判定，见第三节
	writeFixture("rootcase/plain.js", mod("cjs-under-root"));
}

/** 跟 Node 一致的那些：[名字, 夹具文件, Node 24 给的答案] */
const SAME_AS_NODE: Array<[string, string, string]> = [
	["写全 .ts 后缀", "proj/r-impl.ts", "kind:impl"],
	["../ 跨目录", "proj/r-to-js.js", "kind:js"],
	["指自己（写全后缀）算同一份", "proj/r-self.js", "kind:self"],
	["不写后缀时 .js 优先", "dot/r-noext.js", "kind:js"],
	["写全 .cjs", "dot/r-cjs.js", "kind:cjs"],
	["写全 .json", "dot/r-json.js", "kind:json"],
	["只有 .d.ts 时命中不了", "dot/r-dts.js", "code:MODULE_NOT_FOUND"],
	["裸说明符 + exports 的 .", "proj/r-bare.js", "kind:pkg"],
	["裸说明符 + exports 的子路径", "proj/r-bare-sub.js", "kind:sub"],
	["向上走到上一层的 node_modules", "deep/tree/r-up.js", "kind:pkg"],
	["指目录走 index.js", "dot/r-jsdir.js", "kind:jsdir"],
	["自己 package.json 声明的依赖", "declared/r-dep.js", "kind:dep"],
	["require 一份 .mjs：两边都交回 ES 模块的命名空间", "dot/r-mjs.js", "kind:mjs"],
	// 走磁盘绝对路径时，GodotJS 完全不掺和，Node 的解析器不探 .ts（下面三条的期望值是 Node 24 亲测）
	["不写后缀探不到 .ts", "dot/r-only-ts.js", "code:MODULE_NOT_FOUND"],
	["指目录也不探 index.ts", "proj/r-indexed.js", "code:MODULE_NOT_FOUND"],
	["写 .js 后缀不会改指同名的 .ts", "proj/r-tssuffix.js", "code:MODULE_NOT_FOUND"],
];

/** 没在 package.json 的 exports 里列出来的子路径，两边都拒绝 */
const HIDDEN_SUBPATH = ["exports 没列出来的子路径", "proj/r-hidden.js", "code:ERR_PACKAGE_PATH_NOT_EXPORTED"];

/**
 * 后缀探测只在 GodotJS 自己那层有，而且只在那层：说明符不带协议前缀（从工程根起算）时走这条，
 * 表里的三条都探得到 .ts。带 res:// 前缀的说明符不做后缀探测（见上面第一组），
 * 磁盘绝对路径那条路整个交给 Node 原生解析，也不探 .ts（见与 Node 一致那张表）。
 */
const TS_PROBE_ONLY_IN_GODOTJS: Array<[string, string, string]> = [
	["从工程根起算、不写后缀命中 .ts", "tests/module-resolution/fx/indexed/child", "kind:child"],
	["从工程根起算、指目录走 .ts 的 index", "tests/module-resolution/fx/indexed", "kind:indexed"],
	["从工程根起算、写 .js 后缀命中同名的 .ts", "tests/module-resolution/fx/impl.js", "kind:impl"],
];

/** 动态 import 的说明符放进变量，TypeScript 就不会去解析那份 .mjs，交给运行时 */
const ESM_REQUIRE_PATH = "./fx/esm-require.mjs";
const ESM_REL_PATH = "./fx/esm-rel.mjs";
const ESM_IMPORT_RES_PATH = "./fx/esm-import-res.mjs";
/** 这一层不探测后缀、也不展开目录 index，裸名只当字面路径 */
const NO_SUCH_MODULE = "code:Error: GodotJS: no such module file";

export default class TestModuleResolution extends gd.Node {
	async _ready(): Promise<void> {
		beginAsyncTest();
		try {
			buildFixtures();

			// 零、ES 模块脚本里的 require：绝对说明符能用，相对说明符的基准不是本脚本
			const esmSide = (await import(ESM_REQUIRE_PATH)) as { hasRequire: boolean; absolute: string; relative: string };
			check("ES 模块里能拿到 require", esmSide.hasRequire, true);
			check("ES 模块里 require 绝对说明符", esmSide.absolute, "impl");
			check("ES 模块里 require 相对说明符的基准是 res://__node_esm_entry__.js，不是本文件",
				esmSide.relative.includes("res://__node_esm_entry__.js"), true);

			// 一、挂在场景上的脚本里，require 那层怎么写才认
			check("res:// 写全后缀", engineRequire("res://tests/module-resolution/fx/impl.ts"), "kind:impl");
			check("res:// 不写后缀：这一层不探测后缀",
				engineRequire("res://tests/module-resolution/fx/indexed/child").startsWith(NO_SUCH_MODULE), true);
			check("res:// 指目录：这一层不走 index",
				engineRequire("res://tests/module-resolution/fx/indexed").startsWith(NO_SUCH_MODULE), true);
			check("user:// 写全后缀", engineRequire(`${FIXTURES}/proj/impl.ts`), "kind:impl");
			check("user:// 不写后缀：同样不探测后缀",
				engineRequire(`${FIXTURES}/proj/indexed`).startsWith(NO_SUCH_MODULE), true);
			check("磁盘上的绝对路径", engineRequire(`${ABS}/proj/impl.ts`), "kind:impl");
			check("从工程根起算、写全后缀", engineRequire("tests/module-resolution/fx/impl.ts"), "kind:impl");
			check("node: 内置模块", (require("node:path") as { sep: string }).sep, "/");
			check("相对引用的文件里再写 res://（两层传递）",
				JSON.stringify(require("res://tests/module-resolution/fx/chain-a.js")), JSON.stringify({ via: "impl" }));
			check("一个文件里混用 res:// / 工程根 / node: 三种写法",
				JSON.stringify(require("res://tests/module-resolution/fx/mixed.ts")),
				JSON.stringify({ rel: "impl", viaRes: "indexed", sep: "/" }));
			check("相对 import 以本文件为基准",
				((await import(ESM_REL_PATH)) as { seen: string }).seen, "esm-target");
			check("ES 模块里静态 import 也能写 res://",
				((await import(ESM_IMPORT_RES_PATH)) as { seen: string }).seen, "esm-target");
			for (const [label, spec, engineValue] of TS_PROBE_ONLY_IN_GODOTJS) {
				check(`只有 GodotJS 这层认：${label}`, engineRequire(spec), engineValue);
			}

			// 二、被 require 进来的普通模块文件里，说明符的解析结果（跟 Node 对得上）
			for (const [label, file, expected] of SAME_AS_NODE) {
				check(`与 Node 一致：${label}`, engineRequire(`${ABS}/${file}`), expected);
			}
			check(`与 Node 一致：${HIDDEN_SUBPATH[0]}`, engineRequire(`${ABS}/${HIDDEN_SUBPATH[1]}`), HIDDEN_SUBPATH[2]);

			// 三、协议根（user:// 那一层）那份 package.json 不参与判定：
			// 在它下面写一份 "type": "module"，user://rootcase/plain.js 仍按 CommonJS 读
			const rootPackage = "user://package.json";
			const rootFile = gd.FileAccess.open(rootPackage, gd.FileAccess.ModeFlags.WRITE);
			if (rootFile === null) {
				throw new Error(`写不出 ${rootPackage}`);
			}
			rootFile.store_string(JSON.stringify({ name: "user-root", type: "module" }));
			rootFile.close();
			let rootCheck = "协议根的 package.json 没写成功";
			try {
				rootCheck = engineRequire(`${ABS}/rootcase/plain.js`);
			} finally {
				gd.DirAccess.remove_absolute(gd.ProjectSettings.globalize_path(rootPackage));
			}
			check("协议根那份 package.json 不参与判定", rootCheck, "kind:cjs-under-root");

			console.log(`module-resolution: ${checked} 项断言，${failures} 项失败`);
		} catch (error) {
			const e = error as { stack?: string };
			console.error(`module-resolution THREW: ${String(e.stack ?? error)}`);
			reportTestFailure("module-resolution", error);
		}
		endAsyncTest();
	}
}

// SAME_AS_NODE 那一列期望值的来路：把同一套夹具摆在某个目录 F 下，用 Node 24 直接跑
//   node -e 'for (const f of ["proj/r-impl.ts", "dot/r-noext.js", …]) { try { console.log(f, "kind:" + require("/全路径/" + f).kind) } catch (e) { console.log(f, "code:" + (e.code || e.message)) } }'
// 两边一致的那几条才进这张表；只有 GodotJS 认的写法一律另开一张表单独记。
