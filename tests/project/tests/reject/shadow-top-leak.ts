import gd from "godot";

// 这份脚本专门给 Shadow 环境（编辑器后台线程那种、没有逐帧回调的环境）用：
// 顶层就造一条没人接的拒结，然后立刻被收尾。它只能靠那份环境自己的收尾动作报出来，
// 报不出来就说明换到 Node 判定之后，没有帧循环的环境会被静默吞掉。

export default class ShadowTopLeak extends gd.Node {}

Promise.reject(new Error("jsbrej-shadow-top"));
