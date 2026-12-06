extends Node
## GDScript 这一侧的接待员：JS 用例通过它做「只有 GDScript 能做」的那几件事
## （装载 JS 脚本并实例化、读写它的属性、调它的方法、把信号接到 JS 的方法上），
## 再把结果原样交回，让断言都留在 JS 用例里。

signal ping(text: String)

func new_from_script(script_path: String) -> Object:
	var script: Script = ResourceLoader.load(script_path)
	if script == null:
		return null
	return script.new()

func script_can_instantiate(script_path: String) -> bool:
	var script: Script = ResourceLoader.load(script_path)
	return script != null and script.can_instantiate()

func read_property(object: Object, property_name: String) -> Variant:
	return object.get(property_name)

func write_property(object: Object, property_name: String, value: Variant) -> void:
	object.set(property_name, value)

func call_method(object: Object, method_name: String, args: Array) -> Variant:
	return object.callv(method_name, args)

func connect_ping_to(object: Object, method_name: String) -> void:
	ping.connect(Callable(object, method_name))

func emit_ping(text: String) -> void:
	ping.emit(text)
