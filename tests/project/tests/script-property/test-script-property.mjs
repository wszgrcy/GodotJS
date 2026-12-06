// 脚本属性登记接口（jsb.internal.add_script_property）对 details 的要求。
//
// name 必须是非空字符串，type 必须是 Variant.Type 里的整数。这两项不对的登记过去会被静默丢掉：
// 脚本那边只表现为「属性登记了，引擎却问不到」，查起来毫无线索，所以接口要当场拒绝，
// 并把是哪一份原型的登记出了问题说清楚。
//
// 这套用例用 .mjs 写：它要故意把 details 写坏（缺字段、类型不对），而这正是 .ts 的类型检查
// 不允许写的东西，换成 JS 就不用为了递坏参数去绕自己的类型。
import gd from "godot";
import jsb from "godot-jsb";
import { reportTestFailure, beginAsyncTest, endAsyncTest } from "tests/test-status.js";

/**
 * 登记的收件人：这些登记只落在这个一次性类上，它不会被装到任何对象上，
 * 登记进去的内容引擎用不到，拿来试接口的参数校验刚刚好。
 */
class RegistrationTarget extends gd.Node {}

function expect(label, actual, expected) {
    if (actual === expected) {
        console.log(`script-property ok: ${label} -> ${String(actual)}`);
        return;
    }
    reportTestFailure(`script-property: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
}

/** 跑一次登记，把异常取回来；没抛异常就返回 null */
function captureError(action) {
    try {
        action();
    } catch (error) {
        return error instanceof Error ? error : new Error(String(error));
    }
    return null;
}

/** 登记一条写坏了的属性，要求接口拒绝它，并且报错文本里点出问题在哪 */
function expectRejected(label, details, expectedInMessage) {
    const error = captureError(() => {
        jsb.internal.add_script_property(RegistrationTarget.prototype, details);
    });
    if (error === null) {
        reportTestFailure(`script-property: ${label}`, "这条登记本该被拒绝，却当正常处理了");
        return;
    }
    const message = String(error.message);
    if (!message.includes(expectedInMessage)) {
        reportTestFailure(`script-property: ${label}`, `报错文本里该带上「${expectedInMessage}」，实际是：${message}`);
        return;
    }
    console.log(`script-property ok: ${label} -> ${message}`);
}

export default class TestScriptProperty extends gd.Node {
    _ready() {
        beginAsyncTest();
        try {
            const typeOfFloat = gd.Variant.Type.TYPE_FLOAT;
            expectRejected("没写 name 的登记被拒绝", { type: typeOfFloat }, "name");
            expectRejected("name 是空串的登记被拒绝", { name: "", type: typeOfFloat }, "name");
            expectRejected("没写 type 的登记被拒绝", { name: "noType" }, "details.type");
            expectRejected("type 写成字符串的登记被拒绝", { name: "stringType", type: "3" }, "details.type");
            expectRejected("type 不在 Variant.Type 范围内的登记被拒绝", { name: "outOfRange", type: 999 }, "Variant.Type");

            // 只登记属性、类上不写初值是合法用法（值等运行时再填），这条校验不能把它一并挡下来
            const accepted = captureError(() => {
                jsb.internal.add_script_property(RegistrationTarget.prototype, {
                    name: "computedLater",
                    type: gd.Variant.Type.TYPE_BOOL,
                });
            });
            expect("按规范写 name 和 type 的登记不会被拒", String(accepted?.message ?? "ok"), "ok");
        } catch (error) {
            reportTestFailure("script-property", error);
        } finally {
            endAsyncTest();
        }
    }
}
