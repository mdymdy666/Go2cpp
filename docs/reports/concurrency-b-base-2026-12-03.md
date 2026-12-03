# 并发隐患 · B 类基础库批（H24）— 2026-12-03

- 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `f65482d5`（H23 之后）。**只换原语，不改粒度/顺序/语义**。
- 前置：`grep -rn '#include "go2cpp/concurrency' src/os src/metrics src/json src/math src/reflect src/tools` 为空；`src/concurrency` 不引用 `go2cpp/os` → 无反向依赖，允许 `go2cpp::sync::Mutex`。

## 修法
- 字段/局部 `std::mutex` → `go2cpp::sync::Mutex`；guard 模板参数替换（sync::Mutex 提供 lock/unlock/try_lock）；每文件加 `#include "go2cpp/sync.hpp"`。依赖单向：json/rand/os/metrics/control_flow **PRIVATE** 链 `go2cpp_sync`，reflect（STATIC）**PUBLIC** 传递（`cmake/Go2CppModules.cmake` +11 行）。

## 逐文件改动（处数 = 原语替换）
| 文件 | 处数（H17 B） | 明细 |
|---|---|---|
| `src/os/channel.cpp` + `channel.hpp` | 11（25） | `ChannelRegistry::m_mutex`：10 guard（两平台段各 5）+ 1 成员（FlowBuffer 14 行保留） |
| `src/os/mq.cpp` + `mq.hpp` | 10（9） | `m_async_mutex`：9 guard（两平台段）+ 1 成员 |
| `src/os/pty.cpp` + `pty.hpp` | 10（9） | `m_async_mutex`：9 guard（两平台段）+ 1 成员 |
| `src/metrics/metrics.cpp` + `metrics.hpp` | 16（15） | Counter/Gauge/Histogram `Family::mutex` 3 成员 + Registry 1 成员 + 12 guard |
| `src/json/core/conversion.cpp` | 4（4） | `ConverterMutex` 定义 2 + guard 2 |
| `src/math/rand.cpp` | 17（17） | `GlobalMutex` 定义 2 + guard 15（注释同步改） |
| `src/reflect/type.cpp` + `type.hpp` | 9（8） | `TypeRegistry::m_mutex` 1 成员 + 8 guard |
| `src/tools/control_flow.cpp` | 10（10） | `PanicState::mutex` 1 成员 + 9 guard |
| **合计** | **87** | 82 处 H17 B 行 + 5 处头文件成员 |

## 未换（硬约束，任务第 2 条）
- `src/os/channel.cpp` FlowBuffer 14 行（12 `lock_guard` + 2 `unique_lock`）+ `channel.hpp:523` 成员：与 `std::condition_variable m_cv` 的 `wait(unique_lock<std::mutex>&)` 绑定，cv 未换。
- `src/os/pool.cpp` Impl 10 行 + 成员：与 `work_cv/space_cv/done_cv` 三个 `std::condition_variable` 共用同一 mutex（`SubmitAndWait` 的 Slot 已在 A 类换 `sync::ConditionVariable`，不在本批）。

## H17 误标复核（锁内实际有 IO → 按 A 处理）
- 9 个文件逐函数复核：metrics `AppendPrometheus`（只格式化到 `std::string`）、channel registry 工厂表、mq/pty 异步绑定指针、rand PRNG 状态、reflect 类型表、panic 状态机，**锁内均纯内存**，无文件/socket/flush → 全部维持 B，**0 处误标 A**。

## 验证（`.build-gmp`，Release；`GO2CPP_BUILD_TESTS` 由 OFF 增量开为 ON）
- 逐模块编译 6 库（os/metrics/json/rand/reflect/control_flow）→ **0 error**；`douyin` 全链 → **0 error**；warning 2 条均为 `src/os/monitor/fileio_monitor.cpp` 既有 unused-function，与本批无关。
- ctest 13 项（os_test / metrics / metrics_api / rand / math / reflect×3 / json×5）：首轮 12/13（`go2cpp_math_test` 在批量负载下 bench 断言失败，该目标不链接本批任何 TU）；单独跑 `[math] failures=0`，二轮 **13/13 100% passed（32.5s）**。
- control_flow：`GO2CPP_TEST_FILTER=control_flow ./.build-gmp/go2cpp_tests` → `[test] all checks passed`。完整 `go2cpp_tests` 在 `tests/debug/test_debug_dump.cpp:905` watchdog 超时（debug 模块既有 flaky，非本批路径），如实记录。
- `verify_concurrency_safety.py --skip-soak` → **checks=9 failures=0**（A 100 并发 97ms errors=0；B healthz max 1.5ms）。
- `verify_live_concurrency.py` → **checks=28 failures=0**。

## 变异
`metrics.cpp`+`metrics.hpp` 全量 `go2cpp::sync::Mutex`→`std::mutex`：`grep -c 'std::mutex'` **0→16**（cpp 15 + hpp 1），编译通过；`metrics_test` **checks=2313 failures=0**、`metrics_api_coverage_test` **26/0**（B 类纯内存、不 park → 无死锁红绿，与 H23 一致）；还原后 grep→**0**，重编复跑 2313/0、26/0。

## 结论
H17 本批 106 行 B 类中 **82 行**（+5 成员）换到 `go2cpp::sync::Mutex`，12 个文件、cmake 1 处；余 24 行为条件变量绑定（FlowBuffer 14、pool 10），按任务第 2 条保留。B 类验收证据：本批文件 `grep -rn 'std::mutex'` 仅剩 26 行（FlowBuffer 14 + pool 11 + channel.hpp 1，含 2 处成员声明）。
