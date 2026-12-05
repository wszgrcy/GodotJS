#include "jsb_export_plugin.h"

#include "../bridge/jsb_node_module_hooks.h"
#include "../bridge/jsb_web_module_hooks.h"
#include "../weaver/jsb_script.h"

#include "core/io/dir_access.h"

#define JSB_EXPORTER_LOG(Severity, Format, ...) JSB_LOG_IMPL(JSExporter, Severity, Format, ##__VA_ARGS__)

namespace
{
    // 发布目录里的布局（跟 bridge/jsb_web_module_hooks.h 里那几个路径配套）
    constexpr char kWebProjectDir[] = "godotjs/res";     // 工程自己的模块
    constexpr char kWebPresetDir[] = "godotjs/preset";   // 引擎自带的运行期模块
    constexpr char kWebAdapterPath[] = "godotjs/cjs.js"; // CommonJS 外壳

    /**
     * 浏览器只认 ES 模块。CommonJS 写法的模块（引擎自带的运行期模块就是这种）由导出器套上这层外壳。
     * 这层只做格式适配：现造 `module` / `exports`，把 `require` 换成「查已经预载好的模块」，调一次。
     * 模块的路径解析、加载、缓存都不在这儿——那些全由浏览器负责。
     */
    constexpr char kWebCommonJSAdapter[] =
            "// 导出的 CommonJS 模块共用这一层外壳（由导出器生成，不要手改）。\n"
            "// 浏览器只认 ES 模块，所以 CommonJS 写法的模块套一层固定包装：文件被取到时只把工厂函数登记下来，\n"
            "// 真有人要这份模块的导出了才跑工厂。为什么要等：模块之间有依赖，先取到的那份工厂里\n"
            "// require 的可能是后取到的那份，取到的顺序不一定正好是依赖顺序。\n"
            "const factories = new Map();\n"
            "\n"
            "function run(moduleUrl) {\n"
            "\tconst entry = factories.get(moduleUrl);\n"
            "\tif (entry === undefined) {\n"
            "\t\tthrow new Error(`GodotJS: no CommonJS module at ${moduleUrl}`);\n"
            "\t}\n"
            "\tif (entry.module !== undefined) {\n"
            "\t\t// 已经跑过了；循环依赖绕回来时拿到的就是写到一半的 exports，跟 Node 一样\n"
            "\t\treturn entry.module.exports;\n"
            "\t}\n"
            "\tconst module = { exports: {} };\n"
            "\tentry.module = module;\n"
            "\tentry.factory(module, module.exports, (specifier) => globalThis.__jsbWebModules.require(specifier, moduleUrl));\n"
            "\treturn module.exports;\n"
            "}\n"
            "\n"
            "export function jsbRegisterCommonJS(moduleUrl, factory) {\n"
            "\tfactories.set(moduleUrl, { factory: factory, module: undefined });\n"
            "\t// 导出的这个标记只用来告诉引擎「这份模块的导出要现算」\n"
            "\treturn { __jsbCommonJSUrl: moduleUrl, exports: () => run(moduleUrl) };\n"
            "}\n";

    /** 引擎自带模块（`godot` / `godot-jsb`）的浏览器版本：导出对象由引擎现场造，这个文件只是转手 */
    String web_engine_module_source(const String& p_name)
    {
        // 发给浏览器的文本要用 String::utf8 包一份：Godot 的窄字符串字面量是按 Latin-1 读的，
        // 直接拼进文件里中文就花了。
        return vformat(String::utf8("// 引擎自带模块 `%s`：导出对象由引擎构造，这个文件只是把它接到浏览器的模块解析上（import map）。\n"
                       "// 有个标记告诉预载表：这份模块要交的是 default，不是整个命名空间。\n"
                       "export const __jsb_engine_module = true;\n"
                       "export default globalThis.__jsbLoadEngineModule(\"%s\");\n"),
                p_name, p_name);
    }

    /** 把一份字符串写成 JSON 里的字符串字面量（拼清单和 import map 时用） */
    String web_json_string(const String& p_value)
    {
        // 清单和 import map 里的值都是路径，可能碰到的只有引号、反斜杠与控制字符
        String out = "\"";
        for (int i = 0; i < p_value.length(); ++i)
        {
            const char32_t c = p_value[i];
            switch (c)
            {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20)
                    {
                        out += vformat("\\u%04x", (unsigned) c);
                    }
                    else
                    {
                        out += String::chr(c);
                    }
            }
        }
        out += "\"";
        return out;
    }

    /**
     * 浏览器里 `.ts` 这类的落地名字：剥完类型就是另一种扩展名。
     * 这张表只在这一处出现，清单和 import map 都按它算，两边不会写岔。
     */
    String web_module_file_name(const String& p_path)
    {
        const String extension = p_path.get_extension().to_lower();
        if (extension == "ts" || extension == "mts" || extension == "cts")
        {
            const String replacement = extension == "mts" ? "mjs" : (extension == "cts" ? "cjs" : "js");
            return p_path.get_basename() + "." + replacement;
        }
        return p_path;
    }

    /** 从发布目录里的 p_from 走到 p_to 的相对写法（外壳文件 import 用） */
    String web_relative_path(const String& p_from, const String& p_to)
    {
        // p_from 有几层目录就要往上退几步（godotjs/res/a/b/x.js 在第三层）
        const String dir = p_from.get_base_dir(); // 形如 godotjs/res/a/b
        String prefix;
        if (dir.contains("/"))
        {
            const int depth = dir.get_slice_count("/") - 1; // 减去 godotjs 本身
            for (int i = 0; i < depth; ++i)
            {
                prefix += "../";
            }
        }
        return prefix + p_to;
    }
} // namespace

HashSet<String> GodotJSExportPlugin::ignored_paths_ {
    String("res://jsconfig.json"),
    String("res://tsconfig.json"),
    String("res://package.json"),
    String("res://package-lock.json"),
};

GodotJSExportPlugin::GodotJSExportPlugin() : super()
{
    env_ = GodotJSScriptLanguage::get_singleton()->get_environment();
    jsb_check(env_);
}

PackedStringArray GodotJSExportPlugin::_get_export_features(const Ref<EditorExportPlatform>& p_export_platform, bool p_debug) const
{
    // if (FileAccess::exists("res://tsconfig.json"))
    // {
    //     return { "typescript" };
    // }
    return {};
}

void GodotJSExportPlugin::export_raw_files(const PackedStringArray &p_paths)
{
    for (const String& file_path : p_paths)
    {
        // in this situation, we do not call `load module` to avoid unexpected side effects
        // (for example, it's impossible to directly load worker scripts in main env).
        export_raw_file(file_path, false);
    }
}

void GodotJSExportPlugin::get_script_resources(const String &p_dir, Vector<String> &r_list, bool p_is_node_module)
{
    Ref<DirAccess> dir = DirAccess::open(p_dir);

    if (!dir.is_valid())
    {
        JSB_EXPORTER_LOG(Warning, "Could not open explicit script directory for traversal: %s", p_dir);
        return;
    }

    dir->list_dir_begin();
    String filename = dir->get_next();

    while (!filename.is_empty())
    {
        if (filename == "." || filename == ".." || (p_is_node_module && filename == "node_modules"))
        {
            filename = dir->get_next();
            continue;
        }

        String path = p_dir.path_join(filename);

        if (dir->current_is_dir())
        {
            get_script_resources(path, r_list, p_is_node_module);
        }
        else if (ResourceLoader::get_resource_type(path) == jsb_typename(GodotJSScript) && !get_ignored_paths().has(path))
        {
            r_list.push_back(path);
        }

        filename = dir->get_next();
    }

    dir->list_dir_end();
}

// p_path is the exported package full path (like X:/Folder1/Folder2/test.zip)
void GodotJSExportPlugin::_export_begin(const HashSet<String>& p_features, bool p_debug, const String& p_path, int p_flags)
{
    JSB_EXPORTER_LOG(Verbose, "export_begin path: %s", p_path);
    exported_paths_.clear();

    // 浏览器包要在 .pck 之外多写一份模块、一份清单、一份 import map（见头文件里那一段注释）
    web_export_ = p_features.has("web");
    if (web_export_)
    {
        web_output_dir_ = p_path.get_base_dir();
        web_package_path_ = p_path;
        web_manifest_.clear();
        web_import_map_.clear();
        web_emitted_.clear();
        web_export_begin(p_path, p_debug);
    }

    // add all explicitly included file paths in settings
    const PackedStringArray file_paths = jsb::internal::Settings::get_packaging_include_files();
    export_raw_files(file_paths);

    // add all explicitly included directory paths
    const PackedStringArray dir_paths = jsb::internal::Settings::get_packaging_include_directories();
    for (const String& dir_path : dir_paths)
    {
        Vector<String> script_paths;
        get_script_resources(dir_path, script_paths);
        export_raw_files(script_paths);
    }
}

void GodotJSExportPlugin::_export_end()
{
    if (web_export_)
    {
        web_export_end();
    }
}

bool GodotJSExportPlugin::export_raw_file(const String& p_path, bool p_remap)
{
    if (exported_paths_.has(p_path))
    {
        return true;
    }
    Error err;
    const Vector<uint8_t> content = FileAccess::get_file_as_bytes(p_path, &err);
    if (err != OK)
    {
        return false;
    }
    exported_paths_.insert(p_path);
    add_file(p_path, content, p_remap);
    JSB_EXPORTER_LOG(Verbose, "include raw: %s", p_path);
    return true;
}

bool GodotJSExportPlugin::export_module_files(const jsb::LoadedScript& p_script, bool p_remap)
{
    // 内嵌模块的源码已经在引擎二进制里（模块地址用 `preset://` 前缀，见 jsb_node_module_hooks.cpp），
    // 没有要打包的文件，也不是 res:// 下的文件，不用去读
    if (p_script.source_info.source_filepath.begins_with("preset://"))
    {
        return true;
    }
    if (!export_raw_file(p_script.source_info.source_filepath, p_remap))
    {
        JSB_EXPORTER_LOG(Error, "can't read JS source from %s", p_script.source_info.source_filepath);
        return false;
    }

    if (jsb::internal::Settings::is_packaging_with_source_map())
    {
        const String source_map_path = p_script.source_info.source_filepath + ".map";
        if (!export_raw_file(source_map_path, false))
        {
            JSB_EXPORTER_LOG(Verbose, "can't read the sourcemap from %s", source_map_path);
        }
    }

    if (!p_script.source_info.package_filepath.is_empty() && !export_raw_file(p_script.source_info.package_filepath, false))
    {
        JSB_EXPORTER_LOG(Error, "can't read the package.json from %s", p_script.source_info.package_filepath);
        return false;
    }
    return true;
}

bool GodotJSExportPlugin::export_script_dependencies(const String& p_path, bool p_remap)
{
    static constexpr char kNodeModulesPrefix[] = "res://node_modules/";

    if (p_path.is_empty() || exported_paths_.has(p_path))
    {
        return false;
    }
    if (!p_path.begins_with("res://"))
    {
        JSB_EXPORTER_LOG(Warning, "can not export external source: %s", p_path);
        return false;
    }
    if (jsb::internal::Settings::is_packaging_referenced_node_modules() && p_path.begins_with(kNodeModulesPrefix))
    {
        // Node modules may dynamically require files within themselves, and thus these modules won't end up in our
        // module's "children" array. The kRtPackagingReferencedNodeModules setting (on by default) allows us to play
        // it safe and export all JS scripts found in referenced packages. However, this won't cover the case where
        // entirely new packages are dynamically imported. kRtPackagingIncludeDirectories must be used to handle that
        // case.
        int package_path_slash_index = p_path.find_char('/', sizeof(kNodeModulesPrefix) - 1);

        if (p_path[sizeof(kNodeModulesPrefix) - 1] == '@' && package_path_slash_index >= 0)
        {
            package_path_slash_index = p_path.find_char('/', package_path_slash_index + 1);
        }

        String package_path = p_path.substr(0, package_path_slash_index);
        Vector<String> script_paths;
        get_script_resources(package_path, script_paths, true);

        const String package_json_path = jsb::internal::PathUtil::combine(package_path, "package.json");

        if (FileAccess::exists(package_json_path))
        {
            script_paths.append(package_json_path);
        }

        export_raw_files(script_paths);
        return true;
    }

    // export dependent files.
    // force module loading. ensure the module hierarchy available.
    if (jsb::LoadedScript* module; env_->load(p_path, &module) == OK)
    {
        export_module_files(*module, p_remap);

        // 依赖关系直接问 Node：跑过的模块都记着自己 require 进来的那些文件
        Vector<String> dependencies;
        if (!env_->list_required_children(p_path, dependencies))
        {
            JSB_EXPORTER_LOG(Verbose, "no dependency list for %s, it was not loaded by node", p_path);
        }
        for (const String& filename : dependencies)
        {
            if (web_export_)
            {
                web_emit_script_module(filename);
            }
            if (export_script_dependencies(filename, false))
            {
                JSB_EXPORTER_LOG(Verbose, "export dependent source: %s", filename);
            }
        }
    }
    else
    {
        JSB_EXPORTER_LOG(Warning, "failed to include module: %s", p_path);
    }
    return true;
}

void GodotJSExportPlugin::_export_file(const String& p_path, const String& p_type, const HashSet<String>& p_features)
{
    //TODO when exporting for web.impl, need to reorganize all scripts into a monolithic script (like webpack)? and preload it before everything get run.

    if (ignored_paths_.has(p_path))
    {
        skip();
        JSB_EXPORTER_LOG(Verbose, "ignored: %s", p_path);
        return;
    }

    // 脚本文件（`.ts` 连同 `.js` / `.cjs` / `.mjs`）本来就是资源，引擎会按原路径打进包。
    // 这里只负责把它们引到、但不在导出列表里的东西一并带上（`res://node_modules` 下的包就是这样）。
    const String resource_type = ResourceLoader::get_resource_type(p_path);
    if (resource_type == jsb_typename(GodotJSScript))
    {
        if (web_export_)
        {
            web_emit_script_module(p_path);
        }
        export_script_dependencies(p_path, false);
    }
    else if (web_export_ && p_path.get_extension().to_lower() == "json")
    {
        // `import cfg from "res://config/test.json"` 这种写法：数据在 .pck 里，浏览器却只能从包里的
        // 真文件取，所以 JSON 也发一份成只导出默认值的模块（见 web_emit_script_module 的 json 分支）。
        web_emit_script_module(p_path);
    }
}

String GodotJSExportPlugin::get_name() const
{
    return jsb_typename(GodotJSExportPlugin);
}

bool GodotJSExportPlugin::supports_platform(const Ref<EditorExportPlatform>& p_export_platform) const
{
    //TODO
    JSB_EXPORTER_LOG(VeryVerbose, "GodotJSExportPlugin::supports_platform( %s )", p_export_platform.is_valid() ? p_export_platform->get_name() : String("null"));
    return true;
}

// --- 浏览器的产物 -------------------------------------------------------------------
// 浏览器只认 ES 模块，而且只能从页面自己能取到的地址取（读不到 .pck，也读不到引擎二进制），
// 所以导出 web 包时除了 .pck 还要在发布目录里多写：工程自己的模块（`.ts` 已剥类型）、
// 一份清单（引擎要哪些模块、各在哪个地址）、一份 import map（浏览器解析说明符用的对照表）。
// 运行期那一边见 bridge/jsb_web_module_hooks.cpp。

bool GodotJSExportPlugin::web_write_file(const String& p_relative_path, const String& p_content)
{
    const String full_path = web_output_dir_.path_join(p_relative_path);
    if (const Error err = DirAccess::make_dir_recursive_absolute(full_path.get_base_dir()); err != OK)
    {
        JSB_EXPORTER_LOG(Error, "web export: cannot create the output directory for %s", full_path);
        return false;
    }
    Error open_error = OK;
    Ref<FileAccess> file = FileAccess::open(full_path, FileAccess::WRITE, &open_error);
    if (file.is_null())
    {
        JSB_EXPORTER_LOG(Error, "web export: cannot write %s (error %d)", full_path, open_error);
        return false;
    }
    file->store_string(p_content);
    file.unref();
    JSB_EXPORTER_LOG(Verbose, "web export: wrote %s", full_path);
    return true;
}

bool GodotJSExportPlugin::web_emit_preset_modules()
{
    bool ok = true;

    // CommonJS 外壳：所有 CommonJS 写法的模块共用这一份
    ok = web_write_file(kWebAdapterPath, String::utf8(kWebCommonJSAdapter)) && ok;

    // 运行期内嵌模块（`jsb.core`、`godot.typeloader` 这些）：源码嵌在引擎二进制里，浏览器读不到，
    // 得把同一份源码剥掉类型发出去。这几份是 CommonJS 写法，要套外壳。
    Vector<String> preset_names;
    jsb::get_embedded_runtime_module_names(preset_names);
    for (const String& name : preset_names)
    {
        String source;
        if (!jsb::read_embedded_module_source(name, source))
        {
            JSB_EXPORTER_LOG(Error, "web export: the embedded module '%s' is not in this engine build", name);
            ok = false;
            continue;
        }
        String code;
        if (!env_->strip_types(source, code))
        {
            JSB_EXPORTER_LOG(Error, "web export: cannot strip the TypeScript types from the embedded module '%s'", name);
            ok = false;
            continue;
        }
        const String out_rel = String(kWebPresetDir) + "/" + name + ".js";
        const String wrapped = vformat(String::utf8(
                        "// 引擎自带的运行期模块 `%s`（源码在 GodotJS 仓库里，构建时嵌进引擎二进制）。\n"
                        "// 浏览器读不到引擎二进制，导出器把同一份源码剥掉类型发在这儿，并按 CommonJS 写法套上外壳。\n"
                        "import { jsbRegisterCommonJS } from \"%s\";\n"
                        "export const __jsb_commonjs = jsbRegisterCommonJS(import.meta.url, function (module, exports, require) {\n%s\n});\n"
                        "export default __jsb_commonjs;\n"),
                name,
                web_relative_path(out_rel, "cjs.js"),
                code);
        ok = web_write_file(out_rel, wrapped) && ok;

        // 引擎运行期就是按这个名字要这几份模块的（见 Environment::init）
        web_manifest_.push_back(WebManifestEntry{ name, String("preset/") + name + ".js", true });
        web_import_map_[name] = out_rel;
    }

    // `godot` / `godot-jsb` 的导出对象是引擎现场造的，浏览器这边只要一个能 import 的转手文件。
    // 这两份要排在上面那批后面：转手文件一被 import 就会问引擎要导出对象，而那要求 `godot.typeloader`
    // 已经登记好。预载就是按清单的顺序依次取引擎自带那批的（见 impl/web/js/jsb_module_preload.js）。
    for (const char* const name : { "godot", "godot-jsb" })
    {
        const String out_rel = String(kWebPresetDir) + "/" + name + ".js";
        ok = web_write_file(out_rel, web_engine_module_source(name)) && ok;
        web_manifest_.push_back(WebManifestEntry{ String(name), String("preset/") + name + ".js", true });
        web_import_map_[name] = out_rel;
    }
    return ok;
}

void GodotJSExportPlugin::web_export_begin(const String& p_package_path, bool p_debug)
{
    jsb_unused(p_debug);

    // 合成入口场景（放进包里，不是发布目录里的文件）：引擎启动时先加载这份没脚本的场景，
    // 等浏览器把模块取齐了（frame 里问）再把引擎切回项目真正的入口场景，
    // 见 GodotJSScriptLanguage::init / frame。
    static const char* const kBootSceneSource =
            "[gd_scene format=3]\n"
            "\n"
            "[node name=\"GodotJSBoot\" type=\"Node\"]\n";
    const CharString boot_text = String(kBootSceneSource).utf8();
    Vector<uint8_t> boot_bytes;
    boot_bytes.resize(boot_text.length());
    for (int i = 0; i < boot_text.length(); ++i)
    {
        boot_bytes.write[i] = (uint8_t) boot_text[i];
    }
    add_file(jsb::kWebBootScenePath, boot_bytes, false);

    web_load_run_profile();

    if (!web_emit_preset_modules())
    {
        JSB_EXPORTER_LOG(Warning, "web export: some engine runtime modules were not written, the page will report what is missing");
    }
}

bool GodotJSExportPlugin::web_emit_script_module(const String& p_path)
{
    if (web_emitted_.has(p_path) || !p_path.begins_with("res://"))
    {
        return false;
    }
    const String extension = p_path.get_extension().to_lower();
    if (extension == "ts" && p_path.ends_with(".d.ts"))
    {
        return false; // 类型声明里没有运行期内容
    }
    web_emitted_.insert(p_path);

    if (p_path.begins_with("res://node_modules/"))
    {
        // node_modules 里的包多半是 CommonJS，还会动态 require 自己目录里的文件，清单列不全；
        // 浏览器构建先不支持，报出来比默默漏掉好。
        JSB_EXPORTER_LOG(Warning,
                "web export: '%s' comes from node_modules. a web build hands module resolution to the browser, "
                "which cannot read packages out of the .pck, so this module is not written out",
                p_path);
        return false;
    }
    if (!FileAccess::exists(p_path))
    {
        JSB_EXPORTER_LOG(Warning, "web export: '%s' is not there to be read", p_path);
        return false;
    }

    String code = FileAccess::get_file_as_string(p_path);
    bool is_json = extension == "json";
    if (extension == "ts" || extension == "mts" || extension == "cts")
    {
        if (!env_->strip_types(code, code))
        {
            JSB_EXPORTER_LOG(Error, "web export: cannot strip the TypeScript types from %s", p_path);
            return false;
        }
    }

    // 落地文件名：`.ts` 系一律变成对应的 JS 扩展名（浏览器只认 JavaScript）
    String out_tail = web_module_file_name(p_path.trim_prefix("res://"));
    if (is_json)
    {
        // 浏览器里 import 一份 JSON 要写 import attributes，项目里的写法没有；
        // 把 JSON 包成一份只导出默认值的模块，`import x from "res://.../a.json"` 就照原样能用。
        out_tail += ".js";
        code = "export default " + code + ";\n";
    }
    const String out_rel = String(kWebProjectDir) + "/" + out_tail;

    // 这份文件是 ES 模块还是 CommonJS？判定只有一份：Node 那套规则（扩展名 + 管这个文件的 package.json）
    bool is_commonjs = false;
    if (!is_json)
    {
        const jsb::ModuleSourceLocation located = jsb::resolve_module_source(env_.get(), p_path, p_path);
        const String format = located.format;
        is_commonjs = format.is_empty() || format.begins_with("commonjs");
    }
    if (is_commonjs)
    {
        code = vformat(String::utf8(
                        "// 这份是 CommonJS 写法的模块，导出器给它套上外壳，浏览器才能当 ES 模块加载。\n"
                        "import { jsbRegisterCommonJS } from \"%s\";\n"
                        "export const __jsb_commonjs = jsbRegisterCommonJS(import.meta.url, function (module, exports, require) {\n%s\n});\n"
                        "export default __jsb_commonjs;\n"),
                web_relative_path(out_rel, "cjs.js"),
                code);
    }
    if (!web_write_file(out_rel, code))
    {
        return false;
    }

    if (!is_json)
    {
        // 引擎报的模块名就是资源原来的路径，清单里原样写；地址是它在这个发布包里的位置
        web_manifest_.push_back(WebManifestEntry{ p_path, String("res/") + out_tail, false });
    }

    // import map：把浏览器算出来的地址换成真实文件。工工程里常见的写法有四种：同目录里不写后缀（`"./child"`）、
    // 写 `.js`、直接写 `.ts`，以及 `import "res://..."` / `import "tests/foo.js"` 这种引擎风格的写法。
    //
    // 键的写法要注意：浏览器是把说明符先算成绝对地址再去查表的，而 import map 只有长得像地址的键
    // （带 `./`、`/` 或协议头）才按地址对，剩下的一律当裸名逐字比。所以同一份文件要登记好几把钥匙：
    // `./godotjs/res/...` 那种对得上同目录里的相对写法，不带前缀的那种对得上 `res://...` 与
    // 工程根相对的那种写法。只写一种的话，另一种就会去取一个不存在的地址。
    const String source_tail = p_path.trim_prefix("res://");
    const String no_ext_tail = out_tail.get_basename(); // `child.js` → `child`，`data.json.js` → `data.json`
    const Vector<String> tails = { source_tail, out_tail, no_ext_tail };

    for (const String& tail : tails)
    {
        web_import_map_[String("./") + kWebProjectDir + "/" + tail] = out_rel;
        web_import_map_[tail] = out_rel;
        web_import_map_[String("res://") + tail] = out_rel;
    }
    return true;
}

void GodotJSExportPlugin::web_load_run_profile()
{
    // 运行期分档清单（可选）：说明工程里哪些脚本只在 Node 运行期成立。
    // 没有这份文件就照老样子：导出的脚本全都预载。
    static const char* const kRunProfilePath = "res://run-profile.json";
    if (!FileAccess::exists(kRunProfilePath))
    {
        return;
    }

    const Ref<JSON> json = memnew(JSON);
    if (json->parse(FileAccess::get_file_as_string(kRunProfilePath)) != OK)
    {
        JSB_EXPORTER_LOG(Error, "web export: %s is not valid JSON (%s at line %d), preloading every script module",
                kRunProfilePath, json->get_error_message(), json->get_error_line());
        return;
    }

    const Variant parsed = json->get_data();
    if (parsed.get_type() != Variant::DICTIONARY)
    {
        JSB_EXPORTER_LOG(Error, "web export: %s must hold one object at the top level, preloading every script module", kRunProfilePath);
        return;
    }

    const Dictionary profile = parsed;
    if (!profile.has("nodeOnlyPaths"))
    {
        return;
    }

    const Array entries = profile["nodeOnlyPaths"];
    for (int i = 0; i < entries.size(); ++i)
    {
        const Variant& entry = entries[i];
        if (entry.get_type() != Variant::DICTIONARY)
        {
            JSB_EXPORTER_LOG(Error, "web export: nodeOnlyPaths[%d] in %s is not an object", i, kRunProfilePath);
            continue;
        }
        const Dictionary item = entry;
        WebSkippedPath skipped;
        skipped.path = item.get("path", "");
        skipped.reason = item.get("reason", "");
        if (skipped.path.is_empty())
        {
            JSB_EXPORTER_LOG(Error, "web export: nodeOnlyPaths[%d] in %s has an empty 'path'", i, kRunProfilePath);
            continue;
        }
        web_skip_preload_.push_back(skipped);
        JSB_EXPORTER_LOG(Info, "web export: '%s' is Node only (%s)", skipped.path,
                skipped.reason.is_empty() ? "no reason given" : skipped.reason);
    }
}

bool GodotJSExportPlugin::web_skip_preload_matches(const String& p_spec) const
{
    for (const WebSkippedPath& skipped : web_skip_preload_)
    {
        if (p_spec.begins_with(skipped.path))
        {
            return true;
        }
    }
    return false;
}

void GodotJSExportPlugin::web_export_end()
{
    // 清单：引擎照着它让浏览器取模块。地址相对清单自己，整包搬到哪儿都不用改。
    Vector<String> entries;
    int skipped = 0;
    for (int i = 0; i < web_manifest_.size(); ++i)
    {
        const WebManifestEntry& entry = web_manifest_[i];
        // 只在 Node 跑的那批不进清单：预载就是照着清单一份一份 import，那些文件一执行就报错。
        // 文件本身已经发出去了，有人真去 import 它的时候浏览器还能取到。
        if (!entry.preset && web_skip_preload_matches(entry.spec))
        {
            ++skipped;
            continue;
        }
        entries.push_back(vformat("\t\t{ \"spec\": %s, \"url\": %s, \"preset\": %s }",
                web_json_string(entry.spec),
                web_json_string(entry.url),
                entry.preset ? "true" : "false"));
    }
    if (skipped > 0)
    {
        JSB_EXPORTER_LOG(Info, "web export: %d script module(s) are written out but kept out of the preload list (Node only)", skipped);
    }

    String manifest = "{\n\t\"modules\": [\n";
    for (int i = 0; i < entries.size(); ++i)
    {
        manifest += entries[i] + (i + 1 < entries.size() ? "," : "") + "\n";
    }
    manifest += "\t]\n}\n";

    if (!web_write_file(jsb::kWebModuleManifestPath, manifest))
    {
        JSB_EXPORTER_LOG(Error, "web export: cannot write the module manifest");
        return;
    }

    // import map 只能写在页面里（浏览器不支持从文件加载），而且要赶在引擎入口之前
    String imports;
    int index = 0;
    for (const KeyValue<String, String>& E : web_import_map_)
    {
        imports += vformat("%s: %s%s", web_json_string(E.key), web_json_string("./" + E.value),
                (++index < web_import_map_.size()) ? ", " : "");
    }
    const String import_map = String("<script type=\"importmap\">\n{\"imports\": {") + imports + "}}\n</script>\n";

    Ref<FileAccess> html_file = FileAccess::open(web_package_path_, FileAccess::READ);
    if (html_file.is_null())
    {
        JSB_EXPORTER_LOG(Error, "web export: cannot read %s to add the import map", web_package_path_);
        return;
    }
    const String html = html_file->get_as_utf8_string();
    html_file.unref();
    Error open_error = OK;
    // 引擎模板里第一个 <script src="..."> 就是引擎自己的入口，import map 必须排在它前面
    const int anchor = html.find("<script src=\"");
    if (anchor < 0)
    {
        JSB_EXPORTER_LOG(Warning, "web export: cannot find where to put the import map in %s", web_package_path_);
        return;
    }
    const String patched = html.left(anchor) + import_map + html.substr(anchor);
    Ref<FileAccess> html_out = FileAccess::open(web_package_path_, FileAccess::WRITE, &open_error);
    if (html_out.is_null())
    {
        JSB_EXPORTER_LOG(Error, "web export: cannot write back %s", web_package_path_);
        return;
    }
    html_out->store_string(patched);
    html_out.unref();
}
