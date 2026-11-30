# io 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/network/io.cpp`（3713 行）、`src/network/io_backend.cpp`（299 行）、`include/go2cpp/network/io.hpp`；兼容头 `include/go2cpp/io.hpp`（4 行）与 `io_backend.hpp`（23 行）只做转发。
- 前置事实：`docs/reports/t3/module/io.md` **不存在**（ls 报 No such file）；io 公共 API 实际由 `network/io.hpp` 提供，报告归属与 network 重叠。

## 缺陷

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| I1 | P3 | `src/network/io.cpp:262-269` | `DescriptorToken` 析构刻意不回写注册表；过期弱引用只由 `Capture` 同 fd 覆盖（:277-295）或 `Invalidate` erase（:300-310）清理 | `Stripe::tokens` 条目上限=历史不同 fd 数；长跑反复开高位 fd 时缓慢增长（注释自认，有界） |
| I2 | P3 | `src/network/io.cpp:277-295` | `Capture` 覆盖旧 token 时未把旧 token 置 `m_valid=false`，只换 map 条目 | 在途 Hook 持旧 token 时 valid() 仍 true；代际校验防误唤醒，但语义弱化 |
| I3 | P3 | `src/network/io.cpp:3630-3634` | `notify_close` 返回 `m_state && ...`；空管理器返回 false，`NotifyCloseAll` 却 noexcept 无返回值 | 调用方无法区分「无等待者」与「未初始化」 |
| I4 | P3 | `src/network/io_backend.cpp:27-48` | 最近错误槽懒分配且「故意不释放」 | 每线程泄漏一个 std::string，已注释为规避 MinGW emutls 析构次序 |

## 未覆盖

- `io.cpp` 仅读约 400/3713 行（DescriptorRegistry、wait 主路径、cancel/notify_close/DebugSnapshot）；`wait_many`/`wait_any`、`process_event`、定时器轮未逐行。
- `io_backend.cpp` 仅读 1-80 行；epoll ET 边沿与 eventfd 排空未核。

## R1 结论

0 P0/P1；4 个 P3（I1/I2 有界资源与语义弱化，I3/I4 契约与已知取舍）。io 最大问题是**无模块报告**（见 R2），非代码缺陷。
