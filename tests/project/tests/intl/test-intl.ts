import { Node } from "godot";

// 判负靠这行 sentinel：runner 要求输出里必须出现 COMPLETED，且一旦出现 FAILED 就判失败。
const FAILURE_SENTINEL = "GODOTJS_TEST_PROJECT_FAILED";

let failed = false;

function check(label: string, ok: boolean, detail: string) {
    if (!ok) {
        failed = true;
        console.error(`${FAILURE_SENTINEL}: intl: ${label}`);
        console.error(detail);
    }
}

// 每项单独包一层：ICU 数据缺失时 Intl 会抛异常，抛在哪一项不该让后面的项跟着消失。
function attempt(label: string, fn: () => string) {
    try {
        check(label, true, "");
        return fn();
    } catch (error) {
        failed = true;
        console.error(`${FAILURE_SENTINEL}: intl: ${label} 抛异常`);
        console.error(error);
        return "<threw>";
    }
}

/**
 * 覆盖 Intl 与 Unicode 正则。
 *
 * 语言数据（ICU）已经编在 JS 运行时自带的静态库里，不再需要一个单独的数据文件。
 * 数据没到位时后果不是可捕获的报错：Intl.* 全部抛 "Internal error. Icu error."，
 * 而 Date.prototype.toLocaleDateString 会被当成内存耗尽，直接终止整个进程。
 * 所以这组用例验的是“数据真的跟着运行时一起到位了”。
 *
 * 运行时没有 Intl 时整组跳过：这些断言只对编进 ICU 的运行时有意义。
 */
export default class TestIntl extends Node {
    _ready() {
        try {
            if (typeof Intl === "undefined") {
                console.log("TestIntl ready (skipped: 这个运行时没有 Intl)");
                return;
            }

            // Unicode 属性转义用的是 ICU 编死的字符属性表，
            // 但它和下面几项同属"ICU 有没有编进 V8"这一件事，放在一起看更完整。
            check("\\p{Script=Han} 匹配汉字", /\p{Script=Han}/u.test("中"), "汉字没匹配上");
            check("\\p{Script=Han} 不匹配拉丁字母", !/\p{Script=Han}/u.test("A"), "拉丁字母竟然匹配了");

            // 按语言排序与按码点排序结果不同：码点是 "B"(0x42) < "a"(0x61)，
            // 任何语言的排序规则都是 a < B。拿到码点序就说明 ICU 数据没生效。
            const collate = attempt("Intl.Collator", () => new Intl.Collator("en").compare("B", "a").toFixed());
            check("Collator 按语言排序（a 在 B 前）", Number(collate) > 0, `compare("B","a")=${collate}`);

            const grouped = attempt("Intl.NumberFormat", () => new Intl.NumberFormat("en-US").format(1234.5));
            check("NumberFormat 有千分位", grouped === "1,234.5", `实际 ${grouped}`);

            const formatted = attempt("Intl.DateTimeFormat",
                () => new Intl.DateTimeFormat("en-US", { year: "numeric" }).format(new Date(Date.UTC(2026, 0, 2))));
            check("DateTimeFormat 能格式化年份", formatted.includes("2026"), `实际 ${formatted}`);

            const relative = attempt("Intl.RelativeTimeFormat", () => new Intl.RelativeTimeFormat("en").format(-1, "day"));
            check("RelativeTimeFormat 输出文案", relative === "1 day ago", `实际 ${relative}`);

            // 这一项是当初最先出事的：ICU 代码在、数据不在时，V8 在这里直接终止进程。
            const dateText = attempt("Date.prototype.toLocaleDateString",
                () => new Date(Date.UTC(2026, 0, 2)).toLocaleDateString("en-US"));
            check("toLocaleDateString 能格式化年份", dateText.includes("2026"), `实际 ${dateText}`);

            const numberText = attempt("Number.prototype.toLocaleString", () => (1234.5).toLocaleString("en-US"));
            check("Number.toLocaleString 有千分位", numberText === "1,234.5", `实际 ${numberText}`);
        } catch (error) {
            failed = true;
            console.error(`${FAILURE_SENTINEL}: intl`);
            console.error(error);
        }
        // 这行用来确认用例真的被加载执行了：脚本挂不上时引擎只报 ERROR，sentinel 照样打全
        console.log(`TestIntl ready (${failed ? "FAILED" : "ok"})`);
    }
}
