# concurrency-standalone 交付报告（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

真树 @ `e0fa874`（feat/isolated）。产出 `/UserData/CodexWorkSpace/concurrency-standalone`。

## 1. 结构

```
include/concurrency/          25 头（scheduler/fiber/channel/select/future/sync/rwmutex/
                              singleflight/timer/context/locks/spin/timed/thread_policy）
include/concurrency/debug/    3 头（debug_resources/debug_event_ring/debug_config）
include/concurrency/error/    9 头（error/code/local/registry/legacy/scope/fiber + umbrella）
include/concurrency/platform/ 13 头（futex/net_types/compiler/…）+ env.hpp + log.hpp/fnv.hpp
include/concurrency/sync/     sync.hpp（Mutex/CondVar/WaitGroup）
src/concurrency/              15 文件（4 个 win32/asm 保留，CMake 过滤 win32）；src/error/legacy.cpp
tests/ 14 测试 + test_support.hpp + common/temp_dir.hpp；examples/ 3；docs/ 3
CMakeLists.txt：STATIC `concurrency` + INTERFACE `concurrency_headers`，tests/examples 开关
```
## 2. 闭包与裁剪
外部 include 20 类 → 闭包：concurrency 25 + debug 3 + error 9 + platform 13 + sync 1 头。
裁剪：logging 1221 行→40 行静默 shim；hash 467 行→24 行 FNV-1a；config 71 行保留并入
`platform`。主仓 include 前缀与主仓命名空间引用 = 0；命名空间统一 **`g2cconcurrency`**
（debug/sync/core/context/error/platform/detail 为子层）。

## 3. 验证（GCC 13.3 / CMake 3.28 / Release / 干净 build）
```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCONCURRENCY_BUILD_TESTS=ON \
  -DCONCURRENCY_BUILD_EXAMPLES=ON                      # OK
cmake --build build -j4                                # 17 目标，0 error
ctest --test-dir build --output-on-failure             # 14/14 passed, 102.74 s
./build/example_fiber_create_switch                    # rc=0
./build/example_channel_producer_consumer              # rc=0（100 值，sum=5050）
./build/example_select_multiplex                       # rc=0（index=0/1，20ms）
```
耗时：scheduler_smoke 0.03s、channel_thread_stress 84.76s（占 82%）、combinations 0.56s、
fuzz 2.12s、fast_channel 0.18s、fiber_cross_platform 0.01s、fiber_select 0.17s、
future_audit 0.70s、locks 4.27s、park_wake_pair 0.43s、queue_latency 0.18s、sync 2.14s、
sync_cancel_stress 5.07s、timer_stress 2.29s。

## 4. 与 net-standalone 的调度器子集差异
| 项 | net-standalone | concurrency-standalone |
|---|---|---|
| concurrency 源 | 10（scheduler/fiber/context/timer/sync/parking/thread_policy） | 15（+channel/future，win32 保留） |
| concurrency 头 | 部分（无 channel/select/future/locks/singleflight） | 全量 25 头 |
| 额外闭包 | error + logging + platform | debug 3 + error 9 + platform 13 + sync.hpp |
| 命名空间 | 主仓命名空间（未改名） | `g2cconcurrency` |

## 5. 未做 / 风险
- Windows 后端（`*win32*.cpp`、`ctx_switch_win64.asm`）未在本机编译，仅保留源码。
- `test_channel_thread_stress` 84.76s，建议 CI 隔离为慢测试；debug 日志静默，排障需改
  `LoggingUsable()`。
