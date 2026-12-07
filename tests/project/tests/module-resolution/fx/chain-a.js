// 相对引用过来的文件里再写 res://：两层传递要都成立
module.exports = { via: require('./chain-b.js').via };
