#ifndef GODOTJS_TESTS_JSB_NODE_RUNTIME_H
#define GODOTJS_TESTS_JSB_NODE_RUNTIME_H

#include "jsb_test_helpers.h"
#include "../../bridge/jsb_builtins.h"

#if JSB_WITH_NODE
// 需要原生（Node）运行期的用例；Web 导出用浏览器引擎，编不到这里。
namespace jsb::tests
{
}
#endif

#endif

