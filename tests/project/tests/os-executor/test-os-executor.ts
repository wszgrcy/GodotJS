import gd from "godot";
import type { GArray } from "godot";

export default class TestOsExecutor extends gd.Node {
    _ready() {
        let output: GArray = gd.GArray.create([]);
        const code = gd.OS.execute("node", ["-v"], output);
        console.assert(code === 0);
        console.assert(output.proxy().toString().startsWith("v"));
        console.log(code, output.proxy());
    }
}
