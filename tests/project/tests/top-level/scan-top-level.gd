extends Node
## 在后台线程上装载脚本，把"这条线程是哪条号"和"装出来的是什么"交回给测试脚本。
##
## 交回来的一律是 JSON 文本：后台线程上造出来的 Godot 对象不能拿到主线程去用，只有文本能带回来。
## 每装一份脚本都用 CACHE_MODE_IGNORE_DEEP：留着缓存的话拿到的是已经装好的那份，顶层代码不会再
## 跑第二遍，也就试不出"同一份脚本被求值两遍"这件事了。

const PROBE := "res://tests/top-level/top-level-probe.ts"
const POOL_SEED := "res://tests/top-level/pool-seed.ts"
const MARK_FILE := "user://top-level-marks.txt"


## 删掉上一次跑留下的打点文件，让计数从零开始
func clean_marks() -> void:
	if FileAccess.file_exists(MARK_FILE):
		DirAccess.remove_absolute(ProjectSettings.globalize_path(MARK_FILE))


## 打点文件里有几行就是顶层代码跑了几遍
func mark_count() -> int:
	if not FileAccess.file_exists(MARK_FILE):
		return 0
	var count := 0
	for line in FileAccess.get_file_as_string(MARK_FILE).split("\n"):
		if String(line).strip_edges() != "":
			count += 1
	return count


## 第一条后台线程：装载一份用不到的脚本，把一份 Shadow 环境领出来再用完交回环境池
func seed_in_background_thread() -> String:
	return _run_on_thread(POOL_SEED)


## 第二条后台线程：装载探针脚本。它领到的环境是前一条线程建的那份
func read_probe_in_background_thread() -> String:
	return _run_on_thread(PROBE)


func _run_on_thread(script_path: String) -> String:
	var thread := Thread.new()
	var err := thread.start(_load_script.bind(script_path))
	if err != OK:
		return JSON.stringify({ "error": "cannot start the reader thread: %s" % error_string(err) })
	return String(thread.wait_to_finish())


func _load_script(script_path: String) -> String:
	var script: Script = ResourceLoader.load(script_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if script == null:
		return JSON.stringify({ "error": "not a script: %s" % script_path })
	# 装载脚本是惰性的：光 load 只会把源码收下来，要到有人问它的成员才会真去执行。
	# 问一次属性表，执行就落在这条线程的环境里；顺带把问出来的属性表交回去，好确认这一步真的跑了。
	var properties := {}
	for entry in script.get_script_property_list():
		properties[String(entry["name"])] = int(entry["type"])
	return JSON.stringify({
		"thread_id": OS.get_thread_caller_id(),
		"global_name": String(script.get_global_name()),
		"properties": properties,
	})
