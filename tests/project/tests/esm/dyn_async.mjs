// 模块里用动态 import，但不写顶层 await：导出的函数里 await，外面调用时才有异步上下文
export async function load_hello() {
	const mod = await import("./hello.mjs");
	return mod.default;
}

export async function load_missing() {
	try {
		await import("./nope.mjs");
		return "resolved";
	} catch (e) {
		return "rejected:" + String(e && e.message ? e.message : e);
	}
}
