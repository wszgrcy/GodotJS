#ifndef GODOTJS_ENGINE_COMPAT_H
#define GODOTJS_ENGINE_COMPAT_H

#include "jsb_engine_version_comparison.h"
#include "../jsb.config.h"

#if defined(__GNUC__) || defined(__clang__)
#   define jsb_force_inline  __attribute__((always_inline))
#elif defined(_MSC_VER)
#   define jsb_force_inline  __forceinline
#else
#   define jsb_force_inline
#endif

#if JSB_GDEXTENSION
#    define jsb_ext_print_rich(Content) ::godot::UtilityFunctions::print_rich(jsb_format("\u001b[90m%s\u001b[39m\n", Content))
#    define jsb_ext_print_line(Content) ::godot::UtilityFunctions::print(Content)
#    define jsb_ext_print_error(Function, File, Line, Error, EditorNotify, IsWarning) ::godot::_err_print_error(Function, File, Line, Error, EditorNotify, IsWarning)
#    define jsb_ext_type_convert(Value, Type) ::godot::UtilityFunctions::type_convert(Value, Type)
#    define jsb_ext_error_string(Error) ::godot::UtilityFunctions::error_string(Error)
#    define jsb_ext_is_cmdline_tool() false
#else
#    define jsb_ext_print_rich(Content) ::OS::get_singleton()->print_rich("\u001b[90m%s\u001b[39m\n", Content)
#    define jsb_ext_print_line(Content) ::print_line(Content)
#    define jsb_ext_print_error(Function, File, Line, Error, EditorNotify, IsWarning) ::_err_print_error(Function, File, Line, Error, EditorNotify, IsWarning ? ERR_HANDLER_WARNING : ERR_HANDLER_ERROR)
#    define jsb_ext_type_convert(Value, Type) ::VariantUtilityFunctions::type_convert(Value, Type)
#    define jsb_ext_error_string(Error) ::VariantUtilityFunctions::error_string(Error)
#    define jsb_ext_is_cmdline_tool() ::Main::is_cmdline_tool()
#endif

#if GODOT_4_3_OR_NEWER
#    define ConstStringRefCompat const String&
#    define ConstStringNameRefCompat const StringName&
#else
#    define ConstStringRefCompat String
#    define ConstStringNameRefCompat StringName
#endif

#if JSB_GDEXTENSION

#include <gdextension_interface.h>
#include <godot_cpp/core/defs.hpp>

#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/variant.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/templates/spin_lock.hpp>
#include <godot_cpp/templates/vector.hpp>
#include <godot_cpp/templates/hash_map.hpp>
#include <godot_cpp/templates/rb_set.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/core/object.hpp>

#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/thread.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/performance.hpp>
#include <godot_cpp/classes/reg_ex.hpp>

using namespace godot;

namespace jsb::compat
{
    typedef godot::ObjectDB ObjectDB;
    typedef godot::Performance Performance;
}

Variant EDITOR_GET(const String &p_setting)
{
    if (EditorInterface::get_singleton())
    {
        Ref settings = EditorInterface::get_singleton()->get_editor_settings();
        if (settings.is_valid() && settings->has_setting(p_setting))
        {
            return settings->get_setting(p_setting);
        }
    }
    return Variant();
}

#ifndef GLOBAL_GET
#define GLOBAL_GET(m_var) ProjectSettings::get_singleton()->get_setting_with_override(m_var)
#endif

#ifndef EDSCALE
#define EDSCALE EditorInterface::get_singleton()->get_editor_scale()
#endif

template<size_t N>
jsb_force_inline StringName _scs_create(const char (&literal)[N], bool p_static)
{
    return N > 0 && p_chr[0] ? StringName((const char*) p_chr, p_static) : StringName();
}

#else // MODULE

#include "core/variant/variant.h"
#include "core/variant/variant_utility.h"
#include "core/os/spin_lock.h"
#include "core/os/memory.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "core/io/json.h"
#include "core/io/file_access.h"
#include "core/io/dir_access.h"
#include "core/io/resource_saver.h"
#include "core/io/resource_loader.h"
#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/object/object.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "core/templates/vector.h"
#include "core/templates/hash_map.h"
#include "core/templates/rb_set.h"
#include "core/string/ustring.h"
#include "core/string/print_string.h"
#include "core/core_constants.h"
#include "core/version.h"
#include "core/string/string_builder.h"
#include "core/error/error_list.h"

#include "main/main.h"
#include "main/performance.h"

// 4.8 起 RegEx/RegExMatch 从 regex 模块挪进了引擎核心（core/string/regex.h），
// 4.7 及更早还在 modules/regex/regex.h，按哪个存在取哪个。
#if __has_include("core/string/regex.h")
#include "core/string/regex.h"
#else
#include "modules/regex/regex.h"
#endif

#include "scene/main/node.h"
#include "scene/resources/packed_scene.h"
#include "scene/scene_string_names.h"
#include "scene/gui/dialogs.h"
#include "scene/gui/tree.h"
#include "scene/gui/tab_container.h"
#include "scene/gui/box_container.h"
#include "scene/gui/button.h"
#include "scene/gui/item_list.h"
#include "scene/gui/line_edit.h"
#include "scene/gui/rich_text_label.h"
#include "scene/gui/popup_menu.h"

#ifdef TOOLS_ENABLED
#if GODOT_4_5_OR_NEWER
#   include "editor/file_system/editor_file_system.h"
#   include "editor/settings/project_settings_editor.h"
#   include "editor/settings/editor_settings.h"
#   include "editor/doc/editor_help.h"
#else
#   include "editor/editor_file_system.h"
#   include "editor/project_settings_editor.h"
#   include "editor/editor_settings.h"
#   include "editor/editor_help.h"
#endif
#   include "editor/editor_interface.h"
#   include "editor/editor_node.h"
#   include "editor/editor_string_names.h"
#   include "editor/export/editor_export.h"
#   include "editor/export/editor_export_plugin.h"
#   include "editor/gui/editor_toaster.h"
#   if GODOT_4_3_OR_NEWER
#       include "editor/plugins/editor_plugin.h"
#       include "editor/themes/editor_scale.h"
#   else
#       include "editor/editor_plugin.h"
#       include "editor/editor_scale.h"
#   endif
#endif

namespace jsb::compat
{
    typedef ::ObjectDB ObjectDB;
    typedef ::Performance Performance;
}

#endif // JSB_GDEXTENSION

#include "jsb_engine_version_comparison.h"

namespace jsb
{
    struct ButtonCompat
    {
        static void set_icon(Button* self, const Ref<Texture2D>& p_icon)
        {
#if GODOT_4_4_OR_NEWER || (JSB_GDEXTENSION && GODOT_4_3_OR_NEWER)
            self->set_button_icon(p_icon);
#else
            self->set_icon(p_icon);
#endif
        }
    };
}

#if !JSB_GDEXTENSION
namespace jsb::compat
{
    // 4.7 moved a class' constants, enums and signals from `ClassDB::ClassInfo` into `GDType`.
    // Every accessor below passes `true` (= no inheritance) to match 4.6, whose maps hold the
    // class' own members only; 4.7 would otherwise also return inherited ones. Those reach
    // JavaScript through the prototype chain instead.
    //
    // 4.7's `GDType::EnumInfo` already pairs each constant name with its value; 4.6 stored the
    // names only, so the shim below restores the values from `constant_map`.
#if GODOT_4_8_OR_NEWER
    using EnumInfoCompat = GDType::EnumInfo;
#elif GODOT_4_7_OR_NEWER
    using EnumInfoCompat = GDType::EnumInfo;
#else
    struct EnumInfoCompat
    {
        StringName name;
        Vector<KeyValue<StringName, int64_t>> values;
        bool is_bitfield = false;
    };
#endif

    // same shape as `EnumInfoCompat`, for callers whose data does not come from `ClassDB`
    struct EnumInfoLocal
    {
        Vector<KeyValue<StringName, int64_t>> values;
        bool is_bitfield = false;
    };

    // pre-4.6 engines used `HashMap` instead of `AHashMap`.
#if GODOT_4_6_OR_NEWER
    using JsbConstantMap = AHashMap<StringName, int64_t>;
#else
    using JsbConstantMap = HashMap<StringName, int64_t>;
#endif

    inline jsb_force_inline const StringName& get_class_name(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_7_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        return p_class_info->gdtype->get_name();
#else
        return p_class_info->name;
#endif
    }

    inline jsb_force_inline const StringName& get_class_super_name(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_7_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        return p_class_info->gdtype->get_super_type_name();
#else
        return p_class_info->inherits;
#endif
    }

#if GODOT_4_8_OR_NEWER
    // 4.8 把常量表拆掉了：每个整数常量是成员表（members()）里一条带类型标记的记录，
    // 没有现成的 map 可以返回，只能现扫一遍建出来。传值返回，调用方照旧接住迭代。
    inline JsbConstantMap get_class_constants(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
        CRASH_COND(p_class_info->gdtype == nullptr);
        JsbConstantMap constants;
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            if (pair.value.type == GDType::Member::Type::INTEGER_CONSTANT)
            {
                constants.insert(pair.key, pair.value.payload.integer_constant.value);
            }
        }
        return constants;
    }
#elif GODOT_4_7_OR_NEWER
    inline jsb_force_inline const JsbConstantMap& get_class_constants(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
        CRASH_COND(p_class_info->gdtype == nullptr);
        return p_class_info->gdtype->get_integer_constant_map(true);
    }
#else
    inline jsb_force_inline const JsbConstantMap& get_class_constants(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
        return p_class_info->constant_map;
    }
#endif

    inline jsb_force_inline size_t get_class_enum_count(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        size_t count = 0;
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            count += pair.value.type == GDType::Member::Type::ENUM ? 1 : 0;
        }
        return count;
#elif GODOT_4_7_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        return p_class_info->gdtype->get_enum_map(true).size();
#else
        return p_class_info->enum_map.size();
#endif
    }

    inline jsb_force_inline size_t get_class_signal_count(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        size_t count = 0;
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            count += pair.value.type == GDType::Member::Type::SIGNAL ? 1 : 0;
        }
        return count;
#elif GODOT_4_7_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        return p_class_info->gdtype->get_signal_map(true).size();
#else
        return p_class_info->signal_map.size();
#endif
    }

    // p_callable: void (const StringName& p_name, const MethodInfo& p_info)
    template <typename TCallable>
    jsb_force_inline void for_each_class_signal(const ClassDB::ClassInfo* p_class_info, const TCallable& p_callable)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            if (pair.value.type == GDType::Member::Type::SIGNAL)
            {
                const MethodInfo* signal = pair.value.payload.signal;
                CRASH_COND(signal == nullptr);
                p_callable(pair.key, *signal);
            }
        }
#elif GODOT_4_7_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        for (const KeyValue<StringName, const MethodInfo*>& pair : p_class_info->gdtype->get_signal_map(true))
        {
            CRASH_COND(pair.value == nullptr);
            p_callable(pair.key, *pair.value);
        }
#else
        for (const KeyValue<StringName, MethodInfo>& pair : p_class_info->signal_map)
        {
            p_callable(pair.key, pair.value);
        }
#endif
    }

    // p_callable: void (const StringName& p_enum_name, const EnumInfoCompat& p_enum_info)
    template <typename TCallable>
    jsb_force_inline void for_each_class_enum(const ClassDB::ClassInfo* p_class_info, const TCallable& p_callable)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            if (pair.value.type == GDType::Member::Type::ENUM)
            {
                const GDType::EnumInfo* enum_info = pair.value.payload.enum_info;
                CRASH_COND(enum_info == nullptr);
                p_callable(pair.key, *enum_info);
            }
        }
#elif GODOT_4_7_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        for (const KeyValue<StringName, const GDType::EnumInfo*>& pair : p_class_info->gdtype->get_enum_map(true))
        {
            CRASH_COND(pair.value == nullptr);
            p_callable(pair.key, *pair.value);
        }
#else
        for (const KeyValue<StringName, ClassDB::ClassInfo::EnumInfo>& pair : p_class_info->enum_map)
        {
            EnumInfoCompat enum_info;
            enum_info.name = pair.key;
            enum_info.is_bitfield = pair.value.is_bitfield;
            for (const StringName& constant_name : pair.value.constants)
            {
                const int64_t* constant_value = p_class_info->constant_map.getptr(constant_name);
                CRASH_COND(constant_value == nullptr);
                enum_info.values.append(KeyValue<StringName, int64_t>(constant_name, *constant_value));
            }
            p_callable(pair.key, enum_info);
        }
#endif
    }

    inline jsb_force_inline size_t get_class_method_count(const ClassDB::ClassInfo* p_class_info)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        size_t count = 0;
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            count += pair.value.type == GDType::Member::Type::METHOD ? 1 : 0;
        }
        return count;
#else
        return p_class_info->method_map.size();
#endif
    }

    // p_callable: void (const StringName& p_name, const MethodBind* p_method)
    template <typename TCallable>
    jsb_force_inline void for_each_class_method(const ClassDB::ClassInfo* p_class_info, const TCallable& p_callable)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            if (pair.value.type == GDType::Member::Type::METHOD)
            {
                const MethodBind* method = pair.value.payload.method;
                CRASH_COND(method == nullptr);
                p_callable(pair.key, method);
            }
        }
#else
        for (const KeyValue<StringName, MethodBind*>& pair : p_class_info->method_map)
        {
            p_callable(pair.key, pair.value);
        }
#endif
    }

    // 把一个属性的 getter/setter 信息收拢成旧版 `ClassDB::PropertySetGet` 的样子，
    // 调用方不必感知版本差异。4.8 不再单独存 getter/setter 方法名，从 MethodBind 里补回来。
    struct PropertySetGetCompat
    {
        int index = -1;
        StringName setter;
        StringName getter;
        MethodBind* _setptr = nullptr;
        MethodBind* _getptr = nullptr;
        Variant::Type type = Variant::NIL;
        const PropertyInfo* property_info = nullptr;
    };

    // p_callable: void (const StringName& p_name, const PropertySetGetCompat& p_getset)
    template <typename TCallable>
    jsb_force_inline void for_each_class_property(const ClassDB::ClassInfo* p_class_info, const TCallable& p_callable)
    {
        CRASH_COND(p_class_info == nullptr);
#if GODOT_4_8_OR_NEWER
        CRASH_COND(p_class_info->gdtype == nullptr);
        for (const KeyValue<StringName, GDType::Member>& pair : p_class_info->gdtype->members(true))
        {
            if (pair.value.type != GDType::Member::Type::PROPERTY)
            {
                continue;
            }
            const GDType::Member::Property& property = pair.value.payload.property;
            PropertySetGetCompat getset;
            getset.index = property.index;
            getset._setptr = const_cast<MethodBind*>(property.setter);
            getset._getptr = const_cast<MethodBind*>(property.getter);
            if (property.setter)
            {
                getset.setter = property.setter->get_name();
            }
            if (property.getter)
            {
                getset.getter = property.getter->get_name();
            }
            if (property.property_info)
            {
                getset.property_info = property.property_info;
                getset.type = property.property_info->type;
            }
            p_callable(pair.key, getset);
        }
#else
        for (const KeyValue<StringName, ClassDB::PropertySetGet>& pair : p_class_info->property_setget)
        {
            PropertySetGetCompat getset;
            getset.index = pair.value.index;
            getset.setter = pair.value.setter;
            getset.getter = pair.value.getter;
            getset._setptr = pair.value._setptr;
            getset._getptr = pair.value._getptr;
            getset.type = pair.value.type;
            getset.property_info = p_class_info->property_map.getptr(pair.key);
            p_callable(pair.key, getset);
        }
#endif
    }
}
#endif // !JSB_GDEXTENSION

#endif
