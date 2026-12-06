import gd from "godot";
import { reportTestFailure } from "../test-status";
import JsTarget from "./js-target";

const GD_COUNTER_PATH = "res://tests/interop/counter.gd";
const JS_TARGET_PATH = "res://tests/interop/js-target.ts";

/**
 * GDScript 写的对象。方法名写在字符串里，tsc 查不到（生成声明只认识引擎自己的方法名），
 * 所以这里按我们真正要调的那几个方法描述一份接口，装载出来的对象转成它用。
 */
interface DynamicObject {
	call(method: string, ...args: unknown[]): unknown;
	callv(method: string, args: unknown): unknown;
	set(property: string, value: unknown): void;
	get(property: string): unknown;
	get_class(): string;
	has_signal(signal_name: string): boolean;
	connect(signal_name: string, callable: gd.Callable): void;
	free(): void;
}

/** 脚本对象：装载 .gd / .ts 拿到的就是它，关心能不能实例化、基类是谁 */
interface ScriptLike {
	can_instantiate(): boolean;
	get_instance_base_type(): string;
	/** 引擎那边方法就叫 new，写成属性形式，不然 tsc 会把 new() 当成构造签名 */
	new: () => DynamicObject | null;
}

function asDynamic(value: unknown): DynamicObject {
	return value as DynamicObject;
}

/**
 * 覆盖 GDScript 与 JS 互相调用。
 *
 * 为什么重要：GDScript 是这个项目里既有的东西，JS 与它是共存的，引擎的 JS 实现没有权利改变
 * 这门语言的语义；JS 脚本又跟 GDScript 脚本走同一个装载入口，GDScript 侧的调用形状就得照原样能用。
 * 两边各测一半：
 * - JS 装载 GDScript 脚本：装出来、实例化、调方法、读写属性、跨语言搬参数（Vector2）、
 *   用 Callable 回调 JS 的方法、把 GDScript 的信号连到 JS 的方法上；
 * - GDScript 装载 JS 脚本：装出来、Script.new() 建实例、调方法、读写脚本属性、把信号连到 JS 的方法上。
 * 用 await 异步测试，保证信号回调真的走到之后再收尾。
 */
export default class TestInterop extends gd.Node {
    private bumpedTotals: number[] = [];

    /** 给 GDScript 回调用的方法：Counter.call_back 会拿着它的 Callable 调过来 */
    doubleFromGd(value: number): number {
        return value * 2;
    }

    private onBumped(total: number): void {
        this.bumpedTotals.push(total);
    }

    async _ready() {
        this.bumpedTotals = [];
        try {
            const bridge = this.get_node_or_null("../Bridge");
            if (bridge === null) {
                throw new Error("找不到接待员节点 Bridge");
            }
            const bridgeObject = asDynamic(bridge);

            // ---- 1. JS 装载 GDScript 脚本并实例化 ----
            const counterScript = gd.ResourceLoader.load(GD_COUNTER_PATH) as unknown as ScriptLike | null;
            if (counterScript === null) {
                throw new Error(`${GD_COUNTER_PATH} 装载失败`);
            }
            this.check(
                "GDScript 脚本的基类问得出来",
                String(counterScript.get_instance_base_type()),
                "RefCounted",
            );
            this.check("GDScript 脚本说它能实例化", counterScript.can_instantiate(), true);

            const counter = counterScript.new();
            if (counter === null) {
                throw new Error("GDScript 脚本 new 不出实例");
            }

            // ---- 2. JS 调 GDScript 方法、读写 GDScript 属性 ----
            this.check("JS 调 GDScript 的 add", Number(counter.call("add", 3)), 3);
            counter.set("step", 2);
            this.check("JS 写的 step 生效", Number(counter.call("add", 3)), 9);
            this.check("JS 读 GDScript 的属性 total", Number(counter.get("total")), 9);

            // ---- 3. 跨语言的参数与返回值搬运（Vector2）----
            const echoed = counter.call("echo_vector", new gd.Vector2(1, 2)) as gd.Vector2;
            this.check("GDScript 返回的 Vector2 x", echoed.x, 2);
            this.check("GDScript 返回的 Vector2 y", echoed.y, 4);

            // ---- 4. GDScript 回调 JS 的方法（Callable 交过去）----
            const doubled = Number(counter.call("call_back", new gd.Callable(this, "doubleFromGd"), 21));
            this.check("GDScript 用 Callable 回调 JS 的方法", doubled, 42);

            // ---- 5. GDScript 的信号连到 JS 的方法上 ----
            this.check("GDScript 的实例上有 bumped 这个信号", counter.has_signal("bumped"), true);
            counter.connect("bumped", new gd.Callable(this, "onBumped"));
            counter.call("emit_bumped", 11);
            counter.call("emit_bumped", 12);
            this.check("GDScript 信号触发了 JS 方法", this.bumpedTotals.join(","), "11,12");
            // counter 是 RefCounted：它的寿命由引用计数管着，不手动 free

            // ---- 6. GDScript 装载 JS 脚本：Script.new() 建实例 ----
            this.check(
                "GDScript 说 JS 脚本能实例化",
                bridgeObject.callv("script_can_instantiate", gd.GArray.create([JS_TARGET_PATH])),
                true,
            );
            const jsInstance = bridgeObject.callv("new_from_script", gd.GArray.create([JS_TARGET_PATH]));
            if (jsInstance === null) {
                throw new Error("GDScript 用 Script.new() 建不出 JS 脚本的实例");
            }
            const jsObject = asDynamic(jsInstance);
            this.check("GDScript new 出来的 JS 实例是引擎对象", jsObject.get_class(), "Node");

            // ---- 7. GDScript 读写 JS 脚本属性、调 JS 的方法 ----
            bridgeObject.callv("write_property", gd.GArray.create([jsInstance, "hits", 4]));
            this.check(
                "GDScript 写的脚本属性读得回来",
                Number(bridgeObject.callv("read_property", gd.GArray.create([jsInstance, "hits"]))),
                4,
            );
            this.check(
                "GDScript 调 JS 的 sum",
                Number(bridgeObject.callv("call_method", gd.GArray.create([jsInstance, "sum", [2, 3]]))),
                5,
            );
            this.check("JS 这边读到 GDScript 写进来的同一个脚本属性", Number(jsObject.get("hits")), 4);

            // ---- 8. GDScript 的信号连到 JS 实例的方法上 ----
            bridgeObject.callv("connect_ping_to", gd.GArray.create([jsInstance, "onPing"]));
            bridgeObject.callv("emit_ping", gd.GArray.create(["hello"]));
            this.check(
                "信号走的是 JS 的方法，文本送到位",
                String(bridgeObject.callv("read_property", gd.GArray.create([jsInstance, "lastText"]))),
                "hello",
            );
            this.check("发一次信号只加一次 hits", Number(bridgeObject.callv("read_property", gd.GArray.create([jsInstance, "hits"]))), 5);
            jsObject.free();

            // ---- 9. JS 这边 new 同一个脚本类，跟 GDScript 建出来的是同一个类 ----
            const own = new JsTarget();
            this.check("JS 自己 new 出来的也是引擎对象", own.get_class(), "Node");
            this.check("同一个脚本类的方法行为一致", own.sum(2, 3), 5);
            own.free();
        } catch (error) {
            reportTestFailure("interop", error);
        }
    }

    private check(label: string, actual: unknown, expected: unknown): void {
        if (actual === expected) {
            console.log(`interop ok: ${label} -> ${String(actual)}`);
            return;
        }
        reportTestFailure(`interop: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
    }
}
