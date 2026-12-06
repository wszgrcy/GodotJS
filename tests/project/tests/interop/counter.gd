extends RefCounted
## 给 JS 用的 GDScript 类：JS 按路径装载这份脚本再 new 出来，
## 用它验证跨语言的方法调用、属性读写、信号连到 JS 函数、参数与返回值的类型搬运。

signal bumped(total: int)

var step: int = 1
var total: int = 0

func add(amount: int) -> int:
	total += amount * step
	return total

func echo_vector(value: Vector2) -> Vector2:
	return value * step

func call_back(callback: Callable, value: int) -> int:
	return callback.call(value)

func emit_bumped(value: int) -> void:
	bumped.emit(value)
