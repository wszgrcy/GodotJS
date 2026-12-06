#ifndef GODOTJS_SETTINGS_H
#define GODOTJS_SETTINGS_H

#include <cstdint>
#include "../compat/jsb_compat.h"
#include "jsb_macros.h"

namespace jsb::internal
{
    class Settings
    {
    public:
        // 调试口设置项的三种取值：
        //   -1 (kDebuggerPortDisabled) 不打开调试口；
        //   0  (kDebuggerPortAuto)     引擎自己挑一个空闲端口，实际端口用 jsb.get_debugger_url() 查；
        //   其他数字                   就用这个端口，抢不到就明确报错（日志里会写是哪个端口、为什么）。
        static constexpr int32_t kDebuggerPortDisabled = -1;
        static constexpr int32_t kDebuggerPortAuto = 0;

        static bool is_bridge_logging_enabled();

        // 这份进程要求把调试口开在哪。返回的还是「要求值」：填 0 时真正的端口要等引擎开完才知道，
        // 那份实际生效的地址用 jsb.get_debugger_url()（JS 侧）或者日志里那句 DevTools listens on 去查。
        static int32_t get_debugger_port();
        static String get_debugger_source_map_base_url();
        static bool get_wait_for_debugger();
        static bool get_sourcemap_enabled();

        static String get_indentation();

        static String get_project_data_dir_name();

        static PackedStringArray get_additional_search_paths();

        static String get_entry_script_path();

        static bool get_camel_case_bindings_enabled();

        static bool is_packaging_with_source_map();

        static PackedStringArray get_packaging_include_files();

        static PackedStringArray get_packaging_include_directories();

        static bool is_packaging_referenced_node_modules();

#ifdef TOOLS_ENABLED
        // [EDITOR ONLY]
        static bool editor_settings_available();
        static PackedStringArray get_ignored_classes();
        static String get_autogen_path();
        static bool get_autogen_scene_dts_on_save();
        static bool get_gen_scene_dts();
        static bool get_autogen_resource_dts_on_save();
        static bool get_gen_resource_dts();
        static bool get_codegen_use_project_settings();
#endif
    };
}

#endif
