/**
 * @file container.hpp
 * @brief `container` 模块的汇总入口：一次引入 Heap / List / Ring 与 KInline 9 容器。
 *
 * @details 各容器位于独立头文件，按需单独 include 可以缩短编译时间；本头只做
 *          转发，不引入任何额外符号或依赖。KInline 系列是「≤N 内联存储、零堆分配，
 *          >N 自研堆结构」的小容器（不依赖 STL 容器），完整语义与限制见
 *          `docs/modules/k-inline-containers.md`。
 *
 * ## 模块定位
 *
 * `container` 模块的**汇总入口**，位于 Go 标准库适配层的最外层。下游是
 * `src/container/container.cpp`（用它做头文件自包含检查）与 `tests/container/` 下的用例；
 * 上层业务代码若同时需要多个容器，包含本头即可。
 *
 * ## 本文件定义什么
 *
 * 本文件**不定义任何符号**：只按固定顺序引入 `heap.hpp`、`list.hpp`、`ring.hpp`
 * 与 9 个 KInline 头文件（deque/list/string/vector/unordered_map/unordered_set/
 * map/set/stack/queue），命名空间统一为 `go2cpp::container`。
 *
 * ## 阅读建议
 *
 * 想弄清某个容器的语义，直接读对应子头文件；本文件只有转发，没有可读的实现细节。
 *
 * ## 边界与陷阱
 *
 * - 只为「同时用到多个容器」的场景服务；只要一个容器时请直接 include 子头文件，
 *   避免把其余模板也拉进编译单元（KInline 头都是模板，本头会把 9 个全部实例化候选）。
 * - 子头文件之间互不依赖，因此本头的引入顺序不影响语义。
 */
#pragma once

#include "go2cpp/container/heap.hpp"
#include "go2cpp/container/list.hpp"
#include "go2cpp/container/ring.hpp"

// KInline 系列（9 容器）。不依赖 STL 容器；按需使用时可单独 include 上面的子头。
#include "go2cpp/container/k_inline_deque.hpp"
#include "go2cpp/container/k_inline_list.hpp"
#include "go2cpp/container/k_inline_map.hpp"
#include "go2cpp/container/k_inline_queue.hpp"
#include "go2cpp/container/k_inline_set.hpp"
#include "go2cpp/container/k_inline_stack.hpp"
#include "go2cpp/container/k_inline_string.hpp"
#include "go2cpp/container/k_inline_unordered_map.hpp"
#include "go2cpp/container/k_inline_unordered_set.hpp"
#include "go2cpp/tools/k_inline_vector.hpp"
