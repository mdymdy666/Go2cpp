# storage · 二次滚动（九阶段 ③，口径纠偏 7 项）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `6a8cfec`（阶段②后），分支 `feat/isolated`。
> 方法：对 `three-piece-why-rest24-2026-11-29.md` 的 storage 行（`1🟡4❌5🟡6❌7❌10❌11🟡14🟡15🟡`）
> 与任务书四项「优先架构」逐条回代码复核；不复用旧报告数字（旧报告 HEAD `71b8286`，2026-11-17）。

## 1. 七项纠偏

| # | 旧/待派表述 | 实际（本轮读代码 + 命令核对） | 处置 |
|---|---|---|---|
| 1 | 「storage 缺 SSTable 布隆过滤器，优先开发」 | **已完整落地**：`Options::bloom_bits_per_key=10`（`kv.hpp:45`）；构建 `sstable.cpp:295-329`（k=bits×0.69=6）；查询 `sstable.cpp:566-593`；读路径**先过滤后二分**（`kv.cpp:1458`）；负命中计数 `Stats::bloom_negatives`（`kv.hpp:170`） | 不重复开发；改为「Bloom 有效性」证据：1e6 无命中点查的 `bloom_negatives`/延迟（⑮ 五维中的 miss 维度） |
| 2 | 「WAL 组提交需开发」 | **kv 轮已完成**（commit `2f0e17a`）：`KV::Impl::GroupSync`（`kv.cpp:1334-1410`）leader 快照 + 一次 `fdatasync`，`wal_sync_coalesced` 可观测（`kv.hpp:160`） | 不重复；storage 报告引用 kv 轮证据并复跑数字 |
| 3 | 「B+tree 节点批量写」 | **不适用**：本模块是 LSM（开放寻址 hash memtable + 块索引 SSTable），无 B+tree；`storage-industry.md §4-1` 已论证硬加要重写格式/迭代器/恢复 | 换真实架构缺口：**`sstables_per_compaction` N 路落地**（见 §2） |
| 4 | 「memtable 无锁读需开发（替代组提交）」 | **已实现**：槽位 `state` 原子发布（constructing→occupied），读者 `acquire` 重试、写入者持写锁（`memtable.hpp:15-23,96-116`） | 不重复；本轮只做并发正确性回归（kv_concurrent_test） |
| 5 | 「`KV::Open` 切换成本 106 处」 | 当前 HEAD 文本引用 **123 处**：`src/include` 2、`examples` 3、`tests` 118（`grep -rn "KV::Open(" src include tests examples bench \| wc -l`）；其中绝大多数是测试内真实构造调用，不是注释 | 结论不变（非插拔，切换要改调用面）；数字更新为 123，且「API 门面抽离」仍是最高 ROI 债（#2，不做理由见 gap §4） |
| 6 | 「storage 只有单库，⑮ 无法补」 | 仓库已有第二/第三实现：`ldb::DB`（LevelDB，`leveldb_kv.hpp:259`）与 `bench/storage/sqlite_kv_bench.cpp`；本机 SQLite **3.45.1**（`pkg-config --modversion sqlite3`）可用 | 本轮补「自研 vs SQLite」5 维（Put/Get/8 线程 Get/sync Put/空间放大），比值 ≤1.1× 或给物理下限 |
| 7 | 「⑥ perf 只能记环境限制」 | `perf_event_paranoid=2` 确实不可用，但 **valgrind 已安装**（`command -v valgrind` → `/usr/bin/valgrind`） | 用 `valgrind --tool=cachegrind` 跑 1e5 点查取 Ir/D1/LL，补 ⑥（不再是纯 E 类） |

## 2. 本轮开发项（唯一）：`sstables_per_compaction` N 路落地

- 现状：字段自认「预留，当前实现不读取」（`kv.hpp:34-38`）；`MaybeCompactLocked` 固定选相邻 2 段
  （`kv.cpp:1721-1742`），但归并堆/多迭代器已支持任意路数（`kv.cpp:1756-1800`）。
- 方案：`width = clamp(sstables_per_compaction, 2, total)`，在**连续 width 段窗口**中按
  「最大/最小 size 比值最小」选窗口；`width==2` 时与原算法逐字节一致（同一窗口集合、同一 ratio）。
- 输出段继承 `inputs[0]->logical_seq()`（窗口最老位置）；`drop_tombstones` 仍要求「一次合并全部段」。
- 验收：新增 `TestCompactionNWay`（N=4，3 版本 × 5000 key，compaction 后全量读回 + 重开读回）；
  变异：把 width 强制回 2 → 用例的 `compactions`/段数断言红。

## 3. 对任务书「1 项 1 commit」的落地映射

1. `feat(storage): honor sstables_per_compaction with N-way window selection`
   —— `src/storage/kv.cpp` + `include/go2cpp/storage/kv.hpp`（仅注释）+ `tests/storage/kv_test.cpp`。
2. 三件套①证据（objdump/cachegrind/L1–L6/2 库五维）→ `docs/reports/t3/module/storage.md` 一次提交。
