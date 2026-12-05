#ifndef GODOTJS_EXPORT_PLUGIN_H
#define GODOTJS_EXPORT_PLUGIN_H

#include "jsb_editor_pch.h"

namespace jsb
{
    class Environment;
}

// improve the pipeline of using typescripts
class GodotJSExportPlugin: public EditorExportPlugin
{
    typedef EditorExportPlugin super;
    GDCLASS(GodotJSExportPlugin, EditorExportPlugin)

public:
    GodotJSExportPlugin();
    virtual String get_name() const override;
    virtual bool supports_platform(const Ref<EditorExportPlatform>& p_export_platform) const override;

    //NOTE direct initialization is required, the copy constructor of `HashSet` is explicit since 4.7
    static const HashSet<String> get_ignored_paths() { return HashSet<String>(ignored_paths_); }

protected:
    virtual void _export_begin(const HashSet<String>& p_features, bool p_debug, const String& p_path, int p_flags) override;
    virtual void _export_file(const String& p_path, const String& p_type, const HashSet<String>& p_features) override;
    virtual void _export_end() override;

    virtual PackedStringArray _get_export_features(const Ref<EditorExportPlatform>& p_export_platform, bool p_debug) const override;

private:
    static HashSet<String> ignored_paths_;

    bool export_script_dependencies(const String& p_path, bool p_remap);
    bool export_module_files(const jsb::LoadedScript& p_script, bool p_remap);
    bool export_raw_file(const String& p_path, bool p_remap);
    void export_raw_files(const PackedStringArray& p_paths);
    void get_script_resources(const String &p_dir, Vector<String> &r_list, bool p_is_node_module = false);

    // --- 浏览器的产物 -------------------------------------------------
    // 浏览器只认 ES 模块，而且只能从页面自己能取到的地址取（读不到 .pck，也读不到引擎二进制）。
    // 所以导出一份 web 包时，除了 .pck 还要在发布目录里多写三样：
    //   脚本本身（`.ts` 先剥类型）、一份清单（引擎要哪些模块、各在哪个地址）、一份 import map。
    // 详见 bridge/jsb_web_module_hooks.h。
    bool web_export_ = false;
    String web_output_dir_;

    // 清单里的一条：引擎报的模块名、相对清单的地址，以及是不是引擎自带的那批。
    // 预载时要先把引擎自带的取上来（`godot` 那份转手文件就问引擎要东西，而引擎要 `godot.typeloader` 已就位）。
    struct WebManifestEntry
    {
        String spec;
        String url;
        bool preset = false;
    };

    Vector<WebManifestEntry> web_manifest_;
    HashMap<String, String> web_import_map_;         // {浏览器算出来的地址（相对页面）, 真实地址}
    HashSet<String> web_emitted_;                    // 已经写过的源文件

    // 只在 Node 运行期成立的模块路径（来自工程的 run-profile.json）。这些文件照发，但不写进预载清单：
    // 它们要么用 node: 内建、要么本来就设计成在浏览器里取不到，预载它们只会让启动报错。
    struct WebSkippedPath
    {
        String path;
        String reason;
    };
    Vector<WebSkippedPath> web_skip_preload_;

    bool web_skip_preload_matches(const String& p_spec) const;

    void web_export_begin(const String& p_package_path, bool p_debug);
    void web_load_run_profile();
    void web_export_end();
    bool web_emit_script_module(const String& p_path);
    bool web_emit_preset_modules();
    bool web_write_file(const String& p_relative_path, const String& p_content);
    String web_package_path_;

    HashSet<String> exported_paths_;
    std::shared_ptr<jsb::Environment> env_;
};

#endif

