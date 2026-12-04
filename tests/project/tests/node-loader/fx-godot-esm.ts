// 脚本里用 ES 模块的写法引入引擎类：`godot` 模块只保证默认导出，具名引入在 ESM 链接阶段就会失败。
import gd from "godot";
// 类型位置用 import type，类型剥离会把这句整条删掉，运行期不会真的去引这个模块
import type { Resource } from "godot";

export const className: string = new gd.Node().get_class();

export const isResourceFn: (r: Resource) => boolean = (r) => r instanceof gd.Resource;
