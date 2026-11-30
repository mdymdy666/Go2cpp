# concurrency 依赖分析（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

真树 `/UserData/CodexWorkSpace/Go2cpp` @ `e0fa874`（feat/isolated）。
范围：`include/go2cpp/concurrency/**`（25 头）+ `src/concurrency/**`（15 文件）。

## 1. 外部 include（按出现次数）

| include | 次数 | 处置 |
|---|---|---|
| `go2cpp/fiber.hpp` / `fiber_local.hpp` / `context.hpp` / `channel.hpp` / `future.hpp` / `thread_policy.hpp` | 7/2/3/1/1/3 | 伞形转发头，改写为项目内同名头 |
| `go2cpp/debug/debug_resources.hpp` / `debug_event_ring.hpp` | 7/5 | 复制（+debug_config，共 3 头） |
| `go2cpp/core/parking_condition.hpp` / `core/timer.hpp` | 7/4 | 伞形转发，改写为 `concurrency/core/*` |
| `go2cpp/sync.hpp` | 6 | 复制为 `concurrency/sync/sync.hpp`（560 行） |
| `go2cpp/platform/futex.hpp` / `net_types.hpp` / `socket_compat.hpp` / `last_error.hpp` / `compiler.hpp` | 4/1/1/1/1 | 复制 platform 全目录（13 头） |
| `go2cpp/error.hpp` / `error/error.hpp` / `error_scope.hpp` / `error_fiber.hpp` | 4/1/1/1 | 复制 error 全目录（8 头+umbrella） |
| `go2cpp/scheduler.hpp` / `scheduler/scheduler.hpp` | 3/1 | 改写为 `concurrency/scheduler/scheduler.hpp` |
| `go2cpp/config/env.hpp` | 3 | 复制并并入 `g2cconcurrency::platform`（71 行） |
| `go2cpp/logging/log.hpp` / `log.hpp` | 2/1 | 仅 3 个宏 + `LoggingUsable`，40 行 shim 替代（裁剪 1221 行） |
| `go2cpp/hash/fnv.hpp` | 1 | 仅 `Fnv1a64`，24 行等价 shim（裁剪 467 行） |
| `go2cpp/detail/context_backend.hpp` | 2 | 改写为 `concurrency/detail/*` |

## 2. 命名空间统计（`go2cpp::X` 出现次数）

debug 90、sync 37、detail 12、core 10、scheduler 4、fiber_local 4、go 3、
default_scheduler 3、config 3、hash 1。

## 3. 最小闭包判定

- **保留**：concurrency 全部 25 头/15 源；debug 3 头；error 9 头 + `src/error/legacy.cpp`；
  platform 13 头；`sync.hpp`；`detail/context_backend`。
- **替代**：logging（1221→40 行静默 shim）、hash（467→24 行）、config（71 行保留改名）。
- **剔除**：`runtime.hpp`（聚合 30+ 模块）、`tools/go.hpp`（default_scheduler 依赖
  config/net）、network/io 等。
- 结论：闭包外 `go2cpp::` = 0，`#include "go2cpp/` = 0；顶层命名空间 `g2cconcurrency`。
