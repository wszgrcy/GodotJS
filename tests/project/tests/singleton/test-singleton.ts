import gd from "godot";
import { reportTestFailure } from "../test-status";
import ConfigSingleton from "./config-singleton";

/**
 * 自动加载（project.godot 的 [autoload] 里登记的 `_Config`）。
 * 这里要固定的三件事：
 * - 自动加载节点确实是按那份 .ts 脚本建出来的，并且挂在场景树根部；
 * - 脚本里 `import` 拿到的类，跟场景树里那个自动加载节点是同一个对象（不是又建了一份）；
 * - 自动加载脚本里 `import` 进来的 JSON 资源能用（JSON 走的是模块装载这条路，跟脚本装载不是一回事）。
 */
function check(label: string, actual: unknown, expected: unknown): void {
	if (actual === expected) {
		console.log(`autoload ok: ${label} -> ${String(actual)}`);
		return;
	}
	reportTestFailure(`autoload: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

export default class TestSingleton extends gd.Node {
	_ready() {
		const singleton = ConfigSingleton.singleton;
		check("自动加载脚本的实例在", singleton !== undefined && singleton !== null, true);
		if (singleton === undefined || singleton === null) {
			return;
		}

		const tree = this.get_tree();
		const root = tree === null ? null : tree.root;
		const autoloadNode = root === null ? null : root.get_node_or_null("_Config");
		check("场景树根部找得到自动加载节点", autoloadNode !== null && autoloadNode !== undefined, true);
		if (autoloadNode === null || autoloadNode === undefined) {
			return;
		}

		check(
			"import 拿到的类跟树里那个自动加载节点是同一个对象",
			singleton.get_instance_id(),
			autoloadNode.get_instance_id(),
		);
		check("自动加载脚本里 import 的 JSON 用得上", singleton.testType.test, true);

		singleton.logTestType();
	}
}
