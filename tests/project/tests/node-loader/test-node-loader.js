"use strict";
Object.defineProperty(exports, "__esModule", { value: true });
const godot = require("godot");

// 判负靠这行 sentinel：跑测试的一方要求输出里出现 COMPLETED，并且一旦出现 FAILED 就判失败。
// 这里自己写一份最小版本，让这个文件不依赖其它测试模块。
const FAILURE_SENTINEL = "GODOTJS_TEST_PROJECT_FAILED";
const FIXTURES = "res://tests/node-loader";

let failed = false;

function fail(context, detail) {
	failed = true;
	console.error(`${FAILURE_SENTINEL}: ${context}`);
	console.error(detail instanceof Error ? (detail.stack ?? detail.message) : String(detail));
}

// 一项一行：对不上就把差异打出来，通过了也打一行，好从日志里确认哪几项真的跑了。
function expect(label, actual, expected) {
	if (actual === expected) {
		console.log(`node-loader ok: ${label} -> ${String(actual)}`);
		return;
	}
	fail(`node-loader: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

// 每项单独包一层：某一项抛异常时，报出来的是那一项，后面的用例照跑。
function expectNoThrow(label, fn, expected) {
	let actual;
	try {
		actual = fn();
	} catch (error) {
		fail(`node-loader: ${label} 抛异常`, error);
		return;
	}
	expect(label, actual, expected);
}

async function expectNoThrowAsync(label, fn, expected) {
	let actual;
	try {
		actual = await fn();
	} catch (error) {
		fail(`node-loader: ${label} 抛异常`, error);
		return;
	}
	expect(label, actual, expected);
}

// 该报错的那一项：报出来的内容里必须带着指定的一段话。
function expectThrowsIncluding(label, fn, needle) {
	let error = null;
	try {
		fn();
	} catch (e) {
		error = e;
	}
	if (error === null) {
		fail(`node-loader: ${label}`, "本该报错，却正常返回了");
		return;
	}
	const message = String(error.message ?? error);
	console.log(`node-loader ok: ${label} -> ${message.split("\n")[0]}`);
	if (!message.includes(needle)) {
		fail(`node-loader: ${label}`, `报错里没有 "${needle}"：${message}`);
	}
}

/**
 * ES 模块的行为用例（资源在 res://tests/esm 下）。
 *
 * 引擎把 `.mjs` 这类文件交给 Node 的加载器：入口由 `Environment::load` 递进去，拿回来的命名空间
 * 就挂在模块记录的 `exports` 上，所以这里用引擎自己的 `require` 加载入口，再看导出的值。
 * 每一行都是一条不能被弄坏的行为：导出写法、循环依赖、CJS/JSON/第三方包互操作、import.meta、
 * 动态 import，以及加载失败时必须次次报原来的错。
 *
 * 带顶层 await 的模块单独归到“该报错”那一类：Godot 读脚本是同步的，Node 只让 `require(ES 模块)`
 * 这种同步入口读不带顶层等待的模块（跟 Node 自己的限制一致）。
 */
function checkEsmFixtures(expectNoThrow, expectNoThrowAsync, expectThrowsIncluding) {
	const ESM = "res://tests/esm";
	const mod = (name) => require(`${ESM}/${name}`);

	// 常见的导出写法
	expectNoThrow("ESM 默认导出", () => mod("forms.mjs").default, "forms");
	expectNoThrow("ESM 重命名导出", () => mod("forms.mjs").renamed, "world");
	expectNoThrow("ESM 星号转发过来的名字", () => mod("forms.mjs").FROM_EXTRA, "extra");
	expectNoThrow("ESM 命名空间导入参与计算", () => mod("forms.mjs").joined, "42-world-world");
	expectNoThrow("ESM 导出的函数能调用", () => mod("forms.mjs").double(21), 42);
	expectNoThrow("ESM 导出的类是个函数", () => typeof mod("forms.mjs").Widget, "function");

	// 从 ES 模块里 import CommonJS / JSON / `godot` 模块
	expectNoThrow("ESM import CommonJS：默认导出就是 module.exports", () => mod("interop.mjs").cjs_default_is_object, true);
	expectNoThrow("ESM import CommonJS：具名导出", () => mod("interop.mjs").cjs_from, 7);
	expectNoThrow("ESM import CommonJS：属性名不是合法标识符也能转出来", () => mod("interop.mjs").oddName, "odd-name");
	expectNoThrow("ESM import CommonJS：纯数字属性名", () => mod("interop.mjs").zeroKey, "zero-key");
	expectNoThrow("ESM import CommonJS：exports.default 不顶掉默认导出", () => mod("interop.mjs").cjs_default_prop, "cjs-default-prop");
	expectNoThrow("ESM import JSON", () => mod("interop.mjs").json_answer, 42);
	expectNoThrow("ESM import godot 模块", () => mod("interop.mjs").godot_node_is_function, true);
	expectNoThrow("ESM 自己的默认导出", () => mod("interop.mjs").default, "interop");

	// ESM -> CommonJS -> ESM：中间那层 CommonJS 里又 require 了一个 .mjs
	expectNoThrow("ESM 经过 CommonJS 中间层", () => mod("chain.mjs").leaf, "leaf-via-widget");

	// 循环依赖
	expectNoThrow("循环依赖：a 看到的 b", () => mod("cycle_a.mjs").seenFromA, "b");
	expectNoThrow("循环依赖：b 看到的 a", () => mod("cycle_b.mjs").seenFromB, "a");

	// import.meta
	expectNoThrow("import.meta.url 指向自己", () => String(mod("meta.mjs").url).includes("tests/esm/meta.mjs"), true);
	expectNoThrow("import.meta 上有 resolve", () => String(mod("meta.mjs").meta_keys).includes("resolve"), true);
	expectNoThrow("import.meta.resolve 解析相对路径", () => String(mod("meta.mjs").resolved).endsWith("/extra.mjs"), true);
	expectNoThrow("import.meta.resolve 解析不到时报错", () => String(mod("meta_bad.mjs").outcome).startsWith("threw:"), true);

	// 模块里写动态 import（不带顶层 await，调用导出的函数时才跑）
	expectNoThrowAsync("动态 import .mjs", async () => await mod("dyn_async.mjs").load_hello(), 42);
	expectNoThrowAsync("动态 import 找不到文件只是 reject",
		async () => String(await mod("dyn_async.mjs").load_missing()).startsWith("rejected:"), true);

	// ES 模块里 import 装在 res://node_modules 下的 CommonJS 包
	expectNoThrow("ESM import 第三方 CommonJS 包", () => mod("bare_papaparse.mjs").parse_type, "function");
	expectNoThrow("ESM import 第三方 CommonJS 包：真能跑", () => mod("bare_papaparse.mjs").roundtrip, 1);

	// 模块身份与解析细节
	expectNoThrow("同一个模块只执行一次", () => mod("identity_main.mjs").same, true);
	expectNoThrow("说明符不写扩展名也能解析", () => mod("no_ext.mjs").v, "world");
	expectNoThrow("工程根目录下的模块能引到同目录的文件", () => require("res://esm_root_a.mjs").value, "root-sibling");
	expectNoThrow("包自带 package.json 写了 type:module 的 .js 按 ES 模块算", () => mod("pkg_type_module/index.js").joined, "type-module-js/sub");

	// CommonJS 入口里 require 一个 .mjs：拿到的也是命名空间
	expectNoThrow("CommonJS require .mjs 的默认导出", () => mod("cjs_requires_esm.js").via_require, 42);
	expectNoThrow("CommonJS require .mjs 的具名导出", () => mod("cjs_requires_esm.js").via_require_named, "world");

	// 默认导出的类能当 Godot 脚本类用
	expectNoThrow(".mjs 里默认导出的类能加载", () => typeof mod("widget_class.mjs").default, "function");

	// 入口自带的自检（对不上就会抛）
	expectNoThrow("入口模块自检通过", () => (mod("entry.mjs"), "ok"), "ok");

	// 该失败的几类：不能第二次当成功返回
	expectThrowsIncluding("ESM 运行时抛错", () => mod("boom.mjs"), "esm-boom");
	expectThrowsIncluding("同一个报错模块再加载一次，报的还是原来的错", () => mod("boom.mjs"), "esm-boom");
	expectThrowsIncluding("语法错误", () => mod("broken.mjs"), "Unexpected token");
	expectThrowsIncluding("依赖的文件不存在", () => mod("missing_dep.mjs"), "nope.mjs");
	expectThrowsIncluding("ESM import 一个会抛错的 CommonJS", () => mod("imports_bad_cjs.mjs"), "cjs-boom");
	expectThrowsIncluding("具名 import 引擎类不支持", () => mod("godot_named.mjs"), "does not provide an export named");
	// 带顶层 await 的模块：同步入口读不了，报的是 Node 自己的那句
	expectThrowsIncluding("顶层 await 的模块同步加载不了", () => mod("tla.mjs"), "top-level await");
	expectThrowsIncluding("顶层 await 等事件循环的模块也一样", () => mod("stall.mjs"), "top-level await");
}

/**
 * 覆盖装在 Node 加载器上的 res:// 钩子。
 *
 * 钩子把 res:// / user:// 的源码用 Godot 的 FileAccess 读出来交给 Node，剩下的解析、类型剥离、
 * 编译执行都是 Node 自己的事。所以下面的断言走 Node 自己的加载器（createRequire），
 * 验的是「Node 能不能把 res:// 下的文件当模块读进来」。
 *
 * 末尾的 import() 验的是另一件事：GodotJS 脚本里的 import() 由 GodotJS 自己的解析器负责，
 * 装钩子不能把这条路弄坏。
 */
class TestNodeLoader extends godot.Node {
	async _ready() {
		try {
			const nodeModule = process.getBuiltinModule("node:module");
			expect("node:module 提供 createRequire", typeof nodeModule.createRequire, "function");
			const nodeRequire = nodeModule.createRequire(process.execPath);

			// .ts：类型标注由 Node 剥掉，磁盘上没有 tsc 产物也能加载
			expectNoThrow("require .ts 的 area()",
				() => nodeRequire(`${FIXTURES}/fx-area.ts`).area({ w: 6, h: 7 }), 42);
			expectNoThrow("require .ts 的 tag",
				() => nodeRequire(`${FIXTURES}/fx-area.ts`).tag, "ts-from-res");
			expectNoThrow("require .ts 两次拿到的是同一个模块",
				() => nodeRequire(`${FIXTURES}/fx-area.ts`) === nodeRequire(`${FIXTURES}/fx-area.ts`), true);
			// CommonJS 写法的 TypeScript 源文件：内嵌的运行期模块就是这种形态
			expectNoThrow("require CommonJS 写法的 .cts 的 pages_of()",
				() => nodeRequire(`${FIXTURES}/fx-cjs-ts.cts`).pages_of({ pages: 512 }), 512);
			expectNoThrow("CommonJS 写法的 .cts 里能 require 到引擎模块",
				() => nodeRequire(`${FIXTURES}/fx-cjs-ts.cts`).godot_node_is_function, true);

			// 内嵌模块：源码在构建时嵌进了引擎二进制，不查任何目录。引擎启动时就是靠这几份把类型注入
			// 装起来的，这里再按模块名读一遍，确认名字表、剥类型、执行这条链路在项目运行环境里也通。
			expectNoThrow("内嵌模块 godot.lib.api 能用", () => typeof require("godot.lib.api").jsb.internal, "object");
			expectNoThrow("内嵌模块 godot.annotations 能用", () => typeof require("godot.annotations").createClassBinder, "function");
			expectNoThrow("内嵌模块 jsb.core 能用", () => typeof require("jsb.core").$wait, "function");
			// 启动时已经加载过一遍，再 require 一次拿到的是同一份导出，不会再执行一遍
			expectNoThrow("重复 require 内嵌模块拿到同一份导出", () => require("jsb.inject") === require("jsb.inject"), true);
			// 下面两份只在带编辑器的引擎里有：菜单里“生成类型”用的就是 jsb.editor.codegen，
			// 输出面板的脚本补全用的就是 jsb.editor.main。
			if (require("godot-jsb").TOOLS_ENABLED) {
				expectNoThrow("内嵌模块 jsb.editor.codegen 能用", () => typeof require("jsb.editor.codegen").TSDCodeGen, "function");
				// 补全的算法是 `for (k in scope)`，只对可枚举的属性有效，所以拿全局对象上的 `require` 验
				expectNoThrow("内嵌模块 jsb.editor.main 的补全能跑",
					() => require("jsb.editor.main").auto_complete("requi").has("require"), true);
			}
			// 名字表里没有的名字不应该被当成内嵌模块收走：它要走普通的查找，报 Node 的“找不到模块”
			expectThrowsIncluding("名字表里没有的名字不会命中内嵌模块",
				() => require("jsb.not-a-module"), "Cannot find module");

			// 类型剥离只剥不转译：enum / 装饰器要转译才能跑，这里必须报 Node 的原话，我们不兜
			expectThrowsIncluding("require 用 enum 的 .ts",
				() => nodeRequire(`${FIXTURES}/fx-enum.ts`), "strip-only mode");
			expectThrowsIncluding("require 用装饰器的 .ts",
				() => nodeRequire(`${FIXTURES}/fx-deco.ts`), "Invalid or unexpected token");

			// `godot` 模块的导出表是运行时现造的（类按需生成），ES 模块的具名 import 在链接阶段就列不出名字，
			// 只保证默认导入。具名 import 的报错见 tests/esm/godot_named.mjs，这里守 .ts 这一侧。
			expectNoThrow(".ts 里默认导入 godot 模块（引擎自带类）",
				() => nodeRequire(`${FIXTURES}/fx-godot-esm.ts`).className, "Node");
			expectNoThrow("GodotJS 的 require 读带类型标注的 .ts",
				() => require("res://tests/node-loader/fx-godot-esm.ts").className, "Node");

			expectNoThrow("ESM 具名 import node 内置模块", () => nodeRequire(`${FIXTURES}/fx-node-builtin.mjs`).type, "function");
			expectNoThrow("require .mjs 的 perimeter()",
				() => nodeRequire(`${FIXTURES}/fx-shape.mjs`).perimeter({ w: 3, h: 4 }), 14);
			// 产物目录不再是搜索路径，`.ts` 源码与 `.js` 一样能被无后缀、带后缀两种说明符命中
			// 无后缀的裸说明符（从引擎的搜索路径起算）也要能命中 `.ts` 源文件
			expectNoThrow("无后缀的裸说明符命中 .ts 源文件",
				() => require("libs/lib-probe").default.name, "LibProbe");
			// TypeScript 工程里 `./fx-area.js` 常常指的是 `fx-area.ts`（以前由 tsc 编译时改回来）
			expectNoThrow("写 `.js` 后缀的说明符命中 `.ts`",
				() => nodeRequire(`${FIXTURES}/fx-import-spec.ts`).fromJsSpec, "ts-from-res");
			// 类型声明文件里只有 declare，没有运行期内容：加载它要报出原因，不能剥完类型跑一个空模块
			expectThrowsIncluding("require .d.ts 声明文件",
				() => nodeRequire(`${FIXTURES}/fx-types.d.ts`), "type declaration file");
			expect("引擎不把 .d.ts 当脚本资源",
				String(godot.ResourceLoader.exists(`${FIXTURES}/fx-types.d.ts`)), "false");

			// 目录里没有 package.json 声明 "type": "module"，所以 .js 按 CommonJS 解释
			expectNoThrow("require CommonJS 的 .js",
				() => nodeRequire(`${FIXTURES}/fx-book.js`).pages, 320);
			// 目录里的 package.json 写了 "type": "module"，所以这个 .js 按 ES 模块解释
			expectNoThrow("require ES 模块的 .js",
				() => nodeRequire(`${FIXTURES}/fx-esm-pkg/fx-title.js`).title, "strip-only");

			expectNoThrow("require .json",
				() => nodeRequire("res://tests/esm/data.json").answer, 42);

			// 读不到的文件要报出来说不清
			expectThrowsIncluding("require 不存在的文件",
				() => nodeRequire(`${FIXTURES}/no-such-module.ts`), "no such module file");

			// 装钩子不能动 GodotJS 自己的 require：项目里所有脚本都走这条路
			expectNoThrow("GodotJS 的 require 仍然读得到 CommonJS",
				() => require("./fx-book.js").pages, 320);

			// ---- Node 的 CommonJS 语义 ----
			// 模块外壳的参数、`__filename`/`__dirname`、`require.cache`、循环依赖、包里的 exports/imports
			// 现在全部由 Node 在管，下面这些断言读的就是 Node 自己交回来的东西。
			const cjsShape = nodeRequire(`${FIXTURES}/fx-cjs-shape.js`);
			expectNoThrow("模块外壳的 exports / module 在位",
				() => cjsShape.paramTypes.exports === "object" && cjsShape.paramTypes.module === "object", true);
			expectNoThrow("模块外壳的 require 是个函数", () => cjsShape.paramTypes.require, "function");
			expectNoThrow("模块外壳的 __filename / __dirname 是字符串",
				() => cjsShape.paramTypes.filename === "string" && cjsShape.paramTypes.dirname === "string", true);
			expectNoThrow("__filename 指的就是这份文件自己",
				() => cjsShape.filename.replace(/\\/g, "/").endsWith("tests/node-loader/fx-cjs-shape.js"), true);
			expectNoThrow("__dirname 是这份文件所在的目录",
				() => cjsShape.dirname.replace(/\\/g, "/").endsWith("tests/node-loader"), true);
			expectNoThrow("require 拿到的就是 module.exports", () => cjsShape.exportsIsModuleExports, true);
			expectNoThrow("require.cache 在模块里也能用", () => cjsShape.requireHasCache, true);
			expectNoThrow("require.resolve 在模块里也能用", () => cjsShape.requireHasResolve, true);
			expectNoThrow("module.children 是个数组", () => cjsShape.moduleHasChildren, true);

			// 模块只缓存一份；删掉缓存里那一条，下一轮 require 会重新执行（编辑器热重载就是这个动作）
			const counterPath = `${FIXTURES}/fx-cjs-counter.js`;
			const counterFirst = nodeRequire(counterPath).loads;
			const counterKey = Object.keys(nodeRequire.cache)
				.find((key) => key.replace(/\\/g, "/").endsWith("tests/node-loader/fx-cjs-counter.js"));
			expectNoThrow("读过的模块在 require.cache 里占一条", () => typeof counterKey, "string");
			expectNoThrow("缓存里那一份就是 require 交回来的那个对象", () => nodeRequire.cache[counterKey].exports, nodeRequire(counterPath));
			expectNoThrow("反复 require 不会重跑（计数不变）", () => nodeRequire(counterPath).loads, counterFirst);
			expectNoThrow("删掉 require.cache 里的那一条", () => delete nodeRequire.cache[counterKey], true);
			expectNoThrow("删掉之后再 require 会重新执行一遍", () => nodeRequire(counterPath).loads, counterFirst + 1);

			// 循环依赖：不报错，拿到的是对方“此刻”的导出对象
			const cycleA = nodeRequire(`${FIXTURES}/fx-cjs-cycle-a.js`);
			expectNoThrow("循环依赖：a 读到 b 写好的名字", () => cycleA.nameFromB, "b");
			expectNoThrow("循环依赖：b 引回去时 a 还没写完（名字一个都列不出）", () => cycleA.keysOfASeenByB, "");
			expectNoThrow("循环依赖：两边引用的是同一个模块对象", () => cycleA.cycleIsOneInstance, true);

			// 包里的 package.json：入口、子路径、内部别名都由 Node 按规范读
			expectNoThrow("包的入口走 package.json 的 exports", () => require("fx-pkg").name, "fx-pkg-main");
			expectNoThrow("包声明的子路径能引到", () => require("fx-pkg").fromSubpath, "sub");
			expectNoThrow("子路径能引到包里的 .json", () => require("fx-pkg").fromData, "data-json");
			expectNoThrow("包内部别名 imports（#internal）能用", () => require("fx-pkg").fromImports, "internal");
			expectThrowsIncluding("没写进 exports 的文件引不到", () => require("fx-pkg/hidden"), "not defined by");

			// node 内置模块：带 `node:` 前缀的写法直接用
			expectNoThrow("require node: 内置模块", () => typeof require("node:util").types, "object");
			expectNoThrow("node:path 能用", () => require("node:path").posix.basename("a/b/c.ts"), "c.ts");

			// GodotJS 脚本里的 import()：这条路仍由 GodotJS 自己的解析器负责
			await expectNoThrowAsync("import() .mjs 的 perimeter()",
				async () => (await import(`${FIXTURES}/fx-shape.mjs`)).perimeter({ w: 3, h: 4 }), 14);
			await expectNoThrowAsync("import() .js",
				async () => (await import(`${FIXTURES}/fx-book.js`)).pages, 320);
			await expectNoThrowAsync("import() 相对路径的 .mjs",
				async () => (await import("./fx-shape.mjs")).perimeter({ w: 3, h: 4 }), 14);

			await checkEsmFixtures(expectNoThrow, expectNoThrowAsync, expectThrowsIncluding);
		} catch (error) {
			fail("node-loader", error);
		}
		// 这行用来确认用例真的被加载执行了：脚本挂不上时引擎只报 ERROR，sentinel 照样打全
		console.log(`TestNodeLoader ready (${failed ? "FAILED" : "ok"})`);
	}
}
exports.default = TestNodeLoader;
