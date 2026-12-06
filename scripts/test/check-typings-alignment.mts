/**
 * 类型声明与引擎里真正注册的接口对不对得上。
 *
 * 为什么要有这个检查：`godot-jsb` 模块上的东西（`jsb.version`、`jsb.internal.*` 那批）
 * 是 C++ 一个属性一个属性挂上去的，`.d.ts` 是另一份手写的说明书。手写说明书容易出两种错：
 * 引擎已经不提供某个接口，说明书还在推荐它（用户照着写，跑到运行时才炸）；
 * 或者引擎早就挂上新接口，说明书没跟（用户不知道有，编辑器也不提示）。
 *
 * 这里两边都读一遍，按层级逐层比对，两个方向都要一致：注册了的必须写进说明书，
 * 写进说明书的必须真注册了。
 *
 * 用法：`node scripts/test/check-typings-alignment.mts`
 */
import { readdirSync, readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const REPO_ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const TYPINGS_FILE = join(REPO_ROOT, "scripts/typings/godot.minimal.d.ts");
const TYPINGS_RUNTIME = join(REPO_ROOT, "scripts/typings/jsb.runtime.d.ts");
const DOC_DIR = join(REPO_ROOT, "docs");

/**
 * 对外接口分别在哪份 C++ 里登记：源码文件 + 挂属性的对象变量名 + 它在说明书里的命名空间路径。
 * `jsb` 主体在 `jsb_bridge_module_loader.cpp`；`jsb.editor` 那套只有编辑器里才有的接口
 * 在 `jsb_editor_utility_funcs.cpp` 挂上去。
 */
const SURFACES: { file: string; objectVariable: string; path: string }[] = [
	{ file: "bridge/jsb_bridge_module_loader.cpp", objectVariable: "jsb_obj", path: "" },
	{ file: "bridge/jsb_bridge_module_loader.cpp", objectVariable: "internal_obj", path: "internal" },
	{ file: "bridge/jsb_bridge_module_loader.cpp", objectVariable: "names_obj", path: "internal.names" },
	{ file: "bridge/jsb_editor_utility_funcs.cpp", objectVariable: "jsb_obj", path: "" },
	{ file: "bridge/jsb_editor_utility_funcs.cpp", objectVariable: "editor_obj", path: "editor" },
];

/**
 * 说明书里只给类型系统看、运行时不存在的名字（`type` / `interface` 声明的那些）。
 * 它们不该拿去跟运行时注册表比，所以单独列出来；新增这种声明时在这里补一条。
 */
const TYPES_ONLY = new Set(["OnReadyEvaluatorFunc", "GObjectConstructor", "ScriptPropertyInfo"]);

/**
 * 已经删掉的接口名：说明书里再出现它们的声明就是错的。
 * 盯的都是“裸 V8 时代手写的替代品”——Node 接管之后引擎里已经没有了。
 */
const REMOVED_APIS = ["set_async_module_loader", "initialize_debugger", "$import", "jsb_amd", "jsb_debugger"];

const failures = new Set<string>();

/**
 * 从一段 C++ 源码里收集挂到某个对象上的属性名。
 * 写法都是 `某对象->Set(context, impl::Helper::new_string_ascii(isolate, "名字"), ...)`，
 * 跨行排版常见，所以先把空白压平再找。
 */
function registeredNames(source: string, objectVariable: string): Set<string> {
	const flat = source.replace(/\s+/g, " ");
	const names = new Set<string>();
	const pattern = new RegExp(
		`${objectVariable}->Set\\(\\s*context,\\s*impl::Helper::new_string_ascii\\(\\s*isolate,\\s*"([A-Za-z_$][\\w$]*)"`,
		"g",
	);
	for (const match of flat.matchAll(pattern)) {
		names.add(match[1]);
	}
	return names;
}

/** 取 `declare module "名字" { ... }` 的模块体文本。 */
function moduleBody(source: string, moduleName: string): string {
	const header = `declare module "${moduleName}"`;
	const start = source.indexOf(header);
	if (start < 0) {
		throw new Error(`说明书里找不到 ${header}`);
	}
	const open = source.indexOf("{", start);
	let depth = 0;
	for (let index = open; index < source.length; index++) {
		if (source[index] === "{") {
			depth++;
		} else if (source[index] === "}") {
			depth--;
			if (depth === 0) {
				return source.slice(open + 1, index);
			}
		}
	}
	throw new Error(`${header} 的大括号没有闭合`);
}

/**
 * 按命名空间层级收集声明出来的成员名，返回 `路径 -> 成员名集合`。
 * 这份说明书每层缩进固定 4 个空格：模块体里的成员在第 1 层，`namespace internal` 的成员在第 2 层，
 * 再往里一层就是第 3 层。路径用 `.` 连接，顶层用空字符串。
 * `type` / `interface` 单独归到 types 里，不跟运行时比。
 */
function declaredByPath(body: string): { values: Map<string, Set<string>>; types: Set<string> } {
	const values = new Map<string, Set<string>>();
	const types = new Set<string>();
	const namespaceStack: { depth: number; name: string }[] = [];
	const declaration =
		/^(\s*)(export\s+)?(declare\s+)?(function|const|let|var|class|namespace|type|interface)\s+([A-Za-z_$][\w$]*)/;
	for (const line of body.split("\n")) {
		const match = line.match(declaration);
		if (!match) {
			continue;
		}
		const depth = match[1].length / 4;
		const kind = match[4];
		const name = match[5];
		while (namespaceStack.length > 0 && namespaceStack[namespaceStack.length - 1].depth >= depth) {
			namespaceStack.pop();
		}
		const path = namespaceStack.map((entry) => entry.name).join(".");
		if (kind === "type" || kind === "interface") {
			types.add(name);
			continue;
		}
		if (!values.has(path)) {
			values.set(path, new Set());
		}
		values.get(path)!.add(name);
		if (kind === "namespace") {
			namespaceStack.push({ depth, name });
		}
	}
	return { values, types };
}

const typings = readFileSync(TYPINGS_FILE, "utf8");
const declared = declaredByPath(moduleBody(typings, "godot-jsb"));

// 按层收集引擎真正注册的名字（同一个路径可能由多份源码分别挂上去，取并集）。
const runtime = new Map<string, Set<string>>();
for (const surface of SURFACES) {
	const source = readFileSync(join(REPO_ROOT, surface.file), "utf8");
	const found = registeredNames(source, surface.objectVariable);
	if (!runtime.has(surface.path)) {
		runtime.set(surface.path, new Set());
	}
	for (const name of found) {
		runtime.get(surface.path)!.add(name);
	}
}

for (const surface of SURFACES) {
	const label = surface.path === "" ? "jsb" : `jsb.${surface.path}`;
	const registered = runtime.get(surface.path) ?? new Set<string>();
	const declaredNames = declared.values.get(surface.path) ?? new Set<string>();
	for (const name of [...registered].sort()) {
		if (!declaredNames.has(name) && !TYPES_ONLY.has(name)) {
			failures.add(`${label}: 引擎注册了 ${name}，说明书里没有这条声明（补声明，或者说明为什么不暴露）`);
		}
	}
	for (const name of [...declaredNames].sort()) {
		if (!registered.has(name) && !TYPES_ONLY.has(name)) {
			failures.add(`${label}: 说明书里声明了 ${name}，引擎已经不再注册（删掉，或者让引擎注册回来）`);
		}
	}
}

// 说明书里如果又出现已删接口的声明，一律算错。讲历史的注释不算，所以只匹配声明形状。
for (const removed of REMOVED_APIS) {
	const escaped = removed.replace(/\$/g, "\\$");
	const declaration = new RegExp(`(^|\\n)\\s*(export\\s+)?(declare\\s+)?(function|const|let|var|class)\\s+${escaped}\\b`);
	if (declaration.test(typings)) {
		failures.add(`说明书里又声明了已删接口 ${removed}`);
	}
}

// TS 运行期那几个模块不在 C++ 上，由 `scripts/jsb.runtime` 里的实现交出接口：
// 实现用 `exports.名字 = 名字` 给出去的名字，跟说明书里声明的必须一致。
// 实现里名字前缀下划线的那批是给引擎内部用的（比如 typeloader 的 `_mod_proxy_`），不进说明书。
const TS_MODULES = [
	{ module: "godot.annotations", impl: "scripts/jsb.runtime/src/godot.annotations.ts" },
	{ module: "godot.typeloader", impl: "scripts/jsb.runtime/src/godot.typeloader.ts" },
];
let tsModuleCompared = 0;
for (const entry of TS_MODULES) {
	const implSource = readFileSync(join(REPO_ROOT, entry.impl), "utf8");
	const implemented = new Set<string>();
	for (const match of implSource.matchAll(/^exports\.([A-Za-z_$][\w$]*)\s*=/gm)) {
		implemented.add(match[1]);
	}
	const documented = new Set<string>();
	for (const match of moduleBody(readFileSync(TYPINGS_RUNTIME, "utf8"), entry.module).matchAll(/^\s*export\s+(?:function|const|class)\s+([A-Za-z_$][\w$]*)/gm)) {
		documented.add(match[1]);
	}
	if (implemented.size === 0) {
		failures.add(`${entry.module}: 在实现里没找到任何 exports.名字 = 的写法，检查实现是不是改了交出接口的方式`);
	}
	for (const name of [...implemented].sort()) {
		if (name.startsWith("_")) {
			continue;
		}
		if (!documented.has(name)) {
			failures.add(`${entry.module}.${name}: 实现里交出了这个接口，说明书里没声明`);
		}
	}
	for (const name of [...documented].sort()) {
		if (!implemented.has(name)) {
			failures.add(`${entry.module}.${name}: 说明书里还声明着，实现里已经不再交出（已删接口残留）`);
		}
	}
	tsModuleCompared += implemented.size;
}

// 文档里还在推荐已删接口同样会误导人，一并查（文档讲历史用的是叙述，不是调用形状）。
for (const entry of readdirSync(DOC_DIR)) {
	if (!entry.endsWith(".md")) {
		continue;
	}
	const text = readFileSync(join(DOC_DIR, entry), "utf8");
	for (const removed of ["jsb_debugger", "jsb_amd"]) {
		if (text.includes(`require("${removed}")`) || text.includes(`"${removed}"`)) {
			failures.add(`docs/${entry}: 还在引用已删接口 ${removed}`);
		}
	}
}

if (failures.size > 0) {
	console.error(`类型声明核对失败（共 ${failures.size} 条）：`);
	for (const failure of [...failures].sort()) {
		console.error(`- ${failure}`);
	}
	process.exit(1);
}

const counts = [...runtime.entries()]
	.map(([path, names]) => `${path === "" ? "jsb" : `jsb.${path}`} ${names.size} 个`)
	.join("、");
console.log(
	`类型声明核对通过：${counts}、TS 运行期模块 ${tsModuleCompared} 个接口，说明书与注册表逐层一致`,
);
