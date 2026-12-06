@tool
extends EditorPlugin

# GodotJS 编辑器插件 UI 的探针，配合 scripts/test/check-editor-ui.mts 使用。
#
# 分工：探针跑在编辑器进程里，负责两件事——
#   1) 把要点的控件在屏幕上的中心坐标打印出来（PROBE_MARK），外部脚本照着坐标喂真鼠标；
#   2) 点完之后检查引擎内部的状态有没有按预期变化（面板是否显示、当前标签页、REPL 里的文本、
#      磁盘上重新生成的类型声明、装进工程的文件），变了打 PROBE_OK，没变打 PROBE_BAD。
#   判定只看引擎内部状态，不看截图。
#
# 输出协议（每行一条，外部脚本按前缀解析）：
#   PROBE_ENV <说明>           环境信息，诊断用
#   PROBE_MARK <名字> <x> <y>  请外部脚本点击这个屏幕坐标
#   PROBE_OK 第 N 步通过        这一步点完，状态确实按预期变了
#   PROBE_BAD <说明>           状态没按预期变（外部脚本据此判负）
#   PROBE_DONE                 全部跑完
#
# 每步等待外部操作都用 Time.get_ticks_msec() 计时，超时判负，绝不无限等。

const REPL_EXPR := "console.log(\"JSB_PROBE_EVAL=\" + (6*7))"
const STEP_TIMEOUT_MS := 40000
# 生成类型声明要把整个工程的资源过一遍，给的时间放宽些。
const TYPES_TIMEOUT_MS := 180000

const STEP_BOTTOM_TAB := 0
const STEP_STATS_TAB := 1
const STEP_REPL_TAB := 2
const STEP_GC := 3
const STEP_EVAL_TYPE := 4
const STEP_EVAL_SUBMIT := 5
const STEP_TYPES := 6
const STEP_INSTALL := 7
const STEP_INSTALL_CONFIRM := 8
const STEP_DONE := 9

var step := STEP_BOTTOM_TAB
var step_started_at := 0
var step_frames := 0
var marked := false
var mark_candidate := Vector2.INF
var mark_stable_count := 0
var finished := false
var diag_tick := 0
var last_ticks := 0
var paused_ms := 0
var typings_before := 0
var confirm_dialog: ConfirmationDialog = null

# 编辑器在首次导入资源时会把插件重建一次，于是同时存在两个探针实例。
# 只让最后建起来的那个跑，否则两边各自打坐标、各自判超时，会把外部脚本搞乱。
static var active_instance := 0


func _is_active() -> bool:
	return get_instance_id() == active_instance


func _enter_tree() -> void:
	print("PROBE_ENV 插件实例启动 pid=", OS.get_process_id(), " 实例=", get_instance_id())
	active_instance = get_instance_id()
	# 编辑器刚启动时界面还没建完，等两帧再开始。
	set_process(false)
	await get_tree().process_frame
	await get_tree().process_frame
	if not _is_active():
		# 这份插件在导入资源的过程中又被重建了一次，旧的那份不该再跑。
		set_process(false)
		return
	print("PROBE_ENV 窗口位置=", DisplayServer.window_get_position(),
		" 尺寸=", DisplayServer.window_get_size())
	print("PROBE_ENV 停靠面板=", describe(_find_docked_panel()), " REPL=", describe(_find_repl()))
	print("PROBE_ENV 底部面板收起状态=", not _dock_visible())
	if _find_docked_panel() == null or _find_repl() == null:
		fail("编辑器里没找到 GodotJS 的停靠面板/REPL，插件没装起来")
		return
	if _dock_visible():
		fail("起点要求底部面板收起，否则点 GodotJS 标签这一步测不出效果")
		return
	step_started_at = Time.get_ticks_msec()
	last_ticks = step_started_at
	set_process(true)


func _exit_tree() -> void:
	pass


func _process(_delta: float) -> void:
	if finished or not _is_active():
		return
	step_frames += 1
	var now := Time.get_ticks_msec()
	if _progress_running():
		# 编辑器自己弹着进度窗口（生成类型声明就会有）的时候，点什么都没反应，
		# 这段时间不能算在“等外部点击”的超时里。
		var span := now - last_ticks
		step_started_at += span
		paused_ms += span
		last_ticks = now
		if paused_ms > 300000:
			fail("进度窗口开着超过 5 分钟，没法继续")
			return
		_diag("进度窗口还开着，先等它结束")
		return
	last_ticks = now
	if now - step_started_at > _step_timeout():
		fail("第 %d 步等待超时（%d 毫秒内没等到预期的状态变化）" % [step, _step_timeout()])
		return
	match step:
		STEP_BOTTOM_TAB:
			wait_tab("GodotJS", "godotjs_tab", _dock_visible, STEP_STATS_TAB)
		STEP_STATS_TAB:
			wait_tab("Statistics", "statistics_tab", tab_checker("Statistics"), STEP_REPL_TAB)
		STEP_REPL_TAB:
			wait_tab("REPL", "repl_tab", tab_checker("REPL"), STEP_GC)
		STEP_GC:
			wait_button("Explicit GC", "gc_button", STEP_EVAL_TYPE, gc_checker)
		STEP_EVAL_TYPE:
			wait_eval_typed()
		STEP_EVAL_SUBMIT:
			wait_eval_submitted()
		STEP_TYPES:
			wait_button("Generate types", "generate_types", STEP_INSTALL, types_checker)
		STEP_INSTALL:
			wait_button("Install GodotJS project files", "install_files",
				STEP_INSTALL_CONFIRM, install_dialog_checker)
		STEP_INSTALL_CONFIRM:
			wait_install_finished()
		STEP_DONE:
			print("PROBE_DONE")
			get_tree().quit()


func _step_timeout() -> int:
	return TYPES_TIMEOUT_MS if step == STEP_TYPES else STEP_TIMEOUT_MS


func fail(msg: String) -> void:
	if not _is_active():
		return
	print("PROBE_BAD " + msg)
	finished = true
	get_tree().quit()


func advance(next_step: int) -> void:
	print("PROBE_OK 第 %d 步通过" % step)
	step = next_step
	marked = false
	step_frames = 0
	mark_candidate = Vector2.INF
	mark_stable_count = 0
	step_started_at = Time.get_ticks_msec()


# 点一下要用的坐标得等界面排好版再打：刚点完标签、刚展开面板的那几帧，控件的全局位置
# 还是上一版布局的值，照那个坐标点会点到空处。这里要求同一个坐标连续几帧不变才认。
func steady(point: Vector2) -> bool:
	if point != mark_candidate:
		mark_candidate = point
		mark_stable_count = 0
		return false
	mark_stable_count += 1
	return step_frames >= 10 and mark_stable_count >= 3


# ---------------------------------------------------------------- 控件查找

# 必须带上内部子节点：TabContainer 的标签条就是内部子节点，
# 不加 include_internal 根本找不到它。
func _walk(node: Node, out: Array) -> void:
	for c in node.get_children(true):
		out.append(c)
		_walk(c, out)


func _by_class(cls: String) -> Array:
	var all: Array = []
	_walk(get_tree().root, all)
	var hits: Array = []
	for n in all:
		if is_instance_valid(n) and n.get_class() == cls:
			hits.append(n)
	return hits


func _one(cls: String) -> Node:
	var hits := _by_class(cls)
	return hits[0] if hits.size() > 0 else null


func describe(n: Node) -> String:
	if n == null:
		return "<无>"
	return "%s vis_in_tree=%s" % [n.get_class(), str(_vis(n))]


func _vis(n: Node) -> bool:
	return n is CanvasItem and (n as CanvasItem).is_visible_in_tree()


# 编辑器自己的进度窗口（生成类型声明、导入资源时都会弹）。
# 它开着的时候鼠标点不到后面的控件，必须等它关掉。
func _progress_running() -> bool:
	for p in _by_class("ProgressDialog"):
		if p.visible:
			return true
	return false


func _find_docked_panel() -> Node:
	return _one("GodotJSDockedPanel")


func _dock_visible() -> bool:
	var panel := _find_docked_panel()
	return panel != null and _vis(panel)


func _find_repl() -> Node:
	return _one("GodotJSREPL")


func _descendants(root_node: Node) -> Array:
	var all: Array = []
	_walk(root_node, all)
	return all


func _find_first_of(root_node: Node, cls: String) -> Node:
	for n in _descendants(root_node):
		if is_instance_valid(n) and n.get_class() == cls:
			return n
	return null


func _find_repl_output() -> Node:
	var repl := _find_repl()
	return null if repl == null else _find_first_of(repl, "RichTextLabel")


func _find_repl_input() -> Node:
	var repl := _find_repl()
	return null if repl == null else _find_first_of(repl, "LineEdit")


# REPL 工具条上只有图标的按钮靠 tooltip 区分（tooltip 写的就是按钮名）。
func _find_repl_button(tooltip: String) -> Node:
	var repl := _find_repl()
	if repl == null:
		return null
	for n in _descendants(repl):
		if is_instance_valid(n) and n is Button and n.tooltip_text == tooltip:
			return n
	return null


func _repl_output_text() -> String:
	var out := _find_repl_output()
	if out == null:
		return ""
	return out.get_text() + "\n" + out.get_parsed_text()


func _find_tab_bar(title: String) -> Node:
	for tb in _by_class("TabBar"):
		for i in tb.get_tab_count():
			if tb.get_tab_title(i) == title:
				return tb
	return null


func _find_tab_container(title: String) -> Node:
	for tc in _by_class("TabContainer"):
		for i in tc.get_tab_count():
			if tc.get_tab_title(i) == title:
				return tc
	return null


func _tab_index(owner: Object, title: String) -> int:
	for i in owner.get_tab_count():
		if owner.get_tab_title(i) == title:
			return i
	return -1


# 屏幕坐标 = 控件所在窗口在屏幕上的位置 + 控件在那个窗口里的全局位置。
# 弹窗（比如安装确认对话框）可能是另一个系统窗口，控件的全局坐标是相对那个窗口的，
# 所以要用控件自己所属的窗口换算，不能一律用主窗口的位置。
func _screen_center(n: Control) -> Vector2:
	var win := n.get_window()
	var origin := Vector2(DisplayServer.window_get_position())
	if win != null and win != get_tree().root:
		origin = Vector2(win.get_position())
	return origin + n.global_position + n.size * 0.5


func _mark_point(name: String, point: Vector2) -> void:
	print("PROBE_MARK " + name + " " + str(int(point.x)) + " " + str(int(point.y)))
	marked = true


func _mark_control(name: String, n: Control) -> void:
	_mark_point(name, _screen_center(n))


func _tab_point(bar: Node, idx: int) -> Vector2:
	var r: Rect2 = bar.get_tab_rect(idx)
	return _screen_center(bar) - bar.size * 0.5 + r.position + r.size * 0.5


func _diag(msg: String) -> void:
	diag_tick += 1
	if diag_tick % 60 == 1:
		print("PROBE_ENV " + msg)


# ---------------------------------------------------------------- 通用等待

# 等某个标签被点中：先在场景树里找到带这个标题的标签条，打出坐标让外部点，
# 然后轮询 done() 判断点完之后的状态变化。
func wait_tab(title: String, mark_name: String, done: Callable, next_step: int) -> void:
	var bar := _find_tab_bar(title)
	if bar == null:
		_diag("还没找到标题为 " + title + " 的标签条")
		return
	if not marked:
		var idx := _tab_index(bar, title)
		var point := _tab_point(bar, idx)
		if not steady(point):
			return
		print("PROBE_ENV 标签「" + title + "」在标签条 ", describe(bar), " 序号=", idx,
			" 标签矩形=", bar.get_tab_rect(idx), " 标签条全局矩形=", bar.get_global_rect())
		_mark_point(mark_name, point)
		return
	if marked:
		_diag("等「" + title + "」生效：鼠标下的控件=" + _describe_mouse_over()
			+ " 面板状态=" + _bottom_panel_state())
	if done.call():
		advance(next_step)


# 鼠标现在压在哪个控件上、键盘焦点在谁身上。外部脚本点完不动，这两项就能确认坐标算得对不对。
func _describe_mouse_over() -> String:
	var vp: Viewport = get_tree().root
	var hovered: Control = vp.gui_get_hovered_control()
	var focus: Control = vp.gui_get_focus_owner()
	return "悬停=%s 焦点=%s 窗口内鼠标=%s" % [
		_describe_control(hovered), _describe_control(focus), str(vp.get_mouse_position())]


func _describe_control(c: Control) -> String:
	if c == null:
		return "<无>"
	return "%s(%s)@%s" % [c.get_class(), c.name, str(c.global_position)]


func _bottom_panel_state() -> String:
	for bp in _by_class("EditorBottomPanel"):
		return "current_tab=%s 面板 vis_in_tree=%s" % [bp.current_tab, str(_vis(bp))]
	return "<无底部面板>"


func tab_checker(title: String) -> Callable:
	return func() -> bool:
		var container := _find_tab_container(title)
		if container == null:
			return false
		var idx := _tab_index(container, title)
		return idx >= 0 and container.current_tab == idx


func wait_button(tooltip: String, mark_name: String, next_step: int, done: Callable) -> void:
	var btn := _find_repl_button(tooltip)
	if btn == null:
		_diag("还没找到 tooltip 为 " + tooltip + " 的按钮")
		return
	if not marked:
		if not steady(_screen_center(btn)):
			return
		print("PROBE_ENV 按钮「" + tooltip + "」", describe(btn),
			" 全局矩形=", btn.get_global_rect())
		_mark_control(mark_name, btn)
		return
	if done.call():
		advance(next_step)
	else:
		_diag("等按钮「" + tooltip + "」生效：" + _describe_mouse_over())


func gc_checker() -> bool:
	return _repl_output_text().find("Explicit GC requested") >= 0


# ---------------------------------------------------------------- 各步骤

func wait_eval_typed() -> void:
	var input := _find_repl_input()
	if input == null:
		_diag("还没找到 REPL 输入框")
		return
	if not marked:
		if not steady(_screen_center(input)):
			return
		print("PROBE_ENV REPL 输入框", describe(input), " 全局矩形=", input.get_global_rect())
		_mark_control("repl_input", input)
		return
	if input.text == REPL_EXPR:
		advance(STEP_EVAL_SUBMIT)


func wait_eval_submitted() -> void:
	if _repl_output_text().find(REPL_EXPR) >= 0:
		typings_before = _typings_stamp()
		print("PROBE_ENV 表达式已提交执行，REPL 输出末段：",
			_repl_output_text().replace("\n", " | "))
		advance(STEP_TYPES)


func _typings_stamp() -> int:
	# 生成类型声明会重写 res://typings/ 里那批 godot*.gen.d.ts，拿这批文件里最新的修改时间作凭据。
	var dir := DirAccess.open("res://typings")
	if dir == null:
		return 0
	var base := ProjectSettings.globalize_path("res://typings")
	var newest := 0
	dir.list_dir_begin()
	var entry := dir.get_next()
	while entry != "":
		if not dir.current_is_dir():
			newest = int(max(newest, FileAccess.get_modified_time(base.path_join(entry))))
		entry = dir.get_next()
	dir.list_dir_end()
	return newest


func types_checker() -> bool:
	var after := _typings_stamp()
	if after > typings_before:
		print("PROBE_ENV 类型声明文件已重新生成，修改时间 ", typings_before, " -> ", after)
		return true
	return false


func install_dialog_checker() -> bool:
	confirm_dialog = _find_confirm_dialog()
	if confirm_dialog != null:
		print("PROBE_ENV 安装确认弹窗已出现")
		return true
	_diag("点过安装按钮，还没等到确认弹窗")
	return false


func _find_confirm_dialog() -> ConfirmationDialog:
	# 安装确认弹窗是插件自己的类（继承 ConfirmationDialog）。
	for w in _by_class("InstallGodotJSPresetConfirmationDialog"):
		if w.visible:
			return w
	return null


func wait_install_finished() -> void:
	if confirm_dialog == null:
		fail("找不到安装确认弹窗")
		return
	if not marked:
		# 要点的是确认按钮，不是“取消”；AcceptDialog 自己知道哪个是确认按钮。
		var ok := confirm_dialog.get_ok_button()
		if ok == null:
			_diag("确认弹窗里还没找到确认按钮")
			return
		if not steady(_screen_center(ok)):
			return
		print("PROBE_ENV 确认按钮所在窗口=", ok.get_window().get_class(),
			" 内嵌在主窗口里=", ok.get_window().is_embedded(),
			" 窗口位置=", ok.get_window().get_position(),
			" 窗口尺寸=", ok.get_window().size,
			" 按钮矩形=", ok.get_global_rect(), " 按钮文本=", ok.text)
		_mark_control("install_confirm", ok)
		return
	_diag("等安装结果：确认窗口还开着=" + str(confirm_dialog.visible)
		+ " " + _describe_mouse_over()
		+ " REPL 输出尾部=[" + _repl_output_text().replace("\n", " | ").right(160) + "]")
	if FileAccess.file_exists("res://tsconfig.json"):
		print("PROBE_ENV 工程文件已装上：res://tsconfig.json 现在存在")
		advance(STEP_DONE)
	elif _repl_output_text().find("Invalid template files") >= 0:
		fail("安装入口走完了，但引擎旁边没有模板目录，装不出文件（见 REPL 输出）")
