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
 *  脚本没绑定时 new 出来就是个没绑定的 JS 空壳（JS 方法能调，get_class() 报 Bad this）。
 *  `marker` 是夹具自带的探针方法：调它并核对返回值，确认实例真的能跑子类代码。 */
function checkInstantiable(label, Lib, marker) {
    check(`${label}：默认导出是类`, typeof Lib === "function", "默认导出不是类");
    const instance = new Lib();
    check(`${label}：new 出来的是引擎对象`, instance.get_class() === "Node", `get_class() 返回 ${instance.get_class()}`);
    check(`${label}：实例上的子类方法可用`, marker(instance), "探针方法调用结果不对");
    instance.free();
}

/** lib-probe 的探针：thrice(7) 应为 21 */
function probeMarker(instance) {
    return instance.thrice(7) === 21;
}

/** lib-import-only 的探针：quarter(9) 应为 2.25 */
function importOnlyMarker(instance) {
    return instance.quarter(9) === 2.25;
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

            checkInstantiable("静态 import", LibProbe, probeMarker);

            const mod = await import("libs/lib-probe");
            check("动态 import 与静态 import 是同一个模块", mod.default === LibProbe, "两次解析拿到的不是同一个类");
            checkInstantiable("动态 import", mod.default, probeMarker);

            // require 与 import 走同一份模块记录（模块 id 就是资源路径），交回来的必须也是那个类
            const required = require("libs/lib-probe");
            check("require 与静态 import 是同一个模块", required.default === LibProbe, "require 拿到的不是同一个类");
            checkInstantiable("require", required.default, probeMarker);

            // 回归：从没被任何脚本资源加载过的模块，只要被求值过，`new` 就该能用。
            // 旧引擎的 ES 模块解析器在依赖图求值完后逐模块登记脚本类；求值交给 Node 后
            // 这一步曾整段丢失，`await import` 后直接 `new` 报 unexpected 'new.target'，
            // 得先有一份脚本资源才能用。夹具见 libs/lib-import-only.ts（别处不许引用）。
            const fresh = await import("libs/lib-import-only");
            checkInstantiable("首次 import（没碰过脚本资源）", fresh.default, importOnlyMarker);
        } catch (error) {
            // 只报失败。完成信号由 start.ts 统一打，场景用例自己打会让套件提前算作完成。
            reportTestFailure("script-class", error);
        } finally {
            endAsyncTest();
        }
    }
}
