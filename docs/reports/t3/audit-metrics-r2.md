# metrics 审计 R2（标准对照）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 对照 `docs/reports/t3/module/metrics.md`；台账 `docs/reports/t3/ISSUES-LEDGER.md:51,146`。

## 8 节对照（抽查）

| 节 | 状态 | 证据 |
|---|---|---|
| ①缺陷 P0-P3 | 有 | C19 三项：错误信息（metrics.cpp:1186）、Add 饱和（:481）、Sum 饱和+DroppedNonFinite（:872/881） |
| ②默认配置 | 有 | 报告记录默认 endpoint/直方图桶；本轮未逐项比对 |
| ③扩展性 | 有 | 报告称自定义 Collector/Registry；未复核 |
| ④性能+安全 | 有 | 报告称 bench 数字；未复跑 |
| ⑤API 覆盖 | 有 | 报告矩阵；未逐 API 核 |
| ⑥安全 6 项 | 有 | 报告 §6；本轮抽 1/6（整数） |
| ⑦用法+文档 | 有 | 报告 |
| ⑧结论 | 有 | 「达标」 |

## 与台账一致性

- ISSUES-LEDGER:146 写「metrics.cpp:1186 带值/名；:481 饱和 CAS；:872/881 Sum 饱和 + DroppedNonFinite」——与当前代码**逐行一致**，行号未漂移。
- ISSUES-LEDGER:51 与 :146 两处描述略有差异（:51 未提测试），但结论一致。

## 安全 6 项抽查

| 项 | 结论 | 证据 |
|---|---|---|
| 1 整数溢出 | 已修 | `Counter::Add` 饱和（:481-495） |
| 2 浮点 | 部分 | Sum 饱和 ±DBL_MAX（:870-881），NaN 不计数（见 R1 T1） |
| 3 生命周期 | 未见问题 | `RegisterImpl` 用 unique_ptr + 入表后指针稳定（:1194-1197） |
| 4 UB | 无 assert/abort | grep 仅 static_assert（:317） |
| 5 并发 | 原子 relaxed + family mutex | :547/:565/:1138 |
| 6 错误处理 | 有异常路径 | 非法类型 throw invalid_argument（:1189） |

## 结论

8 节形式齐全；C19 三修与代码一致，报告未夸大。遗留：T1/T2 两个 P3 未记录在报告。
