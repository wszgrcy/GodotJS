#include "jsb_editor_helper.h"

#include "../bridge/jsb_bridge_helper.h"
#include "../bridge/jsb_callable.h"
#include "../bridge/jsb_type_convert.h"
#include "../weaver/jsb_script.h"

#include "editor/gui/editor_toaster.h"
#include "scene/animation/animation_mixer.h"
#include "scene/resources/packed_scene.h"

// 4.7 changed the output container of the animation list getters
#if GODOT_4_7_OR_NEWER
    using AnimationNameList = LocalVector<StringName>;
#else
    using AnimationNameList = List<StringName>;
#endif

// The following enums must be kept in sync with jsb.editor.codegen.ts
enum class CodeGenType {
    ScriptNodeTypeDescriptor,
    ScriptResourceTypeDescriptor,
};
enum class DescriptorType {
    Godot,
    User,
    FunctionLiteral,
    ObjectLiteral,
    StringLiteral,
    NumericLiteral,
    BooleanLiteral,
    Union,
    Intersection,
    Conditional,
    Tuple,
    Infer,
    Mapped,
    Indexed,
};

bool GodotJSEditorHelper::_request_codegen(jsb::JSEnvironment& p_env, GodotJSScript* p_script, const Dictionary& p_request, Dictionary& p_result)
{
    v8::Isolate* isolate = p_env->get_isolate();
    v8::Local<v8::Context> context = p_env->get_context();

    p_script->load_module_if_missing();
    const String module_id = p_script->get_module_id();

    // 直读 require 的返回值：Node 缓存的就是同一个导出对象，不会多读一份
    v8::Local<v8::Value> module_exports;
    if (!p_env->require_module(module_id, module_exports))
    {
        JSB_LOG(Warning, "Codegen failed to load module script '%s'.", p_script->get_path());
        return false;
    }

    if (module_exports.IsEmpty() || !module_exports->IsObject())
    {
        return false;
    }

    const v8::Local<v8::Value> codegen_func_val = module_exports.As<v8::Object>()->Get(context, jsb_name(p_env, codegen)).ToLocalChecked();

    if (codegen_func_val.IsEmpty() || !codegen_func_val->IsFunction())
    {
        return false;
    }

    const v8::Local<v8::Function> codegen_func = codegen_func_val.As<v8::Function>();

    v8::Local<v8::Value> codegen_request_val;

    if (!jsb::TypeConvert::gd_var_to_js(isolate, context, p_request, codegen_request_val))
    {
        JSB_LOG(Error, "Codegen failed for module '%s': Failed to convert codegen request", module_id);
        return false;
    }

    jsb::impl::TryCatch try_catch(isolate);

    v8::Local<v8::Value> argv[] = { codegen_request_val };
    const v8::MaybeLocal<v8::Value> maybe_result = codegen_func->Call(context, v8::Undefined(isolate), std::size(argv), argv);

    if (try_catch.has_caught())
    {
        JSB_LOG(Error, "Codegen failed for module '%s': %s", module_id, jsb::BridgeHelper::get_exception(try_catch));
        return false;
    }

    v8::Local<v8::Value> result_val;
    Variant result;

    if (!maybe_result.ToLocal(&result_val) || !jsb::TypeConvert::js_to_gd_var(isolate, context, result_val, Variant::Type::DICTIONARY, result))
    {
        return false;
    }

    p_result = result;
    return true;
}

StringName GodotJSEditorHelper::_get_exposed_node_class_name(const StringName& class_name)
{
    StringName exposed_class_name = class_name;

    while (!jsb::internal::NamingUtil::is_original_class_exposed(exposed_class_name))
    {
        exposed_class_name = ClassDB::get_parent_class(exposed_class_name);
    }

    return jsb::internal::NamingUtil::get_class_name(exposed_class_name);
}

Dictionary GodotJSEditorHelper::_build_node_type_descriptor(jsb::JSEnvironment& p_env, Node* p_node, const String& p_scene_resource_path)
{
    Dictionary descriptor;
    Dictionary children;
    int child_count = p_node->get_child_count(true);

    for (int i = 0; i < child_count; i++)
    {
        Node* child = p_node->get_child(i, true);
        children[child->get_name()] = _build_node_type_descriptor(p_env, child);
    }

    ScriptInstance* script_instance = p_node->get_script_instance();
#if GODOT_4_8_OR_NEWER
    // 4.8 起 ScriptInstance::get_script() 返回裸指针 Script*，不用再解引用
    GodotJSScript* script = script_instance != nullptr ? Object::cast_to<GodotJSScript>(script_instance->get_script()) : nullptr;
#else
    GodotJSScript* script = script_instance != nullptr ? Object::cast_to<GodotJSScript>(*script_instance->get_script()) : nullptr;
#endif

    if (script != nullptr)
    {
        Dictionary codegen_request;
        codegen_request[jsb_string_name(type)] = (int32_t) CodeGenType::ScriptNodeTypeDescriptor;
        codegen_request[jsb_string_name(node)] = p_node;
        codegen_request[jsb_string_name(children)] = children;

        if (!_request_codegen(p_env, script, codegen_request, descriptor))
        {
            descriptor.clear();
        }
    }

    if (descriptor.is_empty())
    {
        // By default, only scene (and sub-scene) roots are typed with a user defined type. This ensures that classes are
        // able to use SceneNodes in their type declaration without illegally referencing their own type. Users can use
        // codegen to override this behavior.
        if (script == nullptr
            || p_node->get_scene_file_path().is_empty()
            || GodotJSScriptLanguage::get_singleton()->is_global_class_generic(script->get_path())
            || script->get_global_name().is_empty())
        {
            Dictionary object_literal;
            object_literal[jsb_string_name(type)] = (int32_t) DescriptorType::ObjectLiteral;
            object_literal[jsb_string_name(properties)] = children;

            Array generic_arguments;
            generic_arguments.push_back(object_literal);

            AnimationMixer *animation_mixer = Object::cast_to<AnimationMixer>(p_node);

            if (animation_mixer)
            {
                AnimationNameList library_names;
                animation_mixer->get_animation_library_list(&library_names);

                Dictionary animation_libraries_object_literal;
                Dictionary animation_libraries_properties;
                animation_libraries_object_literal[jsb_string_name(type)] = (int32_t) DescriptorType::ObjectLiteral;
                animation_libraries_object_literal[jsb_string_name(properties)] = animation_libraries_properties;

                for (const StringName &library_name : library_names)
                {
                    Ref<AnimationLibrary> library = animation_mixer->get_animation_library(library_name);

                    Array animation_names_union_array;

                    AnimationNameList animation_names;
                    library->get_animation_list(&animation_names);

                    for (const StringName& animation_name : animation_names)
                    {
                        Dictionary string_literal;
                        string_literal[jsb_string_name(type)] = (int32_t) DescriptorType::StringLiteral;
                        string_literal[jsb_string_name(value)] = animation_name;
                        animation_names_union_array.push_back(string_literal);
                    }

                    Dictionary animation_names_union;
                    animation_names_union[jsb_string_name(type)] = (int32_t) DescriptorType::Union;
                    animation_names_union["types"] = animation_names_union_array;

                    Array animation_generic_arguments;
                    animation_generic_arguments.push_back(animation_names_union);

                    Dictionary animation_library_descriptor;
                    animation_library_descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::Godot;
                    animation_library_descriptor[jsb_string_name(name)] = jsb::internal::NamingUtil::get_class_name("AnimationLibrary");
                    animation_library_descriptor[jsb_string_name(arguments)] = animation_generic_arguments;

                    animation_libraries_properties[library_name] = animation_library_descriptor;
                }

                generic_arguments.push_back(animation_libraries_object_literal);
            }

            descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::Godot;
            descriptor[jsb_string_name(name)] = GodotJSEditorHelper::_get_exposed_node_class_name(p_node->get_class_name());
            descriptor[jsb_string_name(arguments)] = generic_arguments;
        }
        else
        {
            descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::User;
            descriptor[jsb_string_name(name)] = script->get_global_name();
            descriptor[jsb_string_name(resource)] = script->get_path();
        }
    }

    // Optionally replace children literal with SceneNodes["path/to/scene.tscn"]
    if (!p_scene_resource_path.is_empty())
    {
        Variant arguments_var = descriptor[jsb_string_name(arguments)];

        if (arguments_var.is_array())
        {
            Array arguments = arguments_var;
            int argument_count = arguments.size();

            Dictionary children_descriptor;
            children_descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::ObjectLiteral;
            children_descriptor[jsb_string_name(properties)] = children;

            for (int i = 0; i < argument_count; i++)
            {
                Variant argument = arguments[i];

                if (argument.get_type() == Variant::Type::DICTIONARY && Dictionary(argument) == children_descriptor)
                {
                    Dictionary scene_nodes;
                    scene_nodes[jsb_string_name(type)] = (int32_t) DescriptorType::Godot;
                    scene_nodes[jsb_string_name(name)] = "SceneNodes";

                    Dictionary string_literal;
                    string_literal[jsb_string_name(type)] = (int32_t) DescriptorType::StringLiteral;
                    string_literal[jsb_string_name(value)] = p_scene_resource_path.substr(6); // Remove leading res://

                    Dictionary indexed_scene_nodes;
                    indexed_scene_nodes[jsb_string_name(type)] = (int32_t) DescriptorType::Indexed;
                    indexed_scene_nodes[jsb_string_name(base)] = scene_nodes;
                    indexed_scene_nodes[jsb_string_name(index)] = string_literal;

                    arguments[i] = indexed_scene_nodes;
                }
            }
        }
    }

    return descriptor;
}

// Similar logic to EditorNode::_dialog_display_load_error.
void GodotJSEditorHelper::_log_load_error(const String &p_file, const String &p_type, Error p_error)
{
    if (p_error)
    {
        switch (p_error)
        {
            case ERR_CANT_OPEN:
            {
                JSB_LOG(Error, "Can't open file '%s'. The file could have been moved or deleted.", p_file.get_file());
                break;
            }
            case ERR_PARSE_ERROR:
            {
                JSB_LOG(Error, "Error while parsing file '%s'.", p_file.get_file());
                break;
            }
            case ERR_FILE_CORRUPT:
            {
                JSB_LOG(Error, "%s file '%s' appears to be invalid/corrupt.", p_type, p_file.get_file());
                break;
            }
            case ERR_FILE_NOT_FOUND:
            {
                JSB_LOG(Error, "Missing file '%s' or one of its dependencies.", p_file.get_file());
                break;
            }
            case ERR_FILE_UNRECOGNIZED:
            {
                JSB_LOG(Error, "File '%s' is saved in a format that is newer than the formats supported by this version of Godot, so it can't be opened.", p_file.get_file());
                break;
            }
            default:
            {
                JSB_LOG(Error, "Error while loading file '%s'.", p_file.get_file());
                break;
            }
        }
    }
}

void GodotJSEditorHelper::_bind_methods()
{
    ClassDB::bind_static_method(jsb_typename(GodotJSEditorHelper), D_METHOD("show_toast", "text", "severity"), &GodotJSEditorHelper::show_toast);
    ClassDB::bind_static_method(jsb_typename(GodotJSEditorHelper), D_METHOD("get_resource_type_descriptor", "resource_path"), &GodotJSEditorHelper::get_resource_type_descriptor);
    ClassDB::bind_static_method(jsb_typename(GodotJSEditorHelper), D_METHOD("get_scene_nodes", "scene_path"), &GodotJSEditorHelper::get_scene_nodes);
}

Dictionary GodotJSEditorHelper::get_resource_type_descriptor(const String& p_path)
{
    Dictionary descriptor;
    Error err;
    Ref<Resource> resource = ResourceLoader::load(p_path, "", ResourceFormatLoader::CACHE_MODE_REUSE, &err);

    if (resource.is_null())
    {
        _log_load_error(p_path, "Resource", err);
        return descriptor;
    }

	PackedScene* scene = Object::cast_to<PackedScene>(resource.ptr());

    if (scene)
    {
        Node* instantiated_scene = scene->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE);
        if (!instantiated_scene)
        {
            JSB_LOG(Error, "Error instantiating scene from %s", p_path);
            return descriptor;
        }

        jsb::JSEnvironment env(instantiated_scene->get_scene_file_path(), true);

        Array generic_arguments;
        generic_arguments.push_back(_build_node_type_descriptor(env, instantiated_scene, p_path));

        descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::Godot;
        descriptor[jsb_string_name(name)] = "PackedScene";
        descriptor[jsb_string_name(arguments)] = generic_arguments;

        // 该节点从未加入场景树，这里直接销毁，否则每次 codegen 都会泄漏一份场景实例
        memdelete(instantiated_scene);

        return descriptor;
    }

    ScriptInstance* script_instance = resource->get_script_instance();
#if GODOT_4_8_OR_NEWER
    GodotJSScript* script = script_instance != nullptr ? Object::cast_to<GodotJSScript>(script_instance->get_script()) : nullptr;
#else
    GodotJSScript* script = script_instance != nullptr ? Object::cast_to<GodotJSScript>(*script_instance->get_script()) : nullptr;
#endif

    if (script != nullptr)
    {
        jsb::JSEnvironment env(resource->get_path(), true);

        Dictionary codegen_request;
        codegen_request[jsb_string_name(type)] = (int32_t) CodeGenType::ScriptResourceTypeDescriptor;
        codegen_request[jsb_string_name(resource)] = resource;

        if (_request_codegen(env, script, codegen_request, descriptor))
        {
            return descriptor;
        }
    }

    if (script == nullptr || GodotJSScriptLanguage::get_singleton()->is_global_class_generic(script->get_path()))
    {
        descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::Godot;
        descriptor[jsb_string_name(name)] = GodotJSEditorHelper::_get_exposed_node_class_name(resource->get_class_name());
    }
    else
    {
        String class_name = script->is_valid()
            ? static_cast<String>(script->get_global_name())
            : ResourceLoader::get_resource_script_class(p_path);

        if (class_name.is_empty())
        {
            descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::Godot;
            descriptor[jsb_string_name(name)] = jsb::internal::NamingUtil::get_class_name("Object");
        }
        else
        {
            descriptor[jsb_string_name(type)] = (int32_t) DescriptorType::User;
            descriptor[jsb_string_name(name)] = script->get_global_name();
            descriptor[jsb_string_name(resource)] = script->get_path();
        }
    }

    return descriptor;
}

Dictionary GodotJSEditorHelper::get_scene_nodes(const String& p_path)
{
    Error err;
    Ref<PackedScene> scene_data = ResourceLoader::load(p_path, "", ResourceFormatLoader::CACHE_MODE_REPLACE, &err);

    if (scene_data.is_null())
    {
        _log_load_error(p_path, "Resource", err);
        return Dictionary();
    }

    Node* instantiated_scene = scene_data->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE);

    if (!instantiated_scene)
    {
        JSB_LOG(Error, "Error instantiating scene from %s", p_path);
        return Dictionary();
    }

    jsb::JSEnvironment env(instantiated_scene->get_scene_file_path(), true);
    v8::Isolate* isolate = env->get_isolate();
    v8::HandleScope handle_scope(isolate);

    Dictionary nodes;
    int child_count = instantiated_scene->get_child_count(true);

    for (int i = 0; i < child_count; i++)
    {
        Node* child = instantiated_scene->get_child(i, true);
        nodes[child->get_name()] = _build_node_type_descriptor(env, child);
    }

    instantiated_scene->queue_free();

    return nodes;
}

void GodotJSEditorHelper::show_toast(const String& p_text, int p_severity)
{
    // 提示气泡控件是编辑器底栏建的，启动阶段和退出阶段它可能还不存在（或已被释放）。
    // 这时候直接解引用会把编辑器直接弄崩，所以退化成往日志里写一行。
    EditorToaster *toaster = EditorToaster::get_singleton();
    if (toaster == nullptr)
    {
        WARN_PRINT(vformat("GodotJS: %s", p_text));
        return;
    }

    toaster->popup_str(p_text, (EditorToaster::Severity) p_severity);
}
