// 只有这份产物，没有同名的 .ts 源文件：场景里写的是 ghost.ts。
import gd from "godot";
export default class GhostJs extends gd.Node {
	marker() { return "js-ghost"; }
}
