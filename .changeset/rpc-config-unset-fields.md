---
"@godot-js/editor": patch
---

修复 JS 登记 RPC 时配置没写全就整条静默失效（裸写 @rpc 完全不能用）

JS 侧登记 RPC 时把四项配置凑齐整套交给引擎：用户没写的字段也以「键存在、值为 undefined」的形式
递过去。引擎（SceneRPCInterface）把这种 undefined 当成显式给出的非法值，整条 RPC 的注册直接跳过，
对端回一句 "Invalid RPC mode."，调用无声丢掉。只写模式的写法也一样被拒：实测客户端调用服务器的
方法，服务器报 `RPC 'bareEcho' is not allowed ... Mode is ""`，而对端的注册干脆没登记上
（报 "Method not found"）；发起端本地 `rpc_id` 却返回成功，调用看着像正常发出。只有四项全写
（mode、sync、transfer_mode、transfer_channel）的调用才真的送达。发布说明承诺过的 `rpcId`
驼峰别名运行期也不存在，只有类型声明里有。

登记改成与 GDScript 的 @rpc（gdscript_parser.cpp 的 rpc_annotation）逐项一致：用户写过的字段才
交给引擎，没写的保持缺键、由引擎按默认值兜底（call_local=false、transfer_mode=reliable、
channel=0）；模式省略时与 GDScript 相同按 authority 登记（RPC_MODE_AUTHORITY）。旧版 rpc()
装饰器（godot.annotations）和 createClassBinder().rpc 两条登记路径同一套换算。C++ 读取层
（jsb_class_info.cpp）同步加固：rpc_mode、transfer_mode、channel 不是数字，call_local 不是
布尔时，按「没写」跳过并记一条错误日志写明是哪个字段、实际给了什么类型，不再强转。rpc_id 的
驼峰别名 rpcId 补上运行期实现：每次访问转发到 rpc_id 本体，行为与 rpc_id 完全一致；开启驼峰
绑定的工程里真名本来就是 rpcId，不再重复挂别名。

回归用例在 `tests/project/tests/rpc/`：双 ENet 进程（服务器与客户端）双向调用，钉住四项全写
（参数按原类型到达）、只写模式、旧装饰器只写模式、裸写等价 authority（权威方送达、非权威方在
有界观察窗口内不送达）、rpcId 别名，以及一条字段类型写坏的登记（call_local 给字符串、
transfer_mode 与 channel 给 undefined，其余有效字段保留，调用照常送达）。测试矩阵新增 rpc
server/client 步骤同时起两份引擎驱动，任何一边判负该步骤即红；单进程加载该场景时它打一行
跳过说明。修复前的二进制判负（调用被对端拒收、确认等不到、rpcId 不是函数），修复后判过。
