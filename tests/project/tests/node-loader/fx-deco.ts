function deco(target: any, context: any) {}

export class Box {
    @deco
    accessor w: number = 6;
}

export const w = new Box().w;
