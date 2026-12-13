---
"@godot-js/editor": patch
---

修复 `await import(...)` 拿到的脚本类不能直接 `new`（模块求值完成后不再登记脚本类）

把 ES 模块交给 Node 的加载器之后，「模块求值完成就把默认导出登记成 Godot 脚本类」这一步丢了：
旧引擎自己的解析器在依赖图求值完会对每个模块跑一遍登记，Node 只负责求值，没有留这个回调。
表现是工程里任何**只被 import、还没被脚本资源加载过**的脚本类，`new` 出来直接抛
`unexpected 'new.target', you may be instantiating a script class which is not exported as default`；
先 `ResourceLoader.load` 一遍再 `new` 才正常。老工程「构建产物丢进约定目录、`import` 完直接实例化」
的写法整片被砸断，而发布说明里「动态 import 照样登记成脚本类」的承诺仍然成立。

补法：模块加载钩子在每个工程脚本模块（`res://` / `user://`，`node_modules` 除外，
与引擎侧 `LoadedScript::is_script_module` 同一套规则）的源码末尾追加一段登记调用 ——
ES 写法用自引用（循环依赖的一条边，不会长出第二份模块）拿命名空间，CommonJS 直接取
`module.exports`；模块体跑完就地调 `Environment::note_evaluated_module`，登记逻辑与
`Environment::load` 原来那份共用（同一份 `ScriptClassInfo::_parse_script_class`）。
ES 还是 CommonJS 按源码里的顶层语法判，不按 Node 递的格式标签：标签两边对不上是常态
（Node 对 `.ts` 会递 CJS 标签 `"typescript"`，实际执行又按 ES 模块跑）。登记前先查类对象上的
`ClassModuleId` 标记，脚本资源先加载过也不会重复解析。

没打补丁时的现象分两种顺序（都实测过，方便对号排查）：先 `ResourceLoader.load` 再 `import` 一切
正常（登记随首次用到脚本类的那步发生）；**先 `import` 后 `load`** 时，load 之后 `can_instantiate()`
返回 true 但 JS 侧 `new` 仍报错，要到首次 `script.new()` 这类真正实例化的调用才把登记补上。
打补丁后所有顺序都直接可用。

回归用例在 `tests/project/tests/script-class/`：新增夹具 `libs/lib-import-only.ts`
（除该用例外任何地方不得引用），断言「第一次 `await import` 且从未碰过脚本资源」时
`new` 出来的就是真引擎对象。未打补丁判负（原样复现 `unexpected 'new.target'`），打过判过。
