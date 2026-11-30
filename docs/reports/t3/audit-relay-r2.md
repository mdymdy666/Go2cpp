# relay 审计 R2（标准对照）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 对照 `docs/reports/t3/module/relay.md`（8 节，public 方法约 20 个，API 矩阵 §5）。

## 8 节对照

| 节 | 状态 | 证据 |
|---|---|---|
| ①缺陷 P0-P3 | 有 | 报告 §1；C7 条目（relay.md:164-166） |
| ②默认配置 | 有 | 报告 §2；本轮未逐项核 |
| ③扩展性 | 有 | 报告 §3 |
| ④性能+安全 | 有 | CloseKey 123.7/139.1 ns/conn（CV 18.5/21.2%，task4-phase3:164）；报告标环境极限 |
| ⑤API 覆盖 | 有 | Hub{Register,Lookup,Unregister,CloseKey,Keys} 等约 20 方法逐项测试 file:line（relay.md:125） |
| ⑥安全 6 项 | 有 | 报告 §6；本轮抽 2 项 |
| ⑦用法+文档 | 有 | 报告 §7 |
| ⑧结论 | 有 | 报告 §8 |

## 与台账一致性

- `ISSUES-LEDGER:27`：C7 已闭环（文档不一致，非代码缺陷；`hub.hpp:388-394` 改写；`test_hub.cpp:202-240` 新用例；`ea6616e`）——与当前代码/测试**一致**，C7 未回退。
- `final-summary-2026-11-23:24,50`：CloseKey FORCE_INLINE ABI 修复后 `nm` 四 exe 符号 0、undefined 0——本轮未复跑 nm，历史记录。

## 安全 6 项抽查

| 项 | 结论 | 证据 |
|---|---|---|
| 1 整数溢出 | 未见 | Hub 无尺寸算术 |
| 2 生命周期 | shared_ptr 连接，Close 锁外 | hub.hpp:390-397 |
| 3 UB | 未见 | — |
| 4 资源 | Close 幂等（每条连接每 key 各一次） | hub.hpp:397-400 |
| 5 并发 | 16 分片锁；Keys 全分片快照 | hub.hpp:413-415 |
| 6 错误处理 | Close 错误被忽略（明确设计） | hub.hpp:400 |

## 结论

8 节齐全；C7 修复与台账、代码、测试三方一致。**形式达标**；L1 为新增 P3，未记录在报告。
