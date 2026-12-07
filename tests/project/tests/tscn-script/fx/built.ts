// 源码；同名产物 built.js 也在，引擎按产物优先的顺序取那一份。
import gd from "godot";
export default class BuiltTs extends gd.Node {
	marker() { return "ts-source"; }
}
