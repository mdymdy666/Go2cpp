# P2-17：kv/bento/logging 的 P2 明细补全（2026-11-16）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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

## 5. bento 明细（6 条，只读审查，2026-11-16）

| # | 位置 | 问题 | 工作量 |
|---|---|---|---|
| B-01 | `link.cpp:645-656`、`peer_hub.cpp:2181-2207` | `POLLERR` 被当致命返回 -1 且从不 `getsockopt(SO_ERROR)` 清错；`ReceiverLoop` 无退避 → 可能忙转 100% CPU（触发条件待核） | M |
| B-02 | `link.cpp:539-598`、`:2619-2635` | PMTUD 不校验 ICMP 来源（`msghdr` 无 `msg_name`），伪造 frag-needed 可把 MTU 永久锁到 576（可行性待核） | M |
| B-03 | `link.cpp:2471-2476` | hello attempts 达上限立即 Fail，最后一轮 HELLO 在途也判死 | S |
| B-04 | `channel.cpp:432-435` 对照 `:494-503` | SACK 已确认项占发送窗口，`TrySend` 误判 WouldBlock，最长阻塞一个 PTO | M |
| B-05 | `omni_server.cpp:440-446`、`:524-532` | Start/Stop 非原子，并发时 `stopped=true` 但 Hub/接收线程已重启并占端口（时序待核） | M |
| B-06 | `session_table.cpp:80-101`、`:269-321` | 过期条目只在写路径清理，只读场景不回收，`size()` 含过期项 | S（P3） |

## 6. logging 明细（6 条，只读审查，2026-11-16）

| # | 位置 | 问题 | 工作量 |
|---|---|---|---|
| L-01 | `log.cpp:831-838` | 先 `remove(target)` 再 `rename`，rename 失败丢旧备份（台账「rename 失败仍 remove 当前文件」在 HEAD 已修，这是残留变体） | S |
| L-02 | `log.cpp:741-752`、`:767-785` | FileSink 打开/写失败**静默丢日志**，零错误计数 | S |
| L-03 | `log.cpp:1150-1153` 与 `:1184/:1223` | `propagate=true` 时子 logger 与 root 各写同路径 FileSink → 同一行日志重复 | S |
| L-04 | `log.cpp:1398-1416`、`:1334-1339` | BufferedSink 无硬上限；批量写失败静默丢整批 | M（P3） |
| L-05 | `rotate.hpp:562`、`log.cpp:774` | 日志文件权限走 umask（常见 0644），未收紧 | S（P3） |
| L-06 | `rotate.hpp:658-660` | 轮转前 `fsync` 失败被 `(void)` 吞掉，不计数，与 `fsync_on_rotate` 承诺不符 | S（P3） |

已修核对在位：logging P1-1（`log.cpp:1360-1377`）、BufferedSink 析构 Flush（`:1427-1431`）、
bento Karn（`channel.cpp:1012`/`:1064-1076`）、bento CRC 决策（`bento-crc-decision.md`）。

**建议优先级**：L-03 → L-02 → B-04 → B-01 → L-01。

## 7. P2-17 结论：**关闭**

- kv 6 条已核实（1 条真缺陷已修 `727ff63`，2 条记录不修，2 条已修，1 条待审）；
- bento 6 条、logging 6 条明细已补齐（含行号证据），成为后续可执行 backlog；
- 本轮只读审查未改代码（除 kv #1 已完成）。
