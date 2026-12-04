#ifndef GODOTJS_MODULE_RESOLVER_H
#define GODOTJS_MODULE_RESOLVER_H

#include "jsb_bridge_pch.h"
#include "jsb_module.h"

namespace jsb
{
    class Environment;

    /**
     * 把一个模块的源码读成 V8 里可执行的模块。
     *
     * 「这个说明符是哪个文件、是什么格式」不在这里判：资源在 pck 里，Node 的 `fs` 看不见，
     * 所以由 Node 的加载钩子给出答案（见 bridge/jsb_node_module_hooks.cpp 里的 `jsb.node.module.find`），
     * 这里只按判出来的格式执行。
     */
    class IModuleResolver
    {
    public:
        virtual ~IModuleResolver() = default;

        /**
         * 说明符对应的源码在哪、是什么格式；判不出来返回 false（交回链上的下一个解析器）。
         *
         * `p_referrer` 是引用方的模块 id（可以为空）：相对说明符从它所在目录起算，
         * 裸说明符从它上层的 node_modules 起算。
         * `r_source_info.source_filepath` 命中的文件，一律是资源路径（`res://` / `user://` 开头），
         * 模块 id 就是它，同一个文件不管从哪边引都必须是同一个 id。
         */
        virtual bool get_source_info(Environment* p_env, const String& p_referrer, const String& p_module_id, ModuleSourceInfo& r_source_info) = 0;

        /**
         * load source into the module
         * `exports' will be set into `p_module.exports` if loaded successfully
         *
         * `p_defer_esm_evaluation`: 为 true 表示这是 V8 在实例化依赖图的过程中回调进来的，
         * 调用方此刻只想要编译结果。支持原生 ESM 的实现此时只编译不执行，
         * 求值交给最外层那一次调用统一完成，循环依赖才不会断。
         * 不支持原生 ESM 的解析器直接忽略这个参数。
         */
        virtual bool load(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module, bool p_defer_esm_evaluation = false) = 0;

        // `p_filename_abs` the absolute file path accessible for debugger
        static bool load_from_evaluator(Environment* p_env, JavaScriptModule& p_module, const String& p_asset_path, const v8::Local<v8::Function>& p_elevator);
        static bool load_as_json(Environment* p_env, JavaScriptModule& p_module, const String& p_asset_path, const Vector<uint8_t>& p_bytes, size_t p_len);
    };

    /**
     * CommonJS 模块：源码按 Node 的模块外壳（`exports, require, module, __filename, __dirname`）
     * 编译执行。后缀试探、node_modules、package.json 这些查找都在加载钩子那边。
     */
    class DefaultModuleResolver : public IModuleResolver
    {
    public:
        virtual ~DefaultModuleResolver() override = default;

        virtual bool get_source_info(Environment* p_env, const String& p_referrer, const String& p_module_id, ModuleSourceInfo& r_source_info) override;

        /** load module from asset path (use FileAccessSourceReader) */
        // CommonJS 没有稍后再求值这一说，p_defer_esm_evaluation 在这里用不上
        virtual bool load(Environment* p_env, const String& p_asset_path, JavaScriptModule& p_module, bool p_defer_esm_evaluation = false) override;

        /** Compile source from reader (in commonjs style) and init as module */
        static bool load(Environment* p_env, const String& p_asset_path, const internal::ISourceReader& p_reader, JavaScriptModule& p_module);

    private:
        // 把源码包成 Node 的模块外壳再交给 V8
        static size_t read_all_bytes_with_shebang(const internal::ISourceReader& p_reader, Vector<uint8_t>& o_bytes);
    };
}

#endif
