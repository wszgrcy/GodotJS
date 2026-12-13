#include "jsb_class_info.h"
#include "jsb_object_bindings.h"
#include "jsb_type_convert.h"

//TODO it breaks the isolation of 'bridge'
#include "../weaver/jsb_script.h"

namespace jsb
{
#ifdef TOOLS_ENABLED
    void _parse_script_doc(v8::Isolate* isolate, const v8::Local<v8::Context>& context,
        const v8::MaybeLocal<v8::Value> holder, ScriptBaseDoc& r_doc)
    {
        if (v8::Local<v8::Value> tv; holder.IsEmpty() || !holder.ToLocal(&tv) || !tv->IsObject())
        {
            // invalid
        }
        else
        {
            const v8::Local<v8::Object> obj = tv.As<v8::Object>();
            Environment* environment = Environment::wrap(isolate);

            // (@deprecated)
            if (v8::Local<v8::Value> val; obj->Get(context, jsb_name(environment, deprecated)).ToLocal(&val) && val->IsString())
            {
                r_doc.is_deprecated = true;
                r_doc.deprecated_message = impl::Helper::to_string(isolate, val);
            }
            else
            {
                r_doc.is_deprecated = false;
            }
            // (@experimental)
            if (v8::Local<v8::Value> val; obj->Get(context, jsb_name(environment, experimental)).ToLocal(&val) && val->IsString())
            {
                r_doc.is_experimental = true;
                r_doc.experimental_message = impl::Helper::to_string(isolate, val);
            }
            else
            {
                r_doc.is_experimental = false;
            }
            // (@help)
            if (v8::Local<v8::Value> val; obj->Get(context, jsb_name(environment, help)).ToLocal(&val) && val->IsString())
            {
                r_doc.brief_description = impl::Helper::to_string(isolate, val);
            }
            else
            {
                r_doc.brief_description.clear();
            }
        }
    }
#endif

    //NOTE ensure the address of p_class_info being locked during this procedure
    bool _parse_script_class_iterate(v8::Isolate* isolate, const v8::Local<v8::Context>& p_context, const ScriptClassInfoPtr& p_class_info, const v8::Local<v8::Object>& class_obj)
    {
        Environment* environment = Environment::wrap(isolate);

        //TODO collect methods/signals/properties
        v8::Local<v8::Value> prototype_val;
        if (!class_obj->Get(p_context, jsb_name(environment, prototype)).ToLocal(&prototype_val) || !prototype_val->IsObject())
        {
            JSB_LOG(Warning, "(script-parser) class prototype is missing or invalid");
            return false;
        }
        const v8::Local<v8::Object> prototype = prototype_val.As<v8::Object>();

        jsb_check(prototype->IsObject());
        // reset CDO of the legacy JS class
        // p_class_info->js_default_object.Reset();

        // update the latest script class info
        p_class_info->native_class_name = environment->get_native_class(p_class_info->native_class_id)->name;
        jsb_check(internal::VariantUtil::is_valid_name(p_class_info->native_class_name));
        p_class_info->js_class.Reset(isolate, class_obj);
        {
            v8::Local<v8::Value> class_name_val;
            if (class_obj->Get(p_context, jsb_name(environment, name)).ToLocal(&class_name_val) && class_name_val->IsString())
            {
                p_class_info->js_class_name = environment->get_string_name(class_name_val.As<v8::String>());
            }
            else
            {
                p_class_info->js_class_name = StringName();
            }
        }
        p_class_info->methods.clear();
        p_class_info->signals.clear();
        p_class_info->properties.clear();
        p_class_info->rpc_config.clear();
        p_class_info->method_cache.clear();
        p_class_info->flags = ScriptClassFlags::None;

        JSB_LOG(VeryVerbose, "godot js class name %s (native: %s)", p_class_info->js_class_name, p_class_info->native_class_name);

#ifdef TOOLS_ENABLED
        // class doc
        v8::Local<v8::Map> doc_map;
        if (v8::Local<v8::Value> val; prototype->Get(p_context, jsb_symbol(environment, MemberDocMap)).ToLocal(&val) && val->IsMap())
        {
            doc_map = val.As<v8::Map>();
        }
        _parse_script_doc(isolate, p_context, prototype->Get(p_context, jsb_symbol(environment, Doc)), p_class_info->doc);
#endif

        // class rpc config
        v8::Local<v8::Map> rpc_config_map;
        if (v8::Local<v8::Value> val; prototype->Get(p_context, jsb_symbol(environment, ClassRPCConfig)).ToLocal(&val) && val->IsMap())
        {
            rpc_config_map = val.As<v8::Map>();
        }

        // methods
        {
            // const v8::Local<v8::Array> property_names = prototype->GetPropertyNames(p_context, v8::KeyCollectionMode::kOwnOnly, v8::PropertyFilter::ALL_PROPERTIES, v8::IndexFilter::kSkipIndices, v8::KeyConversionMode::kNoNumbers).ToLocalChecked();
            constexpr v8::PropertyFilter property_filter = v8::PropertyFilter::SKIP_SYMBOLS;
            v8::MaybeLocal<v8::Array> maybe_property_names = prototype->GetOwnPropertyNames(p_context, property_filter, v8::KeyConversionMode::kNoNumbers);
            if (maybe_property_names.IsEmpty())
            {
                JSB_LOG(Warning, "(script-parser) failed to enumerate class properties");
                return false;
            }
            const v8::Local<v8::Array> property_names = maybe_property_names.ToLocalChecked();

            const uint32_t len = property_names->Length();
            for (uint32_t index = 0; index < len; ++index)
            {
                v8::HandleScope loop_scope(isolate);
                v8::Local<v8::Value> prop_name_val;
                if (!property_names->Get(p_context, index).ToLocal(&prop_name_val) || !prop_name_val->IsString())
                {
                    continue;
                }
                const v8::Local<v8::Name> prop_name = prop_name_val.As<v8::Name>();
                const String name_s = impl::Helper::to_string(isolate, prop_name);
                if (name_s.is_empty() || name_s == "constructor") continue;

                // check property type with 'GetOwnPropertyDescriptor' instead of direct 'Get' to avoid triggering code execution
                v8::Local<v8::Value> prop_descriptor;
                if (prototype->GetOwnPropertyDescriptor(p_context, prop_name).ToLocal(&prop_descriptor) && prop_descriptor->IsObject())
                {
                    v8::Local<v8::Value> prop_val;
                    if (prop_descriptor.As<v8::Object>()->Get(p_context, jsb_name(environment, value)).ToLocal(&prop_val) && prop_val->IsFunction())
                    {
                        //TODO property categories
                        ScriptMethodInfo method_info = {};
#ifdef TOOLS_ENABLED
                        if (v8::Local<v8::Value> val; !doc_map.IsEmpty() && doc_map->Get(p_context, prop_name).ToLocal(&val) && val->IsObject())
                        {
                            _parse_script_doc(isolate, p_context, val, method_info.doc);
                        }
#endif // TOOLS_ENABLED
                        p_class_info->methods.insert((StringName) name_s, method_info);

                        // check rpc config
                        if (v8::Local<v8::Value> rpc_val;
                            !rpc_config_map.IsEmpty() && rpc_config_map->Get(p_context, prop_name).ToLocal(&rpc_val) && rpc_val->IsObject())
                        {
                            v8::Local<v8::Object> rpc_obj = rpc_val.As<v8::Object>();
                            Dictionary rpc_config;

                            // 字段要「写了且值的类型对」才算有效配置。以前只要键存在就直接强转：
                            // undefined 强转成数字得到的是随机值，引擎（SceneRPCInterface）拿到非法的
                            // rpc_mode/transfer_mode 会整条拒收这条 RPC，远程调用静默丢失，比这里报错难查得多。
                            // 类型不对的字段现在按「没写」跳过并记一条错误日志；键完全没写才是合法的省略，
                            // 由引擎按默认值兜底（与 GDScript @rpc 省略对应字段时的行为一致）。
                            auto log_bad_rpc_field = [&](const char* field, const v8::Local<v8::Value>& val)
                            {
                                String got = "other";
                                if (val.IsEmpty())
                                {
                                    got = "no value";
                                }
                                else if (val->IsUndefined())
                                {
                                    got = "undefined";
                                }
                                else if (val->IsNull())
                                {
                                    got = "null";
                                }
                                else if (val->IsBoolean())
                                {
                                    got = "boolean";
                                }
                                else if (val->IsNumber())
                                {
                                    got = "number";
                                }
                                else if (val->IsString())
                                {
                                    got = "string";
                                }
                                else if (val->IsObject())
                                {
                                    got = "object";
                                }
                                JSB_LOG(Error, "(script-parser) rpc config of method '%s': field '%s' is not valid (got %s); treated as not provided",
                                    name_s, field, got);
                            };

                            // 用 HasOwnProperty 而不是 Has：浏览器档的 V8 兼容层只提供前者；
                            // 配置对象是普通对象字面量，自有属性判断与全链判断结果相同，还更准。
                            // for `rpc_config[name]`, a StringName has an identical hash of it's underlying String
                            // and returns true for equality check. So, it's safe to use jsb_string_name here
                            if (rpc_obj->HasOwnProperty(p_context, jsb_name(environment, rpc_mode)).FromMaybe(false))
                            {
                                v8::Local<v8::Value> config_val;
                                int32_t rpc_mode_value = 0;
                                if (rpc_obj->Get(p_context, jsb_name(environment, rpc_mode)).ToLocal(&config_val)
                                    && config_val->IsNumber() && config_val->Int32Value(p_context).To(&rpc_mode_value))
                                {
                                    rpc_config[jsb_string_name(rpc_mode)] = rpc_mode_value;
                                }
                                else
                                {
                                    log_bad_rpc_field("rpc_mode", config_val);
                                }
                            }
                            if (rpc_obj->HasOwnProperty(p_context, jsb_name(environment, call_local)).FromMaybe(false))
                            {
                                v8::Local<v8::Value> config_val;
                                if (rpc_obj->Get(p_context, jsb_name(environment, call_local)).ToLocal(&config_val) && config_val->IsBoolean())
                                {
                                    rpc_config[jsb_string_name(call_local)] = config_val.As<v8::Boolean>()->Value();
                                }
                                else
                                {
                                    log_bad_rpc_field("call_local", config_val);
                                }
                            }
                            if (rpc_obj->HasOwnProperty(p_context, jsb_name(environment, transfer_mode)).FromMaybe(false))
                            {
                                v8::Local<v8::Value> config_val;
                                int32_t transfer_mode_value = 0;
                                if (rpc_obj->Get(p_context, jsb_name(environment, transfer_mode)).ToLocal(&config_val)
                                    && config_val->IsNumber() && config_val->Int32Value(p_context).To(&transfer_mode_value))
                                {
                                    rpc_config[jsb_string_name(transfer_mode)] = transfer_mode_value;
                                }
                                else
                                {
                                    log_bad_rpc_field("transfer_mode", config_val);
                                }
                            }
                            if (rpc_obj->HasOwnProperty(p_context, jsb_name(environment, channel)).FromMaybe(false))
                            {
                                v8::Local<v8::Value> config_val;
                                int32_t channel_value = 0;
                                if (rpc_obj->Get(p_context, jsb_name(environment, channel)).ToLocal(&config_val)
                                    && config_val->IsNumber() && config_val->Int32Value(p_context).To(&channel_value))
                                {
                                    rpc_config[jsb_string_name(channel)] = channel_value;
                                }
                                else
                                {
                                    log_bad_rpc_field("channel", config_val);
                                }
                            }
                            jsb_check(!p_class_info->rpc_config.has(name_s));
                            p_class_info->rpc_config[name_s] = rpc_config;
                        }
                        JSB_LOG(VeryVerbose, "... method %s", name_s);
                    }
                }
            }
        }

        // tool (@tool_)
        {
            const bool is_tool = class_obj->HasOwnProperty(p_context, jsb_symbol(environment, ClassToolScript)).FromMaybe(false);
            if (is_tool)
            {
                p_class_info->flags = (ScriptClassFlags::Type) (p_class_info->flags | ScriptClassFlags::Tool);
            }
        }

        // icon (@icon)
        {
            if (v8::Local<v8::Value> val; class_obj->Get(p_context, jsb_symbol(environment, ClassIcon)).ToLocal(&val))
            {
                p_class_info->icon = impl::Helper::to_string(isolate, val);
            }
        }

        // signals (@signal_)
        {
            v8::Local<v8::Value> val_test;
            if (prototype->Get(p_context, jsb_symbol(environment, ClassSignals)).ToLocal(&val_test) && val_test->IsArray())
            {
                v8::Local<v8::Array> collection = val_test.As<v8::Array>();
                const uint32_t len = collection->Length();
                for (uint32_t index = 0; index < len; ++index)
                {
                    v8::HandleScope loop_scope(isolate);
                    v8::Local<v8::Value> signal_name_js;
                    if (!collection->Get(p_context, index).ToLocal(&signal_name_js) || !signal_name_js->IsString())
                    {
                        continue;
                    }
                    const StringName signal_name = environment->get_string_name_cache().get_string_name(isolate, signal_name_js.As<v8::String>());
                    p_class_info->signals.insert(signal_name, {});

                    // instantiate a fake Signal property
                    //NOTE: we use JS string representation of signal name for info.Data() to avoid persistent StringNameID requirement.
                    //      therefore any cached string name could be cleaned up on demand (e.g. on memory low) without additional lifetime control.
                    v8::Local<v8::Function> signal_func = JSB_NEW_FUNCTION(p_context, ObjectReflectBindingUtil::_godot_object_signal_get, signal_name_js);
                    prototype->SetAccessorProperty(signal_name_js.As<v8::Name>(), signal_func);
                    JSB_LOG(VeryVerbose, "... signal %s", signal_name);
                }
            }
        }

        // properties (@export_)
        // detect all exported properties (which annotated with @export_)
        {
            v8::Local<v8::Value> val_test;
            if (prototype->Get(p_context, jsb_symbol(environment, ClassProperties)).ToLocal(&val_test) && val_test->IsArray())
            {
                const v8::Local<v8::Array> collection = val_test.As<v8::Array>();
                const uint32_t len = collection->Length();
                for (uint32_t index = 0; index < len; ++index)
                {
                    v8::HandleScope loop_scope(isolate);
                    v8::Local<v8::Value> element;
                    if (!collection->Get(p_context, index).ToLocal(&element))
                    {
                        continue;
                    }
                    const v8::Local<v8::Context>& context = p_context;
                    if (!element->IsObject())
                    {
                        continue;
                    }
                    v8::Local<v8::Object> obj = element.As<v8::Object>();
                    ScriptPropertyInfo property_info;
                    v8::Local<v8::Value> prop_name;
                    if (!obj->Get(context, jsb_name(environment, name)).ToLocal(&prop_name))
                    {
                        continue;
                    }
                    property_info.name = impl::Helper::to_string(isolate, prop_name); // string
                    v8::Local<v8::Value> type_val;
                    if (!obj->Get(context, jsb_name(environment, type)).ToLocal(&type_val))
                    {
                        continue;
                    }
                    int32_t type_int = 0;
                    if (!type_val->Int32Value(context).To(&type_int))
                    {
                        continue;
                    }
                    property_info.type = (Variant::Type) type_int; // int
                    property_info.hint = BridgeHelper::to_enum<PropertyHint>(context, obj->Get(context, jsb_name(environment, hint)), PROPERTY_HINT_NONE);
                    v8::Local<v8::Value> hint_string_val;
                    if (obj->Get(context, jsb_name(environment, hint_string)).ToLocal(&hint_string_val))
                    {
                        property_info.hint_string = impl::Helper::to_string(isolate, hint_string_val);
                    }
                    // usage 可以不写。V8 读对象上不存在的键会拿到 undefined，而 undefined 转整数是 0，
                    // 直接交给 to_enum 就会把「没写」当成「写了 0」，属性就只剩 SCRIPT_VARIABLE 一位。
                    // 存档与导出（把 .tres/.tscn 转成 .res/.scn）只保存带 PROPERTY_USAGE_STORAGE 的属性，
                    // 少了这一位，这些属性永远不会被写进文件。没写时沿用 ScriptPropertyInfo 的默认值。
                    if (v8::Local<v8::Value> usage_val; obj->Get(context, jsb_name(environment, usage)).ToLocal(&usage_val) && !usage_val->IsNullOrUndefined())
                    {
                        property_info.usage = BridgeHelper::to_enum<PropertyUsageFlags>(context, usage_val, PROPERTY_USAGE_DEFAULT);
                    }
                    property_info.usage = property_info.usage | PROPERTY_USAGE_SCRIPT_VARIABLE;

                    v8::Local<v8::Value> cache;

                    if (obj->Get(context, jsb_name(environment, cache)).ToLocal(&cache))
                    {
                        property_info.cache = cache->BooleanValue(isolate);
                    }

#ifdef TOOLS_ENABLED
                    if (v8::Local<v8::Value> val; !doc_map.IsEmpty() && doc_map->Get(p_context, prop_name).ToLocal(&val) && val->IsObject())
                    {
                        _parse_script_doc(isolate, p_context, val, property_info.doc);
                    }
#endif // TOOLS_ENABLED
                    p_class_info->properties.insert(property_info.name, property_info);
                    JSB_LOG(VeryVerbose, "... property %s: %s", property_info.name, Variant::get_type_name(property_info.type));
                }
            }
        }
        return true;
    }

    void ScriptClassInfo::instantiate(Environment* p_env, const StringName& p_module_id, const v8::Local<v8::Object>& p_self)
    {
        // 模块 id 就是脚本的资源路径，引的就是自己那份 Script
        const Ref<GodotJSScript> script = ResourceLoader::load(p_module_id);
        if (script.is_valid())
        {
            jsb_unused(script->can_instantiate()); // make it loaded immediately
            const ScriptInstance* script_instance = script->instance_and_native_object_create(p_self, p_env);
            jsb_unused(script_instance);
            jsb_check(script_instance);
        }
    }

    bool ScriptClassInfo::_parse_script_class(v8::Isolate* isolate, const v8::Local<v8::Context>& p_context, LoadedScript& p_script, const v8::Local<v8::Value>& p_exports)
    {
        const String& source_filepath = p_script.source_info.source_filepath;
        if (!p_script.is_script_module())
        {
            JSB_LOG(VeryVerbose, "(script-parser) non-res module %s", source_filepath);
            return false;
        }
        const v8::Local<v8::Value> exports = p_exports;
        if (!exports->IsObject())
        {
            JSB_LOG(VeryVerbose, "(script-parser) non-standard module %s", source_filepath);
            return false;
        }
        Environment* environment = Environment::wrap(isolate);
        v8::Local<v8::Value> default_val;
        if (!exports.As<v8::Object>()->Get(p_context, jsb_name(environment, default)).ToLocal(&default_val)
            || !default_val->IsObject())
        {
#if JSB_WITH_WEB
            JSB_LOG(VeryVerbose, "(script-parser) no default object %s", source_filepath);
#else
            JSB_LOG(VeryVerbose, "(script-parser) no default object %s", source_filepath);
#endif
            return false;
        }

        // the JS class object itself
        const v8::Local<v8::Object> class_obj = default_val.As<v8::Object>();
        v8::Local<v8::Value> class_id_val;
        if (!class_obj->Get(p_context, jsb_symbol(environment, ClassId)).ToLocal(&class_id_val) || !class_id_val->IsUint32())
        {
            // ignore a javascript which does not inherit from a native class (directly and indirectly both)
            JSB_LOG(VeryVerbose, "(script-parser) base class is non-godot object class %s", source_filepath);
            return false;
        }

        // unsafe
        const NativeClassID native_class_id = (NativeClassID) class_id_val.As<v8::Uint32>()->Value();
        jsb_check(internal::VariantUtil::is_valid_name(environment->get_native_class(native_class_id)->name));

        //TODO maybe we should always add new GodotJS class instead of refreshing the existing one (for simpler reloading flow, such as directly replacing prototype of a existing instance javascript object)
        ScriptClassInfoPtr existed_class_info = environment->find_script_class(p_script.script_class_id);
        if (!existed_class_info)
        {
            ScriptClassID script_class_id;
            existed_class_info = environment->add_script_class(script_class_id);
            p_script.script_class_id = script_class_id;
            existed_class_info->module_id = p_script.id;
        }

        // trick: save godot class id for convenience of getting it in JS class constructor
        if (!class_obj->Set(p_context, jsb_symbol(environment, ClassModuleId), environment->get_string_value(p_script.id)).FromMaybe(false))
        {
            JSB_LOG(Warning, "(script-parser) failed to set class module id for %s", source_filepath);
            return false;
        }

        v8::Local<v8::Value> prototype_val;
        if (!class_obj->Get(p_context, jsb_name(environment, prototype)).ToLocal(&prototype_val) || !prototype_val->IsObject())
        {
            JSB_LOG(Warning, "(script-parser) class prototype is missing for %s", source_filepath);
            return false;
        }
        v8::Local<v8::Value> base_proto_val;
        if (!prototype_val.As<v8::Object>()->Get(p_context, jsb_name(environment, __proto__)).ToLocal(&base_proto_val) || !base_proto_val->IsObject())
        {
            JSB_LOG(Warning, "(script-parser) base prototype is missing for %s", source_filepath);
            return false;
        }
        v8::Local<v8::Value> dt_base_obj_val;
        if (!base_proto_val.As<v8::Object>()->Get(p_context, jsb_name(environment, constructor)).ToLocal(&dt_base_obj_val) || !dt_base_obj_val->IsObject())
        {
            JSB_LOG(Warning, "(script-parser) base constructor is missing for %s", source_filepath);
            return false;
        }
        const v8::Local<v8::Object> dt_base_obj = dt_base_obj_val.As<v8::Object>();
        jsb_check(class_obj != dt_base_obj);

        v8::Local<v8::Value> dt_base_tag;
        if (!dt_base_obj->Get(p_context, jsb_symbol(environment, ClassModuleId)).ToLocal(&dt_base_tag))
        {
            JSB_LOG(Warning, "(script-parser) failed to read base class module id for %s", source_filepath);
            return false;
        }
        existed_class_info->base_script_module_id = dt_base_tag->IsString() ? environment->get_string_name(dt_base_tag.As<v8::String>()) : StringName();
        JSB_LOG(Verbose, "%s script %d inherits script module %s native: %d",
            source_filepath, p_script.script_class_id, existed_class_info->base_script_module_id, *native_class_id);

        jsb_check(existed_class_info->base_script_module_id != p_script.id);
        jsb_check(existed_class_info->module_id == p_script.id);
        existed_class_info->native_class_id = native_class_id;

        return _parse_script_class_iterate(isolate, p_context, existed_class_info, class_obj);
    }

}
