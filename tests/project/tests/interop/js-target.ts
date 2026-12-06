import gd from "godot";
import jsb from "godot-jsb";

/**
 * 给 GDScript 用的 JS 类。
 *
 * GDScript 那边只会按引擎的规矩对它做事：Script.new() 建实例、get/set 属性、call 方法、
 * 把信号连到它的方法上。这里就是把那几件事接住，并把自己被怎么调用记下来，
 * 让 JS 用例能直接核对 GDScript 那一侧到底做没做成。
 */
export default class JsTarget extends gd.Node {
    hits: number = 0;
    lastText: string = "";

    sum(a: number, b: number): number {
        return a + b;
    }

    double(value: number): number {
        return value * 2;
    }

    onPing(text: string): string {
        this.hits += 1;
        this.lastText = text;
        return text.toUpperCase();
    }
}

// 装饰器要外部转译才能跑，这里直接调与装饰器等价的低层登记接口，
// 让 hits / lastText 成为真正的引擎脚本属性：GDScript 用 get/set 就能读写。
jsb.internal.add_script_property(JsTarget.prototype, {
    name: "hits",
    type: gd.Variant.Type.TYPE_INT,
});
jsb.internal.add_script_property(JsTarget.prototype, {
    name: "lastText",
    type: gd.Variant.Type.TYPE_STRING,
});
