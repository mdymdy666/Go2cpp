# net 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/net`（fec_controller 194、reorder_histogram 260）、`include/go2cpp/net`（simulated_network 877 等）。
- 报告 `module/net.md` 已列 N1-N7；本轮独立复核其中可快速验证的两项。

## 缺陷（复核 + 新增）

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| N7 | P3 | `src/net/reorder_histogram.cpp:93-97` | 重传包（count_retransmitted=false）登记已收后**提前 return**，未更新 `stats_.max_reorder_distance` | 诊断指标只统计采样包，排障时低估最大乱序距离；**复核成立** |
| N4 | P2→P3 | `src/net/fec_controller.cpp:141-164` | 冗余处于下限时 `target <= min_redundancy` 分支持续 `SaturatingIncrement(down_confirm_)` 且不清零（只有滞回带 else :167 清零）；`target < redundancy_` 为假故不降档 | 饱和后未来第一次真实降档立即过「连续 N 次」闸门；但好网常态即此，只影响一次降档时机，**建议降为 P3** |
| N8 | P3 | `src/net/fec_controller.cpp:170-185` | `RecommendedParityShards` 用 `redundancy_ * k` 四舍五入，`rounded > max_parity` 才截断；`redundancy_` 已被夹到 ≤0.5，故 k≥2 时不会超 max_parity（默认） | 无实际缺陷；文档化边界即可 |

## 未复核（报告已列，本轮未读代码）

- N1 延迟样本无界（simulated_network.hpp:745）、N2 ready 不计容量（:627-639）、N3 阻塞期不 flush（:753-818）、N5 deadline 加法溢出（:694）、N6 Stats 整表复制（:836-847）——均为报告声称，本轮**未逐行验证**。

## 已确认正确

- `RedundancyForLoss` 对 NaN/越界先 Clamp（fec_controller.cpp:84-105），`loss_high<=loss_low` 被 NormalizeConfig 修正（:63-70），无除零。
- `ReorderPercentile` NaN 归 0、p 夹到 [0,1]（reorder_histogram.cpp:157-170）。

## R1 结论

0 P0/P1；N7 确认（P3），N4 复核成立但降级 P3；N1/N2/N3/N5/N6 未复核。
