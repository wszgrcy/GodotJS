#ifndef JSB_WEB_MODULE_HOOKS_H
#define JSB_WEB_MODULE_HOOKS_H

#include "jsb_bridge_pch.h"

namespace jsb
{
    // 导出器写到发布目录里的清单放哪儿。导出器和运行期共用这个常量，两边不会写岔。
    // 清单是一个 JSON，里面写着「引擎报的模块名 -> 浏览器要取的地址」。
    constexpr char kWebModuleManifestPath[] = "godotjs/modules.json";

    // 导出器往包里塞的那份没脚本的场景。引擎先跑它，等浏览器把模块取齐再切回项目真正的入口场景。
    // 包里没这份场景（导出器没跑）就说明这包不需要等模块，引擎照原样启动。
    constexpr char kWebBootScenePath[] = "res://.godotjs_boot.tscn";
} // namespace jsb

#if JSB_WITH_WEB

#include "core/string/ustring.h"

namespace jsb
{
    class Environment;

    /** 浏览器取模块的进展。数值要跟 impl/web/js/jsb_module_preload.js 里那三个对上。 */
    enum class WebModuleBootState
    {
        kNotStarted = 0,
        kLoading = 1,
        kReady = 2,
        kFailed = 3,
    };

    /**
     * 给全局装上 `__jsbLoadEngineModule`（不要文件的那批模块的入口）与 `require`。
     * 浏览器里没有 Node 的模块系统，这个 `require` 只负责把这件事说清楚，不去读任何模块。
     */
    void install_web_module_hooks(Environment* env);

    /**
     * 开始照着清单让浏览器取模块（不等结果，进展用 web_module_boot_poll 问）。
     * 返回 false 表示这包不需要等模块（包里没有引导场景），引擎照原样启动。
     */
    bool web_module_boot_start(Environment* env);

    /**
     * 问一次预载进展。失败时把原因写进 r_error（浏览器已经取到的模块照旧留着，
     * 一份模块取不到不该拦住整个游戏，引擎真用到它时会在那份脚本上再报一次）。
     */
    WebModuleBootState web_module_boot_poll(Environment* env, String* r_error);

    /**
     * 按引擎报的模块名（`res://...` 或引擎自带模块的名字）取浏览器已经加载好的模块。
     * 没预载过就报错返回 false —— 浏览器这边没有「现取现跑一个模块」的同步办法，
     * 模块是页面在引擎启动期间用原生 ES 模块取的（见 impl/web/js/jsb_module_preload.js）。
     */
    bool web_module_lookup(Environment* env, const String& p_specifier, v8::Local<v8::Value>& r_exports);
} // namespace jsb

#endif // JSB_WITH_WEB
#endif // JSB_WEB_MODULE_HOOKS_H
