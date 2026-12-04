#include "jsb_node_module_hooks.h"

#if JSB_WITH_NODE

#include "jsb_environment.h"
#include "../impl/node/jsb_node.h"

namespace jsb
{
    namespace
    {
        // Node 的模块加载钩子。整个文件只干一件事：Node 的加载器碰到 res:// / user:// 时，
        // 从 Godot 的 FileAccess 取源码交回去。用 FileAccess 而不是 Node 自己的 fs，
        // 是因为导出后的资源在 pck 包里，Node 的文件系统看不见。
        //
        // 说明符上补的 "godot:" 前只是个记号，让 load 认得出这是自己供源码的模块，
        // Node 不会拿它去做任何文件系统查找。
        constexpr char kLoaderHooksSource[] = R"JS(
(() => {
	const nodeModule = process.getBuiltinModule("node:module");
	if (typeof nodeModule.registerHooks !== "function") {
		throw new Error("this Node build does not provide module.registerHooks()");
	}

	const MARK = "godot:";

	// `godot` 模块要晚一点取：钩子是环境刚建好时就装的，那时候 GodotJS 的 typeloader 还没就绪，
	// 当时就去 require("godot") 会直接撞上引擎报错。真正读模块的时候已经在加载脚本了，那时才拿得到。
	let fileAccess = null;
	function godotFileAccess() {
		if (fileAccess === null) {
			fileAccess = require("godot").FileAccess;
		}
		return fileAccess;
	}

	// 扩展名 -> Node 的模块格式。自己供源码时格式必须给对，给错就是按错误的语法解析：
	// .ts 给成 commonjs-typescript 的话，Node 按 CommonJS 解析，文件里的 export 当场语法错。
	// 类型剥离只剥不转译，所以 enum / namespace 这类要转译的写法会由 Node 直接报错，这里不兜。
	const FORMATS = {
		".ts": "module-typescript",
		".mts": "module-typescript",
		".cts": "commonjs-typescript",
		".mjs": "module",
		".cjs": "commonjs",
		".json": "json",
	};

	// `.js` 算哪种模块，跟 GodotJS 现有的规矩一致：从文件所在目录往上找最近的 package.json
	// （工程根那层不算），它写了 "type": "module" 才是 ES 模块，否则算 CommonJS。
	const esmPackageByDir = new Map();
	function isEsmPackage(filePath) {
		const rootEnd = filePath.indexOf("://") + 3;
		let dir = filePath.slice(0, filePath.lastIndexOf("/"));
		while (dir.length > rootEnd) {
			const known = esmPackageByDir.get(dir);
			if (known !== undefined) {
				return known;
			}
			const text = godotFileAccess().get_file_as_string(dir + "/package.json");
			if (text) {
				let esm = false;
				try {
					esm = JSON.parse(text).type === "module";
				} catch {
					esm = false;
				}
				esmPackageByDir.set(dir, esm);
				return esm;
			}
			dir = dir.slice(0, dir.lastIndexOf("/"));
		}
		return false;
	}

	function formatOf(filePath) {
		const dot = filePath.lastIndexOf(".");
		const format = dot > 0 ? FORMATS[filePath.slice(dot)] : undefined;
		if (format !== undefined) {
			return format;
		}
		// 认不出的扩展名按 CommonJS 处理，Node 对未知扩展名也是这么做的
		return isEsmPackage(filePath) ? "module" : "commonjs";
	}

	nodeModule.registerHooks({
		resolve(specifier, context, nextResolve) {
			if (specifier.startsWith("res://") || specifier.startsWith("user://")) {
				return { url: MARK + specifier, shortCircuit: true };
			}
			// 其余说明符（node: 内置模块、磁盘上的 node_modules、godot / godot-jsb）走原路
			return nextResolve(specifier, context);
		},
		load(url, context, nextLoad) {
			if (!url.startsWith(MARK)) {
				return nextLoad(url, context);
			}
			const path = url.slice(MARK.length);
			if (!godotFileAccess().file_exists(path)) {
				throw new Error("GodotJS: no such module file: " + path);
			}
			return { format: formatOf(path), source: godotFileAccess().get_file_as_string(path), shortCircuit: true };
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
