extends Node
## 在后台线程里读一份脚本：读它的那份环境是 Shadow（编辑器后台线程那种环境，没有逐帧回调）。
## 交给测试用的脚本在那份环境里造 Promise 漏结，测试再回引擎日志里核对报没报出来。

## 读一份脚本并让它在这条线程的环境里执行，返回一句话说明是在哪个线程上读的
## （线程号不同才能证明确实换了环境）。
func load_in_background_thread(script_path: String) -> String:
	var thread := Thread.new()
	var err := thread.start(_load_script.bind(script_path))
	if err != OK:
		return "cannot start the scan thread: %s" % error_string(err)
	return String(thread.wait_to_finish())


func _load_script(script_path: String) -> String:
	# CACHE_MODE_IGNORE_DEEP：每次都重新读这份脚本。留着缓存的话拿到的是已经装载好的那份，
	# 顶层代码不会再跑第二遍，测试也就造不出第二条漏结。
	var script: Script = ResourceLoader.load(script_path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if script == null:
		return "not a script: %s" % script_path
	# 读脚本是惰性的：光 load 只会把源码收下来，要到有人问它的成员才会真去执行。
	# 问一次属性表，执行就落在这条线程的环境里。
	script.get_script_property_list()
	return "loaded on thread %d" % OS.get_thread_caller_id()
