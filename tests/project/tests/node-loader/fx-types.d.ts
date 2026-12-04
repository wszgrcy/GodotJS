// 类型声明夹具：里面只有 declare，没有运行期内容。
// 配套用例守住「`.d.ts` 不会被当成脚本加载」，见 tests/node-loader/test-node-loader.js。
export declare const tag: string;

export declare function shout(times: number): string;
