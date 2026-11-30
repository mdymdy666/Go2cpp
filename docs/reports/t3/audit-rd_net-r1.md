# rd_net 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/rd_net`（event_loop 1493、protocol 440、socket 2227）、`include/go2cpp/rd_net`（4 hpp）。
- 报告 `module/rd_net.md` 声称 **2×P1 未修**；本轮复核发现**两个 P1 均与当前代码矛盾**（很可能已修）。

## 缺陷/复核

| ID | P | file:line | 现状 | 判定 |
|---|---|---|---|---|
| P1-1（报告称未修） | — | `src/rd_net/event_loop.cpp:160-168` | `AttachDatagram` 在替换已挂载 socket 的 handler 时**回调 `handler->OnAttached(*this)`**，注释明写「先 AttachDatagram 再 AttachProtocol 不会静默替换」 | **报告过期**：P1-1 的静默丢包根因已在当前代码消除；`protocol.cpp:73` 的 `attached_=true` 会被调用 |
| P1-2（报告称未修） | — | `src/rd_net/event_loop.cpp:588-600` | `DrainDatagramSlot` 先取 `DatagramSocket* const socket = impl_->slots[slot_index].active ? ...`，注释「回调内可能 Detach 后让别的 socket 复用同一槽位」；`DispatchReadyEvents:566-580` 另有 generation 校验 | **部分确认已修**：是否每轮重取 slot 未读完（只读 588-600），标「部分确认」 |
| R1 | P3 | `src/rd_net/protocol.cpp:79,87,125,140` | `attached_` 为 false 时静默丢包/丢定时器，无计数/日志（报告 P3-3） | **确认仍在** |

## 已确认正确（读到的部分）

- `DispatchReadyEvents` 对每个 poll 项校验 `slot_index` 越界、`snapshot.active`、fd 相等、generation 相等（:566-580），可防旧 fd 事件误派发。
- `AttachDatagram` 失败路径不改 slot 表（:154-157 注释 + 实现先校验）。
- P1-1 的修复不改变 `AttachProtocol` 的语义，仅补 OnAttached。

## 未覆盖

- `event_loop.cpp` 1493 行只读约 120 行；`socket.cpp` 2227 行完全未读；
- 未跑 rd_net 测试（报告称 `test_api_coverage.cpp:246` 固化 P1-1 缺陷行为，若代码已修该断言应变红——见 R3）。

## R1 结论

0 个新 P0/P1；R1 确认；但报告的两个 P1 与当前代码矛盾，**必须更新报告/台账**，否则验收依据错误。
