# config.py
import os

def can_build(env, platform):
    module_path = os.path.dirname(os.path.abspath("jsb.h"))
    module_name = os.path.basename(module_path)

    # `regex` is required for `internal/jsb_source_map_cache`.
    # Godot 4.8 起 RegEx 挪进了引擎核心（core/string/regex.h），独立 regex 模块被移除，
    # 所以只在旧版本上声明这个依赖。
    # 注意不能用 realpath：modules/GodotJS 通常是指向外部仓库的软链，
    # 解析软链后就找不到引擎根目录了。
    engine_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    if os.path.isdir(os.path.join(engine_root, "modules", "regex")):
        env.module_add_dependencies(module_name, ["regex"])
    return True

def get_opts(platform):
    from SCons.Variables import BoolVariable, EnumVariable, PathVariable

    return [
        PathVariable("jsb_node_dir", "Directory holding the prebuilt Node.js bundle the engine builds against (include/node plus <platform>.<arch>.release)", "", PathVariable.PathAccept),
    ]

def configure(env):
    pass

def get_icons_path():
    return "weaver-editor/icons"

