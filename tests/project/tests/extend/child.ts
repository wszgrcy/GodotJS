import gd from "godot";

export default class Child extends gd.Node {
    _ready() {
        console.log("Child ready");
    }

    childFn() {
        return true;
    }
}
