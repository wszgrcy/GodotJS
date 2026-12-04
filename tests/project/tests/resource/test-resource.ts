import gd from "godot";
import jsb from "godot-jsb";
import PlayerResource from "./player-resource";

export default class TestResource extends gd.Node {
    warrior!: PlayerResource;
    mage!: PlayerResource;

    _ready() {
        console.log("Warrior stats:")
        this.warrior.log();
        console.assert(this.warrior.health === 10)
        console.assert(this.warrior.attack === 3)
        console.log("Mage stats:")
        this.mage.log();
        console.assert(this.mage.health === 5)
        console.assert(this.mage.attack === 5)
    }
}

// 导出属性：装饰器要转译才能跑，这里直接调用与装饰器等价的低层登记接口。
// `class_`/`hint_string` 用来让编辑器按 PlayerResource 过滤可分配的数值资源。
for (const name of ["warrior", "mage"]) {
    jsb.internal.add_script_property(TestResource.prototype, {
        name,
        type: gd.Variant.Type.TYPE_OBJECT,
        class_: PlayerResource,
    });
}
