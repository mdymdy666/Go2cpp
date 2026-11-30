# storage 独立盲复核（D-1 补强）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`（含 `a7dea83` 的 WAL 容错修复）。复核者：blind-auditor（新 agent，未参与批 1）。方法：只读批 1 结论后，自行读 `kv.cpp` 的 Open/Recover、`wal.cpp` 的 ReadRecord/CRC、`watch.cpp` 的生命周期；未跑测试。

## 一、独立清单（P0/P1/P2）

| ID | file:line | 缺陷 | P |
|---|---|---|---|
| SB-1 | `src/storage/kv.cpp:1108-1113` | **默认仍严格**：`tolerate_corrupt_wal=false` 时一条坏 batch 仍 `SetError + return false`，整库打不开。`a7dea83` 只提供 opt-in 容错（跳过该批并丢弃本文件剩余记录），未改默认值 | P2（策略） |
| SB-2 | `src/storage/watch.cpp:116-118` | `KvAlive()` 与随后 `FlushOffsets` 解引用 `kv_` 之间仍有窗口；`KvLease` 只覆盖部分路径（批 1 自己标“只缩小窗口”） | P2 |
| SB-3 | `src/storage/kv.cpp:1136-1140` | `reader.corrupted()` 一律按“半写尾部”WARN 并继续；中部 CRC 损坏同样被降级为“尾部”，损坏点之后的已确认写被静默丢弃 | P2 |
| SB-4 | `src/storage/kv.cpp:1065-1068` | 任一 `.sst` 打开失败 → `SetError("corrupt sstable")` 整库失败，无隔离/跳过/只读降级 | P2 |
| SB-5 | `src/storage/wal.cpp:402-440` | 分片记录（FIRST/MIDDLE/LAST）总长无独立上限，只受单块 `length <= kBlockSize` 约束；恶意/损坏 WAL 可让 `record` 无限增长到 OOM（本地文件，攻击面小） | P3 |

P0=0，P1=0（在 `a7dea83` 之后；默认配置的可用性取舍见下）。

## 二、与批 1 对比

- **批 1 遗漏：0 条**。SB-1 即批 1 的 S-1，SB-2/3/4 即 S-2/3/4；我另补 SB-5（P3）。
- **批 1 误报：0 条**。S-1 在 `2af4496` 基线确实成立（`git blame` 全为 `17a43cc`）；`a7dea83` 的修复我核实过：新增 `KvOptions::tolerate_corrupt_wal`（`kv.hpp:63`，默认 false）、`recover_corrupt_batches` 计数（`:162`）、105 行失败注入测试。
- **P1 判定**：`a7dea83` 前为 **P1**（不可恢复）；之后是 **P2 策略选择**——严格默认是 fail-safe（不静默丢已确认写），但“单坏批整库不可用”的默认行为未变。若交付要求默认可用，则仍应按 P1 处理；否则必须在部署配置显式开启 `tolerate_corrupt_wal` 并写入手册。
- **批 1 的 S-1 描述**（“报告声称已修、实际未修”）准确：修复确实发生在批 1 之后，不是批 1 误报。

## 三、结论

独立复核确认：storage 的 P1（WAL 坏批）已由 `a7dea83` 以 opt-in 方式缓解，默认仍是严格失败；无新 P1。建议把“默认值/部署手册”列为 P2 收尾项，并给 SB-3 的中部损坏加显式区分（如记录损坏偏移）。
