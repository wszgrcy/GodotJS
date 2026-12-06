// CommonJS 写法：导出器会给它套一层壳，浏览器才能当 ES 模块加载。
module.exports = {
    tag: "web-cjs",
    twice(value) {
        return value * 2;
    },
};
