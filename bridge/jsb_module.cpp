#include "jsb_module.h"

namespace jsb
{
    bool LoadedScript::is_script_module() const
    {
        // 内嵌模块（`preset://`）跟装在 node_modules 里的包不去找脚本类；
        // 前者没有文件，后者是第三方依赖，默认导出不是本工程写的脚本类
        const String &path = source_info.source_filepath;
        if (path.is_empty() || path.contains("node_modules"))
        {
            return false;
        }
        return path.begins_with("res://") || path.begins_with("user://");
    }

#if JSB_SUPPORT_RELOAD && defined(TOOLS_ENABLED)
    void LoadedScript::note_source_state()
    {
        if (source_info.source_filepath.is_empty())
        {
            return;
        }

        time_modified = FileAccess::get_modified_time(source_info.source_filepath);
        hash = FileAccess::get_md5(source_info.source_filepath);
    }

    bool LoadedScript::mark_as_reloading()
    {
        if (!is_reloadable())
        {
            return false;
        }

        const uint64_t latest_time = FileAccess::get_modified_time(source_info.source_filepath);
        if (latest_time && latest_time != time_modified)
        {
            time_modified = latest_time;

            const String latest_hash = FileAccess::get_md5(source_info.source_filepath);
            if (latest_hash.is_empty() || latest_hash != hash)
            {
                hash = latest_hash;
                reload_requested = true;
                return true;
            }
        }
        return false;
    }
#endif

}
