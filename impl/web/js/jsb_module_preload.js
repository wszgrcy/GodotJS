// 引擎启动期间的模块预载（浏览器构建）。
//
// 这个文件是 emscripten 的 pre-js，会被原样放进引擎的启动函数里。它只负责把预载起来跑起来，
// 不等它跑完引擎就开始启动 —— 项目脚本要 `extends` 引擎里的类（`class X extends gd.Node`），
// 那些类是引擎的 main 跑起来之后才造出来的，所以模块只能在引擎启动的这段时间里并行取，
// 取齐了引擎才从引导场景切到项目真正的入口场景（见 weaver/jsb_script_language.cpp）。
//
// 浏览器里没有 Node 的模块系统，脚本只能由浏览器自己取：fetch 读清单，`import()` 取模块，
// 取、编译、执行、缓存全是浏览器的事，这边只留两张对照表：
// 引擎报的模块名 -> 已加载的模块，以及地址 -> 已加载的模块。
// 清单由导出器写在页面旁边（见 weaver-editor/jsb_export_plugin.cpp，
// 文件名跟 bridge/jsb_web_module_hooks.h 里的 kWebModuleManifestPath 一致）。
//
// 注意：这里不能引用引擎里的别的东西（那时候它们还没定义），只用浏览器自带的能力。
const jsbModuleBoot = {
    // 这三个数值要跟 bridge/jsb_web_module_hooks.h 里的 WebModuleBootState 对上
    StateNotStarted: 0,
    StateLoading: 1,
    StateReady: 2,
    StateFailed: 3,

    state: 0,
    manifestError: "",
    moduleErrors: [],

    bySpec: new Map(),
    byUrl: new Map(),

    // 单份模块最多给这么多时间。取不到的模块不能把游戏一直摁在引导场景上：
    // 超时就报错、继续等别的模块。本地服务通常十几毫秒，弱网 + 大文件也就几秒，
    // 这里取的是「肯定不正常」那个量级。
    perModuleTimeoutMs: 30000,

    /** 开始预载（不等结果）。引擎那边每帧用 state 问进展 */
    start: function (manifestPath) {
        if (this.state !== jsbModuleBoot.StateNotStarted) {
            return;
        }
        this.state = jsbModuleBoot.StateLoading;
        const base = (typeof document !== "undefined" && document.baseURI) ? document.baseURI : "./";
        this.loadAll(new URL(manifestPath, base).href);
    },

    loadAll: async function (manifestURL) {
        let entries;
        try {
            const response = await fetch(manifestURL);
            if (!response.ok) {
                throw new Error(`HTTP ${response.status} ${response.statusText}`);
            }
            const manifest = await response.json();
            entries = Array.isArray(manifest.modules) ? manifest.modules : [];
        } catch (err) {
            this.manifestError = `cannot read the module manifest at ${manifestURL}: ${err}`;
            this.state = jsbModuleBoot.StateFailed;
            return;
        }
        // 引擎自带那批先按清单顺序一份一份取：`godot` 那份转手文件一执行就会问引擎要导出对象，
        // 而引擎要 `godot.typeloader` 已经登记好，并行取就保证不了这个先后。
        const preset = entries.filter((entry) => entry.preset);
        for (const entry of preset) {
            await this.loadOne(entry, manifestURL);
        }
        // 剩下的是项目的脚本，互相之间没有这种硬顺序（CommonJS 部那批的导出是用到才算），并行取。
        // loadOne 自己吃掉错误，所以这里不会整批失败。
        await Promise.all(entries.filter((entry) => !entry.preset).map((entry) => this.loadOne(entry, manifestURL)));
        this.state = jsbModuleBoot.StateReady;
    },

    loadOne: async function (entry, manifestURL) {
        const url = new URL(entry.url, manifestURL).href;
        try {
            this.remember(entry.spec, url, await this.importWithTimeout(url));
        } catch (err) {
            // 一份模块取不上不该拖垮整批：引擎真用到它时再把原因报在那份脚本上
            this.moduleErrors.push(`${entry.spec} (${url}): ${err && err.message ? err.message : err}`);
        }
    },

    importWithTimeout: function (url) {
        const timeoutMs = this.perModuleTimeoutMs;
        return new Promise((resolve, reject) => {
            // 等不到的顶层 await 会让 import() 永远不结算（浏览器自己不给超时），
            // 不抦住就会把引导场景一直卡着，所以这里自己计个时。
            const timer = setTimeout(() => {
                reject(new Error(`did not finish loading within ${timeoutMs} ms`));
            }, timeoutMs);
            import(url).then(
                (loaded) => { clearTimeout(timer); resolve(loaded); },
                (err) => { clearTimeout(timer); reject(err); },
            );
        });
    },

    /** 给引擎报错用的文本：清单读不到就报清单，否则把没取上的模块列出来 */
    errorText: function () {
        if (this.manifestError !== "") {
            return this.manifestError;
        }
        return this.moduleErrors.join("\n");
    },

    errorStackPos: function (engine) {
        if (this.state !== jsbModuleBoot.StateFailed && this.moduleErrors.length === 0) {
            return 0; // 0 就是 JS 栈里那个固定的 undefined
        }
        return engine.stack.Push(this.errorText());
    },

    remember: function (spec, url, loaded) {
        this.bySpec.set(spec, loaded);
        this.byUrl.set(url, loaded);
        // `require("./sub")` 这种不写后缀的写法得能命中，所以再去掉一层后缀存一份
        this.byUrl.set(this.withoutExtension(url), loaded);
    },

    withoutExtension: function (url) {
        return url.replace(/\.(js|mjs|cjs)$/, "");
    },

    // 浏览器给 ES 模块的是一个命名空间对象，引擎那边要的是模块自己的导出，分三种：
    // - `godot` / `godot-jsb` 这类引擎自带模块：导出对象是引擎现场造的，文件里只转手了一个 default；
    // - CommonJS 写法的模块（导出器打了 `__jsb_commonjs` 标记）：导出要现算，因为工厂还没跑；
    // - 普通 ES 模块：命名空间对象本身就是导出。
    asExports: function (loaded) {
        if (loaded && typeof loaded === "object") {
            if ("__jsb_engine_module" in loaded) {
                return loaded.default;
            }
            if ("__jsb_commonjs" in loaded) {
                return loaded.__jsb_commonjs.exports();
            }
        }
        return loaded;
    },

    /** 引擎按模块名要模块时用的入口：0 表示没这张模块（0 就是 JS 栈里那个固定的 undefined） */
    moduleStackPos: function (engine, spec) {
        const found = this.bySpec.get(spec);
        if (found === undefined) {
            return 0;
        }
        return engine.stack.Push(this.asExports(found));
    },

    /** 发布目录里的 CommonJS 外壳（godotjs/cjs.js）里的 require 落到这里：只查已经取好的模块 */
    require: function (spec, referrerURL) {
        // 引擎自带那两个名字不靠文件，直接问引擎要（Node 那边也是同一条路）
        if (spec === "godot" || spec === "godot-jsb") {
            return globalThis.__jsbLoadEngineModule(spec);
        }
        let found = this.bySpec.get(spec);
        if (found === undefined && referrerURL) {
            const target = new URL(spec, referrerURL).href;
            found = this.byUrl.get(target);
            if (found === undefined) {
                found = this.byUrl.get(this.withoutExtension(target));
            }
        }
        if (found === undefined) {
            throw new Error(`GodotJS: require('${spec}') cannot be answered in this build: a web build has no Node module system, ` +
                `so only the modules listed in godotjs/modules.json exist here. Use ES module syntax instead: ` +
                `import x from "./x.js" or await import("./x.js")`);
        }
        return this.asExports(found);
    },
};

// CommonJS 外壳靠这个名字找到这张表（外壳本身由导出器生成，见 godotjs/cjs.js）
globalThis.__jsbWebModules = {
    require: (spec, referrerURL) => jsbModuleBoot.require(spec, referrerURL),
};
