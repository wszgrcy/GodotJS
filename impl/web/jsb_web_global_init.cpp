#include "jsb_web_global_init.h"
#include "../../internal/jsb_logger.h"
#include "../../internal/jsb_variant_util.h"
#include "../../bridge/jsb_environment.h"
#include "../../bridge/jsb_type_convert.h"

#include <cstdint>

#ifdef WEB_ENABLED
#include <emscripten/emscripten.h>
#endif

#include "jsb_web_isolate.h"
#include "jsb_web_function_interop.h"
#include "core/core_bind.h"

#ifdef __EMSCRIPTEN__

#define JSNATIVE_API extern "C"

JSNATIVE_API EMSCRIPTEN_KEEPALIVE void jsni_unhandled_rejection(v8::Isolate* isolate, v8::PromiseRejectCallback cb, jsb::impl::StackPosition promise_sp, jsb::impl::StackPosition reason_sp)
{
    v8::HandleScope handle_scope(isolate);
    const v8::PromiseRejectMessage message(isolate,
        v8::kPromiseRejectWithNoHandler,
        promise_sp,
        reason_sp
    );
    cb(message);
}

JSNATIVE_API EMSCRIPTEN_KEEPALIVE void jsni_gc_callback(v8::Isolate* isolate, void* ptr)
{
    const jsb::impl::InternalDataID index = (jsb::impl::InternalDataID)(uintptr_t) ptr;
    {
        jsb::impl::InternalData* data;
        if (!isolate->internal_data_.try_get_value_pointer(index, data))
        {
            return;
        }

        // Callback execution can mutate/reallocate internal_data_.
        // Copy callback payload out of slot storage before invoking callback.
        const v8::WeakCallbackInfo<void>::Callback callback = (v8::WeakCallbackInfo<void>::Callback) data->weak.callback;
        void* callback_parameter = data->weak.parameter;
        void* internal_fields_copy[2] = {
            data->internal_fields[0],
            data->internal_fields[1],
        };

        if (callback)
        {
            const v8::WeakCallbackInfo<void> info(isolate, callback_parameter, internal_fields_copy);
            callback(info);
        }

        jsb::impl::InternalData* post_callback_data;
        if (isolate->internal_data_.try_get_value_pointer(index, post_callback_data))
        {
            JSB_WEB_LOG(VeryVerbose, "remove internal data id:%s", index);
            isolate->internal_data_.remove_at(index);
        }
    }
}

JSNATIVE_API EMSCRIPTEN_KEEPALIVE void jsni_call_function(v8::Isolate* isolate, v8::FunctionCallback cb, bool is_construct_call, jsb::impl::StackPosition stack_base, int argc)
{
    v8::FunctionCallbackInfo<v8::Value> callback_info(isolate, is_construct_call, stack_base, argc);
    cb(callback_info);
}

JSNATIVE_API EMSCRIPTEN_KEEPALIVE void jsni_call_accessor(v8::Isolate* isolate, v8::AccessorNameGetterCallback cb, jsb::impl::StackPosition key_sp, jsb::impl::StackPosition rval_sp)
{
    const v8::Local<v8::Name> key = v8::Local<v8::Name>(v8::Data(isolate, key_sp));
    v8::PropertyCallbackInfo<v8::Value> callback_info(isolate, rval_sp);
    cb(key, callback_info);
}

JSNATIVE_API EMSCRIPTEN_KEEPALIVE void* jsni_generate_internal_data(v8::Isolate* isolate, int internal_field_count)
{
    const jsb::impl::InternalDataID index = isolate->add_internal_data(internal_field_count);
    return (void*)(uintptr_t) *index;
}

static void _custom_print_verbose(const String& p_str)
{
    const CharString str8 = p_str.utf8();
    jsbi_log(str8.get_data());
}

static void _custom_print_line(const String& p_str)
{
    const CharString str8 = p_str.utf8();
    jsbi_log(str8.get_data());
}

static void _custom_print_error(const char *p_function, const char *p_file, int p_line, const String &p_error, bool p_editor_notify, bool p_is_warning)
{
    const String str = jsb::internal::format("[%s] %s [at %s %s:%d]",
        p_is_warning ? "WARN" : "ERROR", p_error, p_function,
        p_file, p_line);
    const CharString str8 = str.utf8();
    jsbi_error(str8.get_data());
}

#define JSNI_FUNC(name) (jsb::impl::FunctionPointer) jsni_##name

namespace jsb::impl
{
    static bool s_logger_initialized = false;
    static thread_local bool tls_js_bridge_initialized = false;

    GlobalInitialize::GlobalInitialize()
    {
        if (!s_logger_initialized)
        {
            s_logger_initialized = true;
            internal::Logger::set_callbacks(_custom_print_verbose, _custom_print_line, _custom_print_error);
        }
    }

    void GlobalInitialize::init()
    {
        static GlobalInitialize global_initialize;
        jsb_unused(global_initialize);

        if (!tls_js_bridge_initialized)
        {
            tls_js_bridge_initialized = true;
            JSB_WEB_LOG(Verbose, "initializing JS bridge for thread");
            jsbi_init(
                JSNI_FUNC(gc_callback),
                JSNI_FUNC(unhandled_rejection),
                JSNI_FUNC(call_function),
                JSNI_FUNC(call_accessor),
                JSNI_FUNC(generate_internal_data),
                CoreBind::OS::get_singleton()->is_debug_build(),
                internal::Settings::is_bridge_logging_enabled());
        }
    }

}

#else

namespace jsb::impl
{
    void GlobalInitialize::init() {}
}

#endif
