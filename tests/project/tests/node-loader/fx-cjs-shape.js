"use strict";

// CommonJS 模块外壳的参数都在手边：Node 执行模块时把这几个名字注了进来。
// 这里只把它们原样交出去，由用例去判，免得判断逻辑也混在模块里。
exports.paramTypes = {
	exports: typeof exports,
	require: typeof require,
	module: typeof module,
	filename: typeof __filename,
	dirname: typeof __dirname,
};

exports.filename = __filename;
exports.dirname = __dirname;

// `module.exports` 就是 require 拿到的那个对象
exports.exportsIsModuleExports = exports === module.exports;
exports.requireHasCache = typeof require.cache === "object" && require.cache !== null;
exports.requireHasResolve = typeof require.resolve === "function";
exports.requireHasMain = "main" in require;
exports.moduleHasChildren = Array.isArray(module.children);
