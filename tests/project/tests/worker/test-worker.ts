import { Node, ProjectSettings } from 'godot';
import { Worker } from 'node:worker_threads';
import { beginAsyncTest, endAsyncTest, reportTestFailure } from '../test-status';

const WORKER_ANSWER_TIMEOUT_MS = 5000;
const COUNT = 100;
const EXPECTED_SUM = (COUNT * (COUNT + 1)) / 2;

type ComputeRequest = {
	count: number;
};

type ComputeResponse = {
	sum: number;
	threadId: number;
	isMainThread: boolean;
};

// 起一个 node 工作线程算一遍再把结果取回来。工作线程里只做计算，不碰引擎。
function computeInWorker(scriptPath: string, request: ComputeRequest): Promise<ComputeResponse> {
	return new Promise<ComputeResponse>((resolve, reject) => {
		const worker = new Worker(scriptPath, { workerData: request });

		const timeout = setTimeout(() => {
			worker.terminate();
			reject(new Error(`worker answered nothing within ${WORKER_ANSWER_TIMEOUT_MS}ms`));
		}, WORKER_ANSWER_TIMEOUT_MS);

		worker.once('error', (error: Error) => {
			clearTimeout(timeout);
			reject(error);
		});

		worker.once('message', (value: ComputeResponse) => {
			worker.once('exit', () => {
				clearTimeout(timeout);
				resolve(value);
			});
			worker.terminate();
		});
	});
}

export default class TestWorker extends Node {
	async _ready() {
		beginAsyncTest();
		try {
			const scriptPath = ProjectSettings.globalize_path('res://tests/worker/compute.worker.js');
			const frameBeforeWaiting = this.get_tree().get_frame();

			const answer = await computeInWorker(scriptPath, { count: COUNT });

			if (answer.isMainThread) {
				throw new Error('the computation did not run on a worker thread');
			}
			if (answer.threadId <= 0) {
				throw new Error(`unexpected worker thread id: ${String(answer.threadId)}`);
			}
			if (answer.sum !== EXPECTED_SUM) {
				throw new Error(`worker sum mismatch: ${String(answer.sum)} !== ${String(EXPECTED_SUM)}`);
			}

			const framesDuringWait = this.get_tree().get_frame() - frameBeforeWaiting;
			console.log(
				`[worker-test] node worker_threads roundtrip ok: thread=${String(answer.threadId)} sum=${String(answer.sum)} framesDuringWait=${String(framesDuringWait)}`
			);
		} catch (error) {
			reportTestFailure('worker-main', error);
			throw error;
		} finally {
			endAsyncTest();
		}
	}
}
