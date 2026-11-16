# P2-17：kv/bento/logging 的 P2 明细补全（2026-11-16）

> 背景：台账只写计数（kv P2×6、bento P2×4、logging P2×6），无法执行。
> 本轮方法：从 `backlog.md` 的待核项（K-18/K-19/K-21 等）提取已有描述，
> 再**读代码核实现状**；核实不到的条目标「需只读复审」。

## 1. kv（6 条，已核实）

代码位置：`src/storage/kv.cpp`（kv 实现不在 `src/kv/`）。

| # | 条目 | 现状 |
|---|---|---|
| 1 | **Tls 槽位不复用**：`~Tls` 只把 `slot->value` 置 kIdle，`next_slot_` 不回退；线程 churn 后 128 槽耗尽，新线程永远 `unregistered_` → `Reclaim()` 永久保守（retired_ 只增） | **✅ 已修**：Tls 新增 `index`，析构时 `ReleaseSlot(index)` 归还 free list；`AcquireSlot` 优先复用归还槽（`free_mu_` 保护，线程退出/新线程首次低频路径）。回归：kv_test 2,436,117/0、kv_concurrent 77,860/0、kv_recovery 22/0。**变异待补**（需 churn>128 线程的断言，下一轮） |
| 2 | `next_slot_` uint32 回绕后复用 0 号槽 | **理论不可达**（需 2^32 次线程创建）；记录不修 |
| 3 | `retired_` 无上限 | **仍存在**（`Reclaim` 只按 min_active 清理；长期有活跃读者时只增）；建议加告警/上限，非正确性问题 |
| 4 | Watch 重开 UAF（`watch.cpp:492` 裸 KV*） | **已修**：`b1884c4` 用存活令牌防 UAF（watch.cpp 仍持 KV*，但 Open 校验令牌） |
| 5 | ApplyBatch 部分应用（WAL 已落盘但内存表未完整应用 → 永久打不开） | **已修**：`kv.cpp:844-852`（A4 P0：失败后 Flush + 重放） |
| 6 | 其余 1 条 | 台账无描述，需只读复审（下一轮） |

## 2. bento（4 条）

台账只有计数（`10-progress.md:826`），无条目描述。本轮**未做只读复审**——如实标注，
下一轮对 bento 做 1 轮 A4 只读审查产出条目（重点：Link 重传/窗口、omni 并发、
帧 CRC 决策已在 `bento-crc-decision.md` 关闭）。

## 3. logging（6 条）

台账只有计数（`10-progress.md:829`），无条目描述。已知已修：P1-1（bypass 不先刷旧
缓冲）、P1（BufferedSink 析构 Flush，`0225fdd`/`7989199`）；滚动 rename 失败仍
remove 当前文件**未见修复记录**——下一轮复审确认。

## 4. 结论

- P2-17：**部分闭环**——kv 6 条已核实到 5 条（1 条待审），bento/logging 仍缺明细；
- 可执行的新条目：**kv #1（Tls 槽位不复用）** 是真实缺陷（下一轮修复 + churn 测试）；
- bento/logging 各需 1 轮只读复审（M）。
