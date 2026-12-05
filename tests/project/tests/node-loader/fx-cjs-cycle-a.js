"use strict";

// 循环依赖的一侧：第一行就引 b，而 b 又会回过头来引这份还没写完的模块。
const b = require("./fx-cjs-cycle-b.js");

exports.name = "a";

// b 是在这份模块写完之前被引起来的，它那边的 a 还列不出名字
exports.keysOfASeenByB = b.keysOfASeenByB;
exports.nameFromB = b.name;
exports.cycleIsOneInstance = b.cycleIsOneInstance();
