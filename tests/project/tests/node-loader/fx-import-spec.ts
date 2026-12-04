// 用 `.js` 后缀引同目录的 `.ts`：TypeScript 工程里这是常见写法（以前由 tsc 在编译时改回后缀）。
import { tag } from "./fx-area.js";

export const fromJsSpec = tag;
