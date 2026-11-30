# storage D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `b622627`。范围：`src/storage/**`（18 文件 11,700 行）+ `include/go2cpp/storage/**`（7 文件），共 14,402 行。
> 方法：重点读 KV 恢复路径、Watcher 生命周期、LevelDB 适配、LSM 打开/compaction；对历史 P1 逐条用 `git blame` 核对是否真的修过。
> 审查者：batch5-audit（r1）。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| S-1 | `src/storage/kv.cpp:1051-1053` | 恢复期 `ApplyBatch(record)` 返回 false → `SetError("corrupt wal batch")` + `Open` 失败，**无「截断到该记录前」降级**；`git blame -L 1048,1055` = `17a43cc`（2026-11-07），`060d90d` 未改此段 | 一条坏 batch（位翻转逃过帧校验/历史遗留超容量 batch/版本不兼容）→ **整库永久打不开**，同目录 SST/WAL 全部不可用 | **P1** |
| S-2 | `src/storage/watch.cpp:116-118` + `src/storage/kv.cpp` 析构 | `KvAlive()` 先 load `alive_==true`，随后 `FlushOffsets` 解引用 `kv_`；KV 析构线程可在两步之间 `alive_flag_->store(false)` 并释放 `impl_` → TOCTOU | 同线程/交叉析构顺序错误时 UAF；令牌只缩小窗口不消除（历史 C2） | P2 |
| S-3 | `src/storage/kv.cpp:1058-1064` | `reader.corrupted()` 一律当「半写尾部」WARN 并继续，无法区分**中部损坏**与尾部 | 中部位翻转后，损坏点之后的已确认写被静默丢弃，`Open` 仍成功（历史 R2） | P2 |
| S-4 | `src/storage/kv.cpp:1010-1013` | 任一 `.sst` `SSTable::Open` 失败 → `SetError("corrupt sstable")` 整库失败，无隔离/跳过 | 单段损坏 = 全库不可用（历史 R3） | P2 |

## 已核验修复（正面）

- **C1（历史 P1）已修**：`watch.cpp:393` `FlushOffsets` 内 `KvLease lease(lifetime_)`（`:423`），`KvLease`（`:80-95`）对 `LifetimeToken::mu` 加锁并读 `alive`；`Close`/`Sync` 路径同（`:447-456`）。
- **L1/L2（历史 P1）已修**：`leveldb_kv.cpp:518` `NewIterator` 用 `std::shared_ptr<leveldb::DB>`（`060d90d`）；`LastError` 已改值返回（报告 §9.7 M3 编译期断言）。
- **C4/C5/F1/L3/L4/L5**：`watch.cpp:135-139` `mem_seq_` 续号；`kv.cpp:1705` 起 k 路流式迭代；三处 `LastError` 值返回；LevelDB 选项校验——均有报告处置记录与测试。
- `orm.cpp:142-154` `QuoteIdentifier` 成对转义 + `BindValues` 参数化，值/标识符两层无注入面。

## 结论

**P0=0，P1=1，P2=3，P3=0**。S-1 是报告声称已修、实际未修的回退：一条 WAL batch 损坏即可让整库不可用，属 P1。其余为已记录的 Watcher/恢复/损坏段策略问题。
