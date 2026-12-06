const gd = require("godot");

// 热重载检查用的脚本类（CommonJS），专给「由引擎那边触发 reload」这一组用，避免与第三组改同一份文件。
// 测试会把 value 改成返回 2，并把下面 __JSB_EXTRA__ 那一行换成一个新写的方法，检查完原样还原。
globalThis.JSB_ENGINE_RELOAD_RUNS = (globalThis.JSB_ENGINE_RELOAD_RUNS || 0) + 1;
console.log(`JSB_MODULE_RELOAD engine-script run=${globalThis.JSB_ENGINE_RELOAD_RUNS}`);

class EngineReloadScript extends gd.Node {
	value() {
		return 1;
	}

	// __JSB_EXTRA__
}

exports.default = EngineReloadScript;
