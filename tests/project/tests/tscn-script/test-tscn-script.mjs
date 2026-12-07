// `.tscn` 里写的脚本路径 -> 引擎真的加载那个文件。
//
// 每一档扩展名各一份场景（fx/scene-*.<ext>），场景里 ext_resource 写的就是那种路径。
// 判据全在引擎内的数据上：加载出来的 Script 资源的 resource_path、节点上的方法能不能调、
// 方法返回的标记是不是那一份文件里的字符串。不看画面。
import gd from "godot";
import { reportTestFailure, beginAsyncTest, endAsyncTest } from "tests/test-status.js";

const FX = "res://tests/tscn-script/fx";

let checked = 0;
let failures = 0;

function check(label, actual, expected) {
	checked++;
	if (actual === expected) {
		console.log(`tscn-script ok: ${label} -> ${String(actual)}`);
		return;
	}
	failures++;
	console.error(`tscn-script FAIL: ${label} -> 期望 ${String(expected)}，实际 ${String(actual)}`);
	reportTestFailure(`tscn-script: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

/** 读一份场景，返回它那个挂了脚本的节点；场景读不出来时返回 null。 */
function markedNodeOf(scenePath) {
	const scene = gd.ResourceLoader.load(scenePath, "", gd.ResourceLoader.CacheMode.IGNORE);
	if (scene === null) {
		return null;
	}
	const root = scene.instantiate();
	// 脚本的 _ready 要进树才跑，这里只需要方法可用，不进树也行，但挂上脚本的节点得真建出来
	return { root, marked: root.get_node("Marked") };
}

/** 跑一遍，出错时把错误的第一行交回去，方便跟别的结果一样对比 */
function catchCode(fn) {
	try {
		return String(fn());
	} catch (error) {
		return `Error: ${String(error && error.message ? error.message : error)}`;
	}
}

/** 节点上那个脚本的路径；没挂上脚本时返回 null */
function scriptPath(marked) {
	const script = marked.get_script();
	return script === null ? null : String(script.resource_path);
}

/** 直接从一份新实例化的场景里取某个节点的脚本路径 */
function scriptPathOf(scene, nodeName) {
	const root = scene.instantiate();
	const path = scriptPath(root.get_node(nodeName));
	root.free();
	return path;
}

export default class TestTscnScript extends gd.Node {
	_ready() {
		beginAsyncTest();
		try {
			// 一、每种扩展名的脚本路径挂到节点上，跑起来的是那个文件里的类
			for (const ext of ["js", "mjs", "cjs", "ts"]) {
				const loaded = markedNodeOf(`${FX}/scene-${ext}.tscn`);
				check(`${ext}：场景能加载`, loaded !== null, true);
				if (loaded === null) {
					continue;
				}
				check(`${ext}：Script 资源的路径就是场景里写的那份`,
					scriptPath(loaded.marked), `${FX}/c-${ext}.${ext}`);
				check(`${ext}：节点上的方法来自那个文件`, loaded.marked.has_method("marker"), true);
				check(`${ext}：方法返回值来自那个文件`, loaded.marked.call("marker"), ext);
				loaded.root.free();
			}

			// 二、`.cts` / `.mts` 不是引擎认得的脚本扩展名：场景读不出来（脚本资源不存在）
			for (const ext of ["cts", "mts"]) {
				check(`${ext}：引擎不把它当脚本资源`,
					gd.ResourceLoader.exists(`${FX}/c-${ext}.${ext}`, "Script"), false);
				const scene = gd.ResourceLoader.load(`${FX}/scene-${ext}.tscn`, "", gd.ResourceLoader.CacheMode.IGNORE);
				// 引擎报 Parse Error 之后仍然返回场景，只是那个节点没挂上脚本
				check(`${ext}：场景里那一行被丢掉，节点上没有任何脚本`,
					scene === null ? "场景没返回" : scriptPathOf(scene, "Marked"), null);
			}

			// 三、场景里写的 `.ts` 源文件在时，就用这份源文件（GodotJS 直接跑源码，没有构建步骤）
			const built = markedNodeOf(`${FX}/scene-built.tscn`);
			check("源文件与同名产物都在：场景能加载", built !== null, true);
			if (built !== null) {
				check("源文件与同名产物都在：Script 资源落在 .ts 源文件上",
					scriptPath(built.marked), `${FX}/built.ts`);
				check("源文件与同名产物都在：跑的是源文件里的类", built.marked.call("marker"), "ts-source");
				built.root.free();
			}

			// 三-b、只有产物、没有同名源文件：`.ts` 就是 `.ts`，引擎不会替它去找同名的 .js 产物。
			// 资源层（场景里的路径）和模块层（require 的说明符）两边都是这样。
			const ghost = markedNodeOf(`${FX}/scene-ghost.tscn`);
			check("只有产物没有源文件：场景能加载", ghost !== null, true);
			if (ghost !== null) {
				check("只有产物没有源文件：场景里那条 .ts 路径没落到产物上", scriptPath(ghost.marked), null);
				ghost.root.free();
			}
			check("只有产物没有源文件：资源层按这条路径找不到东西",
				gd.ResourceLoader.exists(`${FX}/ghost.ts`, "Script"), false);
			check("只有产物没有源文件：模块层按同名 .ts 说明符也找不到",
				catchCode(() => require(`${FX}/ghost.ts`)).startsWith("Error: GodotJS: no such module file"), true);

			// 四、uid:// 写法：uid 与 path 都写着时，先按 uid 找，path 是 uid 找不到时的退路
			const uidText = gd.FileAccess.get_file_as_string(`${FX}/marker.ts.uid`).trim();
			check("uid 文件读得到", uidText.startsWith("uid://"), true);
			const uid = uidText.replace("uid://", "");
			check("uid 能找到脚本资源", gd.ResourceLoader.exists(`uid://${uid}`, "Script"), true);
			check("uid 与资源路径指的是同一份",
				gd.ResourceLoader.get_resource_uid(`uid://${uid}`) === gd.ResourceLoader.get_resource_uid(`${FX}/marker.ts`),
				true);
			const userDir = "user://tscn-script";
			gd.DirAccess.make_dir_recursive_absolute(userDir);
			const sceneText = `[gd_scene load_steps=2 format=3]

[ext_resource type="Script" uid="uid://${uid}" path="${FX}/marker.ts" id="1_s"]

[node name="Root" type="Node"]

[node name="Marked" type="Node" parent="."]
script = ExtResource("1_s")
`;
			const f = gd.FileAccess.open(`${userDir}/scene-uid.tscn`, gd.FileAccess.ModeFlags.WRITE);
			f.store_string(sceneText);
			f.close();
			const byUid = markedNodeOf(`${userDir}/scene-uid.tscn`);
			check("uid:// 的场景能加载", byUid !== null, true);
			if (byUid !== null) {
				check("uid:// 命中的脚本落到 path 指的那份",
					scriptPath(byUid.marked), `${FX}/marker.ts`);
				check("uid:// 命中的节点跑的是那份文件", byUid.marked.call("marker"), "uid-ts");
				byUid.root.free();
			}
			const wrongUid = gd.FileAccess.get_file_as_string(`${FX}/c-js.js.uid`).trim();
			const f2 = gd.FileAccess.open(`${userDir}/scene-mixed-uid.tscn`, gd.FileAccess.ModeFlags.WRITE);
			f2.store_string(`[gd_scene load_steps=2 format=3]

[ext_resource type="Script" uid="${wrongUid}" path="${FX}/marker.ts" id="1_s"]

[node name="Root" type="Node"]

[node name="Marked" type="Node" parent="."]
script = ExtResource("1_s")
`);
			f2.close();
			const mixed = markedNodeOf(`${userDir}/scene-mixed-uid.tscn`);
			// uid 找得到就用 uid，path 只是 uid 找不到时的退路
			check("uid 与 path 不一致时以 uid 为准",
				mixed === null ? "null" : `${scriptPath(mixed.marked)}|${String(mixed.marked.call("marker"))}`,
				`${FX}/c-js.js|js`);

			// 五、路径写错时引擎说什么：脚本资源不存在，且报错里带着原路径
			check("写错的路径：脚本资源不存在", gd.ResourceLoader.exists(`${FX}/nope.ts`, "Script"), false);
			const bad = gd.ResourceLoader.load(`${FX}/nope.ts`, "", gd.ResourceLoader.CacheMode.IGNORE);
			check("写错的路径：load 返回 null", bad === null, true);
			const badScene = gd.FileAccess.open(`${userDir}/scene-bad.tscn`, gd.FileAccess.ModeFlags.WRITE);
			badScene.store_string(`[gd_scene load_steps=2 format=3]

[ext_resource type="Script" path="${FX}/nope.ts" id="1_s"]

[node name="Root" type="Node"]

[node name="Marked" type="Node" parent="."]
script = ExtResource("1_s")
`);
			badScene.close();
			const brokenScene = gd.ResourceLoader.load(`${userDir}/scene-bad.tscn`, "", gd.ResourceLoader.CacheMode.IGNORE);
			// 引擎在日志里报 Parse Error 并丢掉这一行，场景本身仍然返回，只是节点没挂上脚本
			check("写错的路径：节点上没有任何脚本",
				brokenScene === null ? "场景没返回" : scriptPathOf(brokenScene, "Marked"), null);

			// 六、CommonJS 脚本类只认 `exports.default = class`。写成 `module.exports = class` 的，
			// 引擎拿到一份“不包 GodotJS 类的空壳脚本”，节点上挂不上脚本。
			// 这两份夹具写成 user:// 而不是放 fx/：挂在 res:// 场景上的这类空壳脚本会让编辑器
			// 导类型那一步（--generate-types）直接 FATAL 中止，测试工程自己会跑不过。
			const cjsDefault = markedNodeOf(`${FX}/scene-cjs.tscn`);
			check("CommonJS 的 exports.default 写法能当脚本类",
				cjsDefault === null ? "null" : String(cjsDefault.marked.call("marker")), "cjs");
			if (cjsDefault !== null) {
				cjsDefault.root.free();
			}
			const cjsShapes = [
				["module-exports", 'module.exports = class extends require("godot").Node {\n\tmarker() { return "module-exports"; }\n};\n'],
				["exports-default", 'exports.default = class extends require("godot").Node {\n\tmarker() { return "exports-default"; }\n};\n'],
			];
			for (const [name, source] of cjsShapes) {
				const scriptFile = gd.FileAccess.open(`${userDir}/${name}.cjs`, gd.FileAccess.ModeFlags.WRITE);
				if (scriptFile === null) {
					throw new Error(`夹具写不出来：${userDir}/${name}.cjs`);
				}
				scriptFile.store_string(source);
				scriptFile.close();
				const sceneFile = gd.FileAccess.open(`${userDir}/scene-${name}.tscn`, gd.FileAccess.ModeFlags.WRITE);
				if (sceneFile === null) {
					throw new Error(`夹具写不出来：${userDir}/scene-${name}.tscn`);
				}
				sceneFile.store_string(`[gd_scene load_steps=2 format=3]

[ext_resource type="Script" path="${userDir}/${name}.cjs" id="1_s"]

[node name="Root" type="Node"]

[node name="Marked" type="Node" parent="."]
script = ExtResource("1_s")
`);
				sceneFile.close();
				const built = markedNodeOf(`${userDir}/scene-${name}.tscn`);
				const seen = built === null ? "null" : String(built.marked.has_method("marker"));
				check(`CommonJS 写 ${name} 的，节点上能不能拿到方法`, seen, name === "exports-default" ? "true" : "false");
				if (built !== null) {
					built.root.free();
				}
			}

			console.log(`tscn-script: ${checked} 项断言，${failures} 项失败`);
		} catch (error) {
			console.error(`tscn-script THREW: ${String(error && error.stack ? error.stack : error)}`);
			reportTestFailure("tscn-script", error);
		}
		endAsyncTest();
	}
}
