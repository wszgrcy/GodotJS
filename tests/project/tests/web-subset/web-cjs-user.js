// 这份 CommonJS 模块去 require 同目录里的另一份 CommonJS 模块。
// 浏览器里这条 require 由外壳接到引擎的预载表上（见 impl/web/js/jsb_module_preload.js），
// 能不能拿到那份模块真正的导出，就看这条路通不通。
const cjsHelper = require("./web-cjs.js");

module.exports = {
    fromHelper: cjsHelper.tag,
    twice21: cjsHelper.twice(21),
};
