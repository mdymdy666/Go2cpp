# kv 工业实现调研：WriteBatch / 批量 fsync / 分裂与预取

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

对象：RocksDB、LevelDB、LMDB。目的：为 `src/storage/kv.cpp`（LSM：WAL → MemTable → SSTable）找三处可抄/不可抄。
方法：只读上游源码（路径与 URL 见下），不引入依赖。

## 1. RocksDB（main）

| 文件:函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|
| `db/write_batch.cc`: `WriteBatchInternal::InsertInto`、`WriteBatch::Put/Delete` | https://github.com/facebook/rocksdb/blob/main/db/write_batch.cc | 批 = `count + 类型 + 变长 key/value` 的单缓冲；一次 memtable 应用 | 不抄 sequence/多版本（本引擎单版本） |
| `db/db_impl/db_impl_write.cc`: `DBImpl::WriteImpl`；`db/write_thread.cc`: `WriteThread::JoinBatchGroup`、`EnterAsBatchGroupLeader` | https://github.com/facebook/rocksdb/blob/main/db/write_thread.cc | 组提交：并发写者排队，leader 合并多批 → 一次 WAL write + 一次 fsync，follower 等 seq 发布 | 不抄 pipelined write / 非同步写线程池（嵌入式收益 < 复杂度） |
| `table/block_based/block_based_table_builder.cc`: `FlushBlockBySizePolicy`；`block_based_table_reader.cc`: `BlockBasedTable::Open` | https://github.com/facebook/rocksdb/blob/main/table/block_based/block_based_table_builder.cc | 块按大小切分、index/filter 常驻、块内 restart 前缀压缩 | 不抄多级 cache / 压缩 / ColumnFamily |
| `include/rocksdb/write_batch.h`: `WriteBatch::Append` | https://github.com/facebook/rocksdb/blob/main/include/rocksdb/write_batch.h | 批可拼接，上层可攒批后再提交 | 不抄 `WriteBatchWithIndex`（无快照读需求） |

## 2. LevelDB（main）

| 文件:函数 | URL | 抄什么 / 不抄什么 |
|---|---|---|
| `db/db_impl.cc`: `DBImpl::Write` | https://github.com/google/leveldb/blob/main/db/db_impl.cc | 抄：把调用者批与 `writers_` 队列里的批用 `WriteBatchInternal::Append` 合并，一次 `log_->AddRecord`（+可选 Sync）。不抄：`MakeRoomForWrite` 的写停顿细节（本引擎刷盘在写锁内同步做） |
| `db/write_batch.cc`: `WriteBatchInternal::InsertInto` + `MemTableInserter` | https://github.com/google/leveldb/blob/main/db/write_batch.cc | 抄：整批只走一遍 memtable，批内顺序即应用顺序 |
| `db/memtable.cc`: `MemTable::Add` → `SkipList::Insert` | https://github.com/google/leveldb/blob/main/db/memtable.cc | 抄：跳表随机层高，无页分裂；不可变 memtable + 新建即轮转。**结论：LSM 无 B+tree 分裂** |
| `table/block_builder.cc`: `BlockBuilder::Finish` | https://github.com/google/leveldb/blob/main/table/block_builder.cc | 抄：restart 数组，块内二分 + 局部线性扫描 |

## 3. LMDB（`mdb.c`，分支 mdb.master）

| 函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|
| `mdb_page_touch`（COW） | https://github.com/LMDB/lmdb/blob/mdb.master/libraries/liblmdb/mdb.c | 写时复制：首改页拷入 txn dirty list，读者看旧版本；对应本引擎「槽位原子发布 + epoch 延迟回收」 | 不抄单写者事务模型 |
| `mdb_page_split`（页分裂） | 同上 | 页满（`mp_upper - mp_lower < nsize`）才分裂，`mdb_node_move` 在兄弟/父子间搬 key，`mdb_page_new` 后回写父节点 | 不抄 B+tree 页布局（LSM 用跳表 + SSTable，无页分裂） |
| `mdb_txn_commit` → `mdb_page_flush` + `mdb_env_write_meta` | 同上 | 整事务一次落盘、双 meta 页原子切换；`MDB_NOSYNC`/`MDB_NOMETASYNC` 把 fsync 变成可批量的策略 | 不抄 mmap 写回（本引擎 SSTable 只读 mmap） |
| `mdb_env_open` 的 `MDB_NORDAHEAD` | 同上 | 随机读负载显式关闭内核预读；顺序扫描则应显式 `MADV_WILLNEED` | 不抄「一刀切关预读」：按访问模式给 hint |

## 4. 对 kv 的 7 条落地结论

1. **组提交已具备**（`KV::Impl::GroupSync`，`src/storage/kv.cpp:1334`）：并发 `sync_writes` 写者只付一次 `fdatasync`；缺的是**时间窗合批**（当前只靠「同时排队」）与**组计数可观测性**。
2. **WriteBatch 已存在**（`include/go2cpp/storage/kv.hpp`）：单缓冲 + 单条 WAL 记录 + 一次 memtable 应用；缺 `Append`（上层无法攒批）与批上限保护。
3. **WAL 批量 fsync 的批边界正确**：`sync_writes=true` 在整批之后触发，不是每条 Put；新增时间窗时默认值必须为 0（不改变现行为）。
4. **无 B+tree，不应引入**：kv 是 LSM，`分裂` 的等价物是 memtable 轮转 + compaction（`MaybeCompactLocked`）；强行加 B+tree 会与现有 SSTable 格式冲突。
5. **预取的等价物是 SSTable 块级 hint**：顺序迭代对下一块 `madvise(MADV_WILLNEED)`；点查对数据区 `MADV_RANDOM`（LMDB `MDB_NORDAHEAD` 的反向用法）。
6. **可观测性优先**：Groups、group 平均大小、预取命中都应进 `Stats`，否则「批量」无法被基准证明。
7. **明确不抄**：多版本快照、多级 compaction、WriteBatchWithIndex、压缩、pipelined write。
