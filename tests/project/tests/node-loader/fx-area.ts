// 只写能被直接擦掉的类型语法（interface、类型标注）：Node 的类型剥离只剥不转译，
// enum / namespace 这类要转译的写法会直接被 Node 拒掉。
export interface Box {
	readonly w: number;
	readonly h: number;
}

export function area(box: Box): number {
	const size: number = box.w * box.h;
	return size;
}

export const tag: string = "ts-from-res";
