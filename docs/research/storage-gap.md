# storage · 差距矩阵（九阶段 ②）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `f2708af`（阶段①后）。
> 只读核实：`include/go2cpp/storage/**`（7 头）、`src/storage/**`（18 文件）、`tests/storage/**`（20 文件）。
> 判据：每个「有」带 file:line；每个「缺」给最小实现 + 做/不做理由。上游依据见 `storage-industry.md`。
> 口径：九阶段 15 维沿用 `three-piece-why-rest24-2026-11-29.md` 的 ①–⑮ 编号；本模块审计结论为
> `1🟡 4❌ 5🟡 6❌ 7❌ 10❌ 11🟡 14🟡 15🟡`（缺口 4.5 分，P2）。

## 1. 九阶段缺口逐项（9 个未达标格）

| 项 | 判定 | 类型 | 现状证据 | 本轮动作 |
|---|---|---|---|---|
| ① 分层图 | 🟡 | B | `docs/modules/storage-*.md` 6 篇是 API/默认值/用法；无「调用方 → KV 门面 → WAL/MemTable/SSTable/Arena」分层图与依赖方向 | 在 `storage.md` 补 1 图 + 4 条依赖方向（S） |
| ④ 扩展点 | ❌ | C+D | `KV` 是具体类（`kv.hpp:167`），`Open` 硬编码 LSM（`kv.cpp:1659`）；全仓 `KV::Open` 106 处引用；LevelDB 是独立 `ldb::DB`（`leveldb_kv.hpp:259`）无共同基类 | **不做**：抽 `KVBackend` 需改公共头 + 全量回归，超本轮预算；在 §3 记为最高 ROI 债 |
| ⑤ objdump | 🟡 | D | `storage.md` 无当前 HEAD 指令数；只有 2026-11-17 历史文本 | 本轮 `objdump -d -C` 统计 `.text` + btree/sstable 路径符号（`bench/storage/objdump_insn.py`） |
| ⑥ perf/IPC | ❌ | E | WSL2 `perf_event_paranoid=2`、无 `CAP_PERFMON`；报告无 cachegrind | 用 `valgrind --tool=cachegrind` 跑 1e5 次 Get 取 Ir/D1（若未安装则如实记 E + 用 objdump 静态指令数替代） |
| ⑦ 18 类 + 下限 | ❌ | A | 报告无「18 类对照 + 物理下限」 | 补前 5 类：顺序写、随机写、点查命中、点查未命中、顺序扫描；每类给物理下限（内存带宽/fsync/设备）与实测比值 |
| ⑩ L3 10 万 | ❌ | B | 已有 `TestL3FixedSeed100k`（`kv_test.cpp:627`，种子 `0x4B56C0DE2026`）但属 kv 轮；storage 报告未引用 | 复用同一用例重跑并记入 storage 报告（用例级证据 + 10 万条全量回读） |
| ⑪ L4 场景 | 🟡 | B | `tests/storage` 有 db/orm/queue/watch/memcache 用例，但无「≥3 个端到端场景 + 断言」清单 | 3 场景：LSM 崩溃恢复、Queue 生产消费、Watch 变更通知（复用现有 ctest 目标，逐个跑通） |
| ⑭ CV | 🟡 | C | 历史 CV 5.31–7.98%，靠 best-of-N 降级 | 5 轮 `taskset -c 2` + 中位 + CV，与 SQLite 同窗口 |
| ⑮ 2 库×5 维 | 🟡 | A+D | 只有自研 KV + LevelDB 两实现（维度不全）；SQLite 基准 `bench/storage/sqlite_kv_bench.cpp` 存在但未进报告 | 自研 vs **SQLite**（Put/Get/8线程Get/sync Put/空间放大），比值 ≤1.1× 或给物理下限 |

## 2. 机制层「已具备」清单（防止重复开发，逐条 file:line）

| 机制 | 现状 | 证据 |
|---|---|---|
| 原子批 `WriteBatch` | 单缓冲 `count+类型+变长 kv`，整批一条 WAL + 一次 memtable 应用；`Append` 已加 | `kv.hpp:68-108`、`kv.cpp:1310-1332`、`2f0e17a` |
| WAL 组提交 | leader 取 `issued_` 快照，一次 `fdatasync` 覆盖全部排队写；`wal_sync_coalesced` 计数 | `kv.cpp:1334-1410`、`kv.hpp:160` |
| SSTable Bloom | 默认 10 bits/key（`kv.hpp:45`），构建 `sstable.cpp:295-329`，查询 `sstable.cpp:566-593`，读路径先过滤 `kv.cpp:1458`，负命中计数 `bloom_negatives` | 同左 |
| MemTable 无锁读 | 槽位 `state` 原子发布（constructing→occupied），读者 acquire load 重试；x86 无额外指令 | `memtable.hpp:15-23,96-116` |
| 顺序扫描预取 | 每 16 块 `madvise(MADV_WILLNEED)`，Windows no-op；可 A/B 关闭 | `sstable.cpp` `PrefetchWindow`、`kv.hpp:47-50` |
| 零拷贝读 | SSTable 默认 mmap，Get 两次二分 + 一次 value memcpy；无 read() 系统调用 | `sstable.cpp:453-470`、`kv.cpp:8-10` |
| 快照 + epoch 回收 | `PublishSnapshot` 交换 shared_ptr；旧段由 `epoch_.Reclaim()` 延迟释放 | `kv.cpp:1838-1848` |
| WAL 坏批容错 | `tolerate_corrupt_wal` 跳过结构坏批并计 `recover_corrupt_batches`，默认严格 | `kv.hpp:52-60`、`a7dea83` |

**结论：任务书列的「B+tree 节点批量写 / SSTable 布隆过滤器 / WAL 组提交 / memtable 无锁读」四项中，
后三项已完整落地，第一项不适用（本模块是 LSM，无 B+tree，`storage-industry.md §4-1`）。**

## 3. 真实机制缺口（本轮只做 1 项）

| # | 机制 | 差距 | 最小实现 | 本轮 |
|---|---|---|---|---|
| 1 | compaction 选择器路数 | `Options::sstables_per_compaction` 是**预留字段**（`kv.hpp:34-38` 注释自认「当前实现不读取」）；归并 heap 已支持任意路数（`kv.cpp:1756-1800`），但选择器固定取相邻 2 段（`kv.cpp:1721-1742`） | 按 `sstables_per_compaction` 选连续 N 段窗口（同「大小最接近」准则），N=2 时行为逐字节不变；补 1 个 N=3/4 数据正确性用例 | **做** |
| 2 | KV 后端插拔 | 无 `KVBackend`/注册表；切换后端要改 106 处调用面 | 抽 `KVBackend` + `KV` 门面，LevelDB 适配同接口；`KV::Open` 保留兼容 | 不做（公共头 + 全量回归，L；见 §4） |
| 3 | ORM 方言 | 0 处抽象（`db.cpp:1172`/`orm.cpp:1205` 全 SQLite SQL） | `Dialect` 接口 + 绑定/建表 SQL 生成器 | 不做（需新依赖 + 跨层重构） |
| 4 | Watch 数据源 | `Watcher::Open(KV*)` 绑定具体类（`watch.hpp:88`） | `ChangeSource` 接口 + KV 适配器 | 不做（P2，收益低于 #1） |
| 5 | 批大小上限 | `WriteBatch` 无 `max_batch_bytes` | `Options::max_batch_bytes`（默认 0=不限） | 不做（默认限制会改变恢复期重放行为） |

## 4. 不做清单（附理由）

- **#2 `KVBackend`**：这是 t1 判定的最高 ROI 架构债，但需要新虚接口 + 公共头变动 + LevelDB/Queue/Watch
  三处适配 + 全量 ctest；本轮 60 分钟预算内无法做到「实现 + 变异 + 2 库五维」，硬做只会得到假证据。
- **#3 ORM 方言**：storage 的 SQLite 层（db/orm）与 LSM 引擎共用 `GO2CPP_WITH_SQLITE`，引入 PostgreSQL
  需要 CI 依赖与网络（WSL 无 sudo），属环境不可行。
- **B+tree**：格式层重写（SSTable/迭代器/恢复），且 `storage-industry.md §4-1` 已论证无收益。
- **多级 compaction / 并发 compaction / 时间窗组提交**：单线程嵌入式场景收益 < 复杂度；组提交时间窗会
  直接抬高 `sync_writes` 的 p99，默认 0 已是正确取舍。
- **1e7/1e8 规模**：单轮 1e7 需数分钟；本轮按 1e6×5 轮 + L3 10 万固定种子取证。
