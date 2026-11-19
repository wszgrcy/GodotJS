'use strict';

// 这个文件跑在 node 的工作线程里，和主线程不共用 isolate，所以只允许做计算：
// 不要在这里 import 'godot'，也不要碰 Godot 的对象。
const { parentPort, threadId, isMainThread, workerData } = require('node:worker_threads');

function triangular(n) {
	let total = 0;
	for (let i = 1; i <= n; i++) {
		total += i;
	}
	return total;
}

if (parentPort) {
	parentPort.postMessage({
		sum: triangular(workerData.count),
		threadId,
		isMainThread,
	});
}
