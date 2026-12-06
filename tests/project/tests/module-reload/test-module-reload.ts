import gd from "godot";
import { beginAsyncTest, endAsyncTest, reportTestCompleted, reportTestFailure } from "../test-status";

/**
 * 脚本热重载的底层语义：改了脚本内容之后，把那份模块从缓存里忘掉，再要一次就必须重新读文件、
 * 重新执行，新代码生效。
 *
 * 引擎里热重载的全部逻辑就是「让 Node 忘掉 require.cache 里那一项」这个入口：JS 那边是
 * `jsb.node.forget`，C++ 那边是 `Environment::forget_module`，脚本资源这边的总入口是 `Script.reload`。
 * 编辑器里的文件监视只是它的触发器，不属于本场景的判据（那条触发链路怎么走的、能不能自动化，
 * 结论写在 docs/capability-coverage.json 的 script-reload 条目里）。这里钉五件事：
 *
 * 1. 忘掉一份 CommonJS 模块之后再 require：重新读文件、重新执行，新的返回值与新写的方法都看得见；
 * 2. 只作废被点名的那一份：它 require 进来的模块还在缓存里（拿回来的还是同一个对象、没重跑），
 *    点名那一份它才重跑；
 * 3. 挂在节点上的脚本走 `Script.reload` 时同样生效：新实例读新代码，改动之前就存在的旧实例
 *    会被重新挂到新写的类上（跟着变），脚本类上也看得到新写的方法；
 * 4. ES 模块（`.ts`）抹了也不重跑：require(esm) 会在 CommonJS 的缓存里留一项，`forget` 抹得掉那一项，
 *    但 ES 模块真正那份模块图 Node 没留清除入口（见 docs/node-godot-integration-map.md 里 forget 那一行），
 *    所以改了文件再要一次还是旧代码，要拿新代码只能重启引擎。
 *    哪一天 ES 模块也能重跑了，第 4 组断言会红，提醒连同文档一起更新。
 * 5. 同一件事由引擎那边触发时也要成立（编辑器里就是这么触发的）：那时候调用栈里没有 JS，
 *    V8 那边「当前线程的 isolate」是空的，重挂原型那一步得自己把 isolate 进进去。
 *    这一段由同目录的 engine-driver.gd 代跑，理由写在那份文件里。
 *
 * 素材每次被执行都会打印一行 `JSB_MODULE_RELOAD <名字> run=N`。执行次数记在 globalThis 上：
 * 模块被重新执行时它自己里的变量会从头再来，只有挂在外面才数得准。
 */

const DIR = "res://tests/module-reload";
/** 依赖模块（CommonJS），被 fx-reloadable.js 引进来，用来验「只作废被点名的那一份」 */
const DEP = `${DIR}/fx-dep.js`;
/** 主角模块（CommonJS） */
const CJS = `${DIR}/fx-reloadable.js`;
/** 主角模块（ES 模块） */
const ES = `${DIR}/fx-reloadable-es.ts`;
/** 挂到节点上的脚本类（CommonJS） */
const SCRIPT_CJS = `${DIR}/fx-script-class.js`;
/** 挂到节点上的脚本类（ES 模块） */
const SCRIPT_ES = `${DIR}/fx-script-class-es.ts`;
/** 挂到节点上的脚本类（CommonJS），专给「由引擎那边触发 reload」那一组用，避开与第三组改同一份文件 */
const ENGINE_SCRIPT = `${DIR}/fx-engine-reload.js`;
/** 驱动上面那组用例的 GDScript 类 */
const ENGINE_DRIVER = `${DIR}/engine-driver.gd`;
/** 素材里标出「新写的方法插这里」的记号，测试把这一行换成一个新方法 */
const EXTRA_MARK = "// __JSB_EXTRA__";

/** 素材在 globalThis 上留下的执行次数，键名与素材里写的一致 */
type RunKey =
	| "JSB_DEP_RUNS"
	| "JSB_CJS_RUNS"
	| "JSB_ES_RUNS"
	| "JSB_SCRIPT_RUNS"
	| "JSB_ES_SCRIPT_RUNS"
	| "JSB_ENGINE_RELOAD_RUNS";

const globals = globalThis as unknown as Record<string, number | undefined>;
const jsbNode = (globalThis as { jsb?: { node?: { forget?: (spec: string) => boolean } } }).jsb?.node;

function runs(key: RunKey): number {
	return globals[key] ?? 0;
}

function write(path: string, text: string): void {
	const file = gd.FileAccess.open(path, gd.FileAccess.ModeFlags.WRITE);
	if (file === null) {
		throw new Error(`${path} 写不进去（错误码 ${gd.FileAccess.get_open_error()}）`);
	}
	file.store_string(text);
	file.flush();
}

function read(path: string): string {
	return String(gd.FileAccess.get_file_as_string(path));
}

function sleep(ms: number): Promise<void> {
	return new Promise((resolve) => setTimeout(resolve, ms));
}

/**
 * 等到「现在这一刻的秒数」已经晚于文件的修改时间。
 * 文件的修改时间只细到秒，而引擎判「文件变过」是先比时间再比内容，同一秒里改写完它是不认的。
 */
async function waitUntilFileSecondIsPast(path: string): Promise<void> {
	for (let round = 0; round < 100; round++) {
		if (Math.floor(Date.now() / 1000) > Number(gd.FileAccess.get_modified_time(path))) {
			return;
		}
		await sleep(50);
	}
	throw new Error(`${path} 的修改时间等不到被现在超过`);
}

/** Node 的 CommonJS 缓存里有没有这份文件（缓存的键是操作系统路径，这里去掉 res:// 再比结尾） */
function inRequireCache(path: string): boolean {
	const tail = path.replace("res://", "");
	return Object.keys(require.cache).some((key) => key.endsWith(tail));
}

/** 挂上这份脚本的节点，连同它 value() 的结果一起交回来 */
function instantiate(script: any): { holder: any; value: number } {
	const holder: any = new gd.Node();
	holder.set_script(script);
	if (!holder.has_method("value")) {
		holder.free();
		throw new Error("脚本建出来的对象没有 value()");
	}
	return { holder, value: Number(holder.callv("value", [])) };
}

/**
 * 把素材改成「改动版」：value 改成返回 2，并把记号那一行换成一个新写的方法。
 * 改不动就直接抛——素材被改过而这里的改写没生效的话，绝不能悄悄当成通过。
 */
function toChanged(text: string, valueLine: string, extraBody: string): string {
	if (!text.includes(valueLine) || !text.includes(EXTRA_MARK)) {
		throw new Error(`素材里找不到要改写的那两处（${valueLine} / ${EXTRA_MARK}），素材格式变了`);
	}
	const changed = text.replace(valueLine, valueLine.replace("1", "2")).replace(EXTRA_MARK, extraBody);
	if (changed === text) {
		throw new Error("改写没生效，检查 toChanged 里的改写规则");
	}
	return changed;
}

export default class TestModuleReload extends gd.Node {
	private failed = false;

	private expect(label: string, actual: unknown, expected: unknown): void {
		if (actual === expected) {
			console.log(`module-reload ok: ${label} -> ${String(actual)}`);
			return;
		}
		this.failed = true;
		// 每条失配都自己打一行：reportTestFailure 只留下第一条，不补这一句后面的失配会在日志里隐身
		console.error(`module-reload FAIL: ${label} — 期望 ${String(expected)}，实际 ${String(actual)}`);
		reportTestFailure(`module-reload: ${label}`, `期望 ${String(expected)}，实际 ${String(actual)}`);
	}

	async _ready() {
		beginAsyncTest();
		try {
			await this.runAll();
		} catch (error) {
			this.failed = true;
			reportTestFailure("module-reload", error);
		} finally {
			endAsyncTest();
		}

		const tree = this.get_tree();
		if (tree !== null && tree.current_scene === this) {
			// 只有本场景自己被当主场景跑才由本场景收摊；被 start.ts 收进套件时这两件事归 start.ts
			if (!this.failed) {
				reportTestCompleted();
			}
			tree.quit();
		}
	}

	private async runAll(): Promise<void> {
		if (jsbNode?.forget === undefined) {
			throw new Error("没有 jsb.node.forget，这份构建里没有 Node 的模块缓存可清");
		}
		const forget = jsbNode.forget;

		// 素材的原样先读下来，收尾按原样写回去，跑完工作区里不会留下任何差异
		const originals = new Map<string, string>();
		for (const path of [DEP, CJS, ES, SCRIPT_CJS, SCRIPT_ES, ENGINE_SCRIPT]) {
			originals.set(path, read(path));
		}
		// 会被改写的那几份里必须有记号；没记号说明停在改动版（上一次跑到一半崩了）
		for (const path of [CJS, ES, SCRIPT_CJS, SCRIPT_ES, ENGINE_SCRIPT]) {
			if (!originals.get(path)!.includes(EXTRA_MARK)) {
				// 这里不猜原样，直接让人还原
				throw new Error(`${path} 里没有 ${EXTRA_MARK}，像是停在改动版，先用 git 还原本目录再跑`);
			}
		}

		try {
			this.commonJsModule(forget);
			this.esModule(forget);
			await this.scriptClassReload(SCRIPT_CJS, "JSB_SCRIPT_RUNS", true);
			await this.esScriptClassReload();
			await this.engineSideReload();
		} finally {
			for (const [path, text] of originals) {
				write(path, text);
			}
		}
	}

	/** 一与二：忘掉一份 CommonJS 模块，只作废被点名的那一份，它引进来的依赖不受影响 */
	private commonJsModule(forget: (spec: string) => boolean): void {
		type Shape = { value(): number; depStamp: { run: number }; extra?: () => number };
		const depBefore = runs("JSB_DEP_RUNS");
		const cjsBefore = runs("JSB_CJS_RUNS");

		const mod1 = require(CJS) as Shape;
		this.expect("CommonJS 那份改动前 value()", mod1.value(), 1);
		this.expect("CommonJS 那份新执行了一次", runs("JSB_CJS_RUNS"), cjsBefore + 1);
		this.expect("它引进来的依赖也新执行了一次", runs("JSB_DEP_RUNS"), depBefore + 1);
		this.expect("CommonJS 那份在 require.cache 里", inRequireCache(CJS), true);
		const depStamp = (require(DEP) as { stamp: { run: number } }).stamp;
		this.expect("主角模块拿到的依赖就是缓存里那一份", mod1.depStamp === depStamp, true);

		write(CJS, toChanged(read(CJS), "exports.value = () => 1;", "exports.extra = () => 7;"));
		this.expect("点名忘掉 CommonJS 那份", forget(CJS), true);
		const mod2 = require(CJS) as Shape;
		this.expect("忘掉之后再 require，新代码生效", mod2.value(), 2);
		this.expect("被点名的那份又执行了一次", runs("JSB_CJS_RUNS"), cjsBefore + 2);
		this.expect("新写的方法看得见", typeof mod2.extra, "function");
		this.expect("它引进来的依赖没有被重新执行", runs("JSB_DEP_RUNS"), depBefore + 1);
		this.expect("依赖还是同一个对象", mod2.depStamp === depStamp, true);

		this.expect("点名忘掉那份依赖", forget(DEP), true);
		const depStamp2 = (require(DEP) as { stamp: { run: number } }).stamp;
		this.expect("那份依赖被重新执行", runs("JSB_DEP_RUNS"), depBefore + 2);
		this.expect("那份依赖换成了新对象", depStamp2 === depStamp, false);
	}

	/** 四的前半：ES 模块抹掉缓存那一项也不重跑，新代码不生效 */
	private esModule(forget: (spec: string) => boolean): void {
		type Shape = { value(): number; extra?: () => number };
		const esBefore = runs("JSB_ES_RUNS");

		const es1 = require(ES) as Shape;
		this.expect("ES 那份改动前 value()", es1.value(), 1);
		this.expect("ES 那份新执行了一次", runs("JSB_ES_RUNS"), esBefore + 1);
		console.log(`module-reload info: ES 那份在 require.cache 里 -> ${String(inRequireCache(ES))}`);

		write(ES, toChanged(read(ES), "\treturn 1;", "export function extra(): number {\n\treturn 7;\n}"));
		// require(esm) 会在 CommonJS 的缓存里留一项，所以 forget() 报的是“抹掉了”；
		// 但 ES 模块真正那份模块图不在这里，抹这一项只能拿到原来那份代码。
		this.expect("点名忘掉 ES 那份：require.cache 那一项抹得掉", forget(ES), true);
		const es2 = require(ES) as Shape;
		this.expect("ES 那份再 require 还是旧代码", es2.value(), 1);
		this.expect("ES 那份没有重新执行", runs("JSB_ES_RUNS"), esBefore + 1);
		this.expect("ES 那份上也看不到新写的方法", typeof es2.extra, "undefined");
	}

	/** 三：挂到节点上的脚本走引擎那条 reload 入口。reloads=false 的是 ES 模块那份，它照旧不变 */
	private async scriptClassReload(path: string, key: RunKey, reloads: boolean): Promise<void> {
		const before = runs(key);
		const script: any = gd.ResourceLoader.load(path);
		if (script === null) {
			throw new Error(`${path} 装载失败`);
		}

		const oldOne = instantiate(script);
		this.expect(`${path} 改动前实例的 value()`, oldOne.value, 1);
		this.expect(`${path} 的模块新执行了一次`, runs(key), before + 1);

		await waitUntilFileSecondIsPast(path);
		const extraBody = reloads ? "extra() {\n\t\t\treturn 7;\n\t}" : "extra(): number {\n\t\t\treturn 7;\n\t}";
		write(path, toChanged(read(path), "\t\treturn 1;", extraBody));
		this.expect(`${path} 的 Script.reload 返回 OK`, Number(script.reload(true)), 0);
		// reload 只是登记成「待重读」，下一次用到这份脚本时才真的重新读、重新执行
		this.expect(`${path} reload 之后还能实例化`, script.can_instantiate(), true);

		const newOne = instantiate(script);
		this.expect(`${path} 新实例读到的代码`, newOne.value, reloads ? 2 : 1);
		this.expect(`${path} 的脚本类上新写的方法`, script.has_script_method("extra"), reloads);
		this.expect(`${path} 的模块执行次数`, runs(key), reloads ? before + 2 : before + 1);
		// 改动之前就存在的那个实例：能重载就被重新挂到新类上（跟着变），不能重载就照旧
		this.expect(
			`${path} 那个旧实例有没有跟上新代码`,
			oldOne.holder.has_method("extra"),
			reloads,
		);
		this.expect(`${path} 那个旧实例的 value()`, Number(oldOne.holder.callv("value", [])), reloads ? 2 : 1);
		newOne.holder.free();
		oldOne.holder.free();
	}

	/** 四的后半：同样那条引擎入口，ES 模块那份抹了不重跑，新代码不生效 */
	private async esScriptClassReload(): Promise<void> {
		await this.scriptClassReload(SCRIPT_ES, "JSB_ES_SCRIPT_RUNS", false);
	}

	/**
	 * 五：同一件事由引擎那边触发。编辑器里的热重载走的就是这条路：EditorFileSystem 报文件变了 →
	 * 脚本被标成待重读 → 下一次用到这份脚本时重新读、重新执行、把还活着的实例重挂到新写的类上。
	 * 那条调用栈里没有任何 JS，而上面几组都是在本场景（一份 JS 脚本）里调的 reload，
	 * 那时 isolate 已经进过了，试不到这条路，所以这一段交给 engine-driver.gd 去跑。
	 */
	private async engineSideReload(): Promise<void> {
		const before = runs("JSB_ENGINE_RELOAD_RUNS");
		const script: any = gd.ResourceLoader.load(ENGINE_SCRIPT);
		if (script === null) {
			throw new Error(`${ENGINE_SCRIPT} 装载失败`);
		}
		const driverClass: any = gd.ResourceLoader.load(ENGINE_DRIVER);
		if (driverClass === null) {
			throw new Error(`${ENGINE_DRIVER} 装载失败`);
		}
		const driver: any = driverClass.new();
		if (driver === null) {
			throw new Error(`${ENGINE_DRIVER} 建不出实例`);
		}

		try {
			// 先把活实例建起来：模块在这一步被读进来执行，改动前的代码、文件时间戳与摘要一起记下
			driver.call("begin", this.get_tree(), script);
			this.expect("引擎那边那组：改动前实例的 value()", Number(driver.get("value_before")), 1);
			this.expect("引擎那边那组：模块新执行了一次", runs("JSB_ENGINE_RELOAD_RUNS"), before + 1);

			await waitUntilFileSecondIsPast(ENGINE_SCRIPT);
			write(ENGINE_SCRIPT, toChanged(read(ENGINE_SCRIPT), "\t\treturn 1;", "extra() {\n\t\t\treturn 7;\n\t}"));

			// 下面这一步之后，reload 与 can_instantiate 都是从引擎那边进来的，本协程只是在这里等结果
			driver.call("schedule_reload");
			for (let round = 0; round < 300 && driver.get("done") !== true; round++) {
				await sleep(20);
			}

			this.expect("引擎那边那组：驱动跑完了", driver.get("done"), true);
			this.expect("引擎那边那组：Script.reload 返回 OK", Number(driver.get("reload_err")), 0);
			this.expect("引擎那边那组：reload 之后还能实例化", driver.get("can_instantiate_after"), true);
			this.expect("引擎那边那组：新实例读到的代码", Number(driver.get("value_after")), 2);
			this.expect("引擎那边那组：脚本类上新写的方法", driver.get("script_has_extra"), true);
			this.expect("引擎那边那组：旧实例跟上了新代码", driver.get("old_has_extra"), true);
			this.expect("引擎那边那组：旧实例的 value()", Number(driver.get("old_value")), 2);
			this.expect("引擎那边那组：模块执行次数", runs("JSB_ENGINE_RELOAD_RUNS"), before + 2);
		} finally {
			driver.call("stop");
		}
	}
}
