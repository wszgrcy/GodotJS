import gd from "godot";
import ConfigSingleton from "./config-singleton";

export default class TestSingleton extends gd.Node {
    _ready() {
        console.log("Test singleton read", "calling config singleton");

        ConfigSingleton.singleton.logTestType();
    }
}
