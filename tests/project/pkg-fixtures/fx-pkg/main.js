"use strict";

// 包的入口：下面每一行都靠 package.json 里声明过的那条路取内容
exports.name = "fx-pkg-main";
exports.fromSubpath = require("fx-pkg/sub").value;
exports.fromData = require("fx-pkg/data").value;
exports.fromImports = require("#internal").value;
