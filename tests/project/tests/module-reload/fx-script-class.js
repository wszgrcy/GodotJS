const gd = require("godot");

// 热重载检查用的脚本类（CommonJS）：挂到节点上，走引擎那条 reload 入口。
// 测试会把 value 改成返回 2，并把下面 __JSB_EXTRA__ 那一行换成一个新写的方法，检查完原样还原。
globalThis.JSB_SCRIPT_RUNS = (globalThis.JSB_SCRIPT_RUNS || 0) + 1;
console.log(`JSB_MODULE_RELOAD script run=${globalThis.JSB_SCRIPT_RUNS}`);

class ReloadableScript extends gd.Node {
	value() {
		return 1;
	}

	// __JSB_EXTRA__
}

exports.default = ReloadableScript;
