import gd from "godot";

/**
 * 脚本类夹具：只走「模块被求值就登记脚本类」这条路，配套用例见
 * tests/script-class/test-script-class-import-only.mjs。
 *
 * 这份文件必须保持：没有任何场景/脚本资源去加载它，也没有别处 import 它。
 * 用例要求它是第一次被执行——这样 `new` 成得了就只能是因为模块求值完成时登记了脚本类。
 * 一旦有人把它挂进场景或者提前 load，这条回归用例就失效了。
 */
export default class LibImportOnly extends gd.Node {
    quarter(x: number): number {
        return x / 4;
    }
}
