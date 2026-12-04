import gd from "godot";

/**
 * 脚本类夹具：验证一个 `.ts` 源文件被引擎直接当作脚本加载，并能 `new` 出引擎对象。
 *
 * 内容必须保持能被 Node 直接剥类型运行：`export default` 一个继承引擎类的类，
 * 实例方法照常可调用。配套用例见 tests/script-class/test-script-class.mjs。
 */
export default class LibProbe extends gd.Node {
    thrice(x: number): number {
        return x * 3;
    }
}
