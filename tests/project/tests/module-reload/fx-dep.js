"use strict";

// 热重载检查用的依赖模块（CommonJS）。它被 fx-reloadable.js 引进来，本身不被改写，
// 用来验「忘掉一份模块」不会牵连它引进来的那些模块。
//
// 执行次数记在 globalThis 上：模块被重新执行时它自己里的变量会从头再来，只有挂在外面才数得准。
globalThis.JSB_DEP_RUNS = (globalThis.JSB_DEP_RUNS || 0) + 1;
console.log(`JSB_MODULE_RELOAD dep run=${globalThis.JSB_DEP_RUNS}`);

// 每次执行都新建一个对象，测试拿它比对前后拿到的是不是同一个模块实例
exports.stamp = { run: globalThis.JSB_DEP_RUNS };
