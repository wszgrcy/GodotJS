"use strict";
Object.defineProperty(exports, "__esModule", { value: true });
const godot = require("godot");

// 判负靠这行 sentinel：跑测试的一方要求输出里出现 COMPLETED，并且一旦出现 FAILED 就判失败。
// 这个脚本是手写的 `.js`，拿不到 `test-status`（那是 `.ts` 的编译产物，产物路径在 .godot 下），
// 所以这里自己写一份最小版本。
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
			// 类型剥离只剥不转译：enum 要转译才能跑，这里必须报 Node 的原话，我们不兜
			expectThrowsIncluding("require 用 enum 的 .ts",
				() => nodeRequire(`${FIXTURES}/fx-enum.ts`), "strip-only mode");

			expectNoThrow("require .mjs 的 perimeter()",
				() => nodeRequire(`${FIXTURES}/fx-shape.mjs`).perimeter({ w: 3, h: 4 }), 14);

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

			// GodotJS 脚本里的 import()：这条路仍由 GodotJS 自己的解析器负责
			await expectNoThrowAsync("import() .mjs 的 perimeter()",
				async () => (await import(`${FIXTURES}/fx-shape.mjs`)).perimeter({ w: 3, h: 4 }), 14);
			await expectNoThrowAsync("import() .js",
				async () => (await import(`${FIXTURES}/fx-book.js`)).pages, 320);
			await expectNoThrowAsync("import() 相对路径的 .mjs",
				async () => (await import("./fx-shape.mjs")).perimeter({ w: 3, h: 4 }), 14);
		} catch (error) {
			fail("node-loader", error);
		}
		// 这行用来确认用例真的被加载执行了：脚本挂不上时引擎只报 ERROR，sentinel 照样打全
		console.log(`TestNodeLoader ready (${failed ? "FAILED" : "ok"})`);
	}
}
exports.default = TestNodeLoader;
