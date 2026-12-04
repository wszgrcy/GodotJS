#ifndef GODOTJS_PATH_UTIL_H
#define GODOTJS_PATH_UTIL_H

#include "../compat/jsb_compat.h"

namespace jsb::internal
{
    class PathUtil
    {
    public:
        static String combine(const String& p_base, const String& p_add)
        {
            if (p_base.ends_with("/"))
            {
                return p_base + p_add;
            }
#if JSB_GDEXTENSION
            //TODO it must be a bug of godot-cpp codegen: string.hpp operator+ is not const
            return p_base.is_empty() ? p_add : const_cast<String&>(p_base) + '/' + p_add;
#else
            return p_base.is_empty() ? p_add : p_base + '/' + p_add;
#endif
        }

        static String combine(const String& p_base, const String& p_add1, const String& p_add2)
        {
            return combine(p_base, combine(p_add1, p_add2));
        }

        static String to_platform_specific_path(const String& p_path);

        // return the upper directory path ('/' and '\' are both accepted)
        static String dirname(const String& p_name);

        // return the last component of the give path ('/' and '\' are both accepted)
        static String get_last_component(const String& p_name);

        /**
         * \brief extract the relative path (eliminate all '.' and '..')
         * \note '\' will NOT be handled
         */
        static Error extract(const String& p_path, String& o_path);

        static String extends_with(const String& p_path, const String& p_ext);

        /**
         * \brief if the given path string is absolute
         */
        static bool is_absolute_path(const String& p_path);

        /**
         * 路径的后缀是不是 GodotJS 认得的脚本源文件（`.js` / `.cjs` / `.mjs` / `.ts` / `.cts` / `.mts`）。
         * 类型声明文件（`.d.ts`）不算：它只有声明，没有可执行内容。
         */
        static bool is_recognized_script_extension(const String& p_path);

        static bool delete_file(const String& p_path);
    };

}

#endif
