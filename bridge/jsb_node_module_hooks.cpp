#include "jsb_node_module_hooks.h"

#include "../jsb_project_preset.h"

#include "core/io/dir_access.h"
#include "core/io/file_access.h"

namespace jsb
{
    namespace
    {
        /**
         * 内嵌模块的名字表：这些说明符不查项目目录，直接取内嵌源里的同名条目（条目名就是模块名）；
         * 源码是 GodotJS 自己的运行期源文件，构建时按同样的名字嵌进二进制，名字与文件的对应关系
         * 在 SCsub 的 preset 配置里。这一段不碰 Node，所以没有 Node 环境的构建也能用（导出资源时要问）。
         */
        constexpr const char* const kEmbeddedRuntimeModules[] = {
            "godot.lib.api",
            "godot.typeloader",
            "godot.annotations",
            "jsb.core",
            "jsb.inject",
        };

#ifdef TOOLS_ENABLED
        constexpr const char* const kEmbeddedEditorModules[] = {
            "jsb.editor.main",
            "jsb.editor.codegen",
        };
#endif

        /** 这个名字在内嵌模块表里吗（源码没读，只查名字） */
        bool in_embedded_module_table(const String& p_name)
        {
            for (const char* const name : kEmbeddedRuntimeModules)
            {
                if (p_name == name)
                {
                    return true;
                }
            }
#ifdef TOOLS_ENABLED
            for (const char* const name : kEmbeddedEditorModules)
            {
                if (p_name == name)
                {
                    return true;
                }
            }
#endif
            return false;
        }

        /** 从内嵌源里读一份源码（先找运行期那份，再找编辑器那份） */
        bool read_preset_source(const String& p_name, String& r_source)
        {
            jsb::internal::PresetSource preset = GodotJSProjectPreset::get_source_rt(p_name);
#ifdef TOOLS_ENABLED
            if (!preset.is_valid())
            {
                preset = GodotJSProjectPreset::get_source_ed(p_name);
            }
#endif
            size_t len = 0;
            const char* data = preset.get_data(len);
            if (data == nullptr || len == 0 || len > (size_t) INT32_MAX)
            {
                return false;
            }
            r_source = String::utf8(data, (int) len);
            return true;
        }

        /** 名字是内嵌模块就把源码读出来 */
        bool read_embedded_module(const String& p_name, String& r_source)
        {
            return in_embedded_module_table(p_name) && read_preset_source(p_name, r_source);
        }
    } // namespace

    bool is_embedded_module_name(const String& p_name)
    {
        return in_embedded_module_table(p_name);
    }

    void get_embedded_runtime_module_names(Vector<String>& r_names)
    {
        for (const char* const name : kEmbeddedRuntimeModules)
        {
            r_names.push_back(name);
        }
    }

    bool read_embedded_module_source(const String& p_name, String& r_source)
    {
        return read_embedded_module(p_name, r_source);
    }

} // namespace jsb

#if JSB_WITH_NODE

#include "jsb_environment.h"
#include "../internal/jsb_settings.h"

namespace jsb
{
    namespace
    {
        // 说明符 → 文件位置的映射。全工程只有这一份，引擎的 require、Node 的加载钩子、动态 import
        // 都问它，三方才不会把同一个说明符算成不同文件。
        //
        // 为什么要单独一段：资源在 pck / 虚拟路径里，Node 的 `fs` 看不见，「这个说明符是哪个文件」
        // 只能由这里回答。而引擎的 require 在加载钩子之前就在使用这份映射（两份环境都是），
        // 所以这一段不能碰 node 的东西，要在钩子装好之前就能跑。
        constexpr char kModuleMapSource[] = R"JS(
(() => {
	const PROTOCOLS = ["res", "user", "preset"];

	// ---- 内嵌模块 ----
	//
	// GodotJS 自己的运行期模块（`godot.lib.api`、`jsb.inject` 这些）不来自项目目录，源码在构建时
	// 就嵌进了引擎二进制。名字能不能在这儿命中，由 C++ 那份表回答（装这段脚本之前挂在 globalThis 上），
	// 读源码用的是同一份入口。
	//
	// 这些模块一律按 CommonJS + 剥类型读：源码里用 require / exports 写，类型标注由 Node 抹掉。
	// 模块地址用 `preset://` 这个协议，是为了跟项目里的文件区分开：导出资源时它不参与打包，
	// 模块 id 也不会跟项目里的同名文件混在一起。
	const PRESET_PROTOCOL = "preset://";
	const PRESET_FORMAT = "commonjs-typescript";
	const presetSourceQuery = globalThis.__jsbPresetSource ?? null;

	/** 内嵌模块的源码；名字不是内嵌模块（或者含斜杠，内嵌模块的名字就是模块名本身）返回 null */
	function presetSource(name) {
		if (presetSourceQuery === null || typeof name !== "string" || name.indexOf("/") >= 0) {
			return null;
		}
		const source = presetSourceQuery(name);
		return typeof source === "string" ? source : null;
	}

	/** `preset://<模块名>` → 模块名；不是内嵌地址返回 null */
	function presetNameOf(spec) {
		return spec.startsWith(PRESET_PROTOCOL) ? spec.slice(PRESET_PROTOCOL.length) : null;
	}

	/** 资源路径的协议根（`res://` / `user://`）；磁盘路径就是根目录 `/` */
	function protocolRoot(spec) {
		const protocolEnd = spec.indexOf("://");
		return protocolEnd >= 0 ? spec.slice(0, protocolEnd + 3) : "/";
	}

	/** 协议前缀之后的那一段（磁盘路径就是整个路径） */
	function specTail(spec) {
		const protocolEnd = spec.indexOf("://");
		return protocolEnd >= 0 ? spec.slice(protocolEnd + 3) : spec;
	}

	/**
	 * 去掉路径里的 `.` 与 `..`，以及重复的斜杠。
	 *
	 * 资源路径里的分隔符固定是 "/"（跟 res:// 的写法一致），跟操作系统无关，
	 * 所以这里自己算，不用 node 的 path（这一段要在加载钩子装好之前就能跑）。
	 */
	function normalizePath(path) {
		const protocolEnd = path.indexOf("://");
		let head = "";
		let body = path;
		if (protocolEnd >= 0) {
			head = path.slice(0, protocolEnd + 3);
			body = path.slice(protocolEnd + 3);
		} else if (path.startsWith("/")) {
			head = "/";
			body = path.slice(1);
		}
		const kept = [];
		for (const part of body.split("/")) {
			if (part === "" || part === ".") {
				continue;
			}
			if (part === "..") {
				if (kept.length > 0 && kept[kept.length - 1] !== "..") {
					kept.pop();
				} else if (head === "") {
					kept.push("..");
				}
				continue;
			}
			kept.push(part);
		}
		return head + kept.join("/");
	}

	/** 取上一层；已经在 `res://` / `user://` 这一层就停在这层 */
	function dirnameSpec(spec) {
		const root = protocolRoot(spec);
		const cut = spec.lastIndexOf("/");
		if (cut < 0) {
			return spec;
		}
		if (cut + 1 <= root.length) {
			return root;
		}
		const head = spec.slice(0, cut);
		return head.length < root.length ? root : head;
	}

	/** 拼路径并化简（`res://a/b` + `../c` → `res://a/c`） */
	function joinSpec(base, ...parts) {
		return normalizePath([base, ...parts].filter((part) => part !== "" && part !== ".").join("/"));
	}

	function isAbsolutePath(spec) {
		return spec.startsWith("/") || spec.indexOf("://") > 0;
	}

	// 文件在不在、读一份内容，都由 C++ 递过来的两扇窗负责（见 `__jsbFileExists` / `__jsbReadTextFile`）
	function fileExists(spec) {
		// 内嵌模块不是文件，别拿 `preset://` 去问 FileAccess（FileAccess 认不出这个协议）
		if (!spec || presetNameOf(spec) !== null) {
			return false;
		}
		return globalThis.__jsbFileExists(spec) === true;
	}

	const jsonCache = new Map();
	/** 读一份 JSON；读不到或者写坏了都返回 null */
	function readJSON(path) {
		if (jsonCache.has(path)) {
			return jsonCache.get(path);
		}
		let parsed = null;
		if (fileExists(path)) {
			try {
				parsed = JSON.parse(String(globalThis.__jsbReadTextFile(path)));
			} catch {
				parsed = null;
			}
		}
		jsonCache.set(path, parsed);
		return parsed;
	}

	// ---- 说明符 → 文件 ----
	//
	// 查找规则照 Node 的 CommonJS 解析走：先按文件（原样 → 补后缀），再按目录（package.json
	// 声明的入口 → index.*）；包名一律走 node_modules（从引用方所在目录一层层往上，到协议根为止），
	// 路径形式一律相对引用方。`.ts` 与 `.js` 一样是源文件，无后缀的说明符两种都能命中。

	// 同一个名字既有 `.js` 又有 `.ts` 时以 `.js` 为准：`.js` 是现成能跑的那一份，`.ts` 还要剥类型
	const MODULE_EXTENSIONS = [".js", ".cjs", ".mjs", ".json", ".ts", ".cts", ".mts"];
	const PACKAGE_EXPORTS_CONDITIONS = ["require", "default"];

	/**
	 * 类型声明文件（`.d.ts` 这一类）里只有 `declare`，没有运行期内容，不能当模块用：
	 * 交给 Node 剥类型再执行只会得到一个语法错误，所以在判定阶段就当它不存在。
	 */
	function isTypeDeclaration(path) {
		return path.endsWith(".d.ts") || path.endsWith(".d.mts") || path.endsWith(".d.cts");
	}

	/** 去掉末尾已知的模块后缀；不是已知后缀就返回 null */
	function stripModuleExtension(path) {
		for (const extension of MODULE_EXTENSIONS) {
			if (path.endsWith(extension)) {
				return path.slice(0, path.length - extension.length);
			}
		}
		return null;
	}

	/**
	 * 一个路径指哪个文件：原样 → 补上常见后缀 → 换掉已写的后缀。
	 *
	 * 最后一步是为 TypeScript 的写法留的：`import "./foo.js"` 在 TS 工程里常常指向 `foo.ts`
	 * （以前由 tsc 在编译时改回来），现在引擎直接读 `.ts`，磁盘上并没有 `foo.js`，
	 * 不换后缀这类写法就全部找不到文件。
	 */
	function probeFile(path) {
		if (fileExists(path)) {
			if (isTypeDeclaration(path)) {
				throw new Error(`'${path}' is a type declaration file, it has no runtime content to load`);
			}
			return path;
		}
		for (const extension of MODULE_EXTENSIONS) {
			const candidate = path + extension;
			if (fileExists(candidate) && !isTypeDeclaration(candidate)) {
				return candidate;
			}
		}
		const base = stripModuleExtension(path);
		if (base !== null) {
			for (const extension of MODULE_EXTENSIONS) {
				if (extension === ".json") {
					// `./foo.js` 不会是想引 `foo.json`
					continue;
				}
				const candidate = base + extension;
				if (fileExists(candidate) && !isTypeDeclaration(candidate)) {
					return candidate;
				}
			}
		}
		return null;
	}

	/** 目录里的 `index.*` */
	function probeIndex(dir) {
		for (const extension of MODULE_EXTENSIONS) {
			const index = joinSpec(dir, "index" + extension);
			if (fileExists(index) && !isTypeDeclaration(index)) {
				return index;
			}
		}
		return null;
	}

	/** 只认包内路径（`./lib/x.js`）；协议形式的路径没有实例在用，认不出来就交给别的写法去猜 */
	function exportsTarget(value, subpath, wildcard) {
		if (typeof value === "string") {
			if (!value.startsWith("./")) {
				return null;
			}
			return wildcard ? value.replace("*", subpath) : value + subpath;
		}
		if (Array.isArray(value)) {
			for (const alternative of value) {
				const hit = exportsTarget(alternative, subpath, wildcard);
				if (hit !== null) {
					return hit;
				}
				// null 是包作者明确写了「这条路不给用」，后面的候选和 default 都不必再试
				if (alternative === null) {
					return null;
				}
			}
			return null;
		}
		if (value === null || typeof value !== "object") {
			return null;
		}
		for (const condition of PACKAGE_EXPORTS_CONDITIONS) {
			if (!(condition in value)) {
				continue;
			}
			const hit = exportsTarget(value[condition], subpath, wildcard);
			if (hit !== null || value[condition] === null) {
				return hit;
			}
		}
		return null;
	}

	/**
	 * 包声明的对外入口（package.json 的 exports，没写 exports 就按 main 算一份等价写法）。
	 * 两样都没声明返回 null，调用方退回 index.*。
	 */
	function packageExports(packageJson) {
		if (packageJson.exports !== undefined && packageJson.exports !== null) {
			const exports = packageJson.exports;
			if (typeof exports === "string" || Array.isArray(exports)) {
				// 简写：整个包就对应这一份文件
				return { ".": exports };
			}
			if (typeof exports !== "object") {
				return null;
			}
			const keys = Object.keys(exports);
			if (keys.length === 0) {
				return null;
			}
			// 更老的简写：整张表直接就是条件表（`{ "require": ..., "import": ... }`）
			return keys[0].startsWith(".") ? exports : { ".": exports };
		}
		if (typeof packageJson.main === "string" && packageJson.main !== "") {
			const main = packageJson.main.startsWith(".") ? packageJson.main : "./" + packageJson.main;
			// main 的等价 exports 写法：包根对应 main，包内子路径原样接在后面
			return { ".": main, "./": "./" };
		}
		return null;
	}

	/** 最长匹配的 exports 键（键里带 `*` 的就是包内子路径的模板） */
	function exportsKey(exports, lookup) {
		let best = null;
		for (const key of Object.keys(exports)) {
			const wildcard = key.indexOf("*");
			const prefix = wildcard >= 0 ? key.slice(0, wildcard) : key;
			if (!lookup.startsWith(prefix) || !(prefix.endsWith("/") || prefix === lookup)) {
				continue;
			}
			if (best === null || prefix.length > best.prefix.length) {
				best = { prefix, key, subpath: lookup.slice(prefix.length), wildcard: wildcard >= 0 };
			}
		}
		return best;
	}

	/** 包目录（dir）声明的入口里，包内子路径（`.` 或 `sub/x.js`）指的是哪个文件 */
	function probePackage(dir, subpath) {
		const packageJson = readJSON(joinSpec(dir, "package.json"));
		if (packageJson === null) {
			return null;
		}
		const exports = packageExports(packageJson);
		if (exports === null) {
			return null;
		}
		// exports 的键都写成 `.` / `./sub`，子路径先归成这个形状再去比
		const lookup = subpath === "." ? "." : "./" + subpath.replace(/^\.?\//, "");
		const match = exportsKey(exports, lookup);
		if (match === null) {
			return null;
		}
		const relative = exportsTarget(exports[match.key], match.subpath, match.wildcard);
		return relative === null ? null : probeFile(joinSpec(dir, relative));
	}

	/** 目录形式：package.json 声明的入口，再 `index.*` */
	function probeDirectory(path) {
		return probePackage(path, ".") ?? probeIndex(path);
	}

	/** 一个路径指的是哪个文件：先按文件（原样、补后缀），再按目录 */
	function probePath(path) {
		return probeFile(path) ?? probeDirectory(path);
	}

	/** 包名形式的说明符拆成包目录（`@scope/pkg` 或 `pkg`）和包内子路径 */
	function splitPackage(specifier) {
		const parts = specifier.split("/");
		const scoped = parts[0].startsWith("@") && parts.length > 1;
		const packageSegments = scoped ? 2 : 1;
		return { packagePath: parts.slice(0, packageSegments).join("/"), subpath: parts.slice(packageSegments).join("/") || "." };
	}

	/** 包目录（dir）那份 package.json 有没有用 exports 圈定对外可见的文件 */
	function packageDeclaresExports(dir) {
		const packageJson = readJSON(joinSpec(dir, "package.json"));
		return packageJson !== null && packageJson.exports !== undefined && packageJson.exports !== null;
	}

	/** 在一个 node_modules 或搜索路径里找裸说明符 */
	function probeInRoot(root, specifier) {
		const { packagePath, subpath } = splitPackage(specifier);
		const target = joinSpec(root, packagePath);
		if (subpath !== ".") {
			const hit = probePackage(target, subpath);
			if (hit !== null) {
				return hit;
			}
			if (packageDeclaresExports(target)) {
				// 包用 exports 圈定了外面能引哪几份文件，没列出来的就是引不到（Node 也是这么判的）
				const error = new Error(`Package subpath './${subpath}' is not defined by "exports" in ${joinSpec(target, "package.json")}`);
				error.code = "ERR_PACKAGE_PATH_NOT_EXPORTED";
				throw error;
			}
			return probePath(joinSpec(target, subpath));
		}
		// 搜索路径底下也可能直接放着一个文件（`tests/test-status.js` 这类），不只有包
		return probeDirectory(target) ?? probeFile(target);
	}

	/**
	 * 包内部别名（`#internal` 这种写法）：从引用方往上找最近一份写了 `imports` 的 package.json，
	 * 按那张表指到包内的文件。
	 *
	 * Node 自己认得这种写法，但它看不到资源包里的文件（res:// 下的 package.json 它读不到），
	 * 这一步得我们先做掉。
	 */
	function probeImportsAlias(parentSpec, specifier) {
		const root = protocolRoot(parentSpec);
		for (let dir = dirnameSpec(parentSpec); ; dir = dirnameSpec(dir)) {
			const packageJson = readJSON(joinSpec(dir, "package.json"));
			if (packageJson !== null && packageJson.imports !== undefined && packageJson.imports !== null) {
				const imports = packageJson.imports;
				if (typeof imports !== "object") {
					return null;
				}
				const match = exportsKey(imports, specifier);
				if (match === null) {
					return null;
				}
				const relative = exportsTarget(imports[match.key], match.subpath, match.wildcard);
				return relative === null ? null : probeFile(joinSpec(dir, relative));
			}
			if (dir === root || dirnameSpec(dir) === dir) {
				return null;
			}
		}
	}

	/** 引用方往上到协议根的 node_modules 链（跟 Node 同一条规则） */
	function nodeModulesChain(parentSpec) {
		const chain = [];
		const root = protocolRoot(parentSpec);
		for (let dir = dirnameSpec(parentSpec); ; dir = dirnameSpec(dir)) {
			chain.push(joinSpec(dir, "node_modules"));
			if (dir === root || dirnameSpec(dir) === dir) {
				break;
			}
		}
		return chain;
	}

	// 引擎的模块搜索路径（工程根、res://node_modules 以及项目设置里额外加的）：
	// 只有 C++ 那边知道全貌，装这段脚本之前挂在 globalThis 上。
	const SEARCH_ROOTS = globalThis.__jsbModuleSearchPaths ?? [];

	/**
	 * 从引擎的搜索路径起算的裸说明符，比如 `"libs/lib-probe"`、`"tests/test-status.js"`、
	 * `"papaparse"`（装在 `res://node_modules` 下时）。
	 *
	 * 顺序跟搜索路径的次序一致。
	 */
	function probeSearchRoots(parentSpec, specifier) {
		const parentRoot = protocolRoot(parentSpec);
		const roots = SEARCH_ROOTS.slice();
		if (!roots.includes(parentRoot)) {
			// 引用方用的协议不在搜索路径里（user:// 这类），补上它自己那份
			roots.push(parentRoot);
		}
		for (const searchRoot of roots) {
			if (protocolRoot(searchRoot) !== parentRoot) {
				continue;
			}
			const hit = probeInRoot(searchRoot, specifier);
			if (hit !== null) {
				return hit;
			}
		}
		return null;
	}

	/** 裸说明符（papaparse、@scope/pkg/sub、libs/lib-probe） */
	function probeBare(parentSpec, specifier) {
		// 内嵌模块先排：这几个名字是引擎运行期自己在用的，不能被项目里的同名包或者同名文件顶掉
		if (presetSource(specifier) !== null) {
			return PRESET_PROTOCOL + specifier;
		}
		for (const modules of nodeModulesChain(parentSpec)) {
			const hit = probeInRoot(modules, specifier);
			if (hit !== null) {
				return hit;
			}
		}
		return probeSearchRoots(parentSpec, specifier);
	}

	/**
	 * 把说明符找成一个真实存在的文件（资源路径或者磁盘绝对路径），找不到返回 null。
	 */
	function findTarget(parentSpec, specifier) {
		// Node 把上一次解析出来的地址再递回来（补后缀、依赖图里的二次解析）
		const asSpec = moduleApi.urlToSpec === null ? null : moduleApi.urlToSpec(specifier);
		if (asSpec !== null) {
			return probePath(asSpec);
		}
		// 写明了 res:// / user:// 的说明符就是绝对资源路径
		if (specProtocol(specifier) !== null) {
			return probePath(specifier);
		}
		if (isAbsolutePath(specifier)) {
			return probePath(specifier);
		}
		if (specifier.startsWith("./") || specifier.startsWith("../")) {
			return probePath(joinSpec(dirnameSpec(parentSpec), specifier));
		}
		// `#` 开头是包内部别名，只能由包自己的 package.json 解释
		if (specifier.startsWith("#")) {
			return probeImportsAlias(parentSpec, specifier);
		}
		return probeBare(parentSpec, specifier);
	}

	function specProtocol(specifier) {
		const end = specifier.indexOf("://");
		if (end <= 0) {
			return null;
		}
		const protocol = specifier.slice(0, end);
		return PROTOCOLS.includes(protocol) ? protocol : null;
	}

	// ---- 模块格式 ----
	//
	// 源码交给谁读都得先把格式说明白（Node 的加载钩子漏了格式会直接报 ERR_UNKNOWN_MODULE_FORMAT）。
	// 扩展名能定下来就按扩展名；`.js` 这类两种格式都可能的，看包自带的 package.json 怎么说。
	// 类型剥离只剥不转译，所以 enum / namespace 这类要转译的写法会由 Node 直接报错，这里不兜。
	const FORMATS = {
		".ts": "module-typescript",
		".mts": "module-typescript",
		".cts": "commonjs-typescript",
		".mjs": "module",
		".cjs": "commonjs",
		".json": "json",
	};

	/**
	 * 管这个文件的 package.json（文件所在目录往上第一份），没有返回 null。
	 *
	 * 走到 `res://` / `user://` 这一层就停：协议根目录那份 package.json 说的是仓库自己的模块格式，
	 * 不是这些资源的（Node 换算路径时同样走不出这套文件系统的根）。
	 * 这一条只能自己判：package.json 在 pck 里，Node 读 package.json 用的是它自己的文件系统。
	 */
	function packageJsonOf(filePath) {
		const rootEnd = filePath.indexOf("://") + 3;
		for (let dir = dirnameSpec(filePath); dir.length > rootEnd; dir = dirnameSpec(dir)) {
			const path = joinSpec(dir, "package.json");
			if (fileExists(path)) {
				return path;
			}
		}
		return null;
	}

	/**
	 * 这个文件按哪种格式读：扩展名 → 包声明的 type → 兜底 commonjs。
	 * 类型声明文件不是模块，返 null。
	 */
	function formatOf(spec, packageJsonPath) {
		if (presetNameOf(spec) !== null) {
			return PRESET_FORMAT;
		}
		if (isTypeDeclaration(spec)) {
			return null;
		}
		const dot = spec.lastIndexOf(".");
		const format = dot > 0 ? FORMATS[spec.slice(dot)] : undefined;
		if (format !== undefined) {
			return format;
		}
		if (dot <= 0 || spec.endsWith(".js")) {
			const packageJson = packageJsonPath === null ? null : readJSON(packageJsonPath);
			return packageJson !== null && packageJson.type === "module" ? "module" : "commonjs";
		}
		return "commonjs";
	}

	function isESModuleFormat(format) {
		return format === "module" || format === "module-typescript";
	}

	// 引擎自带的模块：不靠文件，走引擎的 require。
	// `godot` / `godot-jsb` 这类名字固定的、以及运行时才登记的内置脚本包（`godot.annotations`），
	// 都由 C++ 那份模块表回答（装这段脚本之前挂在 globalThis 上）。
	const engineModuleNameQuery = globalThis.__jsbIsEngineModule ?? null;
	const engineNamedExportsQuery = globalThis.__jsbModuleHasNamedExports ?? null;

	function isEngineModule(specifier) {
		if (specifier.startsWith("node:")) {
			return true;
		}
		return engineModuleNameQuery !== null && engineModuleNameQuery(specifier) === true;
	}

	/**
	 * 这个引擎模块能不能具名引入。`godot` / `godot-jsb` 的导出对象是引擎现场构造的
	 * （`godot` 还是按需生成的 Proxy），列不出名字，摊不出稳定的名字表，所以只给默认导出。
	 * node 的内置模块走 require 就能拿到全部导出，算能具名。
	 */
	function isNamedEngineModule(specifier) {
		if (engineNamedExportsQuery !== null && engineNamedExportsQuery(specifier) === true) {
			return true;
		}
		// node 内置模块的名字表只有加载钩子那侧拿得到（这段脚本比钩子先装），
		// 钩子没装时 `isNodeBuiltin` 还是 null，那时候也不会有 ES 模块来问
		return moduleApi.isNodeBuiltin !== null && moduleApi.isNodeBuiltin(specifier) === true;
	}

	/**
	 * 说明符 → 文件位置、模块格式，以及管这个文件的 package.json；没找到返回 null。
	 */
	function findEntry(parentSpec, specifier) {
		if (isEngineModule(specifier)) {
			return null;
		}
		const target = findTarget(parentSpec, specifier);
		if (target === null) {
			return null;
		}
		const packageJson = packageJsonOf(target);
		return { specifier: target, format: formatOf(target, packageJson), package: packageJson };
	}

	const moduleApi = {
		/**
		 * @param specifier 说明符（相对说明符可以由调用方先拼成绝对资源路径）
		 * @param referrer  引用方的资源路径；加载钩子那边可能递进来 file:// 地址，靠 urlToSpec 换算
		 * @returns 命中的文件、格式、管它的 package.json；没命中返回 null
		 */
		find(specifier, referrer) {
			return findEntry(referrer, specifier);
		},
		/** 这个文件按哪种格式读；文件不存在或者不是模块时返回 null */
		format(spec) {
			if (presetNameOf(spec) !== null) {
				return presetSource(presetNameOf(spec)) === null ? null : PRESET_FORMAT;
			}
			if (!fileExists(spec)) {
				return null;
			}
			return formatOf(spec, packageJsonOf(spec));
		},
		/** 内嵌模块的源码；不是内嵌模块返回 null */
		presetSource,
		isESModule(format) {
			return isESModuleFormat(format);
		},
		isEngineModule,
		isNamedEngineModule,
		isTypeDeclaration,
		/** node 内置模块（fs、path…）的名字判定，由加载钩子那侧装上来；没装时是 null */
		isNodeBuiltin: null,
		// 地址换算要用的东西只有加载钩子那段有（要 node:url），装好之前先当没有
		urlToSpec: null,
		specProtocol,
		specTail,
	};

	(globalThis.jsb ??= {}).node ??= {};
	globalThis.jsb.node.module = moduleApi;

	return moduleApi;
})();
)JS";

        // Node 的模块加载钩子。把 res:// / user:// 的文件接到 Node 的加载器上：路径换算、取源码由这里
        // 供，模块格式在解析时一并说明，循环依赖、类型剥离等等全部由 Node 自己处理。
        //
        // 取源码用 FileAccess 而不是 Node 自己的文件系统：导出后的资源打进 pck 包，Node 看不见。
        // 但路径换算仍然用磁盘路径的形态（见下面的 protocolRoots），因为 Node 只会拿 file:// 地址
        // 去拼相对路径、找 node_modules，换成别的协议名它在半路就会把地址算错。
        constexpr char kLoaderHooksSource[] = R"JS(
(() => {
	const nodeModule = process.getBuiltinModule("node:module");
	const urlModule = process.getBuiltinModule("node:url");
	const nativePath = process.getBuiltinModule("node:path");
	const moduleMap = globalThis.jsb.node.module;
	const { specProtocol, specTail, isEngineModule, isTypeDeclaration } = moduleMap;

	if (typeof nodeModule.registerHooks !== "function") {
		throw new Error("this Node build does not provide module.registerHooks()");
	}

	// 剥类型这件事只有 Node 自己能干。导出发浏览器的包的时候要用它把 `.ts` 变成浏览器能跑的 `.js`，
	// 所以在这里把它挂到全局（读它的那一边见 Environment::strip_types）。
	globalThis.__jsbStripTypes = typeof nodeModule.stripTypeScriptTypes === "function"
		? (source) => nodeModule.stripTypeScriptTypes(source, { mode: "strip" })
		: null;

	const PROTOCOLS = ["res", "user", "preset"];
	const PRESET_PROTOCOL = "preset://";

	/** `preset://<模块名>` → 模块名；不是内嵌地址返回 null */
	function presetNameOf(spec) {
		return spec.startsWith(PRESET_PROTOCOL) ? spec.slice(PRESET_PROTOCOL.length) : null;
	}
	// GodotJS 自带的引擎模块（`godot`、`godot-jsb`）：Node 的加载器不认识这两个名字，
	// 由下面那个 `godotjs:engine/` 地址转给 C++ 的取用入口（见 Environment::load_engine_module）。
	const ENGINE_MODULE_PREFIX = "godotjs:engine/";

	// 文件在不在、读一份内容，都由 C++ 递过来的两扇窗负责（见 `__jsbFileExists` / `__jsbReadTextFile`）
	function fileExists(spec) {
		return spec ? globalThis.__jsbFileExists(spec) === true : false;
	}

	// ---- res:// 与 file:// 地址的换算 ----
	//
	// Node 只会对 file:// 地址做目录拼接（相对说明符、node_modules 的查找都靠它），换成
	// `godot:res://...` 这种自定义协议，它中途就会把地址当成相对路径拼到工作目录上去。
	// 所以这里把每个协议挂在一个固定的假根目录下。这些目录磁盘上并不存在（导出后的资源在 pck 里），
	// 它们只是给 Node 拼路径用的记号，取内容一律走 FileAccess。
	const VFS_ROOT = nativePath.resolve("/__jsb_vfs__");
	let roots = null;
	function protocolRoots() {
		if (roots === null) {
			roots = PROTOCOLS.map((protocol) => ({ protocol, root: nativePath.join(VFS_ROOT, protocol) }));
		}
		return roots;
	}

	function specToUrl(spec) {
		const protocol = specProtocol(spec);
		if (protocol === null) {
			return null;
		}
		const root = protocolRoots().find((entry) => entry.protocol === protocol).root;
		const parts = specTail(spec).split("/").filter((part) => part !== "" && part !== ".");
		return urlModule.pathToFileURL(nativePath.normalize(nativePath.join(root, ...parts))).href;
	}

	/**
	 * 命中的文件是哪个地址：资源路径走上面那个假根目录，磁盘上的绝对路径直接用它自己的地址。
	 *
	 * 引用方自己就在磁盘上时（脚本的调试名就是磁盘路径，从源码目录跑项目时那些文件也真在磁盘上），
	 * 映射表回回来的就是磁盘路径，那种文件 Node 自己读得到。
	 */
	function pathToURL(spec) {
		if (typeof spec !== "string" || spec.includes("://") || !nativePath.isAbsolute(spec)) {
			return null;
		}
		return urlModule.pathToFileURL(spec).href;
	}

	/**
	 * 把一个地址换回资源路径。Node 递过来的地址有两种形状：`file://` 地址，以及
	 * CommonJS 模块的 `filename`（就是上面那个假根目录下的本地路径），两种都要认。
	 * 不属于任何资源协议时返回 null。
	 */
	function urlToSpec(url) {
		if (typeof url !== "string") {
			return null;
		}
		let local = url;
		if (url.startsWith("file:")) {
			try {
				local = urlModule.fileURLToPath(url);
			} catch {
				return null;
			}
		} else if (!url.startsWith(VFS_ROOT)) {
			return null;
		}
		for (const entry of protocolRoots()) {
			if (local.length > entry.root.length && local.startsWith(entry.root + nativePath.sep)) {
				return entry.protocol + "://" + local.slice(entry.root.length + 1).split(nativePath.sep).join("/");
			}
		}
		return null;
	}

	// 映射表那边碰到 file:// 形态的说明符/引用方时要靠这个换算，补给它
	moduleMap.urlToSpec = urlToSpec;

	// node 内置模块的名字表（fs、path…）也只有这里拿得到，同样补给映射表：
	// 这些模块的导出是普通对象，从 ES 模块里具名引入要走得通。
	// `builtinModules` 里存的名字不带 `node:` 前缀，比对之前先把前缀去掉。
	function isNodeBuiltinName(specifier) {
		return nodeModule.builtinModules.includes(
				specifier.startsWith("node:") ? specifier.slice("node:".length) : specifier);
	}
	moduleMap.isNodeBuiltin = isNodeBuiltinName;

	// ---- 从 ES 模块里 import CommonJS / JSON ----
	//
	// 这两种目标都生成一个一次性的转发模块，原因是 Node 认具名导出靠的是静态分析：
	// CommonJS 那份源码它要从磁盘读，JSON 它又当不出具名导出，而我们的文件在 pck / 虚拟路径里，
	// Node 读不到（报出来就是“does not provide an export named ...”）。这里先把目标执行一遍，
	// 再把它的属性逐个写成 export（ESM 的导出名可以是字符串，属性名不是合法标识符也能导出去）。
	// 目标本身仍旧由 Node 的 require 执行，跟别处 require 它时是同一份。
	const BRIDGE_SUFFIX = "?jsb-bridge";

	function bridgeSource(spec) {
		const loaded = globalThis.jsb.node.require(spec);
		const lines = [
			`const __jsb_target = globalThis.jsb.node.require(${JSON.stringify(spec)});`,
			"export default __jsb_target;",
		];
		const names = loaded === null || typeof loaded !== "object" ? [] : Object.keys(loaded);
		names.forEach((name, index) => {
			// default 这个名字已经给整个 exports 了，不能再导一份
			if (name === "default") {
				return;
			}
			const local = `__jsb_named_${index}`;
			lines.push(`const ${local} = __jsb_target[${JSON.stringify(name)}];`);
			// 导出名一律加引号：属性名可能是 "0" 这种不是标识符的东西，写成 `as 0` 就是语法错误
			lines.push(`export { ${local} as ${JSON.stringify(name)} };`);
		});
		return lines.join("\n");
	}

	// 要执行一个模块的地方全从 `jsb.node.require` 走，它背后就是 Node 的 require：
	// 模块外壳、require.cache、循环依赖、类型剥离都由 Node 负责。
	//
	// createRequire 要 Node 的内置模块都就位了才建得出来，钩子安装那一步还没到那个时机，
	// 所以留到真要加载时再建。基准地址用一份不存在的项目文件：递进来的说明符一律是绝对资源路径
	// （res:// / user:// / preset://）或者内置模块名，基准只是给 Node 一个引用方地址。
	let nodeRequire = null;
	function nodeRequireOf() {
		if (nodeRequire === null) {
			nodeRequire = nodeModule.createRequire(specToUrl("res://__node_esm_entry__.js"));
		}
		return nodeRequire;
	}

	function requireSpec(spec) {
		return nodeRequireOf()(spec);
	}

	/**
	 * require 给 C++ 用的入口：把异常装在箱子里带回去，C++ 那侧才能原样挂回 isolate。
	 * 带顶层 await 的模块由 Node 自己说“require 不了”，报出来的就是它那句。
	 */
	function tryRequire(spec) {
		const box = {};
		try {
			box.ok = true;
			box.value = requireSpec(spec);
		} catch (error) {
			box.ok = false;
			box.error = String((error && error.message) || error);
			box.error_value = error;
		}
		return box;
	}

	/**
	 * 让 Node 把这份模块忘掉，下一次 require 重新读文件、重新执行（编辑器里改了脚本之后热重载用）。
	 *
	 * 只能清 CommonJS 的缓存：Node 没给 ES 模块的模块图留清除入口，那类模块只能等下次启动。
	 */
	function forget(spec) {
		const r = nodeRequireOf();
		let filename;
		try {
			filename = r.resolve(spec);
		} catch {
			return false;
		}
		if (!(filename in r.cache)) {
			return false;
		}
		delete r.cache[filename];
		return true;
	}

	/**
	 * 这个模块直接 require 进来的哪些文件（只一层）。导出打包时顺着它把依赖收齐。
	 * 依赖关系不在 GodotJS 里另建一份，直接读 Node 模块图上的 children。
	 */
	function moduleChildren(spec) {
		const r = nodeRequireOf();
		let filename;
		try {
			filename = r.resolve(spec);
		} catch {
			return [];
		}
		const mod = r.cache[filename];
		if (!mod || !Array.isArray(mod.children)) {
			return [];
		}
		return mod.children.map((child) => child.filename).filter((name) => typeof name === "string");
	}

	const node = globalThis.jsb.node;

	node.require = requireSpec;
	node.tryRequire = tryRequire;
	node.forget = forget;
	node.moduleChildren = moduleChildren;

	// 全局 `require` 换成 Node 的那一份：eval / 控制台里写 require(...) 时，跟模块里拿到的是同一套。
	// createRequire 要等 Node 的内置模块都就位，所以做成取时才建，读到的始终是同一个 require 对象。
	Object.defineProperty(globalThis, "require", {
		configurable: true,
		enumerable: true,
		get() {
			return nodeRequireOf();
		},
	});

	node.esm = node.esm || {
		/**
		 * 动态 `import(...)` 的入口，C++ 的动态导入回调调它。
		 *
		 * 这里自己把说明符解析成资源路径再加载，而不是交给 C++ 的解析器：解析和加载都跟静态 import
		 * 走同一条路，`await import(x)` 和 `import x` 才能拿到同一个模块。
		 */
		dynamicImport(specifier, referrer) {
			const box = {};
			try {
				const parentSpec = urlToSpec(referrer) ?? referrer;
				const entry = moduleMap.find(specifier, parentSpec);
				if (entry === null && !isEngineModule(specifier)) {
					throw new Error(`Cannot find module '${specifier}' from '${parentSpec}'`);
				}
				box.ok = true;
				box.value = requireSpec(entry === null ? specifier : entry.specifier);
			} catch (error) {
				box.ok = false;
				box.error = String((error && error.message) || error);
				box.error_value = error;
			}
			return box;
		},
	};

	// 工程脚本模块的源码末尾要追加一段登记动作（对应 __jsbNoteScriptClass）：模块体刚跑完，
	// 就把默认导出登记成 Godot 脚本类，和旧引擎解析器「依赖图求值完再逐个解析」的语义一致。
	// 少了它，`await import(...)` 拿到的脚本类要等某份脚本资源先把它实例化一次才 `new` 得动。
	// 内嵌模块与 node_modules 里的包不加（和引擎侧 LoadedScript::is_script_module 同一套规则）。
	//
	// ES 写法还是 CommonJS 写法，看源码本身，不看格式标签：标签两边对不上是常态
	//（Node 对 `.ts` 可能递 "typescript" 这个 CJS 标签，而真正跑起来又靠语法探测按 ES 模块执行，
	// GodotJS 自己的格式表则把 `.ts` 一律算 module-typescript）。判错方向会直接把模块弄坏：
	// 给真正的 CJS 模块静态 import 是语法错误；反过来在 ES 模块里读 module.exports 会 ReferenceError。
	// 所以：源码里有顶层 ES 语法就按 ES 模块加（静态自引用拿命名空间，绑定是活的）；
	// 其余按 CommonJS 加，并用 `typeof module` 兜底 —— ES 作用域里没有 module，typeof 不会报错，
	// 万一这份模块被 Node 的语法探测升级成 ES 模块执行，这句也只是跳过，不会把模块弄坏。
	function scriptClassFooter(spec, format, url, source) {
		const protocol = moduleMap.specProtocol(spec);
		if (protocol !== "res" && protocol !== "user") {
			return "";
		}
		if (spec.includes("node_modules")) {
			return "";
		}
		const esmFooter = () =>
			// 自引用就是循环依赖的一条边：不会再长出第二份这个模块
			`\n;import * as __jsbSelf from ${JSON.stringify(url)};\n;globalThis.__jsbNoteScriptClass(${JSON.stringify(spec)}, ${JSON.stringify(format)}, __jsbSelf);\n`;
		const cjsFooter = () =>
			`\n;if (typeof module === "object" && module) globalThis.__jsbNoteScriptClass(${JSON.stringify(spec)}, ${JSON.stringify(format)}, module.exports);\n`;
		// 带强制扩展名的没有悬念：.mjs/.mts 必是 ES 模块，.cjs/.cts 必是 CommonJS
		if (/\.(mjs|mts)$/.test(spec)) {
			return esmFooter();
		}
		if (/\.(cjs|cts)$/.test(spec)) {
			return cjsFooter();
		}
		// `.js` / `.ts` 看源码里的顶层 ES 语法。`export type` / `export interface` /
		// `import type` 不算：它们剥完类型就不存在，写在 CommonJS 的 `.cts`/`.ts` 里也合法
		//（有真实夹具靠这一点，误判会把静态 import 加进 CJS 模块弄出语法错误）。
		if (/(^|\n)[ \t]*(?:import(?![ \t]+type\b)|export(?![ \t]+(?:type|interface)\b))[ \t{*"']/.test(source)) {
			return esmFooter();
		}
		if (format === "commonjs" || format === "commonjs-typescript" || format === "typescript") {
			return cjsFooter();
		}
		return "";
	}

	nodeModule.registerHooks({
		resolve(specifier, context, nextResolve) {
			// 已经是我们的 URL（引擎把资源路径转成的 file:// 形式）：原样收下，不再猜一次文件
			if (urlToSpec(specifier) !== null) {
				return { url: specifier, shortCircuit: true };
			}
			// 引擎的绝对资源路径，比如 res://tests/esm/entry.mjs：引擎读 ES 模块入口就是这形。
			// 这里不判后缀也不查文件在不在：文件叫什么、读不到要怎么说，都跟 Node 自己的 require 保持一致
			if (specProtocol(specifier) !== null) {
				return { url: specToUrl(specifier), shortCircuit: true };
			}
			const parentSpec = urlToSpec(context.parentURL);
			if (parentSpec === null) {
				// 引用方不在 Godot 的资源里（磁盘上的 node_modules 等），交回 Node 按常规规则处理
				return nextResolve(specifier, context);
			}
			if (isEngineModule(specifier)) {
				// 引擎自带的模块（godot / godot-jsb）和 node 内置模块都转给引擎的 require：
				// node 内置模块在这份构建里只能这么拿（Node 自己认不出自带的内置模块）
				const engineURL = ENGINE_MODULE_PREFIX + specifier;
				// 引用方是 ES 模块、又是个列得出名字的引擎模块：套上那个转发模块，
				// 不然具名 import 在链接阶段就会被 Node 判成“没这个导出”
				if (moduleMap.isNamedEngineModule(specifier) && moduleMap.isESModule(moduleMap.format(parentSpec))) {
					return { url: `${engineURL}${BRIDGE_SUFFIX}`, format: "module", shortCircuit: true };
				}
				return { url: engineURL, shortCircuit: true };
			}
			const entry = moduleMap.find(specifier, parentSpec);
			if (entry === null) {
				throw new Error(`Cannot find module '${specifier}' from '${parentSpec}'`);
			}
			const targetURL = specToUrl(entry.specifier) ?? pathToURL(entry.specifier);
			if (targetURL === null) {
				throw new Error(`GodotJS: cannot turn '${entry.specifier}' into a module address`);
			}
			// 引用方是 ES 模块、目标不是（CommonJS 或 JSON）：走上面那个转发模块
			if (moduleMap.isESModule(moduleMap.format(parentSpec)) && !moduleMap.isESModule(entry.format)) {
				return { url: `${targetURL}${BRIDGE_SUFFIX}`, format: "module", shortCircuit: true };
			}
			// 不把格式一并递回去：文件是 Node 自己读过的（见 load），包声明的 type 由它自己判
			return { url: targetURL, shortCircuit: true };
		},
		load(url, context, nextLoad) {
			if (url.endsWith(BRIDGE_SUFFIX)) {
				const target = url.slice(0, -BRIDGE_SUFFIX.length);
				// 转发模块的 targets 既可能是资源地址（从 ES 模块里引 CommonJS / JSON），也可能是引擎模块名
				const targetName = target.startsWith(ENGINE_MODULE_PREFIX)
						? target.slice(ENGINE_MODULE_PREFIX.length)
						: urlToSpec(target);
				if (targetName === null) {
					throw new Error(`GodotJS: cannot tell which module this bridge points at: ${url}`);
				}
				return { format: "module", source: bridgeSource(targetName), shortCircuit: true };
			}
			if (url.startsWith(ENGINE_MODULE_PREFIX)) {
				const name = url.slice(ENGINE_MODULE_PREFIX.length);
				// node 的内置模块用 Node 自己的入口取（这份构建里 require 认不出内置模块名，
				// process.getBuiltinModule 是唯一稳的入口）；其余是 GodotJS 自带的引擎模块，
				// 导出对象由 C++ 现场造。
				const source = isNodeBuiltinName(name)
						? `module.exports = process.getBuiltinModule(${JSON.stringify(name)});`
						: `module.exports = globalThis.__jsbLoadEngineModule(${JSON.stringify(name)});`;
				return { format: "commonjs", source, shortCircuit: true };
			}
			const spec = urlToSpec(url);
			if (spec === null) {
				return nextLoad(url, context);
			}
			// 内嵌模块：源码在引擎二进制里，不在任何目录里
			const presetName = presetNameOf(spec);
			if (presetName !== null) {
				const source = moduleMap.presetSource(presetName);
				if (source === null) {
					throw new Error(`GodotJS: the embedded module '${presetName}' is not in this engine build`);
				}
				return { format: moduleMap.format(spec), source, shortCircuit: true };
			}
			if (!fileExists(spec)) {
				throw new Error(`GodotJS: no such module file: ${spec}`);
			}
			if (isTypeDeclaration(spec)) {
				throw new Error(`GodotJS: ${spec} is a type declaration file, it has no runtime code to load`);
			}
			// 格式在 resolve 里就定了，Node 递过来的就是这个值；只有它没递过来
			// （比如直接拿一个地址去 require）才自己算一遍
			const source = String(globalThis.__jsbReadTextFile(spec));
			const format = context.format ?? moduleMap.format(spec);
			return {
				format,
				source: source + scriptClassFooter(spec, format, url, source),
				shortCircuit: true,
			};
		},
	});
})();
)JS";

        /** 在环境的全局对象上找一个分组的入口（`jsb.node.<group>`），取不到返回空 */
        v8::Local<v8::Object> hooked_api(Environment* p_env, const char* p_group)
        {
            v8::Isolate* isolate = p_env->get_isolate();
            const v8::Local<v8::Context> context = p_env->get_context();
            v8::Local<v8::Value> holder = context->Global();
            for (const char* name : { "jsb", "node" }) {
                v8::Local<v8::Value> next;
                if (!holder->IsObject() ||
                        !holder.As<v8::Object>()->Get(context, impl::Helper::new_string_ascii(isolate, name)).ToLocal(&next) ||
                        !next->IsObject()) {
                    return v8::Local<v8::Object>();
                }
                holder = next;
            }
            v8::Local<v8::Value> group;
            if (!holder.As<v8::Object>()->Get(context, impl::Helper::new_string_ascii(isolate, p_group)).ToLocal(&group) ||
                    !group->IsObject()) {
                return v8::Local<v8::Object>();
            }
            return group.As<v8::Object>();
        }

        /** 跑一段脚本，失败时把异常信息留在 p_error 里 */
        bool run_script(Environment* p_env, const char* p_source, size_t p_len, const char* p_name, String* p_error)
        {
            v8::Isolate* isolate = p_env->get_isolate();
            const v8::Local<v8::Context> context = p_env->get_context();
            const v8::TryCatch try_catch(isolate);

            const v8::MaybeLocal<v8::Value> result = impl::Helper::eval(isolate, context, p_source, static_cast<int>(p_len), p_name);
            if (!result.IsEmpty())
            {
                return true;
            }
            if (p_error != nullptr)
            {
                *p_error = "(unknown error)";
                if (!try_catch.Message().IsEmpty())
                {
                    const v8::String::Utf8Value utf8(isolate, try_catch.Message()->Get());
                    *p_error = String::utf8(*utf8);
                }
            }
            return false;
        }
        /** 脚本问某个名字是不是引擎登记的模块（不靠文件的那些：`godot`、内置脚本包） */
        void is_engine_module_name(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            const v8::Local<v8::Context> context = isolate->GetCurrentContext();
            Environment* env = Environment::wrap(context);
            if (env == nullptr || info.Length() < 1 || !info[0]->IsString())
            {
                info.GetReturnValue().Set(false);
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            const String name = impl::Helper::to_string(isolate, info[0]);
            info.GetReturnValue().Set(env->find_module_loader(name) != nullptr);
        }

        /**
         * 脚本问某个引擎模块能不能具名引入（导出表的属性名列得出）。
         * `godot`、`godot-jsb` 返 false：它们的导出对象是运行时现造的，ES 模块链接阶段列不全名字。
         */
        void module_has_named_exports(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            const v8::Local<v8::Context> context = isolate->GetCurrentContext();
            Environment* env = Environment::wrap(context);
            if (env == nullptr || info.Length() < 1 || !info[0]->IsString())
            {
                info.GetReturnValue().Set(false);
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            const String name = impl::Helper::to_string(isolate, info[0]);
            info.GetReturnValue().Set(env->module_has_named_exports(name));
        }
        /** 脚本问某个名字是不是内嵌模块（源码嵌在引擎二进制里），并取回源码；不是则返回 undefined */
        void embedded_module_source(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            if (info.Length() < 1 || !info[0]->IsString())
            {
                info.GetReturnValue().SetUndefined();
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            const String name = impl::Helper::to_string(isolate, info[0]);
            String source;
            if (!read_embedded_module(name, source))
            {
                info.GetReturnValue().SetUndefined();
                return;
            }
            info.GetReturnValue().Set(impl::Helper::new_string(isolate, source));
        }

        /** 这个路径上有没有文件（`res://` 连带 pck 一起问，磁盘路径问文件系统） */
        bool path_has_file(const String& p_path)
        {
            if (p_path.is_empty())
            {
                return false;
            }
            const Ref<DirAccess> da = DirAccess::create_for_path(p_path);
            return da.is_valid() && da->file_exists(p_path);
        }

        /** 这个路径上有没有文件。资源在 pck 里、还没解盘的时候 Node 自己完全看不见，全靠它判 */
        void file_exists(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            if (info.Length() < 1 || !info[0]->IsString())
            {
                info.GetReturnValue().Set(false);
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            info.GetReturnValue().Set(path_has_file(impl::Helper::to_string(isolate, info[0])));
        }

        /** 读一份文本文件（`res://` / `user://` / 磁盘绝对路径都认）；读不到返回 undefined */
        void read_text_file(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            if (info.Length() < 1 || !info[0]->IsString())
            {
                info.GetReturnValue().SetUndefined();
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            const String path = impl::Helper::to_string(isolate, info[0]);
            if (!path_has_file(path))
            {
                info.GetReturnValue().SetUndefined();
                return;
            }
            const String content = FileAccess::get_file_as_string(path);
            info.GetReturnValue().Set(impl::Helper::new_string(isolate, content));
        }

        /**
         * 工程脚本模块源码末尾那段登记代码的入口（见本文件里的 `scriptClassFooter`）：
         * 模块体刚跑完时告诉引擎把默认导出登记成 Godot 脚本类。
         */
        void note_script_class(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
            v8::Isolate* isolate = info.GetIsolate();
            if (info.Length() < 3 || !info[0]->IsString())
            {
                return;
            }
            const v8::HandleScope handle_scope(isolate);
            Environment* env = Environment::wrap(isolate->GetCurrentContext());
            if (env == nullptr)
            {
                return;
            }
            const String module_id = impl::Helper::to_string(isolate, info[0]);
            const String format = info[1]->IsString() ? impl::Helper::to_string(isolate, info[1]) : String();
            env->note_evaluated_module(module_id, format, info[2]);
        }
    } // namespace

    // 钩子读文件靠上面那两扇窗（`__jsbFileExists` / `__jsbReadTextFile`），它们直接踩在 C++ 的
    // FileAccess 上。不能绕到 `godot` 模块去拿 FileAccess：`godot` 模块要先加载 `godot.typeloader`，
    // 而加载那份模块本身就要读文件，那就转回了。

    bool install_node_module_hooks(Environment* p_env)
    {
        v8::Isolate* isolate = p_env->get_isolate();
        const v8::Local<v8::Context> context = p_env->get_context();

        const v8::Local<v8::Function> is_engine_module = JSB_NEW_FUNCTION(context, is_engine_module_name, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbIsEngineModule"), is_engine_module)
                .Check();

        // 引擎自带模块的取用入口（`godot` / `godot-jsb`），加载钩子的 load 一侧用；
        // 浏览器构建装的也是同一个入口，两边共用（见 bridge/jsb_environment.cpp）。
        install_engine_module_loader_global(p_env);

        const v8::Local<v8::Function> has_named_exports = JSB_NEW_FUNCTION(context, module_has_named_exports, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbModuleHasNamedExports"), has_named_exports)
                .Check();

        // 内嵌模块的查询入口（名字 -> 源码），上面的映射段和加载钩子都用它
        const v8::Local<v8::Function> preset_source = JSB_NEW_FUNCTION(context, embedded_module_source, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbPresetSource"), preset_source)
                .Check();

        // 读文件的两扇窗（在不在、读一份文本），钩子直接踩 C++ 的 FileAccess，不经 `godot` 模块
        const v8::Local<v8::Function> file_exists_func = JSB_NEW_FUNCTION(context, file_exists, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbFileExists"), file_exists_func)
                .Check();
        const v8::Local<v8::Function> read_text_file_func = JSB_NEW_FUNCTION(context, read_text_file, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbReadTextFile"), read_text_file_func)
                .Check();

        // 模块求值完成后的脚本类登记入口（每个工程脚本模块源码末尾追加的那段代码调它）
        const v8::Local<v8::Function> note_script_class_func = JSB_NEW_FUNCTION(context, note_script_class, {});
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbNoteScriptClass"), note_script_class_func)
                .Check();

        // 说明符的搜索路径（工程根、res://node_modules、项目设置里额外加的），
        // 装脚本之前一并挂上去（顺序就是查找顺序）
        const PackedStringArray search_roots = [&]() {
            PackedStringArray roots;
            roots.push_back("res://");
            roots.push_back("res://node_modules");
            roots.append_array(internal::Settings::get_additional_search_paths());
            return roots;
        }();
        const v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Array> search_paths = v8::Array::New(isolate, search_roots.size());
        for (int i = 0; i < search_roots.size(); i++) {
            search_paths->Set(context, i, impl::Helper::new_string(isolate, search_roots[i])).Check();
        }
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbModuleSearchPaths"), search_paths)
                .Check();

        String error;
        if (!run_script(p_env, kModuleMapSource, sizeof(kModuleMapSource) - 1, "jsb.node.module.map.js", &error))
        {
            JSB_LOG(Error, "node: cannot install the module resolver: %s", error.utf8().get_data());
            return false;
        }

        if (!run_script(p_env, kLoaderHooksSource, sizeof(kLoaderHooksSource) - 1, "jsb.node.module.hooks.js", &error))
        {
            JSB_LOG(Error, "node: cannot install the res:// loader hooks: %s", error.utf8().get_data());
            return false;
        }

        JSB_LOG(Debug, "node: loader hooks installed for res:// and user://");
        return true;
    }

    ModuleSourceLocation resolve_module_source(Environment* p_env, const String& p_specifier, const String& p_referrer)
    {
        ModuleSourceLocation location;
        if (p_specifier.is_empty())
        {
            return location;
        }

        // 这个入口也从引擎那边调（导出插件就调它），调用方不保证已经进入过 isolate：
        // V8 造句柄要有 HandleScope，没有就直接把进程判死，所以自己把作用域套上。
        v8::Isolate* isolate = p_env->get_isolate();
        v8::Isolate::Scope isolate_scope(isolate);
        v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = p_env->get_context();
        const v8::Context::Scope context_scope(context);

        const v8::Local<v8::Object> api = hooked_api(p_env, "module");
        if (api.IsEmpty())
        {
            return location;
        }

        const v8::Local<v8::Value> find_value =
                api->Get(context, impl::Helper::new_string_ascii(isolate, "find")).FromMaybe(v8::Local<v8::Value>());
        if (!find_value->IsFunction())
        {
            return location;
        }

        v8::Local<v8::Value> argv[] = {
            impl::Helper::new_string(isolate, p_specifier),
            impl::Helper::new_string(isolate, p_referrer),
        };
        v8::Local<v8::Value> entry;
        if (!find_value.As<v8::Function>()->Call(context, api, 2, argv).ToLocal(&entry) || !entry->IsObject())
        {
            return location;
        }

        const v8::Local<v8::Object> result = entry.As<v8::Object>();
        const v8::Local<v8::Value> path =
                result->Get(context, impl::Helper::new_string_ascii(isolate, "specifier")).FromMaybe(v8::Local<v8::Value>());
        if (!path->IsString())
        {
            return location;
        }
        // 模块 id 一律用资源路径：从磁盘地址那边引过来的（脚本的引用方有可能是这种）先换回来，
        // 同一个文件不管从哪边引都是同一个 id，不会在模块缓存里落成两份。
        location.path = ProjectSettings::get_singleton()->localize_path(impl::Helper::to_string(isolate, path));

        const v8::Local<v8::Value> format =
                result->Get(context, impl::Helper::new_string_ascii(isolate, "format")).FromMaybe(v8::Local<v8::Value>());
        if (format->IsString())
        {
            location.format = impl::Helper::to_string(isolate, format);
        }
        const v8::Local<v8::Value> package =
                result->Get(context, impl::Helper::new_string_ascii(isolate, "package")).FromMaybe(v8::Local<v8::Value>());
        if (package->IsString())
        {
            location.package_json = impl::Helper::to_string(isolate, package);
        }
        return location;
    }
}

#endif // JSB_WITH_NODE
