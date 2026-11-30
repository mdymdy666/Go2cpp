# net 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战 N4 的严重性

- 报告定 P2（滞后保护退化）。复核实现：`target <= min_redundancy` 时确实每采样自增 `down_confirm_`，但降档还要求 `target < redundancy_`；只有 `redundancy_` 已在下限时 target==min 才同时满足，此时本就无可降。
- 结论：饱和只会在「已经最低」时发生，未来第一次真实降档会跳过 N 次确认——影响是**降档快一拍**，不是保护失效。**建议 P3**，与 R1 一致。

## 挑战 N7

- 代码事实：提前 return 在 `AddSample`/`max_reorder_distance` 更新之前（:93-97），重传包不采样是设计（避免分位自我强化），但 max 指标也一起跳过属副作用。**确认 P3**。

## 挑战「已修」声称

- net 报告没有「已修」声称，只有「新增测试 test_net_api_gaps.cpp 110 checks」；本轮未跑该测试（无 `.build-t3-debug` 假设），标未复核。
- B2 混合场景称 107200 checks 与变异红绿（net.md 末尾），本轮未复现。

## 未覆盖分支

- `simulated_network.hpp` 877 行仅读报告描述，未读实现；
- `fec_controller` 的 `Reset()` 与构造一致性已读（:187-197），无问题；
- 未跑任何 net 测试。

## R3 结论

N7 真实（P3）；N4 降级为 P3；N1/N2/N3/N5/N6 未复核。net 无 P0/P1 证据，但「达标」结论依赖未复跑的测试数字。
