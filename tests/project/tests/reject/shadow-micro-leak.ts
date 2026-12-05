import gd from "godot";

// 这份脚本专门验「收尾那一帧不能省」：漏结不是顶层当场造的，而是排在微任务里，要等有人来清
// 微任务才存在；Node 也是在那一刻才把它判成没人接。这份环境用完就没人再推了，报不出来就说明
// 收尾那一帧被省掉了。

export default class ShadowMicroLeak extends gd.Node {}

Promise.resolve().then(() => {
	Promise.reject(new Error("jsbrej-shadow-micro"));
});
