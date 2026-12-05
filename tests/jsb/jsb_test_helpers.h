#ifndef GODOTJS_TESTS_TEST_HELPERS_H
#define GODOTJS_TESTS_TEST_HELPERS_H

#include "../../weaver/jsb_script_language.h"
#include "tests/test_macros.h"

#include <chrono>
#include <thread>

#define JSB_TESTS_EXECUTION_SCOPE(env) const jsb::tests::V8ContextScope JSB_CONCAT(unique_, __COUNTER__)(env)

namespace jsb::tests
{
    struct StubBindings
    {
        static void constructor(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
        }

        static void method(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
        }

        static void function(const v8::FunctionCallbackInfo<v8::Value>& info)
        {
        }
    };

    struct Utils
    {
        static void print_exception(const impl::TryCatch& try_catch)
        {
            if (try_catch.has_caught())
            {
                String message;
                try_catch.get_message(&message);
                MESSAGE("JS Exception: ", message);
            }
        }
    };

    struct CurrentWorkingDirectory
    {
    private:
        String original_working_dir;

        CurrentWorkingDirectory()
        {
            original_working_dir = DirAccess::get_full_path(".", DirAccess::ACCESS_FILESYSTEM);
            CHECK(!original_working_dir.is_empty());
        }

    public:
        static void reset()
        {
            static CurrentWorkingDirectory env;
            CHECK(OS::get_singleton()->set_cwd(env.original_working_dir) == OK);
        }
    };

    struct V8ContextScope
    {
    private:
        v8::Isolate* isolate_;
        v8::Isolate::Scope isolate_scope_;
        v8::HandleScope handle_scope_;
        v8::Local<v8::Context> context_;
        v8::Context::Scope context_scope_;

    public:
        // V8 15 needs the isolate entered before anything is done with it, so this
        // scope enters it. Re-entering an isolate that is already entered on the
        // same thread is allowed (V8 just bumps a counter), so code under test that
        // enters it again is fine.
        V8ContextScope(v8::Isolate* isolate)
        : isolate_(isolate)
        , isolate_scope_(isolate)
        , handle_scope_(isolate)
        , context_(isolate->GetCurrentContext())
        , context_scope_(isolate->GetCurrentContext())
        {}

        V8ContextScope(jsb::Environment* env)
        : isolate_(env->get_isolate())
        , isolate_scope_(env->get_isolate())
        , handle_scope_(env->get_isolate())
        , context_(env->get_context())
        , context_scope_(env->get_context())
        {}

        ~V8ContextScope() = default;

        operator v8::Isolate*() const { return isolate_; }
    };

    /**
     * Where the test project sits. CI starts the engine binary from the engine root, while the
     * copy under `tests/bin` is started from the module directory, so both layouts are tried.
     */
    inline String locate_test_project()
    {
        const String from_engine_root = String("modules/") + JSB_MODULE_NAME_STRING + "/tests/project";
        const String from_module_dir = "tests/project";

        const String candidates[] = { from_engine_root, from_module_dir };
        for (const String& candidate : candidates)
        {
            if (FileAccess::exists(candidate.path_join("project.godot")))
            {
                return candidate;
            }
        }

        MESSAGE("no project.godot found under: ", from_engine_root, " or ", from_module_dir);
        return from_engine_root;
    }

    struct GodotJSScriptLanguageIniter
    {
    public:
        GodotJSScriptLanguageIniter()
        {
            // the working directory has to be restored before the project is looked up:
            // an earlier case may have left it inside the test project
            CurrentWorkingDirectory::reset();
            open(locate_test_project());
        }

        GodotJSScriptLanguageIniter(const String p_base_path)
        {
            CurrentWorkingDirectory::reset();
            open(p_base_path);
        }

        ~GodotJSScriptLanguageIniter()
        {
            GodotJSScriptLanguage::get_singleton()->finish();
        }

    private:
        void open(const String& p_base_path)
        {
            CHECK(ProjectSettings::get_singleton()->setup(p_base_path, String(), true) == OK);
            CHECK(OS::get_singleton()->set_cwd(p_base_path) == OK);
            CHECK(FileAccess::exists("project.godot"));
            // MESSAGE("init GodotJSScriptLanguage on thread ", Thread::get_caller_id());

            check_required_files();
            GodotJSScriptLanguage::get_singleton()->init();
        }

    private:
        void check_required_files()
        {
        	CHECK(FileAccess::exists("./package.json"));
        	CHECK(FileAccess::exists("./tsconfig.json"));
            // There is no compiled output to wait for: `.ts` sources are read as they are and
            // Node strips the type annotations. The script-class fixture below is what the
            // cases that load a script class need.
            CHECK(FileAccess::exists("./libs/lib-probe.ts"));
        }
    };

}
#endif

