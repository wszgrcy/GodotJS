// 热重载检查用的主角模块（ES 模块形态），与同目录的 fx-reloadable.js 讲同一件事。
// 测试会把 value 改成返回 2，并把下面 __JSB_EXTRA__ 那一行换成一个新写的方法，检查完原样还原。
const globals = globalThis as unknown as Record<string, number | undefined>;
globals.JSB_ES_RUNS = (globals.JSB_ES_RUNS ?? 0) + 1;
console.log(`JSB_MODULE_RELOAD es run=${globals.JSB_ES_RUNS}`);

export function value(): number {
	return 1;
}

// __JSB_EXTRA__
