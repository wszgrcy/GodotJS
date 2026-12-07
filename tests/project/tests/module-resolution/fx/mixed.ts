// 一个文件里同时用三种写法：res://、从工程根起算、node: 内置模块。
const viaRes = require('res://tests/module-resolution/fx/impl.ts');
const viaRoot = require('tests/module-resolution/fx/indexed');
const path = require('node:path');
module.exports = { rel: viaRes.kind, viaRes: viaRoot.kind, sep: path.sep };
