# kv（storage）· 差距矩阵 + 二次滚动（九阶段 ②③）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `9e33811`，分支 `feat/isolated`。
> 读代码：`include/go2cpp/storage/kv.hpp`（315 行）+ `src/storage/kv.cpp`（2,071 行）
> + `sstable.cpp`（738）/`sstable.hpp`（218）+ `wal.cpp`（475）/`wal.hpp`（92）
> + `memtable.cpp`（174）/`memtable.hpp`（129）+ `tests/storage/*`（20 文件）。
> 判据：每个「有」带 file:line，每个「缺」给最小实现与「做/不做」理由。
> **口径声明**：前一个 agent 被中断且无产出，仓库里没有旧 kv 差距清单；
> 本表 7 项是**本轮按代码重核**得出，不是抄旧结论（见 §3 二次滚动的纠偏）。

## 1. 现状（按代码逐项核实）

| 能力 | 现状 | 证据 |
|---|---|---|
| 原子批 `WriteBatch` | 单缓冲 `count + 类型 + 变长 key/value`；整批一条 WAL 记录 + 一次 memtable 应用 | `include/go2cpp/storage/kv.hpp:68-108`、`src/storage/kv.cpp:1310-1332` |
| WAL 组提交 | 并发 `sync_writes` 写者抢 leader，一次 `fdatasync` 覆盖 `issued_` 快照之前的全部记录 | `src/storage/kv.cpp:1334-1410`（`GroupSync`） |
| sync 触发点 | 在整批之后触发，不是每条 Put；`Put`/`Delete`/`Write` 三处同构 | `src/storage/kv.cpp:1297`、`:1328` |
| MemTable 结构 | **开放寻址哈希 + Arena**，容量固定不 rehash；写满即刷盘 | `src/storage/memtable.hpp:1-30` |
| 读路径 | SSTable 默认 mmap（Windows pread 回退）；块内 offset 数组二分；Bloom 过滤 | `src/storage/sstable.cpp:453-470`、`sstable.hpp:1-25` |
| 顺序扫描 | `SSTableIterator` 按块推进（Compaction k 路归并的输入） | `src/storage/sstable.cpp:689-737` |
| 运行统计 | puts/gets/deletes/write_batches/wal_syncs/memtable_flushes/… 共 22 项 | `include/go2cpp/storage/kv.hpp:143-176` |
| 基准/测试 | `kv_bench`、`bench_db`、`features_bench`、`kv_test`（243 万 checks 历史）等 | `tests/storage/`、`cmake/Go2CppKv.cmake:81-137` |

## 2. 差距矩阵（7 项）

| # | 机制 | 现状 | 差距 | 最小实现 | 本轮 |
|---|---|---|---|---|---|
| 1 | `WriteBatch::Append` | 缺：只有 `Put/Delete/Clear`，上层攒批得自己拼 repr | 无法把两个已构造的批合并，违背「批提交」初衷 | `void Append(const WriteBatch&)`：拼接 repr、累加 count、空批短路；单测覆盖顺序与计数 | **做** |
| 2 | 批大小上限保护 | 缺：`repr_` 只受内存限制 | 超大 batch 无背压（可能一次写爆 WAL 缓冲） | `Options::max_batch_bytes`（默认 0=不限） | 不做（LevelDB 同样不设限；加默认限制会改变既有行为，留给调用方） |
| 3 | WAL 组提交时间窗 | 缺：只合并「同时排队」的写者 | 低频 `sync` 写者无法被合批 | `Options::sync_batch_delay_us`（默认 0） | 不做（引入可控延迟却默认无收益；先补可观测性 #4） |
| 4 | 组提交可观测性 | 部分：`wal_syncs` 有，但「组数 / 每次 fsync 覆盖几条记录」没有 | 无法用基准证明「批量 fsync」真的成立 | `Stats::wal_group_syncs`（leader 成功轮数）+ `StatsString` 一行 | **做** |
| 5 | SSTable 顺序扫描预取 | 缺：全仓库无 `madvise`/`prefetch` | mmap 页故障主导冷扫描延迟 | `SSTableIterator` 每 16 块对下一窗口 `MADV_WILLNEED`（页对齐；Windows no-op） | **做** |
| 6 | 点查 `MADV_RANDOM` | 缺 | 与顺序扫描 hint 冲突 | 按 workload 切换 | 不做（会拖慢 compaction/scan；点查已由 Bloom 把接触面压到 1 段） |
| 7 | B+tree 节点分裂预取 | **不适用**：本模块是 LSM（hash memtable + SSTable），没有 B+tree | 名词错配，硬加会与 SSTable 格式冲突 | 等价物 = #5 的块预取 | 不做（不引入 B+tree，理由见 §3-3） |

## 3. 二次滚动（4 项口径纠偏）

| # | 旧/待派表述 | 实际（本轮读代码） | 处置 |
|---|---|---|---|
| 1 | 「kv 缺 WriteBatch 批提交」 | `WriteBatch` 早已存在（`kv.hpp:68-108`）：整批单条 WAL 记录 + 一次 memtable 应用 + 原子可见，`KV::Write` 在 `kv.cpp:1310` | 差距从「做批提交」改为「做 `Append` 拼接」（#1）；批提交本体不重复开发 |
| 2 | 「WAL 未批量 fsync，需开发」 | `GroupSync`（`kv.cpp:1334-1410`）已实现计数式组提交：leader 取 `issued_` 快照，一次 `fdatasync` 覆盖所有已排队记录（`kv.cpp:1397` 记 `kWalSyncs`） | 开发项改为「补 `wal_group_syncs` 可观测性」（#4）+ 基准证明合批比，不再改同步逻辑 |
| 3 | 「B+tree 节点分裂预取」 | 本模块**没有 B+tree**：memtable 是开放寻址哈希（`memtable.hpp:1-30`），磁盘侧是块索引 SSTable；「分裂」等价物是刷盘/compaction（`kv.cpp:1624`） | 明确不引入 B+tree；改做 SSTable 块预取（#5），避免为对齐名词破坏存储格式 |
| 4 | 「`bench_storage_*` 存在」 | 仓库**没有** `bench/storage/`；基准确在 `tests/storage/{kv_bench,bench_db,features_bench}.cpp`，CMake 目标名 `go2cpp_kv_bench` 等（`cmake/Go2CppKv.cmake:104,135`） | 报告与后续命令一律用真实路径/目标名，不再引用不存在的 `bench_storage_*` |

## 4. 不做清单（附理由，如实）

- **#2 批上限**：默认 0（不限）与 LevelDB 一致；限制值应由上层按 WAL 缓冲推导，硬编码会在恢复路径误伤（恢复期重放的是历史批大小）。
- **#3 时间窗**：`sync_writes=true` 的调用方买的是「返回即持久」，加等待窗直接增加 p99 延迟；并发合批已覆盖吞吐场景。
- **#6 `MADV_RANDOM`**：同一映射既被 compaction 顺序读、又被点查随机读，静态 hint 必然伤一边；需要按调用点 hint 而非按文件。
- **#7 B+tree**：本模块的「分裂」等价物是 memtable 刷盘 + compaction；引入 B+tree 要重写 SSTable 与迭代器，超出本轮预算且无收益证据。
- **多版本快照 / 多级 compaction / WriteBatchWithIndex**：`kv.hpp` 文件头已声明刻意不做，本轮不扩 API 面。
