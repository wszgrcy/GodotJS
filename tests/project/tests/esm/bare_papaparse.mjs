// ES 模块里 import 一个装在 res://node_modules 下的 CommonJS 包
import Papa from "papaparse";

export const parse_type = typeof Papa.parse;
// parse 不写 header 时返回的是 { data, errors, meta }，写了 header 才按列名把每行组成对象
export const roundtrip = Number(Papa.parse(Papa.unparse([{ a: 1 }]), { header: true }).data[0].a);
