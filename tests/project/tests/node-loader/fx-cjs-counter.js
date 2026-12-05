"use strict";

// 每次被执行就把全局上的计数加一：用例靠它确认「从缓存里删掉再 require 会重新执行一遍」。
globalThis.__jsbCjsCounterLoads = (globalThis.__jsbCjsCounterLoads ?? 0) + 1;

exports.loads = globalThis.__jsbCjsCounterLoads;
