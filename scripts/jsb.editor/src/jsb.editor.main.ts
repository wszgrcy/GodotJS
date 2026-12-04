// entry point (editor only)
// 内嵌模块按 CommonJS 读，只能剥类型不能转译：对外挂在 `exports` 上。
const { OS, PackedStringArray } = require("godot");

function auto_complete(pattern: string): PackedStringArray {
    let results = new PackedStringArray();
    if (typeof pattern !== "string") {
        return results;
    }

    let scope: any = null;
    let head = "";
    let index = pattern.lastIndexOf(".");
    let left = "";
    if (index >= 0) {
        left = pattern.substring(0, index + 1);
        try {
            scope = eval(pattern.substring(0, index));
        } catch (e) {
            return results;
        }
        pattern = pattern.substring(index + 1);
    } else {
        scope = globalThis;
    }

    for (let k in scope) {
        if (k.indexOf(pattern) == 0) {
            results.append(head + left + k);
        }
    }
    return results;
}

exports.auto_complete = auto_complete;
