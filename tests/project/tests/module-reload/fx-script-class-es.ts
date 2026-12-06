import gd from "godot";

// 热重载检查用的脚本类（ES 模块形态），与同目录的 fx-script-class.js 讲同一件事。
// 测试会把 value 改成返回 2，并把下面 __JSB_EXTRA__ 那一行换成一个新写的方法，检查完原样还原。
const globals = globalThis as unknown as Record<string, number | undefined>;
globals.JSB_ES_SCRIPT_RUNS = (globals.JSB_ES_SCRIPT_RUNS ?? 0) + 1;
console.log(`JSB_MODULE_RELOAD es-script run=${globals.JSB_ES_SCRIPT_RUNS}`);

export default class ReloadableEsScript extends gd.Node {
	value(): number {
		return 1;
	}

	// __JSB_EXTRA__
}
