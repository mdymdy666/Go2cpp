# rd_net 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战报告的两个 P1

| 挑战 | 结果 |
|---|---|
| P1-1 真的已修吗 | 是：`event_loop.cpp:160-168` 替换 handler 时调用 `handler->OnAttached(*this)`，且注释直接点名该场景；`protocol.cpp:73` 收到回调后置 `attached_=true`。**修复形态与报告建议的「方案①」一致** |
| 修复有回归测试吗 | **高风险**：报告称 `test_api_coverage.cpp:246` 的 `TestAttachOrderContractGap` 断言 `!probe.attached`（缺陷行为）；若代码已修而断言未翻转，该测试**应当变红**。本轮未跑测试，无法确认测试是否同步更新——**父 agent 的全量 ctest 可能在此暴露** |
| P1-2 是否完全修 | 未确认：`DrainDatagramSlot` 开头用局部 socket 快照，但循环体是否每轮重取 `impl_->slots[slot_index]` 未读完；若仍持 `Slot&` 则 UAF 仍在 |

## 挑战「2×P1 未修」的台账

- `ISSUES-LEDGER` 未列 rd_net 的 P1（报告自有 P1-1/P1-2）；若代码已修，台账缺失「已修」条目，属流程缺陷。
- 修复 commit 未标识；`git log` 未查（时间预算）。

## 未覆盖分支

- `event_loop.cpp` 的 timer/stream 路径、`socket.cpp` 全部未读；
- 未跑任何 rd_net 测试。

## 已修声称复核（反向）

- 报告声称「未修」而代码「已修」——这是**反向矛盾**，比「声称已修而实际未修」更需警惕：说明报告与 HEAD 脱节。
- 建议动作：跑 `test_api_coverage` 确认 T246 断言状态，再更新 `module/rd_net.md` §1/§8。

## R3 结论

P1-1 判定**已修（高置信）**；P1-2 **部分确认**；P3-3 仍存。报告与代码严重脱节，rd_net 不能按报告结论验收。
