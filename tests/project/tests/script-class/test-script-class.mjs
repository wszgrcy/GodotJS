// 脚本类夹具：`.ts` 源文件本身就是脚本，不需要任何编译产物。
//
// 这里守住三件事：引擎能按 `.ts` 建出脚本资源并解析出基类、`new` 出来的是真正的引擎对象、
// 静态 import / 动态 import / require 三条路拿到的是同一个类。
//
// 夹具是 `res://libs/lib-probe.ts`。
import gd from "godot";
import { reportTestFailure, beginAsyncTest, endAsyncTest } from "tests/test-status.js";
import LibProbe from "libs/lib-probe";

/** 脚本类源文件 */
const SOURCE = "res://libs/lib-probe.ts";

function check(label, ok, detail) {
    if (!ok) {
        throw new Error(`script-class: ${label} —— ${detail}`);
    }
}

/** new 会走 ScriptClassInfo::instantiate：它按模块路径加载那个 Script 再建真正的引擎对象，
 *  脚本没绑定时 new 出来就是个没绑定的 JS 空壳（JS 方法能调，get_class() 报 Bad this）。 */
function checkInstantiable(label, Lib) {
    check(`${label}：默认导出是类`, typeof Lib === "function", "默认导出不是类");
    const instance = new Lib();
    check(`${label}：new 出来的是引擎对象`, instance.get_class() === "Node", `get_class() 返回 ${instance.get_class()}`);
    check(`${label}：实例上的子类方法可用`, instance.thrice(7) === 21, "thrice(7) 不等于 21");
    instance.free();
}

export default class TestScriptClass extends gd.Node {
    async _ready() {
        beginAsyncTest();
        try {
            check("源文件在", gd.FileAccess.file_exists(SOURCE), `${SOURCE} 不存在`);

            const script = gd.ResourceLoader.load(SOURCE);
            check("脚本能加载", script !== null, `ResourceLoader.load(${SOURCE}) 返回 null`);
            check("脚本能实例化", script.can_instantiate() === true, `can_instantiate() 返回 ${script.can_instantiate()}`);
            check("脚本类基类解析正确", script.get_instance_base_type() === "Node",
                `get_instance_base_type() 返回 ${script.get_instance_base_type()}`);

            checkInstantiable("静态 import", LibProbe);

            const mod = await import("libs/lib-probe");
            check("动态 import 与静态 import 是同一个模块", mod.default === LibProbe, "两次解析拿到的不是同一个类");
            checkInstantiable("动态 import", mod.default);

            // require 与 import 走同一份模块记录（模块 id 就是资源路径），交回来的必须也是那个类
            const required = require("libs/lib-probe");
            check("require 与静态 import 是同一个模块", required.default === LibProbe, "require 拿到的不是同一个类");
            checkInstantiable("require", required.default);
        } catch (error) {
            // 只报失败。完成信号由 start.ts 统一打，场景用例自己打会让套件提前算作完成。
            reportTestFailure("script-class", error);
        } finally {
            endAsyncTest();
        }
    }
}
