# storage 工业实现调研：B+tree 批量写 / Bloom / 组提交

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

对象：RocksDB、LMDB、SQLite。目的：为 `src/storage/kv.cpp`（LSM：WAL → MemTable → SSTable）、
`src/storage/sstable.cpp`、`src/storage/wal.cpp` 找可抄/不可抄。只读上游源码，不引入依赖。
前序：`docs/reports/t3/module/kv.md`（WriteBatch/组提交/预取已完成）、`docs/research/kv-industry.md`。

## 1. RocksDB（main）

| 文件:函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|
| `table/block_based/block_builder.cc`: `BlockBuilder::Add` / `Finish` / `EstimateSizeAfterKV` | https://github.com/facebook/rocksdb/blob/main/table/block_based/block_builder.cc | **restart 间隔（默认 16）**：块内顺序扫描用线性推进、定位用 restart 二分；本引擎块内已有 offset 数组（等价物），`BlockBuilder::EstimatedSize` 已做切块边界 | 前缀压缩：本引擎 key 短、解码分支比省下的字节更贵（`sstable.hpp:6-7` 已声明） |
| `table/block_based/block_based_table_builder.cc`: `WriteBlock` / `FlushBlockBySizePolicy` / `FilterBlockBuilder::Finish` | https://github.com/facebook/rocksdb/blob/main/table/block_based/block_based_table_builder.cc | **按目标大小切块 + 每文件一个 filter block + footer 带 filter 偏移**：本引擎 `BlockBuilder`/footer 布局同构 | 压缩、校验和、分区 filter：单文件 4KB 块下收益 < 复杂度 |
| `table/block_based/block_based_table_reader.cc`: `BlockBasedTable::Get` → `FilterBlockReader::MayMatch` | https://github.com/facebook/rocksdb/blob/main/table/block_based/block_based_table_reader.cc | **先 filter 后 index 的顺序**（负查询零 I/O）：本引擎 `kv.cpp:1458` 已是这个顺序，`Stats::bloom_negatives` 可观测 | 多级 cache / mmap 分区加载 |
| `db/compaction/compaction_job.cc`: `CompactionJob::Run` / `ProcessKeyValueCompaction`；`db/version_set.cc`: `VersionStorageInfo::PickCompaction` | https://github.com/facebook/rocksdb/blob/main/db/compaction/compaction_job.cc | **多输入归并（N 路 heap）+ 输出继承最老输入之后的位置**：本引擎 heap 已支持任意路数，但选择器只取 2 段（`kv.cpp:1719-1741`）→ 本轮补 N 路 | 分层 score / 并发 compaction / 子compaction；单线程嵌入式无收益 |
| `util/bloom_impl.h`: `BloomFilterPolicy::CreateFilter` / `KeyMayMatch` | https://github.com/facebook/rocksdb/blob/main/util/bloom_impl.h | **每 key 位数 → 探测数 k=bits×ln2，双哈希**：本引擎 `sstable.cpp:295-329,570-593` 已同构（10 bits/key、k=6） | 全量 filter / Ribbon filter（格式变更） |

## 2. LMDB（`mdb.master`）

| 函数（`libraries/liblmdb/mdb.c`） | URL | 抄什么 | 不抄什么 |
|---|---|---|---|
| `mdb_page_touch`（COW） | https://github.com/LMDB/lmdb/blob/mdb.master/libraries/liblmdb/mdb.c | **写时复制 + 读者看旧版本**：本引擎映射为「快照发布 + `epoch_.Reclaim()` 延迟回收」；读者不阻塞写 | 单写者事务模型（本引擎允许并发写、内部串行化） |
| `mdb_page_split` / `mdb_node_move` / `mdb_node_add` | 同上 | **节点满才分裂、key 在兄弟间搬移**：本引擎无 B+tree，等价物是 memtable 满即轮转 + compaction；不实现页内搬移 | B+tree 页布局：与 SSTable 格式/迭代器冲突，需重写磁盘格式 |
| `mdb_page_search`（页内二分 + 子页定位） | 同上 | **页内 cell 指针数组 + 二分**：本引擎数据块 offset 数组、索引块二分同构 | 分支页/leaf 页两级格式 |
| `mdb_txn_commit` → `mdb_page_flush` → `mdb_env_write_meta`（双 meta 页原子切换） | 同上 | **元数据双副本 + 单点原子切换**：本引擎 footer 校验 + `.tmp` rename + 目录 fsync 达成同一语义（`kv.cpp:1576-1620`） | 双 meta 页编号轮转（需要固定映射，本引擎每段独立文件） |
| `mdb_env_sync0` / `MDB_NOSYNC` / `MDB_NOMETASYNC` | 同上 | **同步策略可按事务选择**：本引擎 `sync_writes` 同构；批量 fsync 由 `GroupSync` 覆盖多次提交 | 延迟 meta 同步的默认值（崩溃语义变弱，默认必须严格） |

## 3. SQLite（`src/btree.c` / `src/wal.c` / `src/pager.c`）

| 文件:函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|
| `btree.c`: `sqlite3BtreeInsert` → `balance()` → `balance_nonroot()` | https://github.com/sqlite/sqlite/blob/master/src/btree.c | **一次插入只在必要时分裂，分裂时批量搬 cell 并一次写父页**：本引擎的「批量写」等价物是 memtable 整批刷盘 + N 路归并一次写新段 | B+tree 页分裂/合并/溢出页：格式与实现全部要重写 |
| `btree.c`: `allocateSpace` / `freeSpace` / `defragmentPage` | 同上 | **页内空闲块管理与整理**：本引擎 SSTable 不可变，无页内空洞；刷盘时顺序追加天然无碎片 | 可变页（本引擎段不可变，COW 语义更简单） |
| `btree.c`: `sqlite3BtreeMovetoUnpacked`（cell pointer 二分） | 同上 | **页内有序数组二分**：本引擎 `SSTable::FindBlock` / 块内 offset 二分即此思想 | `BtCursor` 多层栈式游标 |
| `wal.c`: `sqlite3WalFrames`（一个事务的全部页帧一次写 + 一次 sync）；`sqlite3WalCheckpoint` | https://github.com/sqlite/sqlite/blob/master/src/wal.c | **组提交：一次 fsync 覆盖多帧**：本引擎 `GroupSync`（`kv.cpp:1334-1410`）已实现；checkpoint「读不阻塞写」= 本引擎快照发布 | WAL 索引 hash 表（本引擎单 log 顺序重放，恢复 O(n) 已够） |
| `pager.c`: `sqlite3PagerWrite`（COW）/ `sqlite3PagerCommitPhaseOne` | https://github.com/sqlite/sqlite/blob/master/src/pager.c | **提交前不覆盖旧页**：本引擎 `.tmp` + rename 同语义 | 页缓存 / journal 回滚（本引擎无原地更新） |

## 4. 对本模块的 7 条落地结论

1. **无 B+tree，且不应引入**：LSM 的「节点批量写」等价物是「memtable 整批刷盘 + N 路归并」；
   引入 B+tree 要重写 SSTable/迭代器/WAL 语义，与 `sstable.hpp:6-7` 的格式声明冲突。
2. **Bloom 已落地且默认开启**：`Options::bloom_bits_per_key=10`（`kv.hpp:45`），构建/查询/统计
   三处齐全（`sstable.cpp:295-329`、`kv.cpp:1458`、`Stats::bloom_negatives`）——不再重复开发。
3. **组提交已落地**：`GroupSync` 计数式合批 + `wal_sync_coalesced`（`kv.hpp:160`）；SQLite
   `sqlite3WalFrames` 的「一事务一 sync」语义已覆盖，不加时间窗（默认 0，避免 p99 恶化）。
4. **真实架构缺口是 compaction 选择器**：`Options::sstables_per_compaction` 是预留字段
   （`kv.hpp:34-38` 注释「当前实现不读取」），归并 heap 已支持任意路数 → 本轮实现 N 路选择，
   N=2 时行为逐字节不变，消除「配置字段撒谎」的架构债。
5. **RocksDB 的 restart 间隔启示**：顺序扫描应连续推进而非每块二分——本引擎已有块级
   `SSTableCursor` + `scan_prefetch`（kv 上轮），不重复。
6. **元数据原子性用双保险**：SQLite 双 meta 页 / LMDB 双 meta 页都靠「另一份仍有效」；
   本引擎靠 footer 校验 + 原子 rename + 目录 fsync，与之一致，无需双份 footer。
7. **明确不抄**：B+tree 页格式、前缀压缩、分区 filter、压缩/校验和、多级 compaction、
   WAL 索引 hash、页缓存、journal 回滚。
