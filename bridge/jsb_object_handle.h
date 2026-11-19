#ifndef GODOTJS_OBJECT_HANDLE_H
#define GODOTJS_OBJECT_HANDLE_H

#include "jsb_bridge_pch.h"

namespace jsb
{
    // 包装对象靠内部字段里的指针认身份。只数字段个数不够用：Node 自带的 V8 里，
    // Promise 也正好有 1 个内部槽、Uint8Array/Buffer 也正好有 2 个，可那些槽里没有我们的指针，
    // 当成包装对象去解引用就是野指针。所以每个包装对象都在 IF_ClassType 里写自己的标记，
    // 认标记才算我们的包装对象。
    enum EInternalFields
    {
        IF_Pointer = 0,   // pointer to object (used by object/variant both)
        IF_ClassType = 1, // 对象包装放 Godot 类，Variant 包装放 IF_VariantClassTag

        // Variant 包装的标记值，取一个真实类数量远够不到的数
        IF_VariantClassTag = 0x7f00,

        IF_VariantFieldCount = 2,
        IF_ObjectFieldCount = 2,
    };

    // godot Object classes or c++ native wrapped classes are registered in an object registry in Environment.
    // godot Variant (valuetype) DO NOT have it's ObjectHandle.
    struct ObjectHandle
    {
        NativeClassID class_id;

        uint32_t ref_count_;

        // True when a non-refcounted Godot Object is explicitly JS-owned
        // (constructed from JS via native class constructor path).
        // Engine-owned non-refcounted objects (for example sub-objects returned
        // from APIs) must stay false so GC finalization only unbinds them.
        bool js_owned_non_ref_ = false;

#if JSB_DEBUG
        // The raw pointer to the native object.
        // It must be a unique pointer which implies that different objects have different addresses.
        //NOTE it's useless at runtime now. we hold it here to validate the object binding for debugging only.
        void* pointer;
#endif

        // this reference is initially weak and hooked on v8 gc callback.
        // it becomes a strong reference after the `ref_count_` explicitly increased.
        v8::Global<v8::Object> ref_;
    };

}

#endif
