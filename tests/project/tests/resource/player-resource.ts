import gd from "godot";
import jsb from "godot-jsb";

export default class PlayerResource extends gd.Resource {
    health = 0;
    attack = 0;

    log() {
        console.log("health:", this.health, "attack", this.attack);
    }
}

// 导出属性：装饰器要转译才能跑，这里直接调用与装饰器等价的低层登记接口。
// 登记必须发生在类被引擎绑定之前，所以写在模块顶层、类定义之后。
jsb.internal.add_script_property(PlayerResource.prototype, {
    name: "health",
    type: gd.Variant.Type.TYPE_INT,
});

jsb.internal.add_script_property(PlayerResource.prototype, {
    name: "attack",
    type: gd.Variant.Type.TYPE_INT,
});
