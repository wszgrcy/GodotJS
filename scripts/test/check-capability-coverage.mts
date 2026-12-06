/**
 * 校验能力清单 docs/capability-coverage.json。
 *
 * 清单要说的是「这份 JS 运行时承诺了哪些能力，各自由哪个自动化检查看着」。它自己很容易烂掉：
 * 场景改名、断言被删、测试套件从 run-profile.json 里掉出去，清单上却还写着有测试。
 * 这个脚本把这些对应关系逐条查一遍，任何一条对不上就报错退出。
 *
 * 用法：node scripts/test/check-capability-coverage.mts
 */
import { existsSync, readFileSync, readdirSync } from "node:fs";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const moduleRoot = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..");
const projectPath = join(moduleRoot, "tests", "project");
const inventoryPath = join(moduleRoot, "docs", "capability-coverage.json");
const runProfilePath = join(projectPath, "run-profile.json");
const projectConfigPath = join(projectPath, "project.godot");

/** 场景脚本的源码：清单项的 evidence 要在这些文件里找 */
const SCRIPT_EXTENSIONS = [".ts", ".js", ".mjs", ".cjs", ".gd"];

type CheckKind = "scene" | "matrix" | "source" | "ui" | "ci";

interface CapabilityCheck {
	kind: CheckKind;
	scene?: string;
	file?: string;
	evidence?: string;
	reason?: string;
}

interface Capability {
	id: string;
	title: string;
	note: string;
	runtimes: string[];
	checks: CapabilityCheck[];
}

const problems: string[] = [];

function fail(message: string): void {
	problems.push(message);
}

function readJsonFile(path: string, label: string): unknown {
	if (!existsSync(path)) {
		throw new Error(`${label} 不在：${path}`);
	}
	try {
		return JSON.parse(readFileSync(path, "utf-8"));
	} catch (error) {
		throw new Error(`${label} 解析失败：${error instanceof Error ? error.message : String(error)}`);
	}
}

/** run-profile.json 里的套件：场景路径 → 这个场景在哪些档跑 */
function readSuiteRuntimes(): Map<string, string[]> {
	const profile = readJsonFile(runProfilePath, "run-profile.json") as {
		suites?: Array<{ scene: string; runtimes?: string[] }>;
	};
	const suites = new Map<string, string[]>();

	for (const suite of profile.suites ?? []) {
		if (typeof suite.scene !== "string") {
			fail(`run-profile.json 里有一条套件没有 scene 字段`);
			continue;
		}
		suites.set(suite.scene, suite.runtimes ?? ["node", "web"]);
	}

	if (suites.size === 0) {
		throw new Error("run-profile.json 里一条套件都没有，没法核对能力清单");
	}

	return suites;
}

/**
 * 测试工程的入口场景（project.godot 里的 run/main_scene）。
 *
 * 入口场景不在 run-profile.json 的 suites 里——那份清单列的是要一幕一幕加载的套件，
 * 入口场景就是拿着这份清单去加载它们的那段代码本身，写进去会让它加载自己。但它确实是
 * 被跑到的：引擎一 `--path` 起这个工程，跑的就是它，这份对应关系由 project.godot 保证。
 */
function readMainScene(): string {
	const text = readFileSync(projectConfigPath, "utf-8");
	const match = /^run\/main_scene="(.+)"$/m.exec(text);
	if (match === null) {
		throw new Error(`${projectConfigPath} 里找不到 run/main_scene，没法确认测试工程的入口场景是哪一份`);
	}
	return match[1];
}

/** 场景所在目录里的脚本源码，拼成一段文本，用来找 evidence */
function sceneSources(scenePath: string): { dir: string; text: string } {
	const dir = join(projectPath, scenePath.replace(/^res:\/\//, "").split("/").slice(0, -1).join("/"));
	const files = existsSync(dir)
		? readdirSync(dir).filter((name) => SCRIPT_EXTENSIONS.includes(name.slice(name.lastIndexOf("."))))
		: [];
	const text = files.map((name) => readFileSync(join(dir, name), "utf-8")).join("\n");

	return { dir, text };
}

function checkCapability(capability: Capability, index: number, suites: Map<string, string[]>): void {
	const label = `第 ${String(index + 1)} 项${capability.id ? `（${capability.id}）` : ""}`;

	if (!capability.id || capability.id.trim().length === 0) {
		fail(`${label}：缺 id`);
	}
	if (!capability.title || capability.title.trim().length === 0) {
		fail(`${label}：缺 title`);
	}
	if (!capability.note || capability.note.trim().length === 0) {
		fail(`${label}：note 要说清这项在管什么，现在是空的`);
	}
	if (!Array.isArray(capability.runtimes) || capability.runtimes.length === 0) {
		fail(`${label}：runtimes 要写明这项在 node / web 哪些档成立`);
	} else {
		for (const runtime of capability.runtimes) {
			if (runtime !== "node" && runtime !== "web") {
				fail(`${label}：runtimes 里有不认识的档名 ${runtime}`);
			}
		}
	}
	if (!Array.isArray(capability.checks) || capability.checks.length === 0) {
		fail(`${label}：checks 是空的，每项能力都要写明由谁看着（没有自动化检查就用 source 并写清原因）`);
		return;
	}

	for (const check of capability.checks) {
		if (check.kind === "scene") {
			checkScene(capability, check, label, suites);
			continue;
		}

		if (check.kind === "matrix") {
			if (!check.file || !check.evidence) {
				fail(`${label}：matrix 这一类要写 file（哪个脚本看着它）和 evidence`);
				continue;
			}
			const filePath = join(moduleRoot, check.file);
			if (!existsSync(filePath)) {
				fail(`${label}：指着 ${check.file}，这个文件不在`);
				continue;
			}
			if (!readFileSync(filePath, "utf-8").includes(check.evidence)) {
				fail(`${label}：${check.file} 里找不到「${check.evidence}」，那段检查代码可能被删了或改名了`);
			}
			continue;
		}

		if (check.kind === "ui") {
			// 自己就能跑完的自动化脚本，但要有真图形环境（开真窗口、真点鼠标），CI 的无显示环境跑不了。
			if (!check.file || !check.evidence) {
				fail(`${label}：ui 这一类要写 file（哪个脚本看着它）和 evidence`);
				continue;
			}
			const uiPath = join(moduleRoot, check.file);
			if (!existsSync(uiPath)) {
				fail(`${label}：指着 ${check.file}，这个脚本不在`);
				continue;
			}
			if (!readFileSync(uiPath, "utf-8").includes(check.evidence)) {
				fail(`${label}：${check.file} 里找不到「${check.evidence}」，那段检查代码可能被删了或改名了`);
			}
			if (!check.reason || check.reason.trim().length === 0) {
				fail(`${label}：ui 这一类要写 reason：说清这条在什么环境跑、怎么跑`);
			}
			continue;
		}

		if (check.kind === "ci") {
			// 由 GitHub Actions 的某个工作流步骤看着：核对那一步里的命令还在不在，命令被删或被改名就报错。
			if (!check.file || !check.evidence) {
				fail(`${label}：ci 这一类要写 file（哪个工作流文件）和 evidence（那一步里必须还在的命令）`);
				continue;
			}
			const workflowPath = join(moduleRoot, check.file);
			if (!existsSync(workflowPath)) {
				fail(`${label}：指着 ${check.file}，这个工作流文件不在`);
				continue;
			}
			if (!readFileSync(workflowPath, "utf-8").includes(check.evidence)) {
				fail(`${label}：${check.file} 里找不到「${check.evidence}」，那一步 CI 命令被删了或改名了`);
			}
			if (!check.reason || check.reason.trim().length === 0) {
				fail(`${label}：ci 这一类要写 reason：说清哪条工作流的哪个步骤、在什么条件下跑，本地怎么自己跑一遍`);
			}
			continue;
		}

		if (check.kind === "source") {
			if (!check.file || !existsSync(join(moduleRoot, check.file))) {
				fail(`${label}：source 指的 ${check.file ?? "（没填）"} 不在仓库里`);
				continue;
			}
			if (!check.reason || check.reason.trim().length === 0) {
				fail(`${label}：没有自动化检查就要写清为什么没测、现在靠什么兜`);
			}
			continue;
		}

		fail(`${label}：不认识检查类型 ${String(check.kind)}，只能是 scene / matrix / ui / ci / source`);
	}
}

function checkScene(capability: Capability, check: CapabilityCheck, label: string, suites: Map<string, string[]>): void {
	const scenePath = check.scene ?? "";
	if (!scenePath.startsWith("res://") || !scenePath.endsWith(".tscn")) {
		fail(`${label}：scene 要写成 res:// 开头的 .tscn 路径，现在是 ${scenePath || "（空）"}`);
		return;
	}

	const sceneOnDisk = join(projectPath, scenePath.replace(/^res:\/\//, ""));
	if (!existsSync(sceneOnDisk)) {
		fail(`${label}：指着 ${scenePath}，场景文件不在`);
		return;
	}

	const suiteRuntimes = suites.get(scenePath);
	// 不在 suites 里的场景只有一种可以是真的被跑到了：测试工程的入口场景（它自己就是
	// 拿 suites 一幕幕加载套件的那段代码，写进去会让它加载自己）。
	const isMainScene = suiteRuntimes === undefined && scenePath === readMainScene();
	if (suiteRuntimes === undefined && !isMainScene) {
		fail(`${label}：${scenePath} 没登记进 run-profile.json 的 suites，也不是测试工程的入口场景，也就是说这个场景根本没被跑过`);
		return;
	}

	if (!check.evidence || check.evidence.trim().length === 0) {
		fail(`${label}：scene 这一类要写 evidence：场景脚本源码里必须还在的断言文字`);
		return;
	}

	const { dir, text } = sceneSources(scenePath);
	if (text.length === 0) {
		fail(`${label}：${basename(dirname(sceneOnDisk))} 目录里没找到脚本文件，没法核对断言还在`);
		return;
	}
	if (!text.includes(check.evidence)) {
		fail(`${label}：${dir} 里找不到断言文字「${check.evidence}」，这条断言被删了或改词了，清单得跟着改`);
		return;
	}

	// 入口场景两边都跑（host-node 直接起工程，web-browser 跑的是导出包里的同一份 main_scene），
	// 它没有 suites 记录可比对，跳过下面这段按档位的核对。
	if (suiteRuntimes === undefined) {
		return;
	}
	for (const runtime of capability.runtimes ?? []) {
		if (!suiteRuntimes.includes(runtime)) {
			fail(`${label}：清单说这项在 ${runtime} 档成立，但 ${scenePath} 在 run-profile.json 里只登记了 ${suiteRuntimes.join("/")}`);
		}
	}
}

function main(): void {
	const suites = readSuiteRuntimes();
	const inventory = readJsonFile(inventoryPath, "capability-coverage.json") as { capabilities?: Capability[] };

	if (!Array.isArray(inventory.capabilities) || inventory.capabilities.length === 0) {
		throw new Error("capability-coverage.json 里 capabilities 是空的");
	}

	const seen = new Set<string>();
	const coveredScenes = new Set<string>();

	for (const [index, capability] of inventory.capabilities.entries()) {
		if (seen.has(capability.id)) {
			fail(`id「${capability.id}」出现了两次`);
		}
		seen.add(capability.id);

		for (const check of capability.checks ?? []) {
			if (check.kind === "scene" && check.scene) {
				coveredScenes.add(check.scene);
			}
		}

		checkCapability(capability, index, suites);
	}

	for (const scene of suites.keys()) {
		if (!coveredScenes.has(scene)) {
			fail(`run-profile.json 里的 ${scene} 没有被任何能力项引用：要么给它归一项，要么说明它测的是什么`);
		}
	}

	if (problems.length > 0) {
		console.error(`能力清单有 ${String(problems.length)} 处对不上：`);
		for (const problem of problems) {
			console.error(`  - ${problem}`);
		}
		process.exit(1);
	}

	const sceneChecks = inventory.capabilities.flatMap((item) => item.checks ?? []).filter((check) => check.kind === "scene").length;
	const matrixChecks = inventory.capabilities.flatMap((item) => item.checks ?? []).filter((check) => check.kind === "matrix").length;
	const uiChecks = inventory.capabilities.flatMap((item) => item.checks ?? []).filter((check) => check.kind === "ui").length;
	const ciChecks = inventory.capabilities.flatMap((item) => item.checks ?? []).filter((check) => check.kind === "ci").length;
	const manualChecks = inventory.capabilities.flatMap((item) => item.checks ?? []).filter((check) => check.kind === "source").length;

	console.log(
		`能力清单核对通过：${String(inventory.capabilities.length)} 项能力，` +
			`场景用例 ${String(sceneChecks)} 条、矩阵步骤 ${String(matrixChecks)} 条、图形界面脚本 ${String(uiChecks)} 条、CI 步骤 ${String(ciChecks)} 条、暂无自动化 ${String(manualChecks)} 条`,
	);
}

main();
