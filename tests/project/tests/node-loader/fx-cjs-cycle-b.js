"use strict";

// 循环依赖的另一侧：引回去的那份还在执行中，拿到的是它此刻的导出对象（不是副本）。
const a = require("./fx-cjs-cycle-a.js");

// 那会儿 a 还没往自己的 exports 上写任何东西，所以名字一个都列不出来
exports.keysOfASeenByB = Object.keys(a).join(",");
exports.name = "b";

// 引回来的就是这个模块本身：再次 require 也是同一个对象
exports.cycleIsOneInstance = () => a === require("./fx-cjs-cycle-a.js");
