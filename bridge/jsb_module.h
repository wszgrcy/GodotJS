#ifndef GODOTJS_MODULE_H
#define GODOTJS_MODULE_H

#include "jsb_bridge_pch.h"

namespace jsb
{
    class Environment;

    namespace ModuleReloadResult
    {
        enum Type : uint8_t
        {
            NoSuchModule,
            NoChanges,
            Requested,
            Disabled,
        };
    }

    /**
     * 一个说明符落到哪份文件、按哪种模块格式读。
     *
     * 「说明符是哪个文件、是什么格式」由 Node 的加载钩子判（见 bridge/jsb_node_module_hooks.cpp 里的
     * `jsb.node.module.find`），这里只是把结果递给要用它的地方（脚本类登记、导出打包）。
     */
    struct ModuleSourceInfo
    {
        /**
         * 命中的文件，一律是资源路径（`res://` / `user://` 开头，内嵌模块是 `preset://`）。
         * 它同时就是模块 id：同一个文件不管从哪边引都必须是同一个 id。
         */
        String source_filepath;

        // Node 判出来的模块格式，为空表示还没判过（比如只给了模块名就来要求热重载）
        String format;

        // [optional] 管这个文件的 package.json（说明符是从包里解析出来时才有）
        String package_filepath;
    };

    /**
     * 一个模块在 Godot 这边的记录：模块 id、它在磁盘上是哪个文件、它的默认导出登记成了哪个脚本类。
     *
     * 模块实例与导出对象都存在 Node 的加载器里（`require.cache`），这里不另存一份；
     * 表里只留「Godot 自己才需要知道的事」：脚本类的归属、热重载要比对的文件新旧。
     * 同一份文件不管从哪边引，模块 id 都是它的资源路径，所以这张表不会跟 Node 的缓存对不上号。
     */
    struct LoadedScript
    {
        StringName id;

        // 源文件与格式，见 `ModuleSourceInfo`
        ModuleSourceInfo source_info;

        // 默认导出登记成的 Godot 脚本类，没登记过就是空
        ScriptClassID script_class_id;

        /// 这份模块的默认导出要不要按 Godot 脚本类去解析（工程自己的脚本算，装在 node_modules 里的包不算）
        bool is_script_module() const;

#if JSB_SUPPORT_RELOAD
        // 这三项跟「编辑器工具」没关系，只跟「磁盘上那份文件动过没有」有关：
        // 比对时间戳与摘要、把模块标成待重读，走的是 Node 的模块缓存入口（Environment::forget_module），
        // 导出的游戏进程里照样能用。以前这里还额外要求 TOOLS_ENABLED，于是模板构建（template_debug/release）
        // 里 mark_as_reloading 恒为 false：Script.reload 返回 OK 却什么都没做，新实例读到的还是旧代码。
        bool reload_requested = false;
        uint64_t time_modified = 0;
        String hash;

        jsb_force_inline bool is_reloading() const { return reload_requested; }

        // 没读到文件时间戳的（内嵌模块、外部源）没得比对，也就重载不了
        bool is_reloadable() const { return time_modified != 0 && !source_info.source_filepath.is_empty(); }

        /// 文件跟上次加载时比是不是变了；变了就把新时间戳记下来并返回 true
        bool mark_as_reloading();

        void mark_as_reloaded() { reload_requested = false; }

        /// 记下文件当前的时间戳与内容摘要，热重载下次就拿这两个值比对
        void note_source_state();
#else
        jsb_force_inline constexpr bool is_reloading() const { return false; }
        jsb_force_inline constexpr bool is_reloadable() const { return false; }
        jsb_force_inline constexpr bool mark_as_reloading() { return false; }
        jsb_force_inline constexpr void mark_as_reloaded() {}
        jsb_force_inline constexpr void note_source_state() {}
#endif
    };

}

#endif
