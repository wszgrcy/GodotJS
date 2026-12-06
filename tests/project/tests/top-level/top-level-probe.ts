import gd from "godot";
import jsb from "godot-jsb";

/**
 * 用来数"一份脚本的顶层代码被执行了几遍"的夹具。
 *
 * 装载一份脚本连着要做两件事：把模块读进来，再照模块登记的信息重算一遍导出属性表（编辑器那种
 * 构建才会做后一件）。这两步都得用手边那份 JS 环境。哪一步自己去环境池里另要一份，那份环境就
 * 没见过这个模块，于是把顶层代码又跑一遍。顶层每跑一遍就往文件里追加一行，所以"文件里有几行"
 * 就是"顶层跑了几遍"。
 *
 * 打点写进文件而不是记在 globalThis 上：一份环境一份 globalThis，只有落到磁盘上的东西才数得到全部。
 * 读写用的是 Node 的 fs（与 shadow-probe 一样）：实测从后台线程那份环境里用引擎的 FileAccess 追加，
 * 有一遍的写入落不到文件上，数出来会少一行。
 */
const MARK_FILE = "user://top-level-marks.txt";
const fs = require("node:fs") as typeof import("node:fs");

function markTopLevelEvaluated(): void {
	// globalize_path：Node 的 fs 只认操作系统路径，不认 res:// 和 user://
	fs.appendFileSync(String(gd.ProjectSettings.globalize_path(MARK_FILE)), `${String(gd.OS.get_thread_caller_id())}\n`);
}

markTopLevelEvaluated();

export default class TopLevelProbe extends gd.Node {
	speed = 1.5;
}

// 带一个导出属性：装载这份脚本时"重算导出属性表"那一步才真的有事要做（要为这个属性造一份
// 默认对象），那一步里再去要环境的路子才会被走到。
jsb.internal.add_script_property(TopLevelProbe.prototype, {
	name: "speed",
	type: gd.Variant.Type.TYPE_FLOAT,
});
