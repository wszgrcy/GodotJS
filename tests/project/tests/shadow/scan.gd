extends Node
## 读一遍 probe 脚本，把引擎问出来的脚本元信息（类名、基类、导出属性）交回给测试脚本核对，
## 顺便把 probe 自己写在 user:// 下的结果文件读出来。这样脚本里查到的结论就变成主线程能直接
## 当数据读的东西，不用去日志里翻。
##
## 同一份读法提供两个入口：一个在后台线程上跑（读脚本的那份环境是 Shadow），
## 一个在主线程上跑（读脚本的那份环境是主环境），两边读回来的东西应当一模一样。

const PROBE := "res://tests/shadow/shadow-probe.ts"
const PROBE_RESULT := "user://shadow-probe.json"


## 删掉上一次跑留下的结果文件
func clean_result_file() -> void:
	if FileAccess.file_exists(PROBE_RESULT):
		DirAccess.remove_absolute(ProjectSettings.globalize_path(PROBE_RESULT))


## 在后台线程上读一遍（读脚本的是 Shadow 环境），结果以 JSON 字符串交回来，
## 免得把后台线程上造出来的 Godot 对象带到主线程去用。
func read_in_background_thread() -> String:
	var thread := Thread.new()
	var err := thread.start(_read_probe)
	if err != OK:
		return JSON.stringify({ "error": "cannot start the scan thread: %s" % error_string(err) })
	return String(thread.wait_to_finish())


## 在主线程上读一遍（读脚本的是主环境）
func read_in_main_thread() -> String:
	return _read_probe()


func _read_probe() -> String:
	var script: Script = ResourceLoader.load(PROBE, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if script == null:
		return JSON.stringify({ "error": "not a script: %s" % PROBE })

	var properties := {}
	for entry in script.get_script_property_list():
		properties[String(entry["name"])] = int(entry["type"])

	return JSON.stringify({
		"caller_thread_id": OS.get_thread_caller_id(),
		"global_name": String(script.get_global_name()),
		"base_type": String(script.get_instance_base_type()),
		"properties": properties,
	})


## 读 probe 写在 user:// 下的结果文件；读不到就交回空串。
## 这份文件是 probe 里动态 import 兑现之后才写的，所以读得到就说明那份环境的队列清过。
func probe_result_text() -> String:
	if not FileAccess.file_exists(PROBE_RESULT):
		return ""
	return FileAccess.get_file_as_string(PROBE_RESULT)
