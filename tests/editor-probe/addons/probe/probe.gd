@tool
extends EditorPlugin

# GodotJS 编辑器插件 UI 的探针，配合 scripts/test/check-editor-ui.mts 使用。
#
# 分工：探针跑在编辑器进程里，负责两件事——
#   1) 把要操作的东西在屏幕上的位置打印出来（PROBE_MARK 是坐标，PROBE_KEYS 是"先激活这个窗口
#      再按这几个键"），外部脚本用 xdotool 真点真敲；
#   2) 操作完之后检查引擎内部的状态有没有按预期变化（面板是否显示、当前标签页、REPL 里的文本、
#      补全候选列表、磁盘上重新生成的类型声明、装进工程的文件、项目设置的值），
#      变了打 PROBE_OK，没变打 PROBE_BAD。
#   判定只看引擎内部状态与磁盘文件，不看截图。
#
# 输出协议（每行一条，外部脚本按前缀解析）：
#   PROBE_ENV <说明>                       环境信息与诊断，每 60 帧最多打一条
#   PROBE_MARK <名字> <x> <y>              请外部脚本点击这个屏幕坐标
#   PROBE_KEYS <名字> <x> <y> <键>...       请外部脚本激活坐标所在的窗口，再依次按这几个键
#   PROBE_OK 第 N 步通过                    这一步做完，状态确实按预期变了
#   PROBE_BAD <说明>                       状态没按预期变（外部脚本据此判负）
#   PROBE_DONE                             全部跑完
#
# 步骤顺序（一步做完才走下一步，每步都有超时，超时判负）：
#   0 点底部面板的 GodotJS 标签 → 1 点 Statistics 页 → 2 点 REPL 页 → 3 点显式 GC
#   → 4 点 REPL 输入框并敲入表达式 → 5 回车提交 → 6 点生成类型声明 → 7 点安装工程文件
#   → 8 点确认弹窗的确认键 → 9 点 REPL 工具条的清屏（断言输出区被清空）
#   → 10 在 REPL 输入框敲前缀 jsb（断言候选列表出来且含 jsb）
#   → 11 接着补一个点（输入变成 jsb.，断言候选都是 jsb. 打头的完整路径）
#   → 12 点顶部 Project 菜单，菜单弹出后用方向键把高亮移到 Project Settings 并回车
#   → 13 等设置页显示，右边分类树里有 GodotJS/runtime 这一分类
#   → 14 点设置页左边的 GodotJS/runtime 分类 → 15 点那条布尔设置项的勾选框（读回 ProjectSettings）
#   → 16 点设置页的关闭按钮 → 结束
#
# 每步等待外部操作都用 Time.get_ticks_msec() 计时，超时判负，绝不无限等。

const REPL_EXPR := "console.log(\"JSB_PROBE_EVAL=\" + (6*7))"
# 补全第一轮的前缀：`jsb` 是这份模块自己挂在全局对象上的名字，候选里必须有它。
const COMPLETE_PREFIX := "jsb"
const COMPLETE_EXPECT := ["jsb"]
# 第二轮在前一轮后面再补一个点：输入变成 "jsb."，考的是成员补全（先求值点号左边再列成员）。
const COMPLETE_MEMBER_PREFIX := "jsb."
# 项目设置页里要点的分类（左边分类树那一项的 metadata）与要点开的布尔设置项。
# 这些名字的前缀就是模块名 GodotJS（jsb.gen.h 里的 JSB_MODULE_NAME）。
const SETTINGS_CATEGORY := "GodotJS/runtime"
const TOGGLE_SETTING := "GodotJS/runtime/logger/source_map_enabled"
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
const STEP_CLEAR := 9
const STEP_COMPLETE := 10
const STEP_COMPLETE_MEMBER := 11
const STEP_PROJECT_MENU := 12
const STEP_OPEN_SETTINGS := 13
const STEP_SETTINGS_CATEGORY := 14
const STEP_SETTINGS_TOGGLE := 15
const STEP_SETTINGS_CLOSE := 16
const STEP_DONE := 17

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
var output_before_clear := ""
var toggle_before := false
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
		# 编辑器自己弹着进度窗口（生成类型声明、导入资源时都会弹）的时候，点什么都没反应，
		# 这段时间不能算在"等外部点击"的超时里。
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
		STEP_CLEAR:
			wait_clear()
		STEP_COMPLETE:
			wait_complete()
		STEP_COMPLETE_MEMBER:
			wait_complete_member()
		STEP_PROJECT_MENU:
			wait_project_menu()
		STEP_OPEN_SETTINGS:
			wait_settings_page()
		STEP_SETTINGS_CATEGORY:
			wait_settings_category()
		STEP_SETTINGS_TOGGLE:
			wait_settings_toggle()
		STEP_SETTINGS_CLOSE:
			wait_settings_close()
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


# 按继承关系找：EditorProperty、CheckButton 这类要找的是一族子类，不是精确类名。
func _by_inherits(cls: String, root_node: Node = null) -> Array:
	var all: Array = []
	_walk(root_node if root_node != null else get_tree().root, all)
	var hits: Array = []
	for n in all:
		if is_instance_valid(n) and n.is_class(cls):
			hits.append(n)
	return hits


func _first_inherits(cls: String, root_node: Node) -> Node:
	var hits := _by_inherits(cls, root_node)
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


func _find_repl_candidates() -> Node:
	var repl := _find_repl()
	return null if repl == null else _find_first_of(repl, "ItemList")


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


func _candidate_texts(list: Node) -> Array:
	var texts: Array = []
	for i in list.get_item_count():
		texts.append(list.get_item_text(i))
	return texts


# 顶部菜单栏：4.7 里顶部菜单是一条 MenuBar，“Project”这些标题不是一个个控件，而是 MenuBar
# 自己画上去的，只能按它的排版算位（标题文字尺寸 + normal 样式的最小宽，项之间空 h_separation）。
# 标题对应的 PopupMenu 就是 MenuBar 的子节点，叫“Project”。
func _find_menu_bar() -> MenuBar:
	for n in _by_class("MenuBar"):
		for i in n.get_menu_count():
			if n.get_menu_title(i) == "Project" and n.is_visible_in_tree():
				return n
	return null


func _menu_index(bar: MenuBar, title: String) -> int:
	for i in bar.get_menu_count():
		if bar.get_menu_title(i) == title:
			return i
	return -1


# 某个菜单标题在 MenuBar 里的矩形（坐标相对 MenuBar 自己，y 从 0 开始）。
func _menu_item_rect(bar: MenuBar, index: int) -> Rect2:
	var font: Font = bar.get_theme_font("font")
	var font_size: int = bar.get_theme_font_size("font_size")
	var style: StyleBox = bar.get_theme_stylebox("normal")
	var hsep: int = bar.get_theme_constant("h_separation")
	var offset := 0.0
	for i in index:
		if bar.is_menu_hidden(i):
			continue
		offset += _menu_title_size(font, font_size, style, bar.get_menu_title(i)).x + hsep
	return Rect2(Vector2(offset, 0), _menu_title_size(font, font_size, style, bar.get_menu_title(index)))


func _menu_title_size(font: Font, font_size: int, style: StyleBox, title: String) -> Vector2:
	# 引擎算每一项宽窄用的就是标题文字的排版尺寸（单行、不限宽），这里同一算法
	var text_size: Vector2 = font.get_string_size(title, HORIZONTAL_ALIGNMENT_LEFT, -1.0, font_size)
	return text_size + style.get_minimum_size()


func _menu_popup(bar: MenuBar, title: String) -> PopupMenu:
	var index := _menu_index(bar, title)
	return null if index < 0 else bar.get_menu_popup(index)


# 项目设置页：EditorNode 一启动就建好了这个窗口，只是平时不显示。
func _find_settings_page() -> Node:
	return _one("ProjectSettingsEditor")


# 设置页左边的分类树：页面里不止一棵树（右边列设置项的也是一棵 Tree），
# 拿带 GodotJS 分类 metadata 的那一棵。
func _settings_tree(page: Node) -> Node:
	if page == null:
		return null
	for tree in _by_inherits("Tree", page):
		if _find_tree_item(tree, SETTINGS_CATEGORY) != null:
			return tree
	return _first_inherits("Tree", page)


# 设置页右边那一列设置项：每个设置项是一个 EditorProperty 控件，
# 自己知道在改哪条设置（get_edited_property）以及界面上写的什么名字（get_label）。
# 分页看时 get_edited_property 给的是分类以里的相对路径（如 logger/source_map_enabled），
# 完整路径也一并接受，免得分页方式变了就找不到。
func _settings_row(page: Node, setting: String) -> Node:
	if page == null:
		return null
	var relative := setting.substr(SETTINGS_CATEGORY.length() + 1)
	for n in _by_inherits("EditorProperty", page):
		if not n.has_method("get_edited_property"):
			continue
		var prop: String = n.get_edited_property()
		if prop == setting or prop == relative:
			return n
	return null


# 分类树里每一项的 metadata 记的是这条分类的完整路径（例如 "GodotJS/runtime"），
# text 是界面上显示的名字。get_first_child/get_next 不跳开被折叠的项，拿到的是完整一份。
func _walk_tree_items(item: TreeItem, out: Array) -> void:
	var child := item.get_first_child()
	while child != null:
		out.append(child)
		_walk_tree_items(child, out)
		child = child.get_next()


func _tree_items(tree: Tree) -> Array:
	var out: Array = []
	var root := tree.get_root()
	if root != null:
		_walk_tree_items(root, out)
	return out


func _find_tree_item(tree: Tree, metadata: String) -> TreeItem:
	for item in _tree_items(tree):
		if str(item.get_metadata(0)) == metadata:
			return item
	return null


func _dump_tree_items(tree: Tree) -> String:
	var parts: Array = []
	for item in _tree_items(tree):
		parts.append("%s<-%s>" % [item.get_text(0), str(item.get_metadata(0))])
	return " ".join(parts)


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
# 弹窗（安装确认对话框、项目设置页）是另一个系统窗口，控件的全局坐标是相对那个窗口的，
# 所以要用控件自己所属的窗口换算，不能一律用主窗口的位置。
func _window_origin(win: Window) -> Vector2:
	if win == null or win == get_tree().root or win.is_embedded():
		return Vector2(DisplayServer.window_get_position())
	return Vector2(win.get_position())


func _screen_center(n: Control) -> Vector2:
	return _window_origin(n.get_window()) + n.global_position + n.size * 0.5


func _mark_point(name: String, point: Vector2) -> void:
	print("PROBE_MARK " + name + " " + str(int(point.x)) + " " + str(int(point.y)))
	marked = true


func _mark_control(name: String, n: Control) -> void:
	_mark_point(name, _screen_center(n))


# 有些操作没有"点一下"的坐标可用（菜单项的位置引擎不对外给），改成请外部脚本
# 先激活坐标所在的那个窗口，再依次按下这几个键。
func _mark_keys(name: String, point: Vector2, keys: Array) -> void:
	print("PROBE_KEYS " + name + " " + str(int(point.x)) + " " + str(int(point.y))
		+ " " + " ".join(PackedStringArray(keys)))
	marked = true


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
		advance(STEP_CLEAR)
	elif _repl_output_text().find("Invalid template files") >= 0:
		fail("安装入口走完了，但引擎旁边没有模板目录，装不出文件（见 REPL 输出）")


# 第 9 步：REPL 工具条上的「清屏」。先确认输出区里有东西，点完之后要求它真的空了。
func wait_clear() -> void:
	var btn := _find_repl_button("Clear Output")
	if btn == null:
		_diag("还没找到 tooltip 为 Clear Output 的按钮")
		return
	var output := _repl_output_text()
	if not marked:
		if output.strip_edges() == "":
			fail("点清屏之前 REPL 输出区就是空的，这一步证明不了清屏有用")
			return
		if not steady(_screen_center(btn)):
			return
		output_before_clear = output
		print("PROBE_ENV 清屏前输出区 ", output.length(), " 个字符，末段=[",
			output.replace("\n", " | ").right(160), "]")
		_mark_control("clear_button", btn)
		return
	var after := _repl_output_text()
	if after.strip_edges() != "":
		_diag("点过清屏，输出区还剩 " + str(after.length()) + " 个字符："
			+ after.replace("\n", " | ").right(120))
		return
	print("PROBE_ENV 清屏生效：输出区 ", output_before_clear.length(), " 个字符 -> 空")
	advance(STEP_COMPLETE)


# 第 10 步：在 REPL 输入框里敲一段前缀，看补全候选列表出来没有、里面有没有预期的名字。
func wait_complete() -> void:
	var input := _find_repl_input()
	var list := _find_repl_candidates()
	if input == null or list == null:
		_diag("还没找到 REPL 输入框或补全候选列表")
		return
	if not marked:
		if not steady(_screen_center(input)):
			return
		print("PROBE_ENV 补全候选列表 ", describe(list), " 打前缀前可见=", list.visible,
			" 候选数=", list.get_item_count())
		_mark_control("repl_input_complete", input)
		return
	var texts := _completion_texts(COMPLETE_PREFIX)
	if texts.size() == 0:
		_diag("等补全候选（前缀 " + COMPLETE_PREFIX + "）：输入框=[" + input.text
			+ "] 候选可见=" + str(list.visible) + " 候选数=" + str(list.get_item_count()))
		return
	print("PROBE_ENV 前缀「" + COMPLETE_PREFIX + "」的补全候选 ", texts.size(), " 项：",
		", ".join(texts))
	for want in COMPLETE_EXPECT:
		if not texts.has(want):
			fail("前缀 " + COMPLETE_PREFIX + " 的补全候选里没有预期的 " + want
				+ "，实际候选是 " + ", ".join(texts))
			return
	advance(STEP_COMPLETE_MEMBER)


# 第 11 步：在前一轮后面再补一个点，输入变成 "jsb."，考成员补全：
# 候选每一项都必须是 "jsb." 打头的完整路径，不然就是候选表在瞎填。
func wait_complete_member() -> void:
	var input := _find_repl_input()
	var list := _find_repl_candidates()
	if input == null or list == null:
		_diag("还没找到 REPL 输入框或补全候选列表")
		return
	if not marked:
		if not steady(_screen_center(input)):
			return
		_mark_control("repl_input_complete_member", input)
		return
	var texts := _completion_texts(COMPLETE_MEMBER_PREFIX)
	if texts.size() == 0:
		_diag("等成员补全（前缀 " + COMPLETE_MEMBER_PREFIX + "）：输入框=[" + input.text
			+ "] 候选可见=" + str(list.visible) + " 候选数=" + str(list.get_item_count()))
		return
	for text in texts:
		if not text.begins_with(COMPLETE_MEMBER_PREFIX):
			fail("成员补全里出现了不以 " + COMPLETE_MEMBER_PREFIX + " 开头的候选：" + text)
			return
	print("PROBE_ENV 前缀「" + COMPLETE_MEMBER_PREFIX + "」的补全候选 ", texts.size(), " 项：",
		", ".join(texts))
	advance(STEP_PROJECT_MENU)


# 候选表里现在这一批候选：要求输入框里的内容正是我们敲进去的前缀，
# 免得拿上一轮留下的候选当这一步的结果。
func _completion_texts(prefix: String) -> Array:
	var input := _find_repl_input()
	var list := _find_repl_candidates()
	if input == null or list == null or not list.visible:
		return []
	if input.text != prefix:
		return []
	return _candidate_texts(list)


# 第 12 步：点顶部的 Project 菜单。4.7 里顶部菜单是一条 MenuBar，“Project”这些标题不是
# 一个个控件，而是 MenuBar 自己画的，这里按它的排版算出那一项的位置。菜单弹出来之后打一行
# PROBE_KEYS，让外部脚本用方向键把高亮移到「Project Settings」再回车（菜单项的位置引擎不对外给）。
func wait_project_menu() -> void:
	var bar := _find_menu_bar()
	if bar == null:
		_diag("还没找到带 Project 项的顶部菜单栏，MenuBar 共 " + str(_by_class("MenuBar").size()) + " 个")
		return
	if not marked:
		var titles: Array = []
		for i in bar.get_menu_count():
			titles.append("%d:%s" % [i, bar.get_menu_title(i)])
		print("PROBE_ENV 顶部菜单栏 ", describe(bar), " 全局矩形=", bar.get_global_rect(),
			" 菜单 ", bar.get_menu_count(), " 项：", ", ".join(titles))
		var rect := _menu_item_rect(bar, _menu_index(bar, "Project"))
		var point := _window_origin(bar.get_window()) + bar.global_position \
			+ Vector2(rect.position.x + rect.size.x * 0.5, rect.size.y * 0.5)
		print("PROBE_ENV Project 那一项在菜单栏里的矩形=", rect, " 屏幕上的位置=", point)
		if not steady(point):
			return
		_mark_point("project_menu", point)
		return
	var popup := _menu_popup(bar, "Project")
	if popup == null or not popup.visible:
		_diag("点过 Project 菜单，菜单弹窗还没出来")
		return
	var titles: Array = []
	var target := -1
	for i in popup.get_item_count():
		var title := popup.get_item_text(i)
		titles.append("%d:%s" % [i, title])
		if target < 0 and title.begins_with("Project Settings"):
			target = i
	print("PROBE_ENV Project 菜单项 ", popup.get_item_count(), " 项：", ", ".join(titles))
	if target < 0:
		fail("Project 菜单里没有以「Project Settings」开头的菜单项")
		return
	var keys: Array = []
	# 菜单刚弹出时没有高亮项，按一次向下键高亮第一项，之后每多一项多按一次。
	for i in target + 1:
		keys.append("Down")
	keys.append("Return")
	# 弹在屏幕上的菜单位置是引擎自己排的，这里把它记下来，出问题好查。
	print("PROBE_ENV 菜单弹窗窗口=", popup.get_window().get_class(),
		" 内嵌=", popup.get_window().is_embedded(),
		" 位置=", popup.get_window().get_position(), " 尺寸=", popup.get_window().size,
		" 高亮要移到第 ", target, " 项，要按的键=", " ".join(keys))
	_mark_keys("project_menu_keys", _window_origin(popup) + popup.size * 0.5, keys)
	advance(STEP_OPEN_SETTINGS)


# 第 13 步：项目设置页弹出来了没有。顺手把左边的分类树和这一档要看的那一条打出来。
func wait_settings_page() -> void:
	var page := _find_settings_page()
	if page == null:
		_diag("编辑器里还没有项目设置页这个窗口")
		return
	if not page.visible:
		_diag("项目设置页还没显示（visible=false）")
		return
	var tree := _settings_tree(page)
	if tree == null:
		fail("项目设置页里没找到左边的分类树")
		return
	print("PROBE_ENV 项目设置页 ", describe(page), " 窗口位置=",
		page.get_window().get_position(), " 尺寸=", page.get_window().size)
	print("PROBE_ENV 分类树 ", _dump_tree_items(tree))
	if _find_tree_item(tree, SETTINGS_CATEGORY) == null:
		fail("项目设置页左边的分类树里没有 " + SETTINGS_CATEGORY + " 这一分类")
		return
	advance(STEP_SETTINGS_CATEGORY)


# 第 14 步：点左边的 GodotJS/runtime 分类，等右边出现这一分类下的 GodotJS 设置项。
func wait_settings_category() -> void:
	var page := _find_settings_page()
	var tree := _settings_tree(page)
	if tree == null:
		_diag("项目设置页的分类树找不到了")
		return
	var row := _settings_row(page, TOGGLE_SETTING)
	if not marked:
		var item := _find_tree_item(tree, SETTINGS_CATEGORY)
		if item == null:
			_diag("分类树里还没找到 " + SETTINGS_CATEGORY)
			return
		# 分类项可能被滚到看不见的地方，先让引擎把它滚进可视范围再算坐标。
		tree.scroll_to_item(item, false)
		var rect: Rect2 = tree.get_item_area_rect(item, 0)
		var point: Vector2 = _window_origin(tree.get_window()) + tree.global_position + rect.position \
			+ Vector2(60, rect.size.y * 0.5)
		if not steady(point):
			return
		print("PROBE_ENV 分类「", item.get_text(0), "」metadata=", str(item.get_metadata(0)),
			" 在分类树里的矩形=", rect, " 分类树全局矩形=", tree.get_global_rect())
		_mark_point("settings_category", point)
		return
	if row == null:
		var shown: Array = []
		for prop in _by_inherits("EditorProperty", page):
			shown.append("%s(%s)" % [prop.get_edited_property(), prop.get_label()])
		var sel: TreeItem = tree.get_selected()
		_diag("点过分类，右边还没出现 " + TOGGLE_SETTING
			+ "；分类树当前选中=" + ("无" if sel == null else str(sel.get_metadata(0)))
			+ "；右边列出的设置项 " + str(shown.size()) + " 个：" + ", ".join(shown))
		return
	var names: Array = []
	for prop in _by_inherits("EditorProperty", page):
		names.append("%s=%s" % [prop.get_edited_property(), prop.get_label()])
	print("PROBE_ENV 分类「" + SETTINGS_CATEGORY + "」右边列出的设置项：", ", ".join(names))
	print("PROBE_ENV 要改的那一项：", row.get_class(), " 界面上写的名字=", row.get_label(),
		" 设置的键=", row.get_edited_property())
	advance(STEP_SETTINGS_TOGGLE)


# 第 15 步：点那条布尔设置项的勾选框，再从 ProjectSettings 里读回来。
func wait_settings_toggle() -> void:
	var page := _find_settings_page()
	var row := _settings_row(page, TOGGLE_SETTING)
	if row == null:
		_diag("项目设置页里找不到 " + TOGGLE_SETTING)
		return
	# 布尔设置项的编辑控件是 EditorPropertyBool 里嵌的一个勾选框（CheckBox）
	var check := _first_inherits("BaseButton", row)
	if check == null:
		fail("设置项 " + TOGGLE_SETTING + " 那一行里没找到勾选框，改不了值")
		return
	if not marked:
		toggle_before = bool(ProjectSettings.get_setting(TOGGLE_SETTING))
		if not steady(_screen_center(check)):
			return
		print("PROBE_ENV 勾选框 ", describe(check), " 点之前的值=", str(toggle_before),
			" 全局矩形=", check.get_global_rect())
		_mark_control("settings_toggle", check)
		return
	var after := bool(ProjectSettings.get_setting(TOGGLE_SETTING))
	if after == toggle_before:
		_diag("点过勾选框，ProjectSettings 里的值还是 " + str(after)
			+ " 勾选框自己的状态=" + str(check.button_pressed) + " " + _describe_mouse_over())
		return
	if check.button_pressed != after:
		fail("ProjectSettings 读回 " + str(after) + "，但界面上的勾选框是 "
			+ str(check.button_pressed) + "，两边不一致")
		return
	print("PROBE_ENV 改值读回正常：", TOGGLE_SETTING, " ", toggle_before, " -> ", after,
		"（勾选框与 ProjectSettings 一致）")
	advance(STEP_SETTINGS_CLOSE)


# 第 16 步：点项目设置页的关闭按钮，确认窗口真的收掉了。
func wait_settings_close() -> void:
	var page := _find_settings_page()
	if page == null:
		fail("项目设置页的窗口不见了")
		return
	if not marked:
		var ok: Button = page.get_ok_button()
		if ok == null:
			_diag("项目设置页里还没找到关闭按钮")
			return
		if not steady(_screen_center(ok)):
			return
		print("PROBE_ENV 项目设置页的关闭按钮文本=", ok.text,
			" 全局矩形=", ok.get_global_rect())
		_mark_control("settings_close", ok)
		return
	if page.visible:
		_diag("点过关闭按钮，项目设置页还开着 " + _describe_mouse_over())
		return
	var saved := ""
	if FileAccess.file_exists("res://project.godot"):
		var f := FileAccess.open("res://project.godot", FileAccess.READ)
		saved = f.get_as_text()
		f.close()
	if saved.contains(TOGGLE_SETTING):
		print("PROBE_ENV 关掉设置页后 res://project.godot 里写下了这条设置：",
			saved.get_slice("\n", saved.find("\n" + TOGGLE_SETTING)).strip_edges())
	else:
		print("PROBE_ENV 提示：res://project.godot 里没写下这条设置（改完没触发保存也算正常，"
			+ "值已经在 ProjectSettings 里了）")
	advance(STEP_DONE)
