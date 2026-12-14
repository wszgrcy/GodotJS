#include "jsb_script_language.h"

#include <iterator>

#include "jsb_monitor.h"
#include "../jsb_project_preset.h"
#include "../internal/jsb_internal.h"

#include "jsb_script.h"

#if JSB_WITH_WEB
#include "scene/main/node.h"
#include "scene/main/scene_tree.h"
#include "scene/resources/packed_scene.h"
#include "core/config/project_settings.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_uid.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#endif

#ifdef TOOLS_ENABLED
#include "../weaver-editor/templates/templates.gen.h"
#endif

GodotJSScriptLanguage* GodotJSScriptLanguage::singleton_ = nullptr;

namespace jsb
{
    void JSEnvironment::init()
    {
        if (is_shadow_ && !target_)
        {
            target_ = GodotJSScriptLanguage::get_singleton()->create_shadow_environment();
        }
    }

    JSEnvironment::JSEnvironment(const String& p_path_hint, bool p_is_shadow_allowed)
    {
        target_ = jsb::Environment::_access();
        if (target_)
        {
            is_shadow_ = false;
        }
        else
        {
            jsb_ensuref(p_is_shadow_allowed, "no available Environment on thread %d for %s: %s", Thread::get_caller_id(), jsb_typename(GodotJSScript), p_path_hint);
            is_shadow_ = true;
        }
    }

    JSEnvironment::~JSEnvironment()
    {
        if (is_shadow_ && target_)
        {
            // 后台线程没有帧循环，这里每用完一次就替这份环境推一帧，把排着的微任务、node 的 libuv
            // 任务与定时器清掉（不然脚本里 import() 之后的那半段永远等不到人兑现），node 到这一步
            // 才判定出来的未处理拒结也是在这一帧里报出来的。
            target_->advance_one_frame();
            GodotJSScriptLanguage::get_singleton()->destroy_shadow_environment(target_);
        }
    }
}

GodotJSScriptLanguage::GodotJSScriptLanguage()
{
    JSB_BENCHMARK_SCOPE(GodotJSScriptLanguage, Construct);
    jsb_check(!singleton_);
    singleton_ = this;
    // 基类允许写成限定名（`extends gd.Node3D`），取最后一段作为基类名，否则会把命名空间 `gd` 当成基类。
    // 非捕获组不改变捕获组的数量，调用处仍按原来的组号取值。
    js_class_name_matcher1_ = RegEx::create_from_string(R"(\s*exports.default\s*=\s*class\s*(\w+)\s+extends\s+(?:\w+\.)*(\w+))");
    js_class_name_matcher2_ = RegEx::create_from_string(R"(\s*exports.default\s*=\s*(\w+)\s*;?)");
    // 打包器产出的默认导出：`export { Name as default }`（可以带其它导出项）。
    js_class_name_matcher3_ = RegEx::create_from_string(R"(export\s*\{[^{}]*\b(\w+)\s+as\s+default\b[^{}]*\})");
    ts_class_name_matcher_ = RegEx::create_from_string(R"(\s*(@[tT]ool\s*\(\s*\)\s*\n*\s*)?export\s+default\s+class\s+(\w+)(\s*<)?[^\n]*(?:>|\s+)extends\s+(?:\w+\.)*(\w+))");
    jsb::internal::StringNames::create();
}

GodotJSScriptLanguage::~GodotJSScriptLanguage()
{
    jsb::internal::StringNames::free();
    jsb_check(singleton_ == this);
    singleton_ = nullptr;

    //TODO manage script list in a safer way (access and ref with script.id)
    MutexLock lock(mutex_);
    while (SelfList<GodotJSScript>* script_el = script_list_.first())
    {
        script_el->remove_from_list();
    }
}

void GodotJSScriptLanguage::init()
{
    if (once_inited_) return;

    JSB_BENCHMARK_SCOPE(GodotJSScriptLanguage, init);
    once_inited_ = true;
    JSB_LOG(Verbose, "Runtime: %s", JSB_IMPL_VERSION_STRING);
    JSB_LOG(VeryVerbose, "jsb lang init");

    jsb::Environment::CreateParams params;
    params.initial_class_slots = (int) ClassDB::classes.size() + JSB_MASTER_INITIAL_CLASS_EXTRA_SLOTS;
    params.initial_object_slots = JSB_MASTER_INITIAL_OBJECT_SLOTS;
    params.initial_script_slots = JSB_MASTER_INITIAL_SCRIPT_SLOTS;
    params.debugger_port = jsb::internal::Settings::get_debugger_port();
    params.thread_id = Thread::get_caller_id();

    // main environment
    environment_ = std::make_shared<jsb::Environment>(params);
    environment_->init();

    if (const String entry_script_path = jsb::internal::Settings::get_entry_script_path();
        !entry_script_path.is_empty())
    {
        environment_->load(entry_script_path);
    }

#if JSB_DEBUG
    if (jsb::compat::Performance::get_singleton()) monitor_ = memnew(GodotJSMonitor);
#endif

#if JSB_WITH_WEB
    // 浏览器里的脚本模块只能由浏览器自己去取（原生 ES 模块），而项目脚本开头就要 `extends` 引擎里的类，
    // 那些类要到引擎的 main 跑起来之后才有 —— 所以模块只能在引擎启动这段时间里并行取，取齐之前引擎不能碰脚本。
    // 这里先把入口场景换成导出器准备的那份空场景，取齐了（frame 里问）再切回去。
    // 包里没那层准备（导出器没跑）就什么都不做，启动流程跟以前一模一样。
    const String main_scene = GLOBAL_GET("application/run/main_scene");
    if (!main_scene.is_empty() && jsb::web_module_boot_start(environment_.get()))
    {
        // 入口场景写成 uid:// 的时候先换成路径，后面切场景只认路径
        web_boot_main_scene_ = ResourceUID::ensure_path(main_scene);
        ProjectSettings::get_singleton()->set("application/run/main_scene", String(jsb::kWebBootScenePath));
        web_boot_state_ = jsb::WebModuleBootState::kLoading;

        // 引擎接着就要建自动加载（Main::start 里就在这一步后面），可现在浏览器还没把模块取回来，
        // 自动加载脚本必然加载不了，而加载不了的自动加载引擎不会重试。先把清单摘下来寄存，
        // 取齐了再挂回去（见 resume_after_web_boot）。
        const HashMap<StringName, ProjectSettings::AutoloadInfo>& autoloads = ProjectSettings::get_singleton()->get_autoload_list();
        Vector<StringName> autoload_names;
        for (const KeyValue<StringName, ProjectSettings::AutoloadInfo>& E : autoloads)
        {
            web_pending_autoloads_.push_back(E.value);
            autoload_names.push_back(E.key);
        }
        // 边遍历边删会让上面的迭代器失效，名字先收齐再摘
        for (const StringName& name : autoload_names)
        {
            ProjectSettings::get_singleton()->remove_autoload(name);
        }
    }
#endif
}

void GodotJSScriptLanguage::finish()
{
    jsb_check(once_inited_);
#if JSB_DEBUG
    if (monitor_) memdelete(monitor_);
#endif
    once_inited_ = false;
    environment_->dispose();
    environment_.reset();
    {
        std::vector<ShadowEnvironment> shadow_environments;
        {
            MutexLock shadow_lock(shadow_mutex_);
            shadow_environments = shadow_environments_;
            shadow_environments_.clear();
        }
        for (const ShadowEnvironment& env : shadow_environments)
        {
            env.holder->dispose();
        }
    }
    JSB_LOG(VeryVerbose, "jsb lang finish");
}

void GodotJSScriptLanguage::frame()
{
    // 定时器时钟由 Environment 自己按墙上时钟推进，这里只负责每帧推一次。
    environment_->update();

#if JSB_WITH_WEB
    if (web_boot_state_ == jsb::WebModuleBootState::kLoading)
    {
        String error;
        web_boot_state_ = jsb::web_module_boot_poll(environment_.get(), &error);
        if (web_boot_state_ == jsb::WebModuleBootState::kReady)
        {
            resume_after_web_boot();
        }
        else if (web_boot_state_ == jsb::WebModuleBootState::kFailed)
        {
            // 清单都没读到，入口场景多半也跑不起来；照旧切过去，让它把原因报在画面上，
            // 比停在那份空场景里什么也看不到好查。
            ERR_PRINT(vformat("GodotJS: preloading the project's modules failed (%s), starting the main scene anyway", error));
            resume_after_web_boot();
        }
    }
#endif
#if JSB_DEBUG
    {
        MutexLock lock(mutex_);
        if (profile_info_map_.enabled)
        {
            for (auto& class_kv : profile_info_map_.classes)
            {
                for (auto& method_kv : class_kv.value.methods)
                {
                    method_kv.value.last_frame_calls = method_kv.value.frame_calls;
                    method_kv.value.last_frame_time = method_kv.value.frame_time;
                    method_kv.value.frame_calls = 0;
                    method_kv.value.frame_time = 0;
                }
            }
        }
    }
#endif
}

#if JSB_WITH_WEB
void GodotJSScriptLanguage::resume_after_web_boot()
{
    web_boot_state_ = jsb::WebModuleBootState::kNotStarted;

    // 引擎自带那几份模块（`jsb.core` 这些）现在浏览器取到了，补上：
    // 环境初始化时它们还没到，那一步在浏览器构建里跳过了（见 Environment::init）。
    if (const Error err = environment_->ensure_runtime_entry_modules(); err != OK)
    {
        ERR_PRINT("GodotJS: the engine's own runtime modules are still not available after preloading");
    }

    // 自动加载：引擎启动时脚本还没到，那几条要么没建起来、要么建了个空壳，
    // 这里把缺的补上（建法跟 Main::start 里那一段一致），再把入口场景还回去。
    SceneTree* scene_tree = Object::cast_to<SceneTree>(OS::get_singleton()->get_main_loop());
    if (scene_tree == nullptr)
    {
        ERR_PRINT("GodotJS: the main loop is not a SceneTree, cannot start the main scene after preloading the modules");
        web_boot_main_scene_ = String();
        return;
    }

    // 把寄存的自动加载清单挂回去，下面照着引擎的建法挨个建出来
    for (const ProjectSettings::AutoloadInfo& info : web_pending_autoloads_)
    {
        ProjectSettings::get_singleton()->add_autoload(info);
    }
    web_pending_autoloads_.clear();

    const HashMap<StringName, ProjectSettings::AutoloadInfo>& autoloads = ProjectSettings::get_singleton()->get_autoload_list();
    for (const KeyValue<StringName, ProjectSettings::AutoloadInfo>& E : autoloads)
    {
        const ProjectSettings::AutoloadInfo& info = E.value;
        if (scene_tree->get_root()->get_node_or_null(NodePath(info.name)) != nullptr)
        {
            continue; // 引擎启动时已经建好了
        }
        Node* node = instantiate_autoload(info.path);
        if (node == nullptr)
        {
            continue; // 具体原因已经在 ResourceLoader 那边报过了
        }
        node->set_name(info.name);
        if (info.is_singleton)
        {
            for (int i = 0; i < ScriptServer::get_language_count(); ++i)
            {
                ScriptServer::get_language(i)->add_global_constant(info.name, node);
            }
        }
        scene_tree->get_root()->add_child(node);
    }

    // 把入口场景还回去：后面再有人问项目设置，看到的应该是项目自己写的那份
    ProjectSettings::get_singleton()->set("application/run/main_scene", web_boot_main_scene_);
    if (const Error err = scene_tree->change_scene_to_file(web_boot_main_scene_); err != OK)
    {
        ERR_PRINT(vformat("GodotJS: cannot start the main scene '%s'", web_boot_main_scene_));
    }
    web_boot_main_scene_ = String();
}

/** 照着 Main::start 里自动加载那一段的写法建一个自动加载节点（这里只补脚本那类） */
Node* GodotJSScriptLanguage::instantiate_autoload(const String& p_path)
{
    Node* node = nullptr;
    if (ResourceLoader::get_resource_type(p_path) == "PackedScene")
    {
        Ref<PackedScene> scene;
        scene.instantiate();
        scene->set_path(ResourceUID::ensure_path(p_path));
        scene->reload_from_file();
        if (scene.is_valid())
        {
            node = scene->instantiate();
        }
    }
    else
    {
        const Ref<Resource> res = ResourceLoader::load(p_path);
        const Ref<Script> script_res = res;
        if (script_res.is_valid())
        {
            const StringName base_type = script_res->get_instance_base_type();
            if (!ClassDB::is_parent_class(base_type, "Node"))
            {
                ERR_PRINT(vformat("GodotJS: cannot start the autoload '%s', the script does not inherit from Node", p_path));
                return nullptr;
            }
            Object* obj = ClassDB::instantiate(base_type);
            node = Object::cast_to<Node>(obj);
            if (node != nullptr)
            {
                node->set_script(script_res);
            }
        }
    }
    if (node == nullptr)
    {
        ERR_PRINT(vformat("GodotJS: cannot start the autoload '%s'", p_path));
    }
    return node;
}
#endif

struct JavaScriptControlFlowKeywords
{
    HashSet<String> values;
    jsb_force_inline JavaScriptControlFlowKeywords()
    {
        constexpr static const char* _keywords[] =
        {
            "if", "else", "switch", "case", "do", "while", "for", "foreach",
            "return", "break", "continue",
            "try", "throw", "catch", "finally",
        };
        for (size_t index = 0; index < ::std::size(_keywords); ++index)
        {
            values.insert(_keywords[index]);
        }
    }
};

bool GodotJSScriptLanguage::is_control_flow_keyword(ConstStringRefCompat p_keyword) const
{
    static JavaScriptControlFlowKeywords collection;
    return collection.values.has(p_keyword);
}

Vector<String> GodotJSScriptLanguage::get_reserved_words() const
{
    return Vector<String> {
        "return", "function", "interface", "class", "let", "break", "as", "any", "switch", "case", "if", "enum",
        "throw", "else", "var", "number", "string", "get", "module", "instanceof", "typeof", "public", "private",
        "while", "void", "null", "super", "this", "new", "in", "await", "async", "extends", "static",
        "package", "implements", "interface", "continue", "yield", "const", "export", "finally", "for",
        "import", "byte", "delete", "goto",
        "default",
    };
}

#if GODOT_4_5_OR_NEWER
Vector<String> GodotJSScriptLanguage::get_doc_comment_delimiters() const
{
    return Vector<String> { "///" };
}

Vector<String> GodotJSScriptLanguage::get_comment_delimiters() const
{
    return Vector<String> { "//", "/* */" };
}

Vector<String> GodotJSScriptLanguage::get_string_delimiters() const
{
    return Vector<String> { "' '", "\" \"", "` `" };
}
#else
void GodotJSScriptLanguage::get_reserved_words(List<String>* p_words) const
{
    for (String keyword : get_reserved_words())
    {
        p_words->push_back(keyword);
    }
}

void GodotJSScriptLanguage::get_doc_comment_delimiters(List<String>* p_delimiters) const
{
    p_delimiters->push_back("///");
}

void GodotJSScriptLanguage::get_comment_delimiters(List<String>* p_delimiters) const
{
    p_delimiters->push_back("//");
    p_delimiters->push_back("/* */");
}

void GodotJSScriptLanguage::get_string_delimiters(List<String>* p_delimiters) const
{
    p_delimiters->push_back("' '");
    p_delimiters->push_back("\" \"");
    p_delimiters->push_back("` `");
}
#endif

#if !GODOT_4_7_OR_NEWER
Script* GodotJSScriptLanguage::create_script() const
{
    return memnew(GodotJSScript);
}
#endif

#if GODOT_4_8_OR_NEWER && defined(TOOLS_ENABLED)
bool GodotJSEditorLanguage::validate(const String& p_code, const String& p_path, List<ScriptError>* r_errors, List<Warning>* r_warnings, List<String>* r_functions, HashSet<int>* r_safe_lines) const
{
    GodotJSScriptLanguage* self = GodotJSScriptLanguage::get_singleton();
    if (self && self->environment_ && self->environment_->validate_script(p_path))
    {
        return true;
    }

    //TODO parse error info
    ScriptError err;
    err.start_line = 0;
    err.message = "NOT_IMPLEMENTED";
    if (r_errors)
    {
        r_errors->push_back(err);
    }
    return false;
}

EditorLanguage* GodotJSScriptLanguage::get_editor_language()
{
    // 引擎约定这里不能返回 nullptr；实现无状态，给一个常驻实例就够。
    static GodotJSEditorLanguage editor_language;
    return &editor_language;
}
#elif !GODOT_4_8_OR_NEWER
bool GodotJSScriptLanguage::validate(const String& p_script, const String& p_path, List<String>* r_functions, List<ScriptError>* r_errors, List<Warning>* r_warnings, HashSet<int>* r_safe_lines) const
{
    if (environment_->validate_script(p_path))
    {
        return true;
    }

    //TODO parse error info
    ScriptError err;
    err.line = 0;
    err.column = 0;
    err.message = "NOT_IMPLEMENTED";
    r_errors->push_back(err);
    return false;
}
#endif

Ref<Script> GodotJSScriptLanguage::make_template(const String& p_template, const String& p_class_name, const String& p_base_class_name) const
{
    Ref<GodotJSScript> spt;
    spt.instantiate();
    String processed_template = p_template;
    processed_template = processed_template.replace("_BASE_", p_base_class_name)
                                 .replace("_CLASS_SNAKE_CASE_", jsb::internal::VariantUtil::to_snake_case_id(p_class_name))
                                 .replace("_CLASS_", jsb::internal::VariantUtil::to_pascal_case_id(p_class_name))
                                 .replace("_TS_", jsb::internal::Settings::get_indentation());
    spt->set_source_code(processed_template);
    return spt;
}

Vector<ScriptLanguage::ScriptTemplate> GodotJSScriptLanguage::get_built_in_templates(ConstStringNameRefCompat p_object)
{
    Vector<ScriptTemplate> templates;
#ifdef TOOLS_ENABLED
    for (int i = 0; i < TEMPLATES_ARRAY_SIZE; i++) {
        if (TEMPLATES[i].inherit == p_object) {
            templates.append(TEMPLATES[i]);
        }
    }
#endif
    return templates;
}

#if GODOT_4_3_OR_NEWER
#if GODOT_4_8_OR_NEWER
void GodotJSScriptLanguage::reload_scripts(const Array& p_scripts)
#else
void GodotJSScriptLanguage::reload_scripts(const Array& p_scripts, bool p_soft_reload)
#endif
{
    JSB_LOG(Verbose, "TODO [GodotJSScriptLanguage::reload_scripts] NOT IMPLEMENTED");
}

void GodotJSScriptLanguage::profiling_set_save_native_calls(bool p_enable)
{
    JSB_LOG(Verbose, "TODO [GodotJSScriptLanguage::profiling_set_save_native_calls] NOT IMPLEMENTED");
}
#endif

void GodotJSScriptLanguage::reload_all_scripts()
{
    //TODO temporarily ignored because it's only called from `RemoteDebugger`
    JSB_LOG(Verbose, "TODO [GodotJSScriptLanguage::reload_all_scripts] temporarily ignored because it's only called from `RemoteDebugger`");
}

#if GODOT_4_8_OR_NEWER
void GodotJSScriptLanguage::reload_tool_script(const Ref<Script>& p_script)
#else
void GodotJSScriptLanguage::reload_tool_script(const Ref<Script>& p_script, bool p_soft_reload)
#endif
{
    //TODO temporarily ignored because it's only called from `ResourceSaver` (we usually write typescripts in vscode)
    JSB_LOG(Verbose, "TODO [GodotJSScriptLanguage::reload_tool_script] temporarily ignored because it's only called from `ResourceSaver` (we usually write typescripts in vscode)");
}

#if !GODOT_4_8_OR_NEWER
void GodotJSScriptLanguage::get_recognized_extensions(List<String>* p_extensions) const
{
    // `.ts` 与 `.js` 同构：都是直接运行、直接挂在节点上的脚本源文件。
    p_extensions->push_back(JSB_TYPESCRIPT_EXT);
    p_extensions->push_back(JSB_JAVASCRIPT_EXT);
    p_extensions->push_back(JSB_COMMONJS_EXT);
    p_extensions->push_back(JSB_MODULE_EXT);
}
#endif


#if GODOT_4_4_OR_NEWER
String GodotJSScriptLanguage::get_global_class_name(const String &p_path, String *r_base_type, String *r_icon_path, bool *r_is_abstract, bool *r_is_tool) const
#else
String GodotJSScriptLanguage::get_global_class_name(const String& p_path, String* r_base_type, String* r_icon_path) const
#endif
{
    // GodotJSScript implementation do not really support threaded access for now.
    // So, we can not load the script module in-place because `get_global_class_name` could be called from EditorFileSystem (background) scan.
    // And for simplicity, we use regex to extract the class name from the source code instead of using ANTLR or similar.
    // Please follow the rules of the class name declaration in the source code.
    //     * `.ts` 源文件: `export default class ClassName extends BaseClassName`
    //     * `.js` / `.cjs`（CommonJS 写法）: `class ClassName extends BaseClassName` and `exports.default = ClassName` (with or without `;`)
    //     * `.mjs`（原生 ESM）: 与 .ts 同形，`export default class ClassName extends BaseClassName`
    //     * 打包器（esbuild 等）产出的 .mjs: `var ClassName = class extends BaseClassName {}` + `export { ClassName as default }`
    //
    // 基类可以写成限定名（`extends gd.Node3D`），只取最后一段。

    // And, we do not support `r_is_abstract` here, please define all abstract class by not exporting it as `default`.
    // It should be equivalent and enough for TS/JS since we do not rely on GodotJSScript to use abstract classes in TS/JS sources.

    Error err;
    const Ref<FileAccess> file_access = FileAccess::open(p_path, FileAccess::READ, &err);
    if (err)
    {
        return String();
    }

    const String source = file_access->get_as_utf8_string();

    // `.d.ts` 里只有类型声明，里面出现的 class 不是可运行的脚本类，不参与全局类登记。
    if (p_path.ends_with("." JSB_DTS_EXT))
    {
        return String();
    }

    // `.ts` 与 `.js` / `.cjs` / `.mjs` 现在都是源文件，但类声明的写法不同，按扩展名分别匹配。
    if (p_path.ends_with("." JSB_TYPESCRIPT_EXT))
    {
        jsb_check(!ts_class_name_matcher_.is_null());

        Ref<RegExMatch> match = ts_class_name_matcher_->search(source);
        if (match.is_valid() && match->get_group_count() == 4)
        {
#if GODOT_4_4_OR_NEWER
            if (r_is_tool) *r_is_tool = match->get_string(1).size() > 0;
#endif

            const String class_name = match->get_string(2);
            if (r_base_type) *r_base_type = match->get_string(4);
            return class_name;
        }
    }
    else if (jsb::internal::PathUtil::is_recognized_script_extension(p_path))
    {
        // check if the class id defined in a single line (export default class ClassName extends BaseClassName)
        jsb_check(!js_class_name_matcher1_.is_null());
        const Ref<RegExMatch> match1 = js_class_name_matcher1_->search(source);
        if (match1.is_valid() && match1->get_group_count() == 2)
        {
            const String class_name = match1->get_string(1);
            if (r_base_type) *r_base_type = match1->get_string(2);
            return class_name;
        }

        // otherwise, it probably defined in separated lines (firstly, check 'class ClassName extends BaseClassName')
        jsb_check(!js_class_name_matcher2_.is_null());
        const Ref<RegExMatch> match2 = js_class_name_matcher2_->search(source);
        if (match2.is_valid() && match2->get_group_count() == 1)
        {
            const String class_name = match2->get_string(1);
            if (r_base_type)
            {
                // then, check 'exports.default = ClassName'
                const Ref<RegEx> base_matcher = RegEx::create_from_string(jsb::internal::format(R"(\s*class\s*%s\s*extends\s+(?:\w+\.)*(\w+)\s*\{?)", class_name));
                const Ref<RegExMatch> base_match = base_matcher->search(source);
                if (base_match.is_valid() && base_match->get_group_count() == 1)
                {
                    *r_base_type = base_match->get_string(1);
                }
            }
            return class_name;
        }

        // 原生 ESM（`.mjs`，以及 package.json 里 type:module 的 `.js`）里没有 `exports.default`，
        // 类声明的形状与 .ts 相同，所以复用同一条正则。
        // 必须放在两条 CommonJS 正则之后：CommonJS 产物里不会出现 `export default class`，
        // 先后顺序不会让两种模块格式互相误判。
        jsb_check(!ts_class_name_matcher_.is_null());
        const Ref<RegExMatch> match_esm = ts_class_name_matcher_->search(source);
        if (match_esm.is_valid() && match_esm->get_group_count() == 4)
        {
            if (r_base_type) *r_base_type = match_esm->get_string(4);
            return match_esm->get_string(2);
        }

        // 打包器产出的形状：类是匿名类表达式赋给一个变量，再用 `export { Name as default }` 导出，
        // 类名只能取那个变量名：
        //     var CB = class extends CharacterBody3D { ... }
        //     export { CB as default };
        // 基类必须真的从 `= class ... extends ...` 里抽到才登记：抽不到就分不清
        // 「默认导出是个 Godot 脚本类」还是「默认导出是个普通对象 / 函数」。
        jsb_check(!js_class_name_matcher3_.is_null());
        const Ref<RegExMatch> match3 = js_class_name_matcher3_->search(source);
        if (match3.is_valid() && match3->get_group_count() == 1)
        {
            const String class_name = match3->get_string(1);
            const Ref<RegEx> base_matcher = RegEx::create_from_string(jsb::internal::format(
                    R"((?:var|let|const)\s+%s\s*=\s*class\s+(?:\w+\s+)?extends\s+(?:\w+\.)*(\w+))", class_name));
            const Ref<RegExMatch> base_match = base_matcher->search(source);
            if (base_match.is_valid() && base_match->get_group_count() == 1)
            {
                if (r_base_type) *r_base_type = base_match->get_string(1);
                return class_name;
            }
        }
    }
    return {};
}

bool GodotJSScriptLanguage::handles_global_class_type(const String& p_type) const
{
    return p_type == jsb_typename(GodotJSScript);
}

String GodotJSScriptLanguage::get_name() const
{
    return jsb_typename(GodotJSScript);
}

String GodotJSScriptLanguage::get_type() const
{
    return jsb_typename(GodotJSScript);
}

void GodotJSScriptLanguage::scan_external_changes()
{
    environment_->scan_external_changes();

#ifdef TOOLS_ENABLED
    // fix scripts with no .js counterpart found (only missing scripts)
    {
        MutexLock lock(mutex_);
        const SelfList<GodotJSScript>* elem = script_list_.first();
        while (elem)
        {
            elem->self()->load_module_if_missing();
            elem = elem->next();
        }
    }
#endif
}

void GodotJSScriptLanguage::profiling_start()
{
#if JSB_DEBUG
    MutexLock lock(mutex_);
    profile_info_map_.enabled = true;
#endif
}

void GodotJSScriptLanguage::profiling_stop()
{
#if JSB_DEBUG
    MutexLock lock(mutex_);
    profile_info_map_.enabled = false;
#endif
}

void GodotJSScriptLanguage::add_script_call_profile_info(const String& p_path, const StringName& p_class, const StringName& p_method, uint64_t p_time)
{
    // we only collect GodotJSScriptInstance function profiling data instead of the deep profiling data from JS runtime.
    // please use Chrome DevTools for deep JS profiling.

#if JSB_DEBUG
    MutexLock lock(mutex_);
    if (!profile_info_map_.enabled) return;

    ScriptClassProfileInfo& prof = profile_info_map_.classes[p_class];
    prof.path = p_path;
    prof.methods[p_method].frame_calls++;
    prof.methods[p_method].frame_time += p_time;
    prof.methods[p_method].total_calls++;
    prof.methods[p_method].total_time += p_time;
#endif
}

bool GodotJSScriptLanguage::is_global_class_generic(const String &p_path) const
{
    Error err;
    const Ref<FileAccess> file_access = FileAccess::open(p_path, FileAccess::READ, &err);
    if (err)
    {
        return false;
    }

    const String source = file_access->get_as_utf8_string();

    if (jsb::internal::PathUtil::is_recognized_script_extension(p_path))
    {
        return false;
    }

    jsb_check(!ts_class_name_matcher_.is_null());

    Ref<RegExMatch> match =  ts_class_name_matcher_->search(source);
    return match.is_valid() && match->get_group_count() == 4 && match->get_string(3).length() > 0;
}

namespace
{
    String to_signature(const String& p_path, const StringName& p_class, const StringName& p_method)
    {
        // path :: line :: class :: method
        return jsb_format("%s::0::%s::%s", p_path, p_class, p_method);
    }
}

int GodotJSScriptLanguage::profiling_get_accumulated_data(ProfilingInfo* p_info_arr, int p_info_max)
{
#if JSB_DEBUG
    MutexLock lock(mutex_);
    if (!profile_info_map_.enabled) return 0;

    int current = 0;
    for (const auto& class_kv : profile_info_map_.classes)
    {
        for (const auto& method_kv : class_kv.value.methods)
        {
            if (current >= p_info_max)
            {
                return current;
            }
            p_info_arr[current].signature = to_signature(class_kv.value.path, class_kv.key, method_kv.key);
            p_info_arr[current].self_time = method_kv.value.total_time;
            p_info_arr[current].total_time = method_kv.value.total_time;
            p_info_arr[current].call_count = method_kv.value.total_calls;
            current++;
        }
    }
    return current;
#else
    return 0;
#endif
}

int GodotJSScriptLanguage::profiling_get_frame_data(ProfilingInfo* p_info_arr, int p_info_max)
{
#if JSB_DEBUG
    MutexLock lock(mutex_);
    if (!profile_info_map_.enabled) return 0;

    int current = 0;
    for (const auto& class_kv : profile_info_map_.classes)
    {
        for (const auto& method_kv : class_kv.value.methods)
        {
            if (current >= p_info_max)
            {
                return current;
            }
            p_info_arr[current].signature = to_signature(class_kv.value.path, class_kv.key, method_kv.key);
            p_info_arr[current].self_time = method_kv.value.last_frame_time;
            p_info_arr[current].total_time = method_kv.value.last_frame_time;
            p_info_arr[current].call_count = method_kv.value.last_frame_calls;
            current++;
        }
    }
    return current;
#else
    return 0;
#endif
}

std::shared_ptr<jsb::Environment> GodotJSScriptLanguage::create_shadow_environment()
{
    const Thread::ID caller_id = Thread::get_caller_id();
    {
        MutexLock shadow_lock(shadow_mutex_);

        for (ShadowEnvironment& shadow : shadow_environments_)
        {
            if (shadow.rc == 0 || shadow.thread_id == caller_id)
            {
                shadow.rc++;
                return shadow.holder;
            }
        }
    }

    jsb::Environment::CreateParams params;
    params.initial_class_slots = 128;
    params.initial_object_slots = 512;
    params.initial_script_slots = 32;
    params.type = jsb::Environment::Type::Shadow;
    params.thread_id = Thread::UNASSIGNED_ID;

    std::shared_ptr<jsb::Environment> env = std::make_shared<jsb::Environment>(params);
    JSB_LOG(Log, "creating a shadow Environment on thread %d for %s [env %s]",
        Thread::get_caller_id(),
        jsb_typename(GodotJSScript),
        (uintptr_t) env->id());
    env->init();
    {
        MutexLock shadow_lock(shadow_mutex_);
        shadow_environments_.push_back({caller_id, env, 1});
    }
    return env;
}

void GodotJSScriptLanguage::destroy_shadow_environment(const std::shared_ptr<jsb::Environment>& p_env)
{
    bool found = false;
    bool should_dispose = false;
    {
        MutexLock shadow_lock(shadow_mutex_);
        const size_t num = shadow_environments_.size();
        for (auto it = shadow_environments_.begin();
            it != shadow_environments_.end();
            ++it)
        {
            if (it->holder == p_env)
            {
                found = true;
                if (--it->rc == 0 && num > JSB_MAX_CACHED_SHADOW_ENVIRONMENTS)
                {
                    should_dispose = true;
                    shadow_environments_.erase(it);
                }
                break;
            }
        }
    }
    jsb_checkf(found, "not a registered shadow environment");
    if (should_dispose) p_env->dispose();
}
