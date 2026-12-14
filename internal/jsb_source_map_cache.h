#ifndef GODOTJS_SOURCE_MAP_CACHE_H
#define GODOTJS_SOURCE_MAP_CACHE_H

#include "jsb_internal_pch.h"
#include "jsb_source_map.h"
// 4.8 起 RegEx/RegExMatch 挪进了引擎核心，4.7 及更早还在 regex 模块里。
#if __has_include("core/string/regex.h")
#include "core/string/regex.h"
#else
#include "modules/regex/regex.h"
#endif

namespace jsb::internal
{
    struct SourceMapCache
    {
        // try to translate the source positions in stacktrace
        String process_source_position(const String& p_stacktrace, SourcePosition* r_position = nullptr);

        void invalidate(const String& p_filename);

        void clear();

    private:
#if JSB_WITH_SOURCEMAP
        struct MatchResult
        {
            String function;
            String filename;
            int line = 0;
            int col = 0;
        };

        SourceMap* find_source_map(const String& p_filename);
        bool match(const String& p_line, MatchResult& r_result);

        Ref<RegEx> source_map_match1_;
        Ref<RegEx> source_map_match2_;
        HashMap<String, SourceMap> cached_source_maps_;
#endif
    };
}

#endif
