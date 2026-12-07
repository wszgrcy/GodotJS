// 从 ES 模块里看 require 还在不在、能不能引同目录的文件。
let hasRequire = false;
try {
	hasRequire = typeof require === "function";
} catch {
	hasRequire = false;
}

let relative = "no-require";
if (hasRequire) {
	try {
		relative = require("./impl.ts").kind;
	} catch (error) {
		relative = `Error: ${String(error && error.message).split("\n")[0]}`;
	}
}

let absolute = "no-require";
if (hasRequire) {
	try {
		absolute = require("res://tests/module-resolution/fx/impl.ts").kind;
	} catch (error) {
		absolute = `Error: ${String(error && error.message).split("\n")[0]}`;
	}
}

export { hasRequire, relative, absolute };
