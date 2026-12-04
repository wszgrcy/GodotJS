// 故意用 enum：类型剥离只剥不转译，这种写法要转译才能跑，Node 会直接报错。
// 用例靠它确认读 .ts 的是 Node 的剥离器，不是别的东西转译出来的产物。
export enum Kind {
	Square = "square",
}

export const kind = Kind.Square;
