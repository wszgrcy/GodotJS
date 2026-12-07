// ES 模块写法（本目录的 package.json 把 .js 定成 ES 模块）：脚本类就是默认导出的那个类。
import gd from "godot";
export default class CJs extends gd.Node {
	marker() { return "js"; }
}
