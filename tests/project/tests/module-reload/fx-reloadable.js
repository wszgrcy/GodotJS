"use strict";

// 热重载检查用的主角模块（CommonJS）。测试会把 value 改成返回 2，并把下面 __JSB_EXTRA__
// 那一行换成一个新写的方法，检查完原样还原。
const dep = require("./fx-dep.js");

globalThis.JSB_CJS_RUNS = (globalThis.JSB_CJS_RUNS || 0) + 1;
console.log(`JSB_MODULE_RELOAD cjs run=${globalThis.JSB_CJS_RUNS}`);

exports.value = () => 1;
// __JSB_EXTRA__
exports.depStamp = dep.stamp;
