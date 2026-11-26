# 模块文档：relay（Hub / Lease / RelayPipe 入口）

> 本文件是 `relay` 模块的**索引**：实现文档拆在 `hub-lease.md`（Hub/Lease/Heartbeat）与
> `relay-pipe.md`（RelayPipe 双向字节中继）两篇。此前 `docs/modules/relay.md` 缺失，
> 新读者按模块名找不到入口（`module-audit-network-v2.md` P2#9）。
> **状态**：索引（2026-11-26）；源码行为、行号与验收数字以两篇子文档为准。

## 1 职责边界

| 组件 | 职责 | 文档 |
|---|---|---|
| `relay::Hub` / `relay::Lease` / `Heartbeat` | 服务发现 / 租约 / 心跳协调面（控制面） | `hub-lease.md` |
| `relay::RelayPipe` | 两条已配对双向流的字节中继（数据面，不解析、不重排、不改写） | `relay-pipe.md` |
| `relay::SplicePipe` | 零拷贝 splice 变体（Linux 路径；经 relay_pipe 间接覆盖） | `relay-pipe.md` |
| `p2p::RelayServer`（**不属于本模块**） | 简化 UDP 中继（`include/go2cpp/p2p/turn.hpp`；无来源鉴权，设计简化，文档已声明） | `p2p-nat-traversal.md` |
| `p2p::TurnServer`（**不属于本模块**） | RFC 5766 TURN（凭据 / permission / 配额） | `p2p-nat-traversal.md` |

## 2 源码与构建

- 公共头：`include/go2cpp/relay/{hub,lease,relay_pipe,splice_pipe}.hpp`
- 实现：`src/relay/{hub,lease,relay_pipe,splice_pipe}.cpp`
- 构建：`cmake/Go2CppRelay.cmake`（聚合入口）→ `cmake/Go2CppRelayHubLease.cmake`（目标 `go2cpp_relay`，别名 `go2cpp::relay`）
- 测试：`tests/relay/`（ctest 标签 `relay` / `relay;long` / `relay;tsan`）

## 3 默认与验收要点（摘要，详见子文档）

- `Lease` / `Heartbeat` 的 `interval<=0` 会被夹到 **1 ms**（`include/go2cpp/relay/lease.hpp:215,231`）：
  公共 API 脚枪，漏传即高频唤醒（P2，`module-audit-network-v2.md` Top#8）。
- `RelayPipe` 有界队列（默认 8 MiB/方向）+ 写 deadline + 5 ms watchdog + `Abort` 双向关闭
  （`src/relay/relay_pipe.cpp:314-411,740-798`），是 availability 巡检确认的强项。
- 时间点加法已用 `SaturatingAdd`（`relay_pipe.cpp:141`，用于 `:352` stall 与 `:742` write_timeout），
  `ISSUES-LEDGER.md` C5 已于 2026-11-26 核实关闭。
- 性能：`relay_pipe` 2×100 MB 本轮 **725.2 MiB/s**（`module-audit-network-v2.md` §1）；
  hub/lease 基线（95.5 ns / 80.5 ns）见 `hub-lease.md:255-260`，非本轮复测。
