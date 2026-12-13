// 内嵌模块按 CommonJS 读，只能剥类型不能转译：`export` 只用在纯类型上，对外要挂到 `exports` 上（集中在文件末尾）。
import type * as Godot from "godot";
import type * as GodotJsb from "godot-jsb";
import type { ClassBinder, ExportOptions, RPCConfig } from "godot.annotations"; // Looks odd, but comes from godot.generated.d.ts i.e. codegen.

const lib_api = require("godot.lib.api");

const { jsb, proxy, FloatType, IntegerType, Node, PropertyHint, PropertyUsageFlags, ProxyTarget, Resource, Variant } =
    lib_api;

type VariantConstructor = abstract new (...args: any[]) => NonNullable<Godot.GAny> | Number | String | Boolean;
type GObjectConstructor = abstract new (...args: any[]) => Godot.Object;

type ClassSpecifier = VariantConstructor | Symbol | EnumPlaceholder | TypePairPlaceholder;

function legacy_decorators_check(context: undefined | string | DecoratorContext) {
    if (typeof context === "object") {
        throw new Error(
            `Legacy decorators must be built with experimentalDecorators enabled. Use createClassBinder() instead.`,
        );
    }
}

function guess_type_name(type: unknown) {
    if (typeof type === "function") {
        return type.name;
    }
    if (type && typeof type === "object") {
        if (typeof type.constructor === "function") {
            return type.constructor.name;
        }
        let proto = Object.getPrototypeOf(type);
        if (typeof proto === "object") {
            return guess_type_name(proto);
        }
    }
    return type;
}

function resolve_variant_type(enum_name: string): Godot.Variant.Type {
    const direct = Reflect.get(Variant.Type, enum_name);
    if (typeof direct === "number") {
        return direct as Godot.Variant.Type;
    }
    const remapped_name = jsb.internal.names.get_enum_value(enum_name);
    const remapped = Reflect.get(Variant.Type, remapped_name);
    if (typeof remapped === "number") {
        return remapped as Godot.Variant.Type;
    }
    throw new Error(`Unknown Variant.Type enum value: ${enum_name}`);
}

const VariantTypeObject = resolve_variant_type("TYPE_OBJECT");

function invoke_with_this<TArgs extends unknown[], TReturn>(
    fn: (...args: TArgs) => TReturn,
    this_arg: unknown,
    ...args: TArgs
): TReturn {
    return Function.prototype.call.call(fn, this_arg, ...args) as TReturn;
}

interface EnumPlaceholder {
    target: Record<string, string | number>;
}

interface TypePairPlaceholder {
    key: VariantConstructor;
    value: VariantConstructor;
}

class EnumPlaceholderImpl implements EnumPlaceholder {
    target: Record<string, string | number>;

    constructor(target: Record<string, string | number>) {
        this.target = target;
    }
}

class TypePairPlaceholderImpl implements TypePairPlaceholder {
    key: VariantConstructor;
    value: VariantConstructor;

    constructor(key: any, value: any) {
        this.key = key;
        this.value = value;
    }
}

function EnumType(type: Record<string, string | number>): EnumPlaceholder {
    return new EnumPlaceholderImpl(type);
}

function TypePair(key: VariantConstructor, value: VariantConstructor): TypePairPlaceholder {
    return new TypePairPlaceholderImpl(key, value);
}

/** @deprecated Use createClassBinder() instead. */
function signal() {
    return function (target: any, name: string) {
        legacy_decorators_check(name);

        if (typeof name !== "string") {
            throw new Error("Signals must have a string name");
        }

        jsb.internal.add_script_signal(target, name);
    };
}

/** @deprecated Use createClassBinder() instead. */
const ExportSignal = signal;

/** @deprecated Use createClassBinder() instead. */
function export_multiline() {
    return export_(Variant.Type.TYPE_STRING, { hint: PropertyHint.PROPERTY_HINT_MULTILINE_TEXT });
}

/** @deprecated Use createClassBinder() instead. */
const ExportMultiline = export_multiline;

function __export_range(
    type: Godot.Variant.Type,
    min: number,
    max: number,
    step: number = 1,
    ...extra_hints: string[]
) {
    let hint_string = `${min},${max},${step}`;
    if (typeof extra_hints !== "undefined") {
        hint_string += "," + extra_hints.join(",");
    }
    return export_(type, { hint: PropertyHint.PROPERTY_HINT_RANGE, hint_string });
}

/** @deprecated Use createClassBinder() instead. */
function export_range(min: number, max: number, step: number = 1, ...extra_hints: string[]) {
    return __export_range(Variant.Type.TYPE_FLOAT, min, max, step, ...extra_hints);
}

/** @deprecated Use createClassBinder() instead. */
const ExportRange = export_range;

/** @deprecated Use createClassBinder() instead. */
function export_range_i(min: number, max: number, step: number = 1, ...extra_hints: string[]) {
    return __export_range(Variant.Type.TYPE_INT, min, max, step, ...extra_hints);
}

/** @deprecated Use createClassBinder() instead. */
const ExportIntRange = export_range_i;

/** String as a path to a file, custom filter provided as hint. */
/** @deprecated Use createClassBinder() instead. */
function export_file(filter: string) {
    return export_(Variant.Type.TYPE_STRING, { hint: PropertyHint.PROPERTY_HINT_FILE, hint_string: filter });
}

/** @deprecated Use createClassBinder() instead. */
const ExportFile = export_file;

/** @deprecated Use createClassBinder() instead. */
function export_dir(filter: string) {
    return export_(Variant.Type.TYPE_STRING, { hint: PropertyHint.PROPERTY_HINT_DIR, hint_string: filter });
}

/** @deprecated Use createClassBinder() instead. */
function export_global_file(filter: string) {
    return export_(Variant.Type.TYPE_STRING, { hint: PropertyHint.PROPERTY_HINT_GLOBAL_FILE, hint_string: filter });
}

/** @deprecated Use createClassBinder() instead. */
const ExportGlobalFile = export_global_file;

/** @deprecated Use createClassBinder() instead. */
function export_global_dir(filter: string) {
    return export_(Variant.Type.TYPE_STRING, { hint: PropertyHint.PROPERTY_HINT_GLOBAL_DIR, hint_string: filter });
}

/** @deprecated Use createClassBinder() instead. */
const ExportGlobalDir = export_global_dir;

/** @deprecated Use createClassBinder() instead. */
function export_exp_easing(hint?: "" | "attenuation" | "positive_only" | "attenuation,positive_only") {
    return export_(Variant.Type.TYPE_FLOAT, { hint: PropertyHint.PROPERTY_HINT_EXP_EASING, hint_string: hint });
}

// TODO: Godot's property hints make for a poor API. We should provide convenience methods to build them.
/** @deprecated Use createClassBinder() instead. */
const ExportExpEasing = export_exp_easing;

/**
 * A Shortcut for `export_(Variant.Type.TYPE_ARRAY, { class_: clazz })`
 */
/** @deprecated Use createClassBinder() instead. */
function export_array(clazz: ClassSpecifier) {
    return export_(Variant.Type.TYPE_ARRAY, { class_: clazz });
}

/** @deprecated Use createClassBinder() instead. */
const ExportArray = export_array;

/**
 * A Shortcut for exporting a dictionary { class_: [key_class, value_class] })`
 */
/** @deprecated Use createClassBinder() instead. */
function export_dictionary(key_class: VariantConstructor, value_class: VariantConstructor) {
    return export_(Variant.Type.TYPE_DICTIONARY, { class_: TypePair(key_class, value_class) });
}

/** @deprecated Use createClassBinder() instead. */
const ExportDictionary = export_dictionary;

function get_hint_string_for_enum(enum_type: Record<string, string | number>): string {
    const enum_vs: Array<string> = [];
    for (const [key, value] of Object.entries(enum_type)) {
        if (typeof value === "number" && value >= 0 && Number.isInteger(value)) {
            enum_vs.push(`${key}:${value}`);
        }
    }
    return enum_vs.join(",");
}

function get_hint_string(clazz: any): string {
    if (typeof clazz === "symbol") {
        if (clazz === IntegerType) {
            return Variant.Type.TYPE_INT + ":";
        }
        if (clazz === FloatType) {
            return Variant.Type.TYPE_FLOAT + ":";
        }
    }

    if (typeof clazz === "function") {
        const prototype = clazz.prototype;

        if (prototype instanceof Resource) {
            return `${VariantTypeObject}/${PropertyHint.PROPERTY_HINT_RESOURCE_TYPE}:${clazz.name}`;
        } else if (
            prototype instanceof Node ||
            ((clazz as any)[ProxyTarget] ?? clazz) === ((Node as any)[ProxyTarget] ?? Node)
        ) {
            return `${VariantTypeObject}/${PropertyHint.PROPERTY_HINT_NODE_TYPE}:${clazz.name}`;
        } else if (typeof prototype !== "undefined") {
            // other than Resource and Node, only primitive types and enum types are supported in gdscript
            //TODO but we barely know anything about the enum types and int/float/StringName/... in JS

            if (clazz === Boolean) {
                return Variant.Type.TYPE_BOOL + ":";
            } else if (clazz === Number) {
                // we can only guess the type is float
                return Variant.Type.TYPE_FLOAT + ":";
            } else if (clazz === String) {
                return Variant.Type.TYPE_STRING + ":";
            } else {
                if (typeof (clazz as any).__builtin_type__ === "number") {
                    return (clazz as any).__builtin_type__ + ":";
                } else {
                    throw new Error("the given parameters are not supported or not implemented");
                }
            }
        }
    }

    if (typeof clazz === "object") {
        if (clazz instanceof EnumPlaceholderImpl) {
            return `${Variant.Type.TYPE_INT}/${Variant.Type.TYPE_INT}:${get_hint_string_for_enum(clazz.target)}`;
        }

        // probably an Array (as key-value type descriptor for a Dictionary)
        if (clazz instanceof TypePairPlaceholderImpl) {
            // special case for dictionary, int is preferred for key type of a dictionary
            const key_type = clazz.key === Number ? Variant.Type.TYPE_INT + ":" : get_hint_string(clazz.key);
            const value_type = get_hint_string(clazz.value);

            if (key_type.length === 0 || value_type.length === 0) {
                throw new Error("the given parameters are not supported or not implemented");
            }
            return key_type + ";" + value_type;
        }
    }
    return "";
}

/** @deprecated Use createClassBinder() instead. */
function export_object(clazz: GObjectConstructor) {
    return export_(VariantTypeObject, { class_: clazz });
}

/** @deprecated Use createClassBinder() instead. */
const ExportObject = export_object;

/**
 * [low level export]
 * @deprecated Use createClassBinder() instead.
 * */
function export_(
    type: Godot.Variant.Type,
    details?: {
        class_?: ClassSpecifier;
        hint?: Godot.PropertyHint;
        hint_string?: string;
        usage?: Godot.PropertyUsageFlags;
    },
) {
    return function (target: any, name: string) {
        legacy_decorators_check(name);

        if (typeof name !== "string") {
            throw new Error("Only properties with a string name/key can be exported");
        }

        const ebd = {
            name,
            type: type,
            hint: PropertyHint.PROPERTY_HINT_NONE,
            hint_string: "",
            usage: PropertyUsageFlags.PROPERTY_USAGE_DEFAULT,
        } satisfies GodotJsb.ScriptPropertyInfo;

        if (typeof details === "object") {
            if (typeof details.hint === "number") ebd.hint = details.hint;
            if (typeof details.usage === "number") ebd.usage = details.usage;
            if (typeof details.hint_string === "string") ebd.hint_string = details.hint_string;

            // overwrite hint if class_ is provided
            try {
                //TODO more general and unified way to handle all types

                if (type === VariantTypeObject) {
                    const clazz = details.class_;
                    if (typeof clazz === "function") {
                        const prototype = clazz.prototype;

                        if (prototype instanceof Resource) {
                            ebd.hint = PropertyHint.PROPERTY_HINT_RESOURCE_TYPE;
                            ebd.hint_string = clazz.name;
                            ebd.usage |= PropertyUsageFlags.PROPERTY_USAGE_SCRIPT_VARIABLE;
                        } else if (
                            prototype instanceof Node ||
                            ((clazz as any)[ProxyTarget] ?? clazz) === ((Node as any)[ProxyTarget] ?? Node)
                        ) {
                            ebd.hint = PropertyHint.PROPERTY_HINT_NODE_TYPE;
                            ebd.hint_string = clazz.name;
                            ebd.usage |= PropertyUsageFlags.PROPERTY_USAGE_SCRIPT_VARIABLE;
                        }
                    }

                    jsb.internal.add_script_property(target, ebd);
                    return;
                }
                let hint_string = get_hint_string(details.class_);
                if (hint_string.length > 0) {
                    ebd.hint =
                        type === Variant.Type.TYPE_ARRAY
                            ? PropertyHint.PROPERTY_HINT_ARRAY_TYPE
                            : PropertyHint.PROPERTY_HINT_TYPE_STRING;
                    ebd.hint_string = hint_string;
                    ebd.usage |= PropertyUsageFlags.PROPERTY_USAGE_SCRIPT_VARIABLE;
                }
            } catch (e) {
                if (ebd.hint === PropertyHint.PROPERTY_HINT_NONE) {
                    console.warn(
                        "the given parameters are not supported or not implemented (you need to give hint/hint_string/usage manually)",
                        `class:${guess_type_name(Object.getPrototypeOf(target))} prop:${name} type:${type} class_:${guess_type_name(details.class_)}`,
                    );
                }
            }
        }

        jsb.internal.add_script_property(target, ebd);
    };
}

/** @deprecated Use createClassBinder() instead. */
function Export(
    type: Godot.Variant.Type,
    details?: {
        class?: ClassSpecifier;
        hint?: Godot.PropertyHint;
        hintString?: string;
        usage?: Godot.PropertyUsageFlags;
    },
) {
    const { hintString, class: cls, ...consistent } = details ?? {};

    return export_(type, {
        ...consistent,
        hint_string: hintString,
        class_: cls,
    });
}

/**
 * In Godot, class members can be exported.
 * This means their value gets saved along with the resource (such as the scene) they're attached to.
 * They will also be available for editing in the property editor.
 * Exporting is done by using the `@export_var` (or `@export_`) annotation.
 */
/** @deprecated Use createClassBinder() instead. */
function export_var(
    type: Godot.Variant.Type,
    details?: {
        class_?: ClassSpecifier;
        hint?: Godot.PropertyHint;
        hint_string?: string;
        usage?: Godot.PropertyUsageFlags;
    },
) {
    return export_(type, details);
}

/** @deprecated Use createClassBinder() instead. */
const ExportVar = export_var;

/**
 * NOTE only int value enums are allowed
 */
/** @deprecated Use createClassBinder() instead. */
function export_enum(enum_type: Record<string, string | number>) {
    return function (target: any, name: string) {
        legacy_decorators_check(name);

        if (typeof name !== "string") {
            throw new Error("Only properties with a string name/key can be exported");
        }

        jsb.internal.add_script_property(target, {
            name,
            type: Variant.Type.TYPE_INT,
            hint: PropertyHint.PROPERTY_HINT_ENUM,
            hint_string: get_hint_string_for_enum(enum_type),
            usage: PropertyUsageFlags.PROPERTY_USAGE_DEFAULT,
        });
    };
}

/** @deprecated Use createClassBinder() instead. */
const ExportEnum = export_enum;

/**
 * NOTE only int value enums are allowed
 */
/** @deprecated Use createClassBinder() instead. */
function export_flags(enum_type: Record<string, string | number>) {
    return function (target: any, name: string) {
        legacy_decorators_check(name);

        if (typeof name !== "string") {
            throw new Error("Only properties with a string name/key can be exported");
        }

        const enum_vs: Array<string> = [];
        for (let c in enum_type) {
            const v = enum_type[c];
            if (typeof v === "string" && enum_type[v] != 0) {
                enum_vs.push(v + ":" + c);
            }
        }
        const ebd: GodotJsb.ScriptPropertyInfo = {
            name,
            type: Variant.Type.TYPE_INT,
            hint: PropertyHint.PROPERTY_HINT_FLAGS,
            hint_string: enum_vs.join(","),
            usage: PropertyUsageFlags.PROPERTY_USAGE_DEFAULT,
        };
        jsb.internal.add_script_property(target, ebd);
    };
}

/** @deprecated Use createClassBinder() instead. */
const ExportFlags = export_flags;

/** 交给引擎的 rpc 配置；键名必须与 C++ 侧（bridge/jsb_class_info.cpp）读取的键逐字一致 */
interface RpcEngineConfig {
    rpc_mode?: number;
    call_local?: boolean;
    transfer_mode?: number;
    channel?: number;
}

/**
 * 把用户写的 RPCConfig 换算成交给引擎的登记配置。
 *
 * 用户没写的字段保持「没有这个键」，不能写成「键在、值为 undefined」：
 * 引擎消费这份配置时（SceneRPCInterface::_parse_rpc_config）把 undefined 当成显式给出的非法值，
 * 会整条跳过这项 RPC 的注册，远程调用被悄悄丢掉且不报错。没写的字段由引擎按默认值处理，
 * 默认值与 GDScript 的 @rpc（gdscript_parser.cpp 的 rpc_annotation）一致：call_local=false、
 * transfer_mode=reliable、channel=0；模式没写时 GDScript 会写入 RPC_MODE_AUTHORITY，这里照抄。
 * 枚举值从引擎运行期获取，编译期不写死数字。
 */
function to_rpc_engine_config(config?: RPCConfig): RpcEngineConfig {
    const engine_config: RpcEngineConfig = {};

    if (typeof config === "object" && config !== null) {
        if (typeof config.mode === "number") {
            engine_config.rpc_mode = config.mode;
        }
        if (typeof config.sync === "string") {
            engine_config.call_local = config.sync === "call_local";
        }
        if (typeof config.transfer_mode === "number") {
            engine_config.transfer_mode = config.transfer_mode;
        }
        if (typeof config.transfer_channel === "number") {
            engine_config.channel = config.transfer_channel;
        }
    }

    if (typeof engine_config.rpc_mode === "undefined") {
        engine_config.rpc_mode = lib_api.MultiplayerAPI.RPCMode.RPC_MODE_AUTHORITY;
    }

    return engine_config;
}

/** @deprecated Use createClassBinder() instead. */
function rpc(config?: RPCConfig) {
    return function (target: any, name: string) {
        legacy_decorators_check(name);

        if (typeof name !== "string") {
            throw new Error("Only methods with a string name can be registered for RPC");
        }

        jsb.internal.add_script_rpc(target, name, to_rpc_engine_config(config));
    };
}

/** @deprecated Use createClassBinder() instead. */
const Rpc = rpc;

/**
 * auto initialized on ready (before _ready called)
 *
 * @deprecated Use createClassBinder() instead.
 */
function onready(evaluator: string) {
    return function (target: any, name: string) {
        legacy_decorators_check(name);

        if (typeof name !== "string") {
            throw new Error("Only methods with a string name can be registered as an onready callback");
        }

        const ebd = { name, evaluator: evaluator };
        jsb.internal.add_script_ready(target, ebd);
    };
}

/** @deprecated Use createClassBinder() instead. */
const OnReady = onready;

/** @deprecated Use createClassBinder() instead. */
function tool() {
    return function (target: any, name: undefined) {
        legacy_decorators_check(name);

        jsb.internal.add_script_tool(target);
    };
}

/** @deprecated Use createClassBinder() instead. */
const Tool = tool;

/** @deprecated Use createClassBinder() instead. */
function icon(path: string) {
    return function (target: any, name: undefined) {
        legacy_decorators_check(name);

        jsb.internal.add_script_icon(target, path);
    };
}

/** @deprecated Use createClassBinder() instead. */
const Icon = icon;

/** @deprecated Use createClassBinder() instead. */
function deprecated(message?: string) {
    return function (target: any, name?: string) {
        legacy_decorators_check(name);

        if (typeof name === "undefined") {
            jsb.internal.set_script_doc(target, undefined, 0, message ?? "");
            return;
        }

        if (typeof name !== "string" || !name) {
            throw new Error("Only methods/properties with a string name/key can be marked as deprecated");
        }

        jsb.internal.set_script_doc(target, name, 0, message ?? "");
    };
}

/** @deprecated Use createClassBinder() instead. */
const Deprecated = deprecated;

/** @deprecated Use createClassBinder() instead. */
function experimental(message?: string) {
    return function (target: any, name?: string) {
        legacy_decorators_check(name);

        if (typeof name === "undefined") {
            jsb.internal.set_script_doc(target, undefined, 1, message ?? "");
            return;
        }

        if (typeof name !== "string" || !name) {
            throw new Error("Only methods/properties with a string name/key can be marked as experimental");
        }

        jsb.internal.set_script_doc(target, name, 1, message ?? "");
    };
}

/** @deprecated Use createClassBinder() instead. */
const Experimental = experimental;

/** @deprecated Use createClassBinder() instead. */
function help(message?: string) {
    return function (target: any, name?: string) {
        legacy_decorators_check(name);

        if (typeof name === "undefined") {
            jsb.internal.set_script_doc(target, undefined, 2, message ?? "");
            return;
        }

        if (typeof name !== "string" || !name) {
            throw new Error("Only methods/properties with a string name/key can be given a help string");
        }

        jsb.internal.set_script_doc(target, name, 2, message ?? "");
    };
}

/** @deprecated Use createClassBinder() instead. */
const Help = help;

export type ClassMemberDecorator<RestrictedContext extends ClassMemberDecoratorContext = ClassMemberDecoratorContext> =
    <Context extends RestrictedContext>(
        target: ClassMemberDecoratorTarget<Context>,
        context: Context,
    ) => void | ClassMemberDecoratorReturn<Context>;
export type ClassMemberDecoratorTarget<Context extends ClassMemberDecoratorContext> =
    Context extends ClassMethodDecoratorContext<infer _, infer Value>
        ? (...args: unknown[]) => Value
        : Context extends ClassGetterDecoratorContext<infer _, infer Value>
          ? () => Value
          : Context extends ClassSetterDecoratorContext<infer _, infer Value>
            ? (value: Value) => void
            : Context extends ClassFieldDecoratorContext
              ? undefined
              : Context extends ClassAccessorDecoratorContext<infer _, infer Value>
                ? { get: () => Value; set: (value: Value) => void }
                : never;
export type ClassMemberDecoratorReturn<Context extends ClassMemberDecoratorContext> =
    Context extends ClassMethodDecoratorContext<infer This, infer Value>
        ? (this: This, ...args: unknown[]) => Value
        : Context extends ClassGetterDecoratorContext<infer This, infer Value>
          ? (this: This) => Value
          : Context extends ClassSetterDecoratorContext<infer This, infer Value>
            ? (this: This, value: Value) => void
            : Context extends ClassFieldDecoratorContext<infer This, infer Value>
              ? (this: This, initialValue: Value) => Value
              : Context extends ClassAccessorDecoratorContext<infer This, infer Value>
                ? {
                      get?(this: This): Value;
                      set?(this: This, value: Value): void;
                      init?(this: This, initialValue: Value): Value;
                  }
                : never;

export type ClassDecorator<This extends abstract new (...args: any) => any = abstract new (...args: any) => any> = (
    target: This,
    context: ClassDecoratorContext<This>,
) => void;
export type ClassDecoratorClass<Context extends ClassDecoratorContext> =
    Context extends ClassDecoratorContext<infer Class> ? Class : never;

export type Decorator<RestrictedContext extends DecoratorContext = DecoratorContext> =
    RestrictedContext extends ClassDecoratorContext
        ? <Context extends RestrictedContext>(target: ClassDecoratorClass<Context>, context: Context) => void
        : RestrictedContext extends ClassMemberDecoratorContext
          ? <Context extends RestrictedContext>(
                target: ClassMemberDecoratorTarget<Context>,
                context: Context,
            ) => void | ClassMemberDecoratorReturn<Context>
          : never;

export type AnyDecorator = (value: unknown, context: DecoratorContext) => unknown;

export type ClassValueMemberDecoratorContext<This = unknown, Value = unknown> =
    | ClassGetterDecoratorContext<This, Value>
    | ClassSetterDecoratorContext<This, Value>
    | ClassFieldDecoratorContext<This, Value>
    | ClassAccessorDecoratorContext<This, Value>;

type OnReadyAssignment<T = unknown, R = unknown> = (this: T, self: T) => R;

function createClassBinder(): ClassBinder {
    const signal_names: string[] = [];
    const property_info_map: Record<string, GodotJsb.ScriptPropertyInfo> = {};
    const rpc_map: Record<string, RPCConfig> = {};
    const onready_map: Record<string, string | GodotJsb.internal.OnReadyEvaluatorFunc> = {};
    let is_tool: boolean = false;
    let icon_path: string | undefined = undefined;
    const deprecated_map: Record<string, string> = {};
    const experimental_map: Record<string, string> = {};
    const help_map: Record<string, string> = {};

    let executed = false;

    const hint_string_name = jsb.internal.names.get_member("hint_string");

    // primary class decorator

    function bind_class() {
        if (executed) {
            throw new Error("Re-using the same class binder across multiple classes is not supported");
        }

        executed = true;

        return (target: GObjectConstructor, context: ClassDecoratorContext) => {
            if (typeof context !== "object") {
                throw new Error(
                    "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                );
            }

            if (!context.name) {
                throw new Error("Only named classes can be exported for consumption by Godot");
            }

            const proto = target.prototype;

            for (const signal_name of signal_names) {
                jsb.internal.add_script_signal(proto, signal_name);
            }

            for (const info of Object.values(property_info_map)) {
                jsb.internal.add_script_property(proto, info);
            }

            for (const [name, config] of Object.entries(rpc_map)) {
                jsb.internal.add_script_rpc(proto, name, to_rpc_engine_config(config));
            }

            for (const [name, evaluator] of Object.entries(onready_map)) {
                jsb.internal.add_script_ready(proto, { name, evaluator });
            }

            if (is_tool) {
                jsb.internal.add_script_tool(target);
            }

            if (icon_path) {
                jsb.internal.add_script_icon(target, icon_path);
            }

            for (const [name, message] of Object.entries(deprecated_map)) {
                jsb.internal.set_script_doc(proto, name, 0, message ?? "");
            }

            for (const [name, message] of Object.entries(experimental_map)) {
                jsb.internal.set_script_doc(proto, name, 1, message ?? "");
            }

            for (const [name, message] of Object.entries(help_map)) {
                jsb.internal.set_script_doc(proto, name, 2, message ?? "");
            }
        };
    }

    function add_property(name: string, type: Godot.Variant.Type, options?: ExportOptions) {
        if (property_info_map[name]) {
            throw new Error(`Property ${name} already exported. You must decorate a getter or a setter, not both.`);
        }

        const ebd = {
            name,
            type: type,
            hint: PropertyHint.PROPERTY_HINT_NONE,
            hint_string: "",
            usage: PropertyUsageFlags.PROPERTY_USAGE_DEFAULT,
        } satisfies GodotJsb.ScriptPropertyInfo;

        if (typeof options === "object") {
            if (typeof options.hint === "number") {
                ebd.hint = options.hint;
            }

            if (typeof options.usage === "number") {
                ebd.usage = options.usage;
            }

            if (typeof options.hint_string === "string") {
                ebd.hint_string = options.hint_string;
            }

            // overwrite hint if class_ is provided
            try {
                //TODO more general and unified way to handle all types

                if (type === VariantTypeObject) {
                    const clazz = options.class;
                    if (typeof clazz === "function") {
                        const prototype = clazz.prototype;

                        if (prototype instanceof Resource) {
                            ebd.hint = PropertyHint.PROPERTY_HINT_RESOURCE_TYPE;
                            ebd.hint_string = clazz.name;
                            ebd.usage |= PropertyUsageFlags.PROPERTY_USAGE_SCRIPT_VARIABLE;
                        } else if (
                            prototype instanceof Node ||
                            ((clazz as any)[ProxyTarget] ?? clazz) === ((Node as any)[ProxyTarget] ?? Node)
                        ) {
                            ebd.hint = PropertyHint.PROPERTY_HINT_NODE_TYPE;
                            ebd.hint_string = clazz.name;
                            ebd.usage |= PropertyUsageFlags.PROPERTY_USAGE_SCRIPT_VARIABLE;
                        }
                    }

                    property_info_map[name] = ebd;
                    return;
                }

                let hint_string = get_hint_string(options.class);

                if (hint_string.length > 0) {
                    ebd.hint =
                        type === Variant.Type.TYPE_ARRAY
                            ? PropertyHint.PROPERTY_HINT_ARRAY_TYPE
                            : PropertyHint.PROPERTY_HINT_TYPE_STRING;
                    ebd.hint_string = hint_string;
                    ebd.usage |= PropertyUsageFlags.PROPERTY_USAGE_SCRIPT_VARIABLE;
                }
            } catch (e) {
                if (ebd.hint === PropertyHint.PROPERTY_HINT_NONE) {
                    console.warn(
                        "the given parameters are not supported or not implemented (you need to give hint/hint_string/usage manually)",
                        `prop:${name} type:${type} class_:${guess_type_name(options.class)}`,
                    );
                }
            }
        }

        property_info_map[name] = ebd;
    }

    function bind_export(type: Godot.Variant.Type, options?: ExportOptions): ClassMemberDecorator {
        return (_target, context) => {
            if (typeof context !== "object") {
                throw new Error(
                    "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                );
            }

            const name = context.name;

            if (typeof name !== "string") {
                throw new Error("Only properties with a string name/key can be exported");
            }

            switch (context.kind) {
                case "accessor":
                case "field":
                case "getter":
                case "setter":
                    add_property(name, type, options && proxy.object_proxy(options, true));
                    return;

                default: {
                    const _context: ClassMethodDecoratorContext = context; // Exhaustive check
                    throw new Error(
                        `The export decorator can not be used to decorate a ${context.kind}. Decorate an auto-accessor, setter or field.`,
                    );
                }
            }
        };
    }

    function bind_range(
        type: Godot.Variant.Type,
        min: number,
        max: number,
        step: number = 1,
        ...extra_hints: string[]
    ) {
        return bind_export(type, {
            hint: PropertyHint.PROPERTY_HINT_RANGE,
            [hint_string_name]: [min, max, step, ...extra_hints].join(","),
        });
    }

    return proxy.key_only_proxy(
        Object.assign(bind_class, {
            // additional class decorators

            tool() {
                return function (target: GObjectConstructor, _context: ClassDecoratorContext) {
                    jsb.internal.add_script_tool(target);
                };
            },
            icon(path: string) {
                return function (target: GObjectConstructor, _context: ClassDecoratorContext) {
                    jsb.internal.add_script_icon(target, path);
                };
            },

            // member decorators

            export: Object.assign(bind_export, {
                multiline(): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_STRING, { hint: PropertyHint.PROPERTY_HINT_MULTILINE_TEXT });
                },
                range(min: number, max: number, step: number, ...extra_hints: string[]): ClassMemberDecorator {
                    return bind_range(Variant.Type.TYPE_FLOAT, min, max, step, ...extra_hints);
                },
                /** String as a path to a file, custom filter provided as hint. */
                range_int(min: number, max: number, step: number, ...extra_hints: string[]): ClassMemberDecorator {
                    return bind_range(Variant.Type.TYPE_INT, min, max, step, ...extra_hints);
                },
                file(filter: string): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_STRING, {
                        hint: PropertyHint.PROPERTY_HINT_FILE,
                        [hint_string_name]: filter,
                    });
                },
                dir(filter: string): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_STRING, {
                        hint: PropertyHint.PROPERTY_HINT_DIR,
                        [hint_string_name]: filter,
                    });
                },
                global_file(filter: string): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_STRING, {
                        hint: PropertyHint.PROPERTY_HINT_GLOBAL_FILE,
                        [hint_string_name]: filter,
                    });
                },
                global_dir(filter: string): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_STRING, {
                        hint: PropertyHint.PROPERTY_HINT_GLOBAL_DIR,
                        [hint_string_name]: filter,
                    });
                },
                exp_easing(
                    hint?: "" | "attenuation" | "positive_only" | "attenuation,positive_only",
                ): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_FLOAT, {
                        hint: PropertyHint.PROPERTY_HINT_EXP_EASING,
                        [hint_string_name]: hint,
                    });
                },
                /**
                 * A Shortcut for `export_(Variant.Type.TYPE_ARRAY, { class: clazz })`
                 */
                array(clazz: ClassSpecifier): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_ARRAY, { class: clazz });
                },
                /**
                 * A Shortcut for exporting a dictionary { class: [key_class, value_class] })`
                 */
                dictionary(key_class: VariantConstructor, value_class: VariantConstructor): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_DICTIONARY, { class: TypePair(key_class, value_class) });
                },
                object<Constructor extends GObjectConstructor>(
                    clazz: Constructor,
                ): ClassMemberDecorator<ClassValueMemberDecoratorContext<unknown, null | InstanceType<Constructor>>> {
                    return bind_export(VariantTypeObject, { class: clazz });
                },
                enum(enum_type: Record<string, string | number>): ClassMemberDecorator {
                    return bind_export(Variant.Type.TYPE_INT, {
                        hint: PropertyHint.PROPERTY_HINT_ENUM,
                        [hint_string_name]: get_hint_string_for_enum(enum_type),
                        usage: PropertyUsageFlags.PROPERTY_USAGE_DEFAULT,
                    });
                },
                flags(enum_type: Record<string, string | number>): ClassMemberDecorator {
                    const hints: Array<string> = [];

                    for (const [key, value] of Object.entries(enum_type)) {
                        if (typeof value === "number" && value > 0 && Number.isInteger(value)) {
                            hints.push(key + ":" + value);
                        }
                    }

                    return bind_export(Variant.Type.TYPE_INT, {
                        hint: PropertyHint.PROPERTY_HINT_FLAGS,
                        [hint_string_name]: hints.join(","),
                        usage: PropertyUsageFlags.PROPERTY_USAGE_DEFAULT,
                    });
                },
                cache(): ClassMemberDecorator<
                    ClassAccessorDecoratorContext<Godot.Object> | ClassSetterDecoratorContext<Godot.Object>
                > {
                    return (target, context) => {
                        if (typeof context !== "object") {
                            throw new Error(
                                "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                            );
                        }

                        const name = context.name;

                        if (typeof name !== "string") {
                            throw new Error("Only properties with a string name/key can be cached");
                        }

                        const info = property_info_map[name];

                        if (!info) {
                            if (context.kind === "accessor") {
                                throw new Error(
                                    `Cache decorator must appear before the export decorator on accessor "${name}"`,
                                );
                            } else {
                                throw new Error(
                                    `Cache decorated setter must appear after the export decorated getter for property "${name}".`,
                                );
                            }
                        }

                        info.cache = true;

                        const update_cached_value = proxy.proxy_unwrap_value(
                            jsb.internal.create_script_cached_property_updater(name),
                        );

                        switch (context.kind) {
                            case "accessor": {
                                const set_value = (
                                    target as ClassMemberDecoratorTarget<ClassAccessorDecoratorContext<Godot.Object>>
                                ).set;

                                return {
                                    set: function (this: Godot.Object, value: unknown) {
                                        set_value.call(this, value);
                                        invoke_with_this(update_cached_value, this, value);
                                    },
                                } satisfies ClassMemberDecoratorReturn<ClassAccessorDecoratorContext> as any;
                            }
                            case "setter": {
                                return function (this: any, value: unknown) {
                                    (
                                        target as ClassMemberDecoratorTarget<ClassSetterDecoratorContext<Godot.Object>>
                                    ).call(this, value);
                                    invoke_with_this(update_cached_value, this);
                                };
                            }

                            default:
                                throw new Error(
                                    `The cache decorator can not be used to decorate a ${(context as ClassMemberDecoratorContext).kind}. Decorate an auto-accessor, setter or field.`,
                                );
                        }
                    };
                },
            }),
            signal() {
                return <
                    Context extends
                        | ClassAccessorDecoratorContext<Godot.Object, Godot.Signal>
                        | ClassGetterDecoratorContext<Godot.Object, Godot.Signal>
                        | ClassFieldDecoratorContext<Godot.Object, Godot.Signal>,
                >(
                    _target: unknown,
                    context: Context,
                ): ClassMemberDecoratorReturn<Context> => {
                    if (typeof context !== "object") {
                        throw new Error(
                            "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                        );
                    }

                    context = proxy.proxy_unwrap_value(context);

                    const name = context.name;

                    if (typeof name !== "string") {
                        throw new Error("Only signals with a string name can be exported");
                    }

                    signal_names.push(name);

                    if (context.kind === "accessor") {
                        return {
                            get: proxy.proxy_unwrap_value(jsb.internal.create_script_signal_getter(name)),
                            set: () => {
                                throw new Error(
                                    `Signal properties cannot be reassigned. Did you mean to .connect() a callback instead?`,
                                );
                            },
                        } satisfies ClassMemberDecoratorReturn<
                            ClassAccessorDecoratorContext<Godot.Object, Godot.Signal>
                        > as any;
                    } else if (context.kind === "field") {
                        context.addInitializer(function (this: Godot.Object) {
                            context.access.set(
                                this,
                                invoke_with_this(proxy.proxy_unwrap_value(jsb.internal.create_script_signal_getter(name)), this),
                            );
                        });
                        return undefined as any;
                    } else if (context.kind === "getter") {
                        return proxy.proxy_unwrap_value(
                            jsb.internal.create_script_signal_getter(name),
                        ) satisfies ClassMemberDecoratorReturn<
                            ClassGetterDecoratorContext<Godot.Object, Godot.Signal>
                        > as any;
                    } else {
                        throw new Error(
                            `The signal decorator can not be used to decorate a ${(context as ClassMemberDecoratorContext).kind}. A \`readonly\` field is recommended.`,
                        );
                    }
                };
            },
            rpc(config?: RPCConfig) {
                return (_target: Function, context: string | ClassMethodDecoratorContext) => {
                    if (typeof context !== "object") {
                        throw new Error(
                            "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                        );
                    }

                    const name = context.name;

                    if (typeof name !== "string") {
                        throw new Error("Only methods with a string name can be remote procedures");
                    }

                    rpc_map[name] = config ? proxy.object_proxy(config, true) : {};
                };
            },
            /**
             * auto initialized on ready (before _ready called)
             * @param evaluator for now, only string is accepted
             */
            onready(evaluator: string | GodotJsb.internal.OnReadyEvaluatorFunc) {
                return (_target: undefined, context: string | ClassFieldDecoratorContext) => {
                    if (typeof context !== "object") {
                        throw new Error(
                            "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                        );
                    }

                    const name = context.name;

                    if (typeof name !== "string") {
                        throw new Error("Only methods with a string name can be registered as an onready callback");
                    }

                    onready_map[name] = evaluator;
                };
            },

            // class or member decorators

            deprecated(message?: string) {
                return function (
                    target: GObjectConstructor,
                    context: ClassDecoratorContext | ClassValueMemberDecoratorContext,
                ) {
                    if (typeof context !== "object") {
                        throw new Error(
                            "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                        );
                    }

                    if (context.kind === "class") {
                        jsb.internal.set_script_doc(target as GObjectConstructor, undefined, 0, message ?? "");
                        return;
                    }

                    const name = typeof context === "object" ? context.name : context;

                    if (typeof name !== "string") {
                        throw new Error("Only methods/properties with a string name/key can be marked as deprecated");
                    }

                    deprecated_map[name] = message ?? "";
                };
            },
            experimental(message?: string) {
                return function (
                    target: GObjectConstructor,
                    context: ClassDecoratorContext | ClassValueMemberDecoratorContext,
                ) {
                    if (typeof context !== "object") {
                        throw new Error(
                            "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                        );
                    }

                    if (context.kind === "class") {
                        jsb.internal.set_script_doc(target as GObjectConstructor, undefined, 1, message ?? "");
                        return;
                    }

                    const name = typeof context === "object" ? context.name : context;

                    if (typeof name !== "string") {
                        throw new Error("Only methods/properties with a string name/key can be marked as experimental");
                    }

                    experimental_map[name] = message ?? "";
                };
            },
            help(message?: string) {
                return function (
                    target: GObjectConstructor,
                    context: ClassDecoratorContext | ClassValueMemberDecoratorContext,
                ) {
                    if (typeof context !== "object") {
                        throw new Error(
                            "The createClassBinder() requires modern decorator support. Disable legacy decorators (experimentalDecorators) in your tsconfig.json",
                        );
                    }

                    if (context.kind === "class") {
                        jsb.internal.set_script_doc(target as GObjectConstructor, undefined, 2, message ?? "");
                        return;
                    }

                    const name = typeof context === "object" ? context.name : context;

                    if (typeof name !== "string") {
                        throw new Error("Only methods/properties with a string name/key can be marked as help");
                    }

                    help_map[name] = message ?? "";
                };
            },
        }),
    );
}

/**
 * 对外名字集中在文件末尾挂到 `exports` 上，不用 `export const`：Node 转译时会给模块内的常量
 * 加上“先声明后赋值”的检查（TDZ），像 `const ExportSignal = signal;` 这种互相引用的写法就会报错。
 */
// helpers
exports.EnumType = EnumType;
exports.TypePair = TypePair;
// signals
exports.signal = signal;
exports.ExportSignal = ExportSignal;
// export hints
exports.export_multiline = export_multiline;
exports.ExportMultiline = ExportMultiline;
exports.export_range = export_range;
exports.ExportRange = ExportRange;
exports.export_range_i = export_range_i;
exports.ExportIntRange = ExportIntRange;
exports.export_file = export_file;
exports.ExportFile = ExportFile;
exports.export_dir = export_dir;
exports.export_global_file = export_global_file;
exports.ExportGlobalFile = ExportGlobalFile;
exports.export_global_dir = export_global_dir;
exports.ExportGlobalDir = ExportGlobalDir;
exports.export_exp_easing = export_exp_easing;
exports.ExportExpEasing = ExportExpEasing;
exports.export_array = export_array;
exports.ExportArray = ExportArray;
exports.export_dictionary = export_dictionary;
exports.ExportDictionary = ExportDictionary;
exports.export_object = export_object;
exports.ExportObject = ExportObject;
exports.export_ = export_;
exports.Export = Export;
exports.export_var = export_var;
exports.ExportVar = ExportVar;
exports.export_enum = export_enum;
exports.ExportEnum = ExportEnum;
exports.export_flags = export_flags;
exports.ExportFlags = ExportFlags;
// rpc
exports.rpc = rpc;
exports.Rpc = Rpc;
// other features
exports.onready = onready;
exports.OnReady = OnReady;
exports.tool = tool;
exports.Tool = Tool;
exports.icon = icon;
exports.Icon = Icon;
exports.deprecated = deprecated;
exports.Deprecated = Deprecated;
exports.experimental = experimental;
exports.Experimental = Experimental;
exports.help = help;
exports.Help = Help;
// bind class members, this is the recommended API
exports.createClassBinder = createClassBinder;
