#include "jsb_path_util.h"

// std::size
#include <iterator>

#include "jsb_internal_pch.h"
#include "jsb_settings.h"
#include "jsb_format.h"
#include "jsb_logger.h"
#include "jsb_macros.h"

// for windows api (like 'DeleteFileW')
#ifdef WINDOWS_ENABLED
#   define WIN32_LEAN_AND_MEAN
#   include <windows.h>
#else
#   include <unistd.h>
#endif

namespace jsb::internal
{
    String PathUtil::to_platform_specific_path(const String& p_path)
    {
        const Ref<FileAccess> file_access = FileAccess::open(p_path, FileAccess::READ);
        const String simplified = (file_access.is_valid() ? file_access->get_path_absolute() : p_path).simplify_path();

#ifdef WINDOWS_ENABLED
        return simplified.replace("/", "\\");
#else
        return simplified;
#endif
    }

    String PathUtil::dirname(const String& p_name)
    {
        int index = p_name.rfind("/");
        if (index < 0)
        {
            index = p_name.rfind("\\");
            if (index < 0)
            {
                // p_name is a pure filename without any dir hierarchy given
                return String();
            }
        }

        String dir = p_name.substr(0, index);
        // `res://a.js` 的上级是 `res://`，不是 `res:/`：只剔掉最后一个斜杠会把协议后面的
        // 双斜杠削掉一个，拼出来的路径过不了 simplify_path
        if (dir.ends_with(":/"))
        {
            dir += "/";
        }
        return dir;
    }

    String PathUtil::get_last_component(const String& p_name)
    {
        int index = p_name.rfind("/");
        if (index < 0)
        {
            index = p_name.rfind("\\");
            if (index < 0)
            {
                return p_name;
            }
        }
        return p_name.substr(index + 1);
    }


    Error PathUtil::extract(const String& p_path, String& o_path)
    {
        o_path = p_path.simplify_path();
        return OK;
    }

    bool PathUtil::is_absolute_path(const String& p_path)
    {
#ifndef WINDOWS_ENABLED
        if (p_path.begins_with("/")) return true;
#endif
        return p_path.contains(":/");
    }

    String PathUtil::extends_with(const String& p_path, const String& p_ext)
    {
        return p_path.ends_with(p_ext) ? p_path : p_path + p_ext;
    }

    bool PathUtil::is_recognized_script_extension(const String& p_path)
    {
        if (p_path.ends_with("." JSB_DTS_EXT))
        {
            // `.d.ts` 结尾也算进了 ".ts" 的判断里，先单独挡掉
            return false;
        }
        return p_path.ends_with("." JSB_JAVASCRIPT_EXT) || p_path.ends_with("." JSB_COMMONJS_EXT) || p_path.ends_with("." JSB_MODULE_EXT)
            || p_path.ends_with("." JSB_TYPESCRIPT_EXT);
    }

    bool PathUtil::delete_file(const String& p_path)
    {
#ifdef WINDOWS_ENABLED
        const Char16String str16 = p_path.utf16();
        if (!DeleteFileW((LPCWSTR) str16.get_data()))
        {
            JSB_LOG(Warning, "failed to delete %s", p_path);
            return false;
        }
#else
        const CharString str8 = p_path.utf8();
        if (unlink(str8.get_data()))
        {
            return false;
        }
#endif
        return true;
    }

}
