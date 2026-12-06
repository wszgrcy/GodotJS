#include "jsb_settings.h"

#include "jsb_internal_pch.h"
#include "jsb_macros.h"
#include "jsb_logger.h"

#define JSB_SET_RESTART(val) (val)
#define JSB_SET_IGNORE_DOCS(val) (val)
#define JSB_SET_BASIC(val) (val)
#define JSB_SET_INTERNAL(val) (val)

namespace jsb::internal
{
#ifdef TOOLS_ENABLED
    static constexpr char kEdDebuggerPort[] =     JSB_MODULE_NAME_STRING "/debugger/editor_port";
    static constexpr char kEdIgnoredClasses[] =     JSB_MODULE_NAME_STRING "/codegen/ignored_classes";
    static constexpr char kEdAutogenPath[] =     JSB_MODULE_NAME_STRING "/codegen/autogen_path";
    static constexpr char kEdAutogenSceneDTSOnSave[] =     JSB_MODULE_NAME_STRING "/codegen/autogen_scene_dts_on_save";
    static constexpr char kEdGenSceneDTS[] =     JSB_MODULE_NAME_STRING "/codegen/generate_scene_dts";
    static constexpr char kEdAutogenResourceDTSOnSave[] =     JSB_MODULE_NAME_STRING "/codegen/autogen_resource_dts_on_save";
    static constexpr char kEdGenResourceDTS[] =     JSB_MODULE_NAME_STRING "/codegen/generate_resource_dts";
    static constexpr char kEdCodegenUseProjectSettings[] =     JSB_MODULE_NAME_STRING "/codegen/use_project_settings";
#endif

    // use unnecessary first category layer (runtime and editor) to make the second layer shown as sections in project settings

    // 调试口那几个设置项共用的说明文字：运行期那一份（项目设置）与编辑器那一份（编辑器设置）语义完全一致，
    // 只是给谁用、谁能改不一样，所以措辞也只写一份，两边各自挂上去。
    static constexpr char kDebuggerPortHelp[] =
            "调试口（Chrome DevTools 协议）开在哪个端口。"
            "0 = 由引擎自己挑一个当下空闲的端口：同时开好几个引擎（编辑器开着又跑游戏、CI 上并行跑）时谁也不抢谁，"
            "实际挑到哪个端口看引擎日志里那句「node: DevTools listens on ...」，脚本里用 jsb.get_debugger_url() 读。"
            "填具体端口号（1-65535）= 就用这个端口：端口被别的进程占着时调试口不会打开，日志会写「the debugger did not start」并说出是哪个端口。"
            "-1 = 不开调试口。";

    // 编辑器那份额外补一句：那边多一条“工程里写的值优先”的规矩，排在下面 get_debugger_port() 里。
    // 为什么指的是 project.godot 而不是 override.cfg：引擎跑编辑器时故意不读 override.cfg
    // （main.cpp 调 ProjectSettings::setup 时把 p_ignore_override 传成了 true），那份通道只对游戏有用。
    static constexpr char kEdDebuggerPortHelpExtra[] =
            "这里存的是本机编辑器一直用的端口：工程的 project.godot 里同名的这一项（[GodotJS/debugger] 段的 "
            "editor_port）优先于这里，只在工程没写的时候才轮到这条（编辑器不看 override.cfg，那条通道只对游戏有用）。";

    static constexpr char kRtBridgeLoggingEnabled[] = JSB_MODULE_NAME_STRING "/runtime/bridge_logging_enabled";
    static constexpr char kRtDebuggerPort[] =     JSB_MODULE_NAME_STRING "/runtime/debugger/debugger_port";
    static constexpr char kRtDebuggerSourceMapBaseUrl[] =     JSB_MODULE_NAME_STRING "/runtime/debugger/source_map_base_url";
    static constexpr char kRtDebuggerWaitForDebugger[] =     JSB_MODULE_NAME_STRING "/runtime/debugger/wait_for_debugger";
    static constexpr char kRtSourceMapEnabled[] = JSB_MODULE_NAME_STRING "/runtime/logger/source_map_enabled";
    static constexpr char kRtAdditionalSearchPaths[] = JSB_MODULE_NAME_STRING "/runtime/core/additional_search_paths";
    static constexpr char kRtEntryScriptPath[] = JSB_MODULE_NAME_STRING "/runtime/core/entry_script_path";
    static constexpr char kRtCamelCaseBindingsEnabled[] = JSB_MODULE_NAME_STRING "/runtime/core/camel_case_bindings_enabled";

    // editor specific settings, but we need it configured as project-wise instead of global-wise
    static constexpr char kRtPackagingWithSourceMap[] = JSB_MODULE_NAME_STRING "/editor/packaging/source_map_included";
    static constexpr char kRtPackagingIncludeFiles[] = JSB_MODULE_NAME_STRING "/editor/packaging/include_files";
    static constexpr char kRtPackagingIncludeDirectories[] = JSB_MODULE_NAME_STRING "/editor/packaging/include_directories";
    static constexpr char kRtPackagingReferencedNodeModules[] = JSB_MODULE_NAME_STRING "/editor/packaging/referenced_node_modules";


#ifdef TOOLS_ENABLED
    bool init_editor_settings()
    {
        static bool inited = false;
        if (!inited)
        {
            if (!EditorSettings::get_singleton())
            {
                if (Engine::get_singleton()->is_editor_hint() || Engine::get_singleton()->is_project_manager_hint() || jsb_ext_is_cmdline_tool())
                {
                    EditorSettings::create();
                    jsb_check(EditorSettings::get_singleton());
                }
                else
                {
                    JSB_LOG(Verbose, "EditorSettings is not available when initialising %s", jsb_typename(jsb::internal::Settings));
                }
            }

            // check before read to avoid redundant warnings
            if (EditorSettings::get_singleton())
            {
                inited = true;
                _EDITOR_DEF(kEdDebuggerPort, 0, true);
                // 说明文字得单独挂一份：_EDITOR_DEF 只能给名字和默认值，设置界面里的解释靠 hint_string。
                EditorSettings::get_singleton()->add_property_hint(
                        PropertyInfo(Variant::INT, kEdDebuggerPort, PROPERTY_HINT_NONE,
                                String(kDebuggerPortHelp) + String(kEdDebuggerPortHelpExtra)));
                _EDITOR_DEF(kEdIgnoredClasses, PackedStringArray(), false);
                _EDITOR_DEF(kEdAutogenPath, "gen/godot", false);
                _EDITOR_DEF(kEdGenSceneDTS, true, false);
                _EDITOR_DEF(kEdAutogenSceneDTSOnSave, true, false);
                _EDITOR_DEF(kEdGenResourceDTS, true, false);
                _EDITOR_DEF(kEdAutogenResourceDTSOnSave, true, false);
                _EDITOR_DEF(kEdCodegenUseProjectSettings, true, false);
            }
        }
        return inited;
    }
#endif

    void init_settings()
    {
        static bool inited = false;
        if (!inited)
        {
            inited = true;
            static constexpr char filter[] = "*." JSB_JAVASCRIPT_EXT ",*." JSB_COMMONJS_EXT ",*." JSB_MODULE_EXT ",*." JSB_TYPESCRIPT_EXT;

            {
                // 默认 0 = 引擎自己挑端口：调试口只开在 127.0.0.1，固定写一个端口只会让多开的引擎互相抢端口。
                PropertyInfo DebuggerPort;
                DebuggerPort.type = Variant::INT;
                DebuggerPort.name = kRtDebuggerPort;
                DebuggerPort.hint_string = kDebuggerPortHelp;
                _GLOBAL_DEF(DebuggerPort, (int) Settings::kDebuggerPortAuto, JSB_SET_RESTART(true), JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(false), JSB_SET_INTERNAL(false));
            }
            _GLOBAL_DEF(kRtDebuggerSourceMapBaseUrl, "http://localhost:9230", JSB_SET_RESTART(false), JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(false), JSB_SET_INTERNAL(false));
            _GLOBAL_DEF(kRtDebuggerWaitForDebugger, false, JSB_SET_RESTART(false), JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));
            _GLOBAL_DEF(kRtSourceMapEnabled, true, JSB_SET_RESTART(false), JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));
            _GLOBAL_DEF(kRtAdditionalSearchPaths, PackedStringArray(), JSB_SET_RESTART(false),  JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));
            _GLOBAL_DEF(kRtCamelCaseBindingsEnabled, false, JSB_SET_RESTART(true), JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));

            {
                PropertyInfo EntryScriptPath;
                EntryScriptPath.type = Variant::STRING;
                EntryScriptPath.name = kRtEntryScriptPath;
                EntryScriptPath.hint = PROPERTY_HINT_FILE;
                EntryScriptPath.hint_string = filter;
                _GLOBAL_DEF(EntryScriptPath, String(), JSB_SET_RESTART(false), JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));
            }

            _GLOBAL_DEF(kRtPackagingWithSourceMap, true, false);

            {
                PropertyInfo PackagingIncludeFiles;
                PackagingIncludeFiles.type = Variant::ARRAY;
                PackagingIncludeFiles.name = kRtPackagingIncludeFiles;
                PackagingIncludeFiles.hint = PROPERTY_HINT_ARRAY_TYPE;
                PackagingIncludeFiles.hint_string = vformat("%s/%s:%s", Variant::STRING, PROPERTY_HINT_FILE, filter);
                _GLOBAL_DEF(PackagingIncludeFiles, Array(), false, JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));
            }

            {
                PropertyInfo PackagingIncludeDirectories;
                PackagingIncludeDirectories.type = Variant::ARRAY;
                PackagingIncludeDirectories.name = kRtPackagingIncludeDirectories;
                PackagingIncludeDirectories.hint = PROPERTY_HINT_ARRAY_TYPE;
                PackagingIncludeDirectories.hint_string = vformat("%s/%s:%s", Variant::STRING, PROPERTY_HINT_DIR, filter);
                _GLOBAL_DEF(PackagingIncludeDirectories, Array(), false, JSB_SET_IGNORE_DOCS(false), JSB_SET_BASIC(true),  JSB_SET_INTERNAL(false));
            }

            _GLOBAL_DEF(kRtPackagingReferencedNodeModules, true, false);
            _GLOBAL_DEF(kRtBridgeLoggingEnabled, false, false);
        }
    }

#ifdef TOOLS_ENABLED
    bool Settings::editor_settings_available()
    {
        return EditorSettings::get_singleton() != nullptr || Engine::get_singleton()->is_editor_hint() || Engine::get_singleton()->is_project_manager_hint() || jsb_ext_is_cmdline_tool();
    }

    PackedStringArray Settings::get_ignored_classes()
    {
        init_editor_settings();
        return EDITOR_GET(kEdIgnoredClasses);
    }

    String Settings::get_autogen_path()
    {
        init_editor_settings();
        return EDITOR_GET(kEdAutogenPath);
    }

    bool Settings::get_autogen_scene_dts_on_save()
    {
        init_editor_settings();
        return EDITOR_GET(kEdAutogenSceneDTSOnSave);
    }

    bool Settings::get_gen_scene_dts()
    {
        init_editor_settings();
        return EDITOR_GET(kEdGenSceneDTS);
    }

    bool Settings::get_autogen_resource_dts_on_save()
    {
        init_editor_settings();
        return EDITOR_GET(kEdAutogenResourceDTSOnSave);
    }

    bool Settings::get_gen_resource_dts()
    {
        init_editor_settings();
        return EDITOR_GET(kEdGenResourceDTS);
    }

    bool Settings::get_codegen_use_project_settings()
    {
        init_editor_settings();
        return EDITOR_GET(kEdCodegenUseProjectSettings);
    }
#endif

    bool Settings::is_packaging_with_source_map()
    {
        init_settings();
        return GLOBAL_GET(kRtPackagingWithSourceMap);
    }

    PackedStringArray Settings::get_packaging_include_files()
    {
        init_settings();
        // rely on auto variant convert from Array
        return (PackedStringArray) GLOBAL_GET(kRtPackagingIncludeFiles);
    }

    PackedStringArray Settings::get_packaging_include_directories()
    {
        init_settings();
        // rely on auto variant convert from Array
        return (PackedStringArray) GLOBAL_GET(kRtPackagingIncludeDirectories);
    }

    bool Settings::is_packaging_referenced_node_modules()
    {
        init_settings();
        return GLOBAL_GET(kRtPackagingReferencedNodeModules);
    }

    bool Settings::is_bridge_logging_enabled()
    {
        init_settings();
        return GLOBAL_GET(kRtBridgeLoggingEnabled);
    }

#ifdef TOOLS_ENABLED
    // 工程的 project.godot 里有没有写下这条端口设置。读不到就当没写：
    // 这条不是登记过的项目设置（登记了就有引擎默认值垫底，“工程里写没写”这份信息会被抹掉）。
    // 引擎跑编辑器时不读 override.cfg，所以这里问到的就是工程自己写下的那份。
    static bool read_editor_port_written_in_project(int32_t& r_port)
    {
        ProjectSettings* project_settings = ProjectSettings::get_singleton();
        if (project_settings == nullptr || !project_settings->has_setting(kEdDebuggerPort))
        {
            return false;
        }

        const Variant written = project_settings->get_setting_with_override(kEdDebuggerPort);
        if (written.get_type() != Variant::INT)
        {
            JSB_LOG(Warning, "%s written in the project must be a number, ignoring it", String(kEdDebuggerPort).utf8().get_data());
            return false;
        }

        r_port = (int32_t) (int) written;
        return true;
    }
#endif

    int32_t Settings::get_debugger_port()
    {
#ifdef TOOLS_ENABLED
        if (Engine::get_singleton()->is_editor_hint())
        {
            // 编辑器这份调试口的取值顺序：工程里写下的同名项 > 编辑器设置 > 默认值（0 = 引擎自己挑）。
            // 为什么这样排：编辑器设置是本机的全局配置，而测试（以及想把某个工程固定连到某个端口的团队）
            // 能写的只有工程自己的设置文件，递不进别人的编辑器设置；把工程里那份排在前面，测试不改用户配置
            // 就能指定端口，而在工程没写的时候用户自己改的编辑器设置照样生效。工程那边写的是 project.godot：
            // 引擎在编辑器档里故意不读 override.cfg（main.cpp 给 ProjectSettings::setup 传了 p_ignore_override）。
            // 两边走的仍然是同一个端口设置名与同一套取值规则（见 kDebuggerPortHelp），没长出第二套端口设置。
            int32_t project_port = 0;
            if (read_editor_port_written_in_project(project_port))
            {
                return project_port;
            }

            init_editor_settings();
            return EDITOR_GET(kEdDebuggerPort);
        }
#endif
        init_settings();
        return GLOBAL_GET(kRtDebuggerPort);
    }

    String Settings::get_debugger_source_map_base_url()
    {
        init_settings();
        return GLOBAL_GET(kRtDebuggerSourceMapBaseUrl);
    }

    bool Settings::get_wait_for_debugger()
    {
        init_settings();
        return GLOBAL_GET(kRtDebuggerWaitForDebugger);
    }

    bool Settings::get_sourcemap_enabled()
    {
        init_settings();
        return GLOBAL_GET(kRtSourceMapEnabled);
    }

    String Settings::get_project_data_dir_name()
    {
        const String project_data_dir = ProjectSettings::get_singleton()->get_project_data_dir_name();
        jsb_check(!project_data_dir.is_empty());
        return project_data_dir;
    }

    PackedStringArray Settings::get_additional_search_paths()
    {
        init_settings();
        return GLOBAL_GET(kRtAdditionalSearchPaths);
    }

    String Settings::get_entry_script_path()
    {
        init_settings();
        return GLOBAL_GET(kRtEntryScriptPath);
    }

    bool Settings::get_camel_case_bindings_enabled()
    {
        init_settings();
        return GLOBAL_GET(kRtCamelCaseBindingsEnabled);
    }

    String Settings::get_indentation()
    {
#ifdef TOOLS_ENABLED
        if (Engine::get_singleton()->is_editor_hint())
        {
            init_settings();
            // use_space_indentation
            if (!!EDITOR_GET("text_editor/behavior/indent/type"))
            {
                const int indent_size = EDITOR_GET("text_editor/behavior/indent/size");
                return String(" ").repeat(indent_size);
            }
        }
#endif
        return "\t";
    }

}
