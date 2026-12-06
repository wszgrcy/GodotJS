extends RefCounted
## 从引擎那边（调用栈里没有任何 JS）走一遍「脚本还有活实例时 reload」。
##
## 为什么要单独一份 GDScript 驱动：脚本重挂原型那套动作（Environment::rebind）是从脚本资源这边进来的，
## 编辑器里的触发者就是引擎本身——EditorFileSystem 报文件变了，脚本被标成待重读，下一次用到这份脚本时
## 重新读文件、重新执行、把还活着的实例重挂到新写的类上。那时候调用栈里只有引擎，V8 那边
## 「当前线程的 isolate」是空的。JS 用例自己去调 reload 时 isolate 已经进过了，走不到这条路，
## 也就照不出「没进 isolate 就进上下文」这种缺陷，所以这件事必须由 GDScript 来做。
##
## 分两步走，顺序由 JS 侧排：begin() 先把活实例建好（这一步在哪条调用栈里都无所谓），
## JS 侧改完文件再调 schedule_reload()，驱动把 reload 那一段挂到引擎的定时器上；
## 定时器到点时是从引擎那边回调进来的，那时候才做 reload 与 can_instantiate，结果记在成员里由 JS 侧取走。

## 跑完了没有（JS 侧轮询这一项）
var done: bool = false
## Script.reload 的返回值（0 = OK）
var reload_err: int = 1
## reload 之后这份脚本还能不能实例化（重挂原型就发生在这一步里面）
var can_instantiate_after: bool = false
## 改动之前那个实例读到的代码
var value_before: int = 0
## reload 之后新建的实例读到的代码
var value_after: int = 0
## 改动之前就存在的那个实例，reload 之后读到的代码
var old_value: int = 0
## 改动之前就存在的那个实例，reload 之后能不能看到新写的方法
var old_has_extra: bool = false
## 脚本类上能不能看到新写的方法
var script_has_extra: bool = false

var _tree: SceneTree = null
var _script: Script = null
var _holder: Node = null

## 建一个挂着这份脚本的活实例，并读一次改动前的代码
func begin(tree: SceneTree, script: Script) -> void:
	_tree = tree
	_script = script
	_holder = Node.new()
	_holder.set_script(script)
	value_before = int(_holder.call("value"))

## 把 reload 那一段挂到引擎的定时器上：到点回调 _reload_from_engine，那条调用栈里没有 JS
func schedule_reload() -> void:
	_tree.create_timer(0.05, true).timeout.connect(_reload_from_engine)

## 收摊：把驱动建的实例放掉
func stop() -> void:
	if _holder != null and is_instance_valid(_holder):
		_holder.free()
	_holder = null
	_script = null
	_tree = null

func _reload_from_engine() -> void:
	reload_err = int(_script.reload(true))
	# 修复前这一段直接段错误：重挂原型要先有「当前线程的 isolate」，从引擎那边进来时那是空的
	can_instantiate_after = _script.can_instantiate()
	var second := Node.new()
	second.set_script(_script)
	value_after = int(second.call("value"))
	script_has_extra = _script.has_script_method("extra")
	old_has_extra = _holder.has_method("extra")
	old_value = int(_holder.call("value"))
	second.free()
	done = true
