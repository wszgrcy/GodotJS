import gd from "godot";
import {
	getActiveAsyncTestCount,
	hasActiveAsyncTests,
	hasTestFailure,
	reportTestCompleted,
	reportTestFailure,
} from "./test-status";

// 场景是一幕一幕加载的，每幕加载完要等一会儿让它把异步用例跑起来
const SCENE_SETTLE_DELAY_MS = 100;
// 挂在场景上的异步用例最多再给这么多时间收尾
const ASYNC_TEST_DRAIN_TIMEOUT_MS = 20000;
const ASYNC_TEST_DRAIN_POLL_MS = 10;

// 运行期分档清单：哪些套件这一档跑、哪些只属于另一边，全写在这份文件里。
// 导出器读的是同一份（见 weaver-editor/jsb_export_plugin.cpp 的 web_load_run_profile）。
const PROFILE_PATH = "res://run-profile.json";

type Runtime = "node" | "web";

interface SuiteEntry {
	scene: string;
	runtimes: string[];
	reason?: string;
}

interface NodeOnlyPath {
	path: string;
	reason?: string;
}

interface RunProfile {
	suites: SuiteEntry[];
	nodeOnlyPaths: NodeOnlyPath[];
}

function currentRuntime(): Runtime {
	// 运行期靠 feature tag 认：浏览器构建带 "web" 这个标记。
	return gd.OS.has_feature("web") ? "web" : "node";
}

function readTextFile(path: string): string | null {
	const file = gd.FileAccess.open(path, gd.FileAccess.ModeFlags.READ);
	if (file === null) {
		return null;
	}
	const text = file.get_as_text();
	file.close();
	return text;
}

function readProfile(): RunProfile | null {
	const text = readTextFile(PROFILE_PATH);
	if (text === null) {
		return null;
	}
	const parsed = JSON.parse(text);
	if (parsed === null || typeof parsed !== "object" || Array.isArray(parsed)) {
		throw new Error(`${PROFILE_PATH} 要是一个对象，实际是 ${typeof parsed}`);
	}
	const profile = parsed as { suites?: unknown; nodeOnlyPaths?: unknown };
	if (!Array.isArray(profile.suites) || !Array.isArray(profile.nodeOnlyPaths)) {
		throw new Error(`${PROFILE_PATH} 要有 suites 和 nodeOnlyPaths 两个数组`);
	}
	return {
		suites: profile.suites as SuiteEntry[],
		nodeOnlyPaths: profile.nodeOnlyPaths as NodeOnlyPath[],
	};
}

function coveredByNodeOnlyPaths(scenePath: string, nodeOnlyPaths: NodeOnlyPath[]): boolean {
	return nodeOnlyPaths.some((entry) => typeof entry.path === "string" && scenePath.startsWith(entry.path));
}

/**
 * 分档清单本身也要被检查：漏写理由、只在一边跑却没在预载名单里登记，都直接判失败。
 * 这份清单是「为什么这一幕没跑」唯一的说明处，写漏了就跟悄悄把用例注释掉没区别。
 */
function checkProfile(profile: RunProfile, runtime: Runtime): string[] {
	const problems: string[] = [];

	if (profile.suites.length === 0) {
		problems.push(`${PROFILE_PATH} 里一个套件都没登记，测试等于什么都没跑`);
	}

	for (const entry of profile.nodeOnlyPaths) {
		if (typeof entry.path !== "string" || entry.path.length === 0) {
			problems.push("nodeOnlyPaths 里有一条没写 path");
			continue;
		}
		if (typeof entry.reason !== "string" || entry.reason.length === 0) {
			problems.push(`nodeOnlyPaths 里 ${entry.path} 没写理由：登记成只在 Node 跑的路径必须说清为什么`);
		}
	}

	for (const suite of profile.suites) {
		if (typeof suite.scene !== "string" || suite.scene.length === 0) {
			problems.push("suites 里有一条没写 scene");
			continue;
		}
		if (!Array.isArray(suite.runtimes) || suite.runtimes.length === 0) {
			problems.push(`${suite.scene} 没分档：要写明它在哪些运行期跑（node / web）`);
			continue;
		}
		for (const name of suite.runtimes) {
			if (name !== "node" && name !== "web") {
				problems.push(`${suite.scene} 的 runtimes 里有不认识的名字：${name}`);
			}
		}
		if (suite.runtimes.includes(runtime)) {
			// 导出的包里 .tscn 是以 .remap 的形式存的，FileAccess 认不到原路径，得问 ResourceLoader
			if (!gd.ResourceLoader.exists(suite.scene)) {
				problems.push(`${suite.scene} 说自己在 ${runtime} 这档跑，但场景文件不在`);
			}
		} else if (typeof suite.reason !== "string" || suite.reason.length === 0) {
			problems.push(`${suite.scene} 不在 ${runtime} 这档跑，却没写理由`);
		}

		// 预载名单只关浏览器的事：Node 档直接读 res://，不进清单也没关系。
		// 规则是双向的：不在浏览器跑的套件必须被 nodeOnlyPaths 覆盖（否则导出器会白预载它们），
		// 在浏览器跑的套件又必须不被覆盖（否则脚本没预载，跑起来只会报“没预载”）。
		const runsOnWeb = suite.runtimes.includes("web");
		const excludedFromPreload = coveredByNodeOnlyPaths(suite.scene, profile.nodeOnlyPaths);
		if (!runsOnWeb && !excludedFromPreload) {
			problems.push(`${suite.scene} 被跳过了，但 nodeOnlyPaths 里没有覆盖它的路径：套件名单和预载名单对不上`);
		}
		if (runsOnWeb && excludedFromPreload) {
			problems.push(`${suite.scene} 说自己在浏览器这档跑，却被 nodeOnlyPaths 排除了预载：脚本进不了浏览器包，跑起来只能报“没预载”`);
		}
	}

	if (profile.suites.every((suite) => !Array.isArray(suite.runtimes) || !suite.runtimes.includes(runtime))) {
		problems.push(`${runtime} 这档一个套件都没得跑`);
	}

	return problems;
}

function selectScenes(profile: RunProfile, runtime: Runtime): string[] {
	const selected: string[] = [];

	for (const suite of profile.suites) {
		if (!Array.isArray(suite.runtimes) || !suite.runtimes.includes(runtime)) {
			console.log(`SKIP ${suite.scene} —— 只属于 ${suite.runtimes?.join("/") ?? "?"}：${suite.reason ?? ""}`);
			continue;
		}
		selected.push(suite.scene);
	}

	console.log(`run-profile: ${runtime} 这档跑 ${selected.length} 个套件，跳过 ${profile.suites.length - selected.length} 个`);
	return selected;
}

export default class Start extends gd.Node {
    async _ready() {
        try {
            const runtime = currentRuntime();
            const profile = readProfile();
            if (profile === null) {
                throw new Error(`${PROFILE_PATH} 读不到：测试工程缺这份分档清单，不能凭空决定跑哪些套件`);
            }
            const problems = checkProfile(profile, runtime);
            if (problems.length > 0) {
                throw new Error(`${PROFILE_PATH} 有问题：\n  ${problems.join("\n  ")}`);
            }
            const scenes = selectScenes(profile, runtime);

            for (const scene of scenes) {
                if (hasTestFailure()) {
                    break;
                }
                console.log("Loading scene", scene);

                const loadedScene = gd.ResourceLoader.load(scene);
                if (!(loadedScene instanceof gd.PackedScene)) {
                    throw new Error(`failed to load PackedScene: ${scene}`);
                }
                const sceneAsNode = loadedScene.instantiate();

                this.get_tree().root?.call_deferred("add_child", sceneAsNode);
                await new Promise((resolve) => setTimeout(resolve, SCENE_SETTLE_DELAY_MS));
                this.get_tree().root?.call_deferred("remove_child", sceneAsNode);
            }

            const asyncDrainStartedAt = Date.now();
			while (hasTestFailure() === false && hasActiveAsyncTests()) {
				const elapsedMs = Date.now() - asyncDrainStartedAt;
				if (elapsedMs > ASYNC_TEST_DRAIN_TIMEOUT_MS) {
					throw new Error(
						`async tests did not drain before completion timeout (remaining=${String(getActiveAsyncTestCount())}, timeoutMs=${String(ASYNC_TEST_DRAIN_TIMEOUT_MS)})`
					);
				}
				await new Promise((resolve) => setTimeout(resolve, ASYNC_TEST_DRAIN_POLL_MS));
			}

            reportTestCompleted();
        } catch (error) {
            reportTestFailure("start", error);
        } finally {
            this.get_tree().quit();
        }
    }
}
