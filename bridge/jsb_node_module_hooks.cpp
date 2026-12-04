#include "jsb_node_module_hooks.h"

#if JSB_WITH_NODE

#include "jsb_environment.h"
#include "../impl/node/jsb_node.h"
#include "../internal/jsb_settings.h"

namespace jsb
{
    namespace
    {
        // Node 的模块加载钩子。整个文件只干一件事：Node 的加载器碰到 res:// / user:// 的资源时，
        // 把「路径 ↔ 地址」的换算和取源码这两件事接上 Godot，模块格式、相对路径、循环依赖、
        // 类型剥离等等全部由 Node 自己处理。
        //
        // 取源码用 FileAccess 而不是 Node 自己的文件系统：导出后的资源打进 pck 包，Node 看不见。
        // 但路径换算仍然用磁盘路径的形态（见下面的 protocolRoots），因为 Node 只会拿 file:// 地址
        // 去拼相对路径、找 node_modules，换成别的协议名它在半路就会把地址算错。
        constexpr char kLoaderHooksSource[] = R"JS(
(() => {
	const nodeModule = process.getBuiltinModule("node:module");
	const urlModule = process.getBuiltinModule("node:url");
	const nativePath = process.getBuiltinModule("node:path");
	// 资源路径里的分隔符固定是 "/"（跟 res:// 的写法一致），跟操作系统无关
	const resourcePath = nativePath.posix;

	/** 资源路径的协议根（`res://` / `user://`）；磁盘路径就是根目录 `/` */
	function protocolRoot(spec) {
		const protocolEnd = spec.indexOf("://");
		return protocolEnd >= 0 ? spec.slice(0, protocolEnd + 3) : "/";
	}

	/** 取资源路径的上一层；已经在 `res://` / `user://` 这一层就停在这层 */
	function dirnameSpec(spec) {
		const protocolEnd = spec.indexOf("://");
		const root = protocolEnd >= 0 ? spec.slice(0, protocolEnd + 3) : "";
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

	/** 把 `res://` / `user://` 这类协议前缀拼回一个路径上 */
	function joinSpec(base, ...parts) {
		const protocolEnd = base.indexOf("://");
		if (protocolEnd < 0) {
			return resourcePath.join(base, ...parts);
		}
		return base.slice(0, protocolEnd + 3) + resourcePath.join(base.slice(protocolEnd + 3), ...parts);
	}

	if (typeof nodeModule.registerHooks !== "function") {
		throw new Error("this Node build does not provide module.registerHooks()");
	}

	const PROTOCOLS = ["res", "user"];
	// GodotJS 自己供的模块：Node 的加载器不认识这两个名字，用一层 CommonJS 外壳转给引擎的 require。
	// 这里显式写 globalThis.require：Node 会往 CommonJS 模块里塞一个自己的 require，写裸名会被它盖掉。
	const ENGINE_MODULE_NAMES = ["godot", "godot-jsb"];
	const ENGINE_MODULE_PREFIX = "godotjs:engine/";

	// `godot` 模块要晚一点取：钩子是环境刚建好时装的，那时候 GodotJS 的 typeloader 还没就绪，
	// 当时就去 require("godot") 会直接撞上引擎报错。真正读模块的时候已经在加载脚本了，那时才拿得到。
	let fileAccess = null;
	function godotFileAccess() {
		if (fileAccess === null) {
			fileAccess = require("godot").FileAccess;
		}
		return fileAccess;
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

	function specProtocol(specifier) {
		const end = specifier.indexOf("://");
		if (end <= 0) {
			return null;
		}
		const protocol = specifier.slice(0, end);
		return protocolRoots().some((entry) => entry.protocol === protocol) ? protocol : null;
	}

	function specToUrl(spec) {
		const protocol = specProtocol(spec);
		if (protocol === null) {
			return null;
		}
		const root = protocolRoots().find((entry) => entry.protocol === protocol).root;
		const parts = spec.slice(protocol.length + 3).split("/").filter((part) => part !== "" && part !== ".");
		return urlModule.pathToFileURL(nativePath.normalize(nativePath.join(root, ...parts))).href;
	}

	function urlToSpec(url) {
		if (typeof url !== "string" || !url.startsWith("file:")) {
			return null;
		}
		let local;
		try {
			local = urlModule.fileURLToPath(url);
		} catch {
			return null;
		}
		for (const entry of protocolRoots()) {
			if (local.length > entry.root.length && local.startsWith(entry.root + nativePath.sep)) {
				return entry.protocol + "://" + local.slice(entry.root.length + 1).split(nativePath.sep).join("/");
			}
		}
		return null;
	}

	// ---- 在资源路径里找文件 ----
	//
	// 说明符可以不带扩展名，也不能指望磁盘上真有这些文件，所以查找规则得自己走一遍：
	// 原样 -> 补扩展名 -> 目录的 package.json main / index。这组规则跟引擎原来的 CommonJS 解析保持一致：
	// 静态 import 由这里找，动态 import 走 C++ 那套解析，两边猜的后缀不一样就会各自找到不同文件。
	const MODULE_EXTENSIONS = [".js", ".cjs", ".mjs", ".json"];

	function fileExists(spec) {
		return godotFileAccess().file_exists(spec);
	}

	const packageCache = new Map();
	function readPackage(dir) {
		if (packageCache.has(dir)) {
			return packageCache.get(dir);
		}
		let packageJson = null;
		const text = fileExists(dir + "/package.json") ? String(godotFileAccess().get_file_as_string(dir + "/package.json")) : "";
		if (text !== "") {
			try {
				packageJson = JSON.parse(text);
			} catch {
				packageJson = null;
			}
		}
		packageCache.set(dir, packageJson);
		return packageJson;
	}

	function probeModuleFile(base) {
		if (fileExists(base)) {
			return base;
		}
		for (const extension of MODULE_EXTENSIONS) {
			if (fileExists(base + extension)) {
				return base + extension;
			}
		}
		const packageJson = readPackage(base);
		if (packageJson && typeof packageJson.main === "string") {
			const entry = probeModuleFile(joinSpec(base, packageJson.main));
			if (entry !== null) {
				return entry;
			}
		}
		for (const extension of MODULE_EXTENSIONS) {
			const index = joinSpec(base, "index" + extension);
			if (fileExists(index)) {
				return index;
			}
		}
		return null;
	}

	/**
	 * 在引擎的模块搜索路径里找裸说明符，比如 `"libs/lib-probe"`、`"tests/test-status.js"`。
	 *
	 * Node 只认 node_modules，引擎以前还允许从 TypeScript 编译产物目录和工程根目录起算，这条得留着。
	 * 顺序跟引擎的搜索路径一致（产物目录在前）：动态 import 走的是 C++ 那套解析，两边顺序不一样时
	 * 同一个说明符会各自解析到不同文件，静态与动态 import 就不是同一个模块了。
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
			const hit = probeModuleFile(joinSpec(searchRoot, specifier));
			if (hit !== null) {
				return hit;
			}
		}
		return null;
	}

	// 引擎的模块搜索路径，C++ 那边在装钩子之前挂在 globalThis 上（TS 编译产物目录只有那边知道）。
	const SEARCH_ROOTS = globalThis.__jsbModuleSearchPaths ?? [];

	// 包名形式的说明符（papaparse、@scope/pkg/sub）：从引用方所在目录一层层往上找 node_modules，
	// 找到 res:// 这一层为止。跟引擎原来的 CommonJS 解析同一条规则。
	function probeNodeModules(parentSpec, specifier) {
		const root = protocolRoot(parentSpec);
		for (let dir = dirnameSpec(parentSpec);;) {
			const hit = probeModuleFile(joinSpec(dir, "node_modules", specifier));
			if (hit !== null) {
				return hit;
			}
			if (dir === root) {
				return null;
			}
			const next = dirnameSpec(dir);
			if (next === dir) {
				return null;
			}
			dir = next;
		}
	}

	// ---- 模块格式 ----
	// 源码由钩子提供时格式必须写明白，漏了 Node 会报 ERR_UNKNOWN_MODULE_FORMAT（实测）。
	// 扩展名能定下来就按扩展名；`.js` 这类两种格式都可能的，看包自带的 package.json 怎么说；
	// 都认不出来的扩展名才用 Node 在解析阶段判出来的格式兜底。
	// 类型剥离只剥不转译，所以 enum / namespace 这类要转译的写法会由 Node 直接报错，这里不兜。
	const FORMATS = {
		".ts": "module-typescript",
		".mts": "module-typescript",
		".cts": "commonjs-typescript",
		".mjs": "module",
		".cjs": "commonjs",
		".json": "json",
	};

	// 从文件所在目录往上找第一份 package.json，它写了 "type": "module" 这个包才算 ES 模块。
	// 走到 res:// / user:// 这一层就停：协议根目录那份 package.json 说的是仓库自己的模块格式，
	// 不是这些资源的（Node 换算路径时同样走不出这套文件系统的根）。
	function packageDeclaresEsm(filePath) {
		const rootEnd = filePath.indexOf("://") + 3;
		let dir = dirnameSpec(filePath);
		while (dir.length > rootEnd) {
			const packageJson = readPackage(dir);
			if (packageJson !== null) {
				return packageJson.type === "module";
			}
			const cut = dir.lastIndexOf("/");
			if (cut <= rootEnd) {
				break;
			}
			dir = dir.slice(0, cut);
		}
		return false;
	}

	function formatOf(spec, resolvedFormat) {
		const dot = spec.lastIndexOf(".");
		const format = dot > 0 ? FORMATS[spec.slice(dot)] : undefined;
		if (format !== undefined) {
			return format;
		}
		if (dot <= 0 || spec.endsWith(".js")) {
			return packageDeclaresEsm(spec) ? "module" : "commonjs";
		}
		return resolvedFormat || "commonjs";
	}

	function isEsmFormat(format) {
		return format === "module" || format === "module-typescript";
	}

	// ---- 从 ES 模块里 import CommonJS / JSON ----
	//
	// 这两种目标都生成一个一次性的转发模块，原因是 Node 认具名导出靠的是静态分析：
	// CommonJS 那份源码它要从磁盘读，JSON 它又当不出具名导出，而我们的文件在 pck / 虚拟路径里，
	// Node 读不到（报出来就是“does not provide an export named ...”）。这里先把目标用引擎的
	// require 执行一遍，再把它的属性逐个写成 export（ESM 的导出名可以是字符串，属性名不是合法
	// 标识符也能导出去）。目标本身仍旧由引擎的 require 执行，跟引擎自己加载它们时是同一份。
	const BRIDGE_SUFFIX = "?jsb-bridge";

	function loadCommonJS(spec) {
		// 这里显式写 globalThis.require：Node 会往 CommonJS 模块里塞一个自己的 require，写裸名会被它盖掉
		return globalThis.require(spec);
	}

	function bridgeSource(spec) {
		const loaded = loadCommonJS(spec);
		const lines = [
			`const __jsb_target = globalThis.jsb.node.esm.loadCommonJS(${JSON.stringify(spec)});`,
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

	/** 把 `godot` / `node:fs` 这类模块交给引擎的 require */
	function isEngineModule(specifier) {
		return ENGINE_MODULE_NAMES.includes(specifier) || specifier.startsWith("node:");
	}

	/**
	 * 把说明符找成一个真实存在的资源路径（或者磁盘绝对路径），找不到返回 null。
	 *
	 * 引擎的 require、静态 import 和动态 import 都用这一套规则，三方解析结果才能对得上。
	 */
	function findTarget(parentSpec, specifier) {
		// 写明了 res:// / user:// 的说明符就是绝对资源路径，直接按它找
		if (specProtocol(specifier) !== null) {
			return probeModuleFile(specifier);
		}
		// 钩子造的 file:// 地址（Node 传递依赖时递过来的就是这种）换算回资源路径
		const asSpec = urlToSpec(specifier);
		if (asSpec !== null) {
			return probeModuleFile(asSpec);
		}
		if (resourcePath.isAbsolute(specifier)) {
			return probeModuleFile(specifier);
		}
		if (specifier.startsWith("./") || specifier.startsWith("../")) {
			return probeModuleFile(joinSpec(dirnameSpec(parentSpec), specifier));
		}
		return probeNodeModules(parentSpec, specifier) ?? probeSearchRoots(parentSpec, specifier);
	}

	/** 真正执行加载：资源路径交给引擎的 require，ES 模块由它转给下面那个入口，CommonJS 直接走它自己的那套 */
	function requireSpec(spec) {
		return globalThis.require(spec);
	}

	// 引擎读一个 ES 模块入口时走这里（C++ 那侧见 bridge/jsb_node_esm_resolver.cpp）。
	// Node 的 require(ES 模块) 是同步的，能一次把整条依赖链读+链接+求值完，跟 Godot 读脚本的节奏一致。
	// 带顶层 await 的模块 Node 不让 require，在 Godot 这边也只能报错：读脚本没有异步入口，
	// 而异步的 import() 是引擎自己的动态导入回调在负贵（见 jsb_node_esm_resolver.cpp），绕不回 Node。
	// createRequire 在钩子安装时不能马上调：Shadow 环境（worker 用的那份 node 环境）里拿不到
	// 建 require 要的内部模块，一装就报错，所以留到真要加载时再建。
	let nodeRequire = null;
	const jsb = globalThis.jsb = globalThis.jsb || {};
	const node = jsb.node = jsb.node || {};
	node.esm = node.esm || {
		loadCommonJS,
		// C++ 那边拿到的引用方可能是钩子造的 file:// 地址（ES 模块里写 import() 就是这种），
		// 换回资源路径才能按引擎的规则继续找。
		urlToSpec,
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
				if (isEngineModule(specifier)) {
					box.ok = true;
					box.value = requireSpec(specifier);
					return box;
				}
				const target = findTarget(parentSpec, specifier);
				if (target === null) {
					throw new Error(`Cannot find module '${specifier}' from '${parentSpec}'`);
				}
				box.ok = true;
				box.value = requireSpec(target);
			} catch (error) {
				box.ok = false;
				box.error = String((error && error.message) || error);
				box.error_value = error;
			}
			return box;
		},
		loadModule(spec) {
			const box = {};
			try {
				if (nodeRequire === null) {
					nodeRequire = nodeModule.createRequire(specToUrl("res://__node_esm_entry__.js"));
				}
				box.ok = true;
				box.value = nodeRequire(spec);
			} catch (error) {
				box.ok = false;
				box.error = String((error && error.message) || error);
				box.error_value = error;
			}
			return box;
		},
	};

	nodeModule.registerHooks({
		resolve(specifier, context, nextResolve) {
			// 已经是我们的 URL（引擎把资源路径转成的 file:// 形式）：原样收下
			if (urlToSpec(specifier) !== null) {
				return { url: specifier, shortCircuit: true };
			}
			// 引擎的绝对资源路径，比如 res://tests/esm/entry.mjs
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
				return { url: ENGINE_MODULE_PREFIX + specifier, shortCircuit: true };
			}
			const target = findTarget(parentSpec, specifier);
			if (target === null) {
				throw new Error(`Cannot find module '${specifier}' from '${parentSpec}'`);
			}
			// 引用方是 ES 模块、目标不是（CommonJS 或 JSON）：走上面那个转发模块
			if (isEsmFormat(formatOf(parentSpec)) && !isEsmFormat(formatOf(target))) {
				return { url: specToUrl(target) + BRIDGE_SUFFIX, shortCircuit: true };
			}
			return { url: specToUrl(target), shortCircuit: true };
		},
		load(url, context, nextLoad) {
			if (url.startsWith(ENGINE_MODULE_PREFIX)) {
				const name = url.slice(ENGINE_MODULE_PREFIX.length);
				return { format: "commonjs", source: `module.exports = globalThis.require(${JSON.stringify(name)});`, shortCircuit: true };
			}
			if (url.endsWith(BRIDGE_SUFFIX)) {
				const target = urlToSpec(url.slice(0, -BRIDGE_SUFFIX.length));
				if (target === null) {
					throw new Error(`GodotJS: cannot tell which module this bridge points at: ${url}`);
				}
				return { format: "module", source: bridgeSource(target), shortCircuit: true };
			}
			const spec = urlToSpec(url);
			if (spec === null) {
				return nextLoad(url, context);
			}
			if (!fileExists(spec)) {
				throw new Error(`GodotJS: no such module file: ${spec}`);
			}
			return { format: formatOf(spec, context.format), source: String(godotFileAccess().get_file_as_string(spec)), shortCircuit: true };
		},
	});
})();
)JS";
    }

    bool install_node_module_hooks(Environment* p_env)
    {
        v8::Isolate* isolate = p_env->get_isolate();

        // 没有 node 环境就没什么可装的：Shadow 环境（编辑器后台读脚本类名用的那份）只登记在
        // Node 的 platform 上，并没有 node 环境，硬跑这段脚本会连 process 都拿不到。
        if (impl::Node::get_require(p_env->node_state(), isolate).IsEmpty())
        {
            return false;
        }

        const v8::HandleScope handle_scope(isolate);
        const v8::Local<v8::Context> context = p_env->get_context();
        const v8::TryCatch try_catch(isolate);

        // 钩子给裸说明符找文件时要走引擎的模块搜索路径，其中 TypeScript 编译产物那一处只有这边知道，
        // 编译钩子源码之前先挂在 globalThis 上。顺序跟 Environment 自己 add_search_path 的次序一致：
        // 动态 import 走的是 C++ 那套解析，两边顺序不同同一个说明符就会解析到不同文件。
        const String search_roots[] = { internal::Settings::get_jsb_out_res_path(), "res://" };
        const v8::Local<v8::Array> search_paths = v8::Array::New(isolate, static_cast<int>(std::size(search_roots)));
        for (int i = 0; i < static_cast<int>(std::size(search_roots)); i++) {
            search_paths->Set(context, i, impl::Helper::new_string(isolate, search_roots[i])).Check();
        }
        context->Global()
                ->Set(context, impl::Helper::new_string_ascii(isolate, "__jsbModuleSearchPaths"), search_paths)
                .Check();

        const v8::MaybeLocal<v8::Value> result = impl::Helper::eval(isolate, context,
            kLoaderHooksSource, static_cast<int>(sizeof(kLoaderHooksSource) - 1), "jsb.node.module.hooks.js");

        if (result.IsEmpty())
        {
            String message = "(unknown error)";
            if (!try_catch.Message().IsEmpty())
            {
                const v8::String::Utf8Value utf8(isolate, try_catch.Message()->Get());
                message = String::utf8(*utf8);
            }
            JSB_LOG(Error, "node: cannot install the res:// loader hooks: %s", message.utf8().get_data());
            return false;
        }

        JSB_LOG(Debug, "node: loader hooks installed for res:// and user://");
        return true;
    }
}

#endif // JSB_WITH_NODE
