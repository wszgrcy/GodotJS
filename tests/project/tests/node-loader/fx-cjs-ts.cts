// CommonJS 写法的 TypeScript 源文件：说明符与导出都用 CommonJS 的那套写法，类型标注由 Node 剥掉。
// 引擎内嵌的运行期模块就是这种形态，所以这条路必须走得通。
const godot = require("godot");

interface BookLike {
	pages: number;
}

// `export type` / `export interface` 属于纯类型语法，剥完不留痕迹，留在 CommonJS 文件里也不影响运行
export interface ShelfLike {
	section: string;
}

export type ShelfAlias = ShelfLike;

const TYPE_MARK = "cjs-ts";

exports.pages_of = function (book: BookLike): number {
	return book.pages;
};

exports.type_mark = TYPE_MARK;

exports.shelf_section = function (shelf: ShelfAlias): string {
	return shelf.section;
};

exports.godot_node_is_function = typeof godot.Node === "function";
