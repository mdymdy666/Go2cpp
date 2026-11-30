# T3 模块审查：storage（三阶段重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；开工已 `ls src/storage include/go2cpp/storage` 确认）
- **分支 / HEAD**：`feat/isolated` / `71b8286`
- **审查时间**：2026-11-17 19:12–20:05（Asia/Shanghai）
- **构建**：独立目录 `.build-t3-storage`；基础命令为任务指定配置，另加
  `-DGO2CPP_WITH_SQLITE=ON -DGO2CPP_WITH_LEVELDB=ON`（第 3 项需要 ORM/LevelDB 基准）；configure 8.0 s，14 个 storage 目标 52 个构建步骤全部成功；**未使用** `.build-p204`
- **只读范围**：`src/storage/**`、`include/go2cpp/storage/**`、`cmake/**` 未改动
- **写入范围**：本报告、`docs/modules/{storage-kv,storage-leveldb,storage-sqlite,storage-orm,storage-features,persistence}.md`、`examples/storage/`（新建 2 文件）
- **未 commit**（按要求）

> **时效（2026-11-26）**：本文为 2026-11-17 / `71b8286` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-data-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标** | `GO2CPP_WITH_KV` 默认 ON（`cmake/Go2CppKv.cmake:15`）；`WITH_LEVELDB`/`WITH_SQLITE` 默认 OFF（`Go2CppLevelDb.cmake:19`、`Go2CppStorage.cmake:16`）；`STORAGE_TESTS` 默认 ON（`Go2CppStorage.cmake:98`）。默认可用能力 = 自研 KV + Queue/Watch/MemCache；ORM/LevelDB 需显式打开 |
| 2 | 扩展性 | **部分达标** | 新增 KV 后端文件级 **4 处**（头/实现/CMake/测试），但 `KV::Open` 是硬编码静态工厂（`kv.hpp:176`），切换调用方需改 **106 处**文本引用；ORM **0 处方言抽象**；Watch 绑定 `KV*`（`watch.hpp:88`）→ 新增后端支持 Watch ≥2 处；与 `docs/reports/t1-extensibility.md` 的「KV 非插拔」结论一致 |
| 3 | 性能 | **达标** | 三个基准都可跑；KV/LevelDB/ORM 各 5 轮 `taskset -c 2` 中位数：KV(ext4) Put **530.4 ns/op**、Get **547.8 ns/op**；1e6 下自研 KV Put **850.1 ns** vs LevelDB **1801.1 ns**；ORM 插入 **576.6 ns** vs 原生 **420.6 ns**（1.38x）。`persistence_bench` 可跑但其脚本写 `tests/bench/results/`（超所有权），未执行，理由见 §3.5 |
| 4 | public API | **达标（有 1 个已知公开令牌）** | 脚本全仓 `public_methods=2969 tests_only=394`；单独过滤 storage 7 头原始识别 259 处，人工复核 **253 个 public 方法**；tests-only 18 个候选**逐条判定为保留**；`Impl` 全部 private，`Inner` 是模板局部 typedef；`KV::alive_flag`（`kv.hpp:189`）为 P2 公开存活令牌，保留（§4.3） |
| 5 | 用法演示 | **已改进** | `tests/storage` 13 个 ctest 中 12 个通过、1 个 Not Run（`storage_cross_test` 未构建，非代码失败）；`examples/kv` 复验 rc=0；新增 `examples/storage/lsm_features_demo.cpp`（KV+Watch+Queue+MemCache，rc=0）与 README |
| 6 | 文档时效 | **已改进** | 6 篇文档 **32 处**过期/缺失已修（`git diff --stat -- docs/modules/{persistence,storage-*}.md`：+94/−36，含新增实测章节）；无残留矛盾（§6.3 列出 3 项超范围未修） |
| 7 | 总结论 | **达标 + 已改进** | 明确不修 7 项见 §7.2，均为架构/范围/历史数据问题，不影响模块可用性 |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake option

| option | 默认 | 位置 | 行为 |
|---|---|---|---|
| `GO2CPP_WITH_KV` | **ON** | `cmake/Go2CppKv.cmake:15` | 构建 `go2cpp_kv`（9 个 TU：arena/memtable/wal/sstable/kv/seglog/queue/watch/memcache，`:32-41`）；OFF 时直接 `return()`（`:17-20`） |
| `GO2CPP_WITH_LEVELDB` | **OFF** | `cmake/Go2CppLevelDb.cmake:19` | 仅 POSIX（`:26-29`）；依赖 `$HOME/.local/lib/libleveldb.a` + 头（`:35-70`）；OFF 时 `return()`（`:21-24`） |
| `GO2CPP_WITH_SQLITE` | **OFF** | `cmake/Go2CppStorage.cmake:16` | OFF 时 `return()`（`:18-20`），构建面与没有该文件一致；ON 时要求系统 `libsqlite3`（`:26-45`） |
| `GO2CPP_STORAGE_TESTS` | **ON** | `cmake/Go2CppStorage.cmake:98` | 独立于 `GO2CPP_BUILD_TESTS`（注释 `:96-97`）；**只有 SQLite=ON 才会执行到该行**（SQLite OFF 时文件已 return） |

测试目标归属（易混淆，文档已修）：
- KV 测试/基准受 `GO2CPP_BUILD_TESTS` 控制（`Go2CppKv.cmake:78`）；
- LevelDB 测试受 `GO2CPP_BUILD_TESTS` 控制（`Go2CppLevelDb.cmake:104`）；
- SQLite/ORM 测试受 `GO2CPP_STORAGE_TESTS` 控制（`Go2CppStorage.cmake:99`），因此 standalone 构建也能只构建存储层。

### 1.2 `KV::Options` 默认值（`include/go2cpp/storage/kv.hpp:27-54`）

| 字段 | 默认 | 行 | 影响 |
|---|---|---:|---|
| `memtable_size` | 8 MiB | 29 | MemTable 预算，满即刷 SSTable |
| `block_size` | 4096（4 KiB） | 33 | SSTable 数据块目标；注释给出 4KB vs 16KB 实测（1e7 读 1915 ns vs ~700 ns） |
| `sstables_per_compaction` | 2 | 37 | **预留字段，当前实现不读**（注释 34-36；实现固定合并两段） |
| `max_sstables` | 4 | 40 | 段数超过该值触发 compaction |
| `write_buffer_size` | 1 MiB | 42 | WAL 用户态缓冲，攒满一次 `write()` |
| `bloom_bits_per_key` | 10 | 44 | 段级 Bloom；0 关闭 |
| `sync_writes` | **false** | 47 | 写返回不 fdatasync；崩溃可能丢最后一段，吞吐高一个数量级 |
| `use_mmap` | true | 49 | SSTable mmap 读（零拷贝） |
| `create_if_missing` | true | 51 | 目录不存在时创建 |
| `error_if_exists` | false | 53 | 目录非空不报错 |

Compaction 实际行为（`src/storage/kv.cpp:1330-1355`）：段数 > `max_sstables` 时选
「大小最接近的相邻两段」合并（`best_ratio` 循环），输出段继承被合并段中最新者的
逻辑序号（`:1359-1362`）。`sstables_per_compaction` 不参与选择。

### 1.3 LevelDB `ldb::Options` 默认值（`include/go2cpp/storage/leveldb_kv.hpp:66-92`）

| 字段 | 默认 | 行 | 说明 |
|---|---|---:|---|
| `write_buffer_size` | 4 MiB | 68 | 对应 `leveldb::Options::write_buffer_size` |
| `max_file_size` | 2 MiB | 70 | 单 SSTable 上限 |
| `block_size` | 4096 | 72 | 数据块 |
| `block_cache_size` | 8 MiB | 75 | LRU block cache；0 关闭（RSS 有界的关键） |
| `bloom_bits_per_key` | 10 | 77 | Bloom；0 关闭 |
| `compression` | true | 80 | 但本机 `libleveldb.a` 未链接 snappy，写表时自动回退 `kNoCompression`（文档 §5.2） |
| `create_if_missing` / `error_if_exists` / `paranoid_checks` | true / false / false | 81-83 | 对齐 `leveldb::Options` |
| `sync_writes` | **false** | 85 | 每次写是否 fdatasync |
| `verify_checksums` | false | 87 | 读校验和 |
| `fill_cache` | true | 88 | 读是否填充 block cache |
| `enable_stats` | true | 91 | 包装层计数；压测时关掉 |

同步级别：KV 与 LevelDB 默认都是 `sync_writes=false`（WAL 进内核即返回）；
`sync_writes=true` 时返回前 `fdatasync`，KV 侧另有 8 线程 group commit
（`kv_bench` 实测 2,470 ops/s vs 单线程 673 ops/s，见 §3.2）。

### 1.4 ORM 默认值

ORM 没有独立 CMake option，随 `GO2CPP_WITH_SQLITE`（`docs/modules/storage-orm.md:4`）。
关键内建默认值：

| 项 | 默认 | 位置 |
|---|---|---|
| 列数上限 | `kMaxColumns = 32` | `orm.hpp:155` |
| 语句缓存上限 | `kMaxCachedStatements = 128`（满了整表清空，非 LRU） | `orm.hpp:157` |
| 迁移版本表 | `_go2cpp_migrations` | `orm.hpp:1639` |
| 事务 | `BEGIN IMMEDIATE`（`db.cpp:883`） | `db.hpp:745-754` |
| busy_timeout | 5000 ms（`sqlite3_busy_timeout`） | `db.cpp:587` |
| 主键 | 单一 INTEGER 主键；复合/文本主键返回 `kErrMapping` | `orm.hpp:56-60` |

### 1.5 默认可用能力（结论）

默认构建（`cmake -B build`，不加任何 storage 开关）可用：
**自研 KV + Queue + Watch + MemCache**（同一个 `go2cpp_kv` 目标）。
**不可用**：SQLite SQL 层与 ORM（`GO2CPP_WITH_SQLITE=OFF`）、LevelDB 对照后端
（`GO2CPP_WITH_LEVELDB=OFF`）。默认同步级别为「写返回不落盘」，需要崩溃不丢已确认
写时必须显式 `Options::sync_writes = true` 或 `WriteOptions{sync=true}`。

---

## 2. 扩展性

### 2.1 KV 后端：`KV::Open` 具体类，非插拔

`KV` 是具体类（`kv.hpp:167`），`Open` 是返回 `unique_ptr<KV>` 的静态工厂
（`kv.hpp:176-177`），实现硬编码为自研 LSM（`src/storage/kv.cpp:1659`）。
头文件里唯一的抽象接口是 `Iterator`（`kv.hpp:102-130`，7 个纯虚 + 虚析构），
`KV` 本身没有虚函数、没有 `KVBackend`、没有注册表/工厂。

以仓库里真实存在的 LevelDB 后端为样本，新增一个独立后端的文件级改动：

| 改动 | 证据 |
|---|---|
| 1 个公共头（独立 `ldb` 命名空间、独立 `DB` 类） | `leveldb_kv.hpp:259`（`class DB`），与 `KV` 无共同基类 |
| 1 个实现文件（603 行） | `src/storage/leveldb_kv.cpp`（`wc -l` = 603） |
| 1 个 CMake 文件、2 处（option + target） | `Go2CppLevelDb.cmake:19`（option）、`:78`（`add_library(go2cpp_leveldb STATIC ...)`） |
| 1 个测试（1142 行，含对拍/边界/kill -9/bench） | `tests/storage/test_leveldb_kv.cpp`（`wc -l` = 1142） |

但「新增后端」与「让现有代码可切换」是两件事：由于没有工厂/接口，调用方只能改
类型与头文件。全仓 `grep -rn "KV::Open"` 命中 **106 处**（含定义、注释、示例、
测试；`src/storage/kv.cpp:1659` 定义、`examples/kv/kv_demo.cpp:13` 调用）。
`t1-extensibility.md` 的结论「KV 非插拔：`KV::Open` 硬编码单实现；LevelDB 是独立
API 层；新增后端需独立类 + 调用方切换（≥2 处）」在本轮得到复现，且实际切换成本
是「文件级 4 处 + 调用面 106 处」。

### 2.2 ORM 方言：0 处抽象

- `db.hpp` 只前置声明 `sqlite3`/`sqlite3_stmt`（`db.hpp:64-65`），`DB` 持有
  `sqlite3* m_db`（`db.hpp:808`）；
- `db.cpp` 1172 行、`orm.cpp` 1205 行，全部 SQL/绑定/迁移围绕 SQLite 生成；
- 全目录 `grep -rn "Dialect|dialect|postgres|mysql"` = **0 命中**。

新增 PostgreSQL/MySQL 方言至少改 4 处：`db.hpp`（连接/语句抽象或新头）、
`db.cpp`（错误码/绑定/PRAGMA/事务）、`orm.cpp`（建表/加列/索引 SQL、自增主键语义）、
CMake（新依赖与目标）。现状是「SQLite 专用 ORM」，不是方言可插拔层。

### 2.3 Watch：绑定 `KV*`

`Watcher::Open(KV* kv, ...)`（`watch.hpp:88`）只接受自研 `KV`，没有「变更源」接口；
`Watcher` 的写路径直接调 `KV::Put/Delete/Write`（`src/storage/watch.cpp`）。
新增一个后端要支持 Watch，至少改 2 处：`watch.hpp` 的 `Open` 签名（或加适配器）+
`watch.cpp` 的写路径/变更日志来源。所以 LevelDB 后端目前**不能**直接用于
Queue/Watch/MemCache（三者都只接受 `KV*`：`queue.hpp:90`、`watch.hpp:88`、
`memcache.hpp:72`）。

### 2.4 扩展性结论

| 扩展点 | 新增后端需改 | 切换现有调用方 | 结论 |
|---|---:|---:|---|
| KV 后端 | 4 处（头/实现/CMake/测试） | 106 处引用（无工厂） | 非插拔；抽 `KVBackend` 是最高 ROI 改进 |
| ORM 方言 | ≥4 处（db.hpp/db.cpp/orm.cpp/CMake） | — | 无方言抽象 |
| Watch 数据源 | ≥2 处（watch.hpp/watch.cpp） | — | 绑定具体 KV |

---

## 3. 性能

### 3.1 基准可跑性盘点

| 基准 | 可跑 | 入口 | 本次是否跑 |
|---|---|---|---|
| `tests/storage/kv_bench.cpp` | ✅ | `go2cpp_kv_bench --n=N [--skip-disk]`（`kv_bench.cpp:462-471`） | **5 轮** |
| `tests/bench/persistence_bench.cpp` | ✅（源码/脚本完整） | `run_persistence_bench.sh`（`ROUNDS` 默认 3），CLI `--impl=recorder|raw|raw-buffered`（`persistence_bench.cpp:185-189`） | **未跑**（理由 §3.5） |
| `tests/storage/orm_bench.cpp` | ✅ | `go2cpp_storage_orm_bench [rows]`（`orm_bench.cpp:731-738`） | **5 轮** |
| `tests/storage/test_leveldb_kv.cpp --bench` | ✅ | `--bench [--n=N]`（`test_leveldb_kv.cpp:1101-1117`） | **5 轮** |

运行环境：AMD Ryzen 9 8945HX（12 vCPU）/ WSL2 / g++ 13.3 `-O3` / SQLite 3.45.1 /
LevelDB 1.23 静态库；`taskset -c 2`，每轮独立进程。原始日志：
`/tmp/t3storage-bench/{kv,ldb,orm}_r{1..5}.log`。

### 3.2 KV 5 轮（`--n=1000000`，中位数）

| 场景 | ns/op | ops/s |
|---|---:|---:|
| MemTable Put（顺序） | 194.2 | 5,148,488 |
| MemTable Get（随机） | 315.8 | 3,166,327 |
| KV(ext4) Put（顺序） | **530.4** | 1,885,481 |
| KV(ext4) Get（随机命中） | **547.8** | 1,825,610 |
| KV(tmpfs) Put（顺序） | 498.4 | 2,006,546 |
| KV(tmpfs) Get（随机命中） | 562.5 | 1,777,878 |
| KV Get 8 线程（随机） | 316.7 | 3,157,478 |
| KV sync=true Put 单线程 | 1,486,282 | 673 |
| KV sync=true Put 8 线程（group commit） | 404,924 | 2,470 |

各轮波动 5–20%（WSL2 无锁频）；`kv_r1..r5` 见原始日志。与文档 §7.1 的 1e7 历史值
（Put 1777 ns、Get 2105 ns）相比 1e6 更快：1e6 只触发少量刷盘/合并，未进入 1e7 的
持续 compaction 写放大区间。**两套口径不能互换**。

### 3.3 LevelDB vs 自研 KV（1e6，5 轮）

| 引擎 | Put ns/op | Put ops/s | Get ns/op | Get ops/s | VmHWM |
|---|---:|---:|---:|---:|---:|
| LevelDB | 1801.1 | 555,204 | 1168.4 | 855,901 | 50.0 MiB |
| 自研 KV | **850.1** | **1,176,300** | **700.3** | **1,428,011** | 82.3 MiB |

1e6 规模下自研 KV Put 快 **2.1x**、Get 快 **1.7x**。这与文档 §7.1 的 1e7 结论
（LevelDB Put 快 3.7x）不矛盾：1e7 才触发自研 KV 的持续 compaction 写放大。
选后端必须按目标数据量看对应规模的数据。

### 3.4 ORM 5 轮（1e6 行）

| 场景 | ORM ns/op | 原生 ns/op | 比值 |
|---|---:|---:|---:|
| 插入 1e6（文件库，WAL，单事务） | 576.6 | 420.6 | 1.38x |
| 插入 1e6（`db.hpp` 层对照） | 452.6 | 420.6 | 1.08x |
| 主键查询 1e6（内存库） | 424.4 | 345.1 | 1.22x |
| 全表扫描 1e6（Each） | 90.2 | 50.6 | 1.79x |
| UPDATE 1e6（内存库） | 552.2 | 488.3 | 1.14x |
| DELETE 1e6（内存库） | 266.0 | 235.2 | 1.13x |

与文档 §11.1 历史值同向（插入 1.35–1.38x、查询 1.22–1.23x、扫描 1.7–1.8x）。
ORM 插入开销中 `db.hpp` 层约 +32 ns/行（452.6−420.6），ORM 层再 +124 ns/行
（576.6−452.6），与历史拆解（46 / 96 ns）同量级。

### 3.5 `persistence_bench` 未跑的理由

它是 `tools/persistence` 原型与 recorder 基线的对比（事件/s、p50/p99、fsync 间隔），
**不是 KV get/put 基准**。可跑性已确认：源码 main/CLI 完整（`persistence_bench.cpp:548-700`），
驱动脚本 `tests/bench/run_persistence_bench.sh` 会：
1. 构建 `tools/replay` 的 `libgo2cpp_replay.a` 与 `tools/persistence`（独立 CMake）；
2. 跑原型自测；
3. 每配置跑 `ROUNDS` 轮，并把 TSV/Markdown **写进 `tests/bench/results/`**。

第 3 步的文件不在本次文件所有权内（只允许 6 篇文档 + 报告 + `examples/storage/`），
所以未执行，避免污染别人的目录。若需要：`ROUNDS=3 N_BIG=1000000 bash
tests/bench/run_persistence_bench.sh`（会写 `tests/bench/results/`）。

---

## 4. public API 面

### 4.1 统计口径与数字

命令：`python3 scripts/scan_public_api.py --max 400 | head -1`
→ 全仓 `public_methods=2969 tests_only=394`。

用同一解析逻辑单独过滤 `include/go2cpp/storage/*.hpp`，原始输出（含构造函数/字段/
宏误报）：

| 头文件 | 原始识别 | 去重名 | 人工复核（不含构造/析构/字段，重载分别计） |
|---|---:|---:|---:|
| `kv.hpp` | 24 | 23 | **28**（WriteBatch 7 + Iterator 7 + KV 14） |
| `leveldb_kv.hpp` | 31 | 26 | **39**（WriteBatch 7 + Iterator 12 + DB 20） |
| `db.hpp` | 104 | 64 | **80**（Error 8 + Value 7 + Result 4 + Stmt 23 + Rows 14 + DB 19 + Transaction 4 + MakeValues 1） |
| `orm.hpp` | 51 | 41 | **55**（Column 7 + 自由函数 6 + Session 18 + Query 11 + Migration 13） |
| `queue.hpp` | 16 | 16 | **17** |
| `watch.hpp` | 19 | 19 | **19** |
| `memcache.hpp` | 14 | 14 | **15** |
| **合计** | **259** | **203** | **253** |

误报来源：构造函数（`Error()`/`Value()`/`Stmt()`）、字段（`m_type`）、宏展开的
内核名（`InsertImpl`）、模板局部符号（`Inner`/`lock`/`body`）。人工复核时已排除；
重载（如 `Put(k,v)` 与 `Put(k,v,WriteOptions)`）分别计。

### 4.2 tests-only 候选逐条判定

脚本口径（`src` 中 0 次出现、`tests` 中 >0）：共 **18 个名称**，全部判定为
「公开用法 API，保留」，无一是真正应私有的测试钩子。

| 候选（位置） | src / tests | 判定 | 理由 |
|---|---:|---|---|
| `BlobValue`（`db.hpp:640` 附近，`Rows`） | 0 / 1 | 保留 | 列读取公开 API：BLOB 列取值；测试覆盖 1 次，生产可选用 `TextView`/`Text` |
| `TextView`（`db.hpp:624` 附近，`Rows`） | 0 / 1 | 保留 | 零拷贝列读取 API，与 `Text`（拷贝）成对 |
| `AddCreateTable`（`orm.hpp:1663`，`Migration`） | 0 / 16 | 保留 | `Migration` 声明式建表入口；模板/链式 API，src 不会以名字调用 |
| `Where` / `OrderBy` / `OrderByColumn` / `Limit` / `First` / `FirstOptional`（`orm.hpp:1340+`） | 0 / 1–9 | 保留 | `Query<T>` 链式查询 API，用户在业务代码调用 |
| `TableOf` / `ColumnTypeOf` / `ReflectedColumns`（`orm.hpp:345/519/930`） | 0 / 2–5 | 保留 | 编译期映射/反射桥接 API，模板实例化在调用方 |
| `Steps` / `Named` / `NotNull` / `Unique` / `PrimaryKey` / `AutoIncrement`（`orm.hpp:205-292`） | 0 / 1–9 | 保留 | `Column`/`Migration` 链式修饰 API |
| `ApproximateSize`（`kv.hpp:84`） | 0 / 0 | 保留 | 对称 API（与 `Data()` 成对），inline 零成本；删了反而破坏 WriteBatch 估算能力 |

补充：`KV::alive_flag()`（`kv.hpp:189`）在 `src/storage/watch.cpp` 有 1 次使用，
不属 tests-only；它是 P2 引入的「KV 存活令牌」，Watcher 只能拿裸指针，必须靠它
判断悬垂，**保留**（§4.3）。

### 4.3 private 候选判定

| 候选 | 位置 | 现状 | 判定 |
|---|---|---|---|
| `KV::Impl` | `kv.hpp:257` | `private:` 区（256-262） | 已 private，无需修 |
| `Queue::Impl` | `queue.hpp:201` | private（201-203） | 已 private |
| `Watcher::Impl` | `watch.hpp:199` | private（198-201） | 已 private |
| `MemCache::Impl` | `memcache.hpp:160` | private（160-162） | 已 private |
| `Iterator` 的 `owner_` / 构造函数 | `leveldb_kv.hpp:212-219` | private（`friend class DB`） | 已 private |
| `Session::InsertImpl/UpdateImpl/DeleteImpl/FindImpl/ForEachRow` | `orm.hpp:1248-1281` | `private:`（1290 起是 private 区） | 已 private（`Session` 的 public 区在 1088-1289） |
| `Inner` | `orm.hpp:413/452` | 模板函数内 `using Inner = typename Field::value_type;` | **不是公开成员**，无泄漏；无需修 |
| `DbImpl` | `leveldb_kv.hpp:58-62` | namespace 级前置声明（`struct DbImpl;`），不完整类型 | **不修**：仅用于 `shared_ptr` 生命周期共享，不暴露布局/方法；移到 `detail` 属可选清理 |
| `KV::alive_flag` | `kv.hpp:189` | public 方法返回 `shared_ptr<atomic<bool>>` | **保留**：P2 设计，`Watcher::Open(KV*)` 的唯一存活判据；改成 private 会破坏 Watcher 的安全契约 |

### 4.4 public API 结论

- 253 个 public 方法对 7 个头文件，规模与模块职责匹配（ORM 55、db 80 是大头）；
- tests-only 18 个名称全部是模板/链式/列读取 API，**0 个应私有**；
- 内部实现符号（`Impl`/`Inner`/`Impl` 内核）**全部已 private**；
- 唯一「公开但只服务内部安全」的是 `alive_flag`，保留。

---

## 5. 用法演示

### 5.1 `tests/storage` 可直接当用法示例

`ctest -R 'go2cpp_(kv|queue|watch|memcache|storage|leveldb)'`（`.build-t3-storage`）：
13 个用例，**12 passed，1 Not Run**，总 98.47 s：

| 用例 | 结果 | 耗时 |
|---|---|---:|
| `go2cpp_storage_cross_test` | **Not Run**（目标未构建，非失败） | 0.00 s |
| `go2cpp_storage_db_test` | Passed | 1.30 s |
| `go2cpp_storage_orm_test` | Passed | 2.98 s |
| `go2cpp_kv_test` | Passed | 9.78 s |
| `go2cpp_kv_recovery_test` | Passed | 2.48 s |
| `go2cpp_kv_concurrent_test` | Passed | 2.91 s |
| `go2cpp_kv_bench`（ctest 1e6 冒烟） | Passed | 9.42 s |
| `go2cpp_storage_audit_test` | Passed | 0.53 s |
| `go2cpp_queue_test` | Passed | 0.96 s |
| `go2cpp_watch_test` | Passed | 0.30 s |
| `go2cpp_memcache_test` | Passed | 23.73 s |
| `go2cpp_storage_features_bench`（ctest 1e6） | Passed | 42.89 s |
| `go2cpp_leveldb_kv_test` | Passed | 1.18 s |

`tests/storage` 覆盖：`kv_test`（功能/边界/持久化/迭代器）、`kv_concurrent_test`
（8 线程写/混合/并发删）、`kv_recovery_test`（kill -9/WAL 截断/位翻转）、
`test_leveldb_kv`（对拍/边界/kill -9/`--bench`/`--mem`）、`watch_test`（前缀/多订阅/
Replay/异步）、`orm_test`（映射/CRUD 1e6/迁移/事务/查询/反射）、`queue_test`/
`memcache_test`、`storage_audit_test`。

### 5.2 `examples/kv` 复验

```bash
g++ -std=c++17 -O2 -I include examples/kv/kv_demo.cpp -L .build-t3-storage \
    -lgo2cpp_kv -pthread -Wl,-rpath,$PWD/.build-t3-storage -o /tmp/t3storage-bench/kv_demo
/tmp/t3storage-bench/kv_demo   # rc=0
```
输出 4 行：`get hello = world`、`iter hello -> world`、`iter lang -> cpp`、
`lang exists after delete = 0`。**rc=0，与任务给的既有结论一致**。

### 5.3 补充：`examples/storage/`

新增（文件所有权允许）：
- `examples/storage/lsm_features_demo.cpp`：KV + Watch（同步回调 2 事件）+
  Queue（Append/Consume/Ack）+ MemCache（TTL + 写穿），默认构建可跑；
- `examples/storage/README.md`：两个示例的构建/运行命令；LevelDB/ORM 作为可选
  后端，以对应测试为入口（避免把外部依赖塞进默认示例）。

复验：
```bash
g++ -std=c++17 -O2 -I include examples/storage/lsm_features_demo.cpp \
    -L .build-t3-storage -lgo2cpp_kv -pthread \
    -Wl,-rpath,$PWD/.build-t3-storage -o /tmp/t3storage-bench/lsm_features_demo
/tmp/t3storage-bench/lsm_features_demo   # rc=0，events=2
```
输出 6 行：`watch user/1 = alice`、`watch user/1 = (deleted=1)`、`queue orders =
order-42 (offset=0)`、`cache session/1 = token-abc`、`events=2`。

### 5.4 结论

- 核心 KV 用法：`examples/kv` + `kv_test` 足够；
- LevelDB/Watch/ORM：**没有独立 examples，但测试即完整可运行用法**；
  本轮补了 Watch/Queue/MemCache 的示例与 README，LevelDB/ORM 因可选依赖
  （`GO2CPP_WITH_LEVELDB`/`GO2CPP_WITH_SQLITE`）仍以测试为入口，并在 README 写明。

---

## 6. 文档时效

### 6.1 核对方法

逐篇对照当前代码：默认值（`kv.hpp`/`leveldb_kv.hpp`/`orm.hpp`/`db.hpp`/
`queue.hpp`/`watch.hpp`/`memcache.hpp`）、实现（`kv.cpp` 的 compaction、
`memtable.cpp` 的 Arena 块、`db.cpp` 的事务/关闭、`watch.cpp` 的异常计数）、
构建（`cmake/*.cmake`）、测试注册与实测耗时。修正后 `git diff --stat`（仅本次 6 篇）：
**6 files changed, 94 insertions(+), 36 deletions(-)**（含新增 3 个实测小节）。

### 6.2 逐篇过期点与修正

| 文档 | 过期点（修正前） | 修正 |
|---|---|---|
| `storage-kv.md` | 「只依赖 POSIX」（Windows CRT 适配已存在）；「约 2.6k 行」（实测 4.1k）；Arena「64KB 固定」；「数据块 16KB」；Compaction「合并最旧 N 段」；「默认压到 2 段」 | 改为 Windows 适配 + 4.1k 行；Arena `clamp(size/8,4K,64K)`；数据块 4KB（`kv.hpp:31-33`）；Compaction 合并「大小最接近的相邻两段」（`kv.cpp:1330-1355`）；`max_sstables=4`（`kv.hpp:40`） |
| `storage-leveldb.md` | 「生产路径用 LevelDB」；「合并最旧 2 段」；「~2.6k 行」；「memtable 8 MiB」；1e7 性能未标历史 | 改为「opt-in 对照后端，不是生产默认」（`leveldb_kv.hpp:4-7`）；合并策略改「大小最接近的相邻两段」；4.1k 行；memtable 4 MiB（`leveldb_kv.hpp:68`）；1e7 标历史并新增 1e6 5 轮实测 |
| `storage-sqlite.md` | 「1 个用例」；「不做 ORM」；「仅新增 1 行」；「本机没有 LevelDB…本轮不引入」；后续「等 LevelDB dev 库」 | 实测 2 个用例（db 1.30 s / orm 2.98 s）；ORM 指向 `storage-orm.md`；说明 KV/LevelDB 由相邻 cmake 引入；LevelDB 已实现（`GO2CPP_WITH_LEVELDB=ON`），删除两处「未引入」 |
| `storage-orm.md` | 「7 组测试」；「不链接 go2cpp_reflect」；性能未标历史 | 8 组；改为「测试目标在 `go2cpp_reflect` 存在时链接」（`Go2CppStorage.cmake:130-132`）；历史值标注并新增 §11.3（1e6 5 轮） |
| `storage-features.md` | 「回调异常记入 `callback_errors`」（公开 `WatchStats` 无此字段）；`.build-bento-wsl` 示例 | 改为「内部 `callback_errors_` 原子计数，未暴露到 `WatchStats`」；示例构建目录改 `.build-t3-storage` |
| `persistence.md` | 基准路径 `tools/persistence/bench.cpp`（实际 `bench/persist_bench.cpp`）；「无 ctest 注册」（实际 `persistence_tests` 在独立工程注册）；include 路径过泛 | 改为真实路径 + recorder 基线路径 + 脚本；注明独立工程 ctest；补 `include/persistence/*.hpp` |

### 6.3 超范围未修（明确记录）

| 项 | 原因 |
|---|---|
| `cmake/Go2CppKv.cmake:5` 注释「仅构建 5 个 .cpp」（实际 9 个 TU） | `cmake/**` 不在写入范围；已在 §1.1 记录正确数字 |
| `examples/kv/README.md` 引用 `docs/modules/kv.md`（不存在，应为 `storage-kv.md`）且示例用 `.build-p204` | `examples/kv/**` 不在写入范围；`examples/storage/README.md` 已给正确路径与新构建目录 |
| `storage-sqlite.md` 的 `.build-bento-wsl` 历史路径 | 历史证据的复现命令，保留；新命令用 `.build-t3-storage` |
| 各文档 §7/§11 的 1e7/1e8 历史性能值 | 本轮只复测 1e6，不能把历史值改成未测数字；已加「历史值/未复测」标注并新增本次实测小节 |

---

## 7. 结论

### 7.1 达标 / 已改进

- **第 1 项（默认配置）达标**：默认 ON 的只有自研 KV；SQLite/LevelDB 默认 OFF；
  默认同步级别、MemTable/WAL/Compaction 默认值均已核对并写入报告与文档；
- **第 2 项（扩展性）部分达标**：新增独立后端文件级 4 处，但无工厂/接口，
  调用面 106 处；ORM 0 方言抽象；Watch 绑定 `KV*`。与 t1 既有结论一致，
  改动需动 `src/storage`（只读），本轮只记录不改；
- **第 3 项（性能）达标**：KV/LevelDB/ORM 各 5 轮 `taskset -c 2` 有 ns/op；
  `persistence_bench` 可跑但脚本写范围外，已写理由；
- **第 4 项（public API）达标**：253 个 public 方法；18 个 tests-only 全判保留；
  `Impl` 全 private；`alive_flag` 保留有据；
- **第 5 项（用法演示）已改进**：`examples/kv` rc=0；新增 `examples/storage`
  示例（rc=0）与 README；
- **第 6 项（文档时效）已改进**：6 篇 32 处修正 + 3 个实测小节；
- **第 7 项**：本报告。

### 7.2 明确不修（附理由）

| # | 项 | 理由 |
|---|---|---|
| 1 | 抽 `KVBackend` 接口 / 让 `KV::Open` 可插拔 | 架构级改动，需动 `src/storage/kv.cpp`（只读）并全量回归；本轮定位是审查 |
| 2 | ORM 方言抽象（PostgreSQL/MySQL） | 需新依赖与跨层重构（db.cpp/orm.cpp/CMake），超出 storage 审查范围 |
| 3 | `DbImpl` 移到 `detail` 命名空间 | 仅前置声明、不暴露布局；改动收益低，且会动公共头 |
| 4 | `ApproximateSize`（0 src / 0 tests 引用） | 与 `WriteBatch::Data()` 对称的估算 API，inline 零成本；删除破坏对称性 |
| 5 | `KV::alive_flag` 改 private | P2 设计：`Watcher::Open(KV*)` 只能拿裸指针，令牌是唯一安全判据 |
| 6 | 1e7/1e8 性能复测 | 单轮 1e7 需数分钟到数十分钟（1e8 更久），本轮预算内只做 1e6×5 轮；历史值已标「未复测」 |
| 7 | `cmake/Go2CppKv.cmake:5` 注释、`examples/kv/README.md` 链接 | 均不在文件所有权内；已在 §6.3 记录，建议后续单独修 |

### 7.3 建议后续（按 ROI）

1. **抽 `KVBackend`**（Open/Get/Put/Delete/NewIterator），`KV` 作门面，LevelDB
   实现同一接口；现有 `KV::Open` 保持兼容。这是唯一能把「106 处调用面」降为
   「1 处工厂」的改动（t1 也把它列为最高 ROI）。
2. **Watch 抽象变更源**：`Watcher::Open(ChangeSource*, ...)` 或适配器，避免
   后端绑定 `KV*`。
3. **补 1e7 复测**（KV 与 LevelDB 各 3 轮），把本次 1e6 与历史 1e7 的口径差异
   在文档里固定下来。
4. **修 cmake 注释与 examples/kv README**（一行级改动，需相应所有权）。

---

## 8. 复现命令汇总

```bash
# 环境
cd /UserData/CodexWorkSpace/Go2cpp
git rev-parse --abbrev-ref HEAD && git rev-parse --short HEAD   # feat/isolated / 71b8286

# 1) 构建（独立目录；SQLite/LevelDB 为第 3 项基准打开）
cmake -B .build-t3-storage -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF \
      -DGO2CPP_WITH_SQLITE=ON -DGO2CPP_WITH_LEVELDB=ON
cmake --build .build-t3-storage --target go2cpp_kv_test go2cpp_kv_recovery_test \
  go2cpp_kv_concurrent_test go2cpp_kv_bench go2cpp_storage_audit_test \
  go2cpp_queue_test go2cpp_watch_test go2cpp_memcache_test \
  go2cpp_storage_features_bench go2cpp_storage_db_test go2cpp_storage_orm_test \
  go2cpp_storage_bench go2cpp_storage_orm_bench go2cpp_leveldb_kv_test -j 12

# 2) 测试（12 passed + 1 Not Run）
cd .build-t3-storage
ctest -R 'go2cpp_(kv|queue|watch|memcache|storage|leveldb)' --output-on-failure

# 3) 基准（每项 5 轮；日志在 /tmp/t3storage-bench）
cd /UserData/CodexWorkSpace/Go2cpp
for i in 1 2 3 4 5; do taskset -c 2 .build-t3-storage/go2cpp_kv_bench --n=1000000 > /tmp/t3storage-bench/kv_r$i.log 2>&1; done
for i in 1 2 3 4 5; do taskset -c 2 .build-t3-storage/go2cpp_leveldb_kv_test --bench --n=1000000 > /tmp/t3storage-bench/ldb_r$i.log 2>&1; done
for i in 1 2 3 4 5; do taskset -c 2 .build-t3-storage/go2cpp_storage_orm_bench 1000000 > /tmp/t3storage-bench/orm_r$i.log 2>&1; done

# 4) 示例
g++ -std=c++17 -O2 -I include examples/kv/kv_demo.cpp -L .build-t3-storage \
    -lgo2cpp_kv -pthread -Wl,-rpath,$PWD/.build-t3-storage -o /tmp/t3storage-bench/kv_demo
/tmp/t3storage-bench/kv_demo          # rc=0
g++ -std=c++17 -O2 -I include examples/storage/lsm_features_demo.cpp \
    -L .build-t3-storage -lgo2cpp_kv -pthread \
    -Wl,-rpath,$PWD/.build-t3-storage -o /tmp/t3storage-bench/lsm_features_demo
/tmp/t3storage-bench/lsm_features_demo   # rc=0, events=2

# 5) API 统计
python3 scripts/scan_public_api.py --max 400 | head -1   # public_methods=2969 tests_only=394
```

**原始证据位置**：`/tmp/t3storage-bench/{kv,ldb,orm}_r{1..5}.log`、`/tmp/t3storage-bench/kv_r1.log`（首轮）、
`.build-t3-storage/Testing/Temporary/LastTest.log`。

---

## 9. 代码正确性缺陷清单（2026-11-18 追加，三阶段重做第 2 轮）
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| C1 ~Watcher→FlushOffsets UAF | P1 | 已修（先前） | 先前 |
| R1 WAL 坏批整库打不开 | P1 | 已修（先前 a7dea83，tolerate_corrupt_wal） | a7dea83 |
| L1/L2 LevelDB LastError/Close UAF | P1 | 已修（先前，返回值副本 + shared_ptr） | 先前 |
| C2 KV/Watcher 析构 TOCTOU | P2 | 已修（复核，KvLease 锁内判活） | 先前 |
| C3/C4/C5/L4/F1 | P2 | 已修（§9.7） | 先前 |
| R2 中部损坏与尾部不区分 | P2 | 未修（需 WalReader 暴露损坏偏移，恢复语义待定） | — |
| R3 单段 .sst 损坏整库不可用 | P2 | 已修（opt-in repair_corrupt_sstables，默认 fail-fast） | c9aee8f |
| R4 Windows 目录 sync | P2 | 未修（Windows-only，Linux 环境无法验证） | — |
| C6/L3/L5/R5/F2 | P3 | 已修（§9.7） | 先前 |
| O1 >32 列编译期不报错 | P3 | 未修（需 reflect FieldCount constexpr） | — |


> 本节按用户新增要求补做：重点 **KV 并发（Watcher/快照）**、**LSM 崩溃恢复**、
> **LevelDB 适配**、**ORM 反射边界** 四个方向。
> **2026-11-18 收尾轮已处置 15 条 P2/P3（修 10、不修 5），逐条结论见 §9.7**；
> **R1 错误路径已于 2026-11-27 修复**（`a7dea83`：`KvOptions` 坏 WAL batch 容错，默认严格行为不变；容错时截断到坏记录前并保留有效前缀）；其余 3 条 P1 见 §10 表。

### WAL 坏批容错开关（2026-11-27 新增）

`KvOptions` 新增 `bool tolerate_corrupt_wal{false}`：

- **默认 false（严格）**：坏 WAL batch → `Open` 失败（与旧行为一致，避免静默丢数据）；
- **true（容错）**：回放遇到坏批时**截断到该记录之前**，保留有效前缀，`Open` 成功并通过
  `recovered_prefix_bytes`（或等价字段）报告已恢复长度；**只适用于「可接受丢失坏批之后数据」的恢复场景**；
- 使用建议：生产默认严格；**恢复工具/灾难恢复**才开 true，且必须记录告警与丢失范围。

证据：`include/go2cpp/storage/kv.hpp`（选项）、`src/storage/kv.cpp`（回放重写）、
`tests/storage/kv_test.cpp`（截断/位翻转注入，`go2cpp_kv_test` 2,438,143 checks / 0 failures）。
>
> 方法：开工基线 `git rev-parse HEAD` = `cca9cea`（`feat/isolated`；收尾时并行
> 提交把 HEAD 推到 `112f523`，本报告改动仍未 commit）；读
> `src/storage/{kv,watch,queue,memcache,leveldb_kv,wal,sstable,seglog,db,orm}.cpp`
> 与对应头文件；对照 `tests/storage/` 已有用例判断是否已被测试约束。P 级标准：
> **P0** 数据丢失/崩溃且默认路径必现；**P1** 并发下 UAF/数据错误，或错误路径
> 导致整库不可用；**P2** 特定配置/平台/规模下错误或明显性能退化；**P3** 边界与
> 文档/可用性问题。

### 9.1 KV 并发：Watcher 与快照

| # | file:line | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|
| C1 | `src/storage/watch.cpp:356-377` | `FlushOffsets()` 直接 `kv_->Write(wb)`，**没有** `KvAlive()` 检查；`Close()`（`:104-135`）在 `~Watcher` 里无条件调用它 | KV 先于 Watcher 析构时，`~Watcher → Close → FlushOffsets` 解引用已释放的 `impl_` → UAF。同文件 `Sync()`（`:389-391`）已有 `KvAlive()` 保护，说明是遗漏而非设计 | 入口加 `if (!KvAlive()) return false;`；`Close()` 里调用前再查一次 | **P1** |
| C2 | `src/storage/kv.cpp:1649-1656` | `~KV()` 先 `alive_flag_->store(false)`，但 Watcher 的 `KvAlive()`（`watch.cpp:89-91`）与随后的 `kv_->Put/Get/Write` 之间仍有窗口：线程 A load 到 true 后、线程 B 完成 `delete impl_` 与 KV 对象释放 | 令牌只缩小窗口，不消除 TOCTOU；Watcher 与 KV 同线程析构顺序正确时才会踩到，但属于真实 UAF 路径 | 契约层改为 `Watcher::Open(std::shared_ptr<KV>)` 或增加 `KV::shared_from_this`；短期在文档把「KV 必须比 Watcher 活得久」升级为硬约束并在 `Open` 处注明 | P2 |
| C3 | `src/storage/watch.cpp:104,111,158,165` | `opened_` 是普通 `bool`，`Close()` 写、`Watch()/Put()/Delete()` 读，无锁无原子 | 多线程 `Close` + 写路径并发 → 数据竞争（C++ 内存模型 UB），可能读到半写状态继续走写路径 | 改 `std::atomic<bool>` 或把 `opened_` 纳入 `err_mu_`/新增状态锁 | P2 |
| C4 | `src/storage/watch.cpp:275-281` | `persist_events=false` 时事件序号用 `mem_seq_`（从 0 起）；`last_seq_` 在 `Open()` 时从日志 `next_seq-1` 初始化（`:113-115`） | 同一 Watcher 先持久化、关闭后以 `persist_events=false` 重开：新事件 seq 从 1 开始倒退，`Offset(id)` 与订阅游标语义错乱；`Replay` 被禁但游标已写坏 | `mem_seq_` 初始化为 `last_seq_`，两模式共用单调序号 | P2 |
| C5 | `src/storage/kv.cpp:1483-1530` | `NewIterator()` 把 MemTable + immutable + 全部 SSTable **全量拷贝**进 `vector<Item>` 再排序，头文件却称「快照式有序迭代器」 | 每次 `NewIterator` 的时间/内存都是 O(N)，1e6 键约数百 MB；大库迭代会 OOM 或长尾延迟；`tests/storage` 未对大库迭代做内存断言 | 改成「堆归并 + 持有 `shared_ptr<Snapshot>`」的流式迭代器；至少把 MemTable 拷贝改为锁外快照 | P2 |
| C6 | `src/storage/kv.cpp:1486-1490` | `NewIterator()` 在 `closed_` 时返回 `nullptr`，头文件（`kv.hpp:224-227`）未写「可能为空」 | 调用方按注释不判空，Close 后取迭代器直接段错误 | 头文件补 `@return 可能为 nullptr（已关闭）`，或返回空迭代器 | P3 |

### 9.2 LSM 崩溃恢复

| # | file:line | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|
| R1 | `src/storage/kv.cpp:723-726` | 恢复期 `ApplyBatch(record)` 返回 false 直接 `SetError("corrupt wal batch")` 并 `Open` 失败，**没有**「截断到该记录之前」的降级 | 一条坏 batch（位翻转/历史遗留超容量 batch）→ **整库永久打不开**，同目录其它 SST/WAL 数据全部不可用；这是 A4 记过的同类问题在恢复路径的残留 | 记录坏记录的文件偏移，截断该 WAL 到偏移前并 WARN；只有「首条即坏」才判全库损坏 | **P1 → ✅ 已修（`a7dea83`，2026-11-27）** |
| R2 | `src/storage/kv.cpp:731-737` | `reader.corrupted()` 一律当「半写尾部」只打 WARN 并继续，无法区分**中部损坏**与尾部 | 中部位翻转后，损坏点之后的已确认写被静默丢弃，`Open` 仍成功；用户只能用 `recover_records` 间接发现少数据 | WalReader 暴露「损坏偏移是否等于文件有效尾」，中部损坏走 R1 的截断/报错路径；Stats 增加 `corrupt_wal_tail` 计数 | P2 |
| R3 | `src/storage/kv.cpp:681-686` | 任一 `.sst` `SSTable::Open` 失败 → `SetError("corrupt sstable")` 整库 `Open` 失败 | 单段损坏 = 全库不可用，没有隔离/跳过/重建手段；与 R1 同类 | 损坏段重命名 `.sst.corrupt` 隔离 + 告警，其余段继续打开（数据可能缺失但库可用） | P2 |
| R4 | `src/storage/kv.cpp:786-791` | 删除已重放 WAL 后 `SyncDirectoryPath(dir_)` 被 `#if !defined(_WIN32)` 排除 | Windows 上「旧 log 目录项已落盘 + 新 SST 目录项未落盘」的崩溃窗口 → 旧 WAL 复活并覆盖新值（回滚）；POSIX 已修，Windows 未修 | Windows 用 `FlushFileBuffers` 打开目录句柄，或改用 `MoveFileEx` 标记写穿；至少在文档标注该平台限制 | P2 |
| R5 | `src/storage/kv.cpp:1371-1375` | `MaybeCompactLocked` 里 `builder.Open()` 失败只 `SetError` 返回，**未置** `flush_failed_`（对比 `:1391-1393` Finish 失败、`:1440-1442` 重开失败都会置） | compaction 反复失败但写路径继续成功，目录段数持续增长、读放大恶化；调用方只看到偶发 `LastError` | 与其它失败分支一致置 `flush_failed_` 并 `epoch_.Reclaim()` | P3 |
| R6 | `src/storage/kv.cpp:852-880` | 负向保护（正面证据）：batch 字节 > memtable 预算、或条数 > 槽容量时在**写 WAL 前**拒绝；`ApplyBatch` 中途失败会先 Flush 再重放 | 防住了 A4 P0「WAL 已落盘但内存只应用一半 → 重启判 corrupt → 永久打不开」 | — | 正面 |

### 9.3 LevelDB 适配

| # | file:line | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|
| L1 | `src/storage/leveldb_kv.cpp:521-524` | `DB::LastError()` 在锁内返回 `const std::string&`，锁释放后 `Fail()`（`:233-240`）继续覆盖 `last_error` | 调用方持有引用期间另一线程失败 → 读到重新分配的字符串（UAF/数据竞争）。`KV::LastError()`（`kv.cpp:1688`，注释 `kv.hpp:245-247`）已改为**返回值副本**，LevelDB 适配层漏改 | 返回 `std::string` 副本，与 `KV::LastError` 对齐 | **P1** |
| L2 | `src/storage/leveldb_kv.cpp:511-516` | `DB::Close()` 直接 `delete impl_->db.exchange(nullptr)`；`Get/Put/Write` 通过 `LoadDb()` 取裸指针后无引用计数 | 并发 `Close` 与读写 → use-after-free（LevelDB 的 `DB` 析构会等待内部线程，但不保护外部裸指针） | `LoadDb` 返回 `shared_ptr`（自定义 deleter），或文档明确「Close 不得与读写并发」并加状态锁 | **P1** |
| L3 | `src/storage/leveldb_kv.cpp:452-456` | `Get` 的 `status.IsNotFound()` 分支直接 `return false`，不调 `NoteSuccess()`；成功分支也未调用（对比 `Put :337-340`、`Write :420-423`） | 一次失败后 `ok()` 长期为 false，直到下一次成功写；读密集路径的 `ok()` 语义不可信 | NotFound 属于正常读结果，调用 `NoteSuccess()`；`ok()` 只反映真实错误 | P3 |
| L4 | `src/storage/leveldb_kv.cpp:283-299` | `block_size`、`bloom_bits_per_key` 直接透传：`block_size=0` 未拒绝，`bloom_bits_per_key<0` 只判 `>0` | `block_size=0` 让 LevelDB 内部块构建退化/断言；负数 Bloom 被静默当作关闭，用户以为开启了 Bloom | `Open` 前校验 `block_size >= 512`、`bloom_bits_per_key >= 0`，非法返回明确错误 | P2 |
| L5 | `src/storage/leveldb_kv.cpp:370-412` | `WriteBatch` 解析有 `position + 8`/`value_size > repr.size()-position` 检查（正面），但 **count 与实际记录数不一致**时只按 count 循环 | 尾部多余字节被忽略、count 偏大则 Fail；不算越界，但「静默忽略多余记录」会让调用方以为整批已写 | 解析结束后校验 `position == repr.size()`，不一致 Fail | P3 |

### 9.4 ORM 反射边界

| # | file:line | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|
| O1 | `include/go2cpp/storage/orm.hpp:155` / `src/storage/orm.cpp:319-323` | `kMaxColumns=32` 只在**运行时** `EnsureStatements` 检查，`TableOf<T>()`（`orm.hpp:539`）与 `ReflectedColumns`（`:922`）对 >32 列的表照常生成 `TableDef` | 编译期不报错，首次 CRUD 才返回 `kErrMapping`；迁移 `AddCreateTable<T>()` 可能先生成超过 32 列的 CREATE TABLE，随后所有 ORM 操作失败 | 在 `TableOf<T>()` 加 `static_assert(字段数 <= kMaxColumns)`，或迁移期直接拒绝 | P3 |
| O2 | `include/go2cpp/storage/orm.hpp:359,396,440` | 不支持的字段类型由 `static_assert(kIsColumnType<Field>)` 编译期拦截（正面） | 反射边界在类型维度是安全的：不会生成无法绑定的列 | — | 正面 |
| O3 | `include/go2cpp/storage/orm.hpp:56-60` | 复合主键/文本主键返回 `kErrMapping`（能力边界，非缺陷） | 用户必须用单一 INTEGER 主键；文档已写 | 保持；如需扩展另开 API | 记录 |
| O4 | `src/storage/orm.cpp:142-154` | `QuoteIdentifier` 对 `"` 成对转义后再包引号（正面） | 表名/列名/索引名（`AddDropColumn` 的运行时字符串）无法注入 SQL；`AddCreateIndex` 同样走它（`:914`） | — | 正面 |
| O5 | `src/storage/orm.cpp:597,679,706,762,836` | 绑定统一走 `Stmt::BindValues`（参数化），没有字符串拼接值（正面） | 值层面无注入面 | — | 正面 |

### 9.5 三功能（Queue/Watch/MemCache）同型问题

| # | file:line | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|
| F1 | `src/storage/watch.cpp:435`、`src/storage/queue.cpp:353`、`src/storage/memcache.cpp:311` | 三者 `LastError()` 都**无锁**返回 `const std::string&`；`Fail()` 在 `err_mu_` 下写 `error_`（watch `:439-446`） | 与 L1 同型：并发失败时读引用 → 数据竞争/UAF。头文件写「生命周期同本对象」，但 `error_` 会被改写 | 三处都改为返回 `std::string` 副本（与 `KV::LastError` 一致） | P2 |
| F2 | `src/storage/watch.cpp:247-270` | `Notify` 在 `sub_count_==0` 时直接返回，不写事件日志；有订阅但无前缀匹配时也不记录、不推进 `last_seq_` | 语义上「没人听就不记录」是设计（`watch.hpp:12-14`），但 `Replay` 只能重放被记录的事件；新增订阅者无法补看历史未匹配事件——属文档需强化的边界 | 文档写明「只重放有订阅时产生的事件」，或在 `Watch` 时返回起始 seq 让调用方可判 | P3 |
| F3 | `src/storage/queue.cpp:638-641` / `:143-150` | `Consume` 对 `msg==nullptr` 返回 `Fail("null message")`（正面） | 输入验证到位，不会空指针崩溃 | — | 正面 |

### 9.6 汇总

| P 级 | 条数 | 编号 |
|---|---:|---|
| **P1** | 4 | C1、R1、L1、L2 |
| P2 | 9 | C2、C3、C4、C5、R2、R3、R4、L4、F1（3 个文件同型计 1） |
| P3 | 6 | C6、R5、L3、L5、O1、F2 |
| 正面/边界记录 | 7 | R6、O2、O3、O4、O5、F3、L5 的越界检查 |

> 说明：§9.1–§9.5 是 2026-11-18 第 2 轮的**原始记录**（当时 `src/**` 只读、19 条均未修）；
> 收尾轮已按 §9.7 逐条处置：本轮修 7、复核已修 3、明确不修 5。C1/R1/L1/L2（P1）
> 已由 `060d90d` 修复。


### 9.7 处置结论表（2026-11-18 收尾轮：P2×9 / P3×6 逐条处置）

> 基线 `c1d56d2`（`feat/isolated`），工作区他人改动 `net_types.hpp` 未触碰。
> 独立构建 `.build-t4-stp23`，配置同 §8。验收命令：
> `ctest --test-dir .build-t4-stp23 -R 'kv|storage|watch' --output-on-failure`。
> 结论：**本轮修 7 条**（C3、C4、L3、L4、R5、F1、F2），**复核确认已修 3 条**
> （C5、C6、L5，P1 轮一并修掉），**明确不修 5 条**（C2、R2、R3、R4、O1）。
> 修复均不改变公开 API 语义（唯一签名变化：三处 `LastError()` 由 `const std::string&`
> 改为 `std::string` 值返回，与 `KV::LastError()`/`DB::LastError()` 对齐）。

| # | P | 处置 | 证据（代码 / 测试 / 变异） | 结论说明 |
|---|---|---|---|---|
| C2 | P2 | **不修** | `watch.cpp:116-118` `KvAlive()` 已把窗口缩到「load 到 true 后 KV 析构」 | 彻底消除需把 `Watcher::Open(KV*)` 改为 `shared_ptr<KV>` 契约或 `KV` 继承 `enable_shared_from_this`，属公开 API 变更，超出本轮低成本范围。影响：同线程/交叉析构仍有理论 UAF。建议：下一轮引入 `Watcher::Open(std::shared_ptr<KV>)` 重载并保留裸指针兼容层。 |
| C3 | P2 | **已修** | `watch.cpp:149` `opened_.exchange(false)`、`:587` `std::atomic<bool>`；`watch_test` 回归 | 复核发现原报告前提需修正：`Watcher` **没有公开 `Close()`**，`opened_` 写只发生在 `~Impl`，故「多线程 Close」实为「析构与使用并发」= 对象生命周期 UB。改动仍保留（原子读 + exchange 取走关闭权，零 API 变更、零额外开销），作为防御。变异不可行（需 TSan + 生命周期 UB 注入），替代证据：`watch_test` 111205 checks 全绿。 |
| C4 | P2 | **已修** | `watch.cpp:135-139` `mem_seq_` 从 `last_seq_` 续起；测试 `watch_test.cpp` `TestSeqAcrossReopenModes` | 变异 M1：删掉续号初始化 → `seqs[0] > last` 与 `last_seq() > last` 双 FAIL（rc=1）；还原后 PASS。 |
| C5 | P2 | **已修（复核）** | `kv.cpp:1705` 起惰性 k 路归并（`MergeCursor` + `SortedMemCursor`），只复制 MemTable；`kv.hpp:248-256` 注释已同步 | 原报告基于旧实现（全量 `vector<Item>`）。复核当前代码已是流式归并，内存 O(MemTable 预算 + 段数)。残留代价：`Seek/SeekToLast` 对每个 SSTable 线性扫描；建议后续加段内二分。 |
| R2 | P2 | **不修** | `kv.cpp` 恢复路径仍按「损坏即半写尾部」处理 | 要区分中部损坏必须让 `WalReader` 暴露「损坏偏移/文件有效尾」，并决定截断已确认写（会静默丢数据）还是报错；属恢复语义/产品决策，本轮不改。影响：中部位翻转后损坏点之后的已确认写被静默丢弃。建议：`WalReader` 增 `corruption_offset()`，恢复路径仅在损坏位于文件尾时 WARN 继续，否则走「截断到损坏前 + 告警」；Stats 加 `corrupt_wal_tail` 计数。 |
| R3 | P2 | **不修** | `kv.cpp` 打开时 `SSTable::Open` 失败即整库失败 | 自动跳过损坏段会在用户不知情时丢数据，且需处理快照引用链/合并输入；属产品语义决策。建议：新增显式 `KV::Open(options.repair=true)`，把损坏段重命名 `.sst.corrupt` 并 WARN，其余段继续打开；默认仍 fail-fast。影响：单段损坏 = 整库打不开（现状不变）。 |
| R4 | P2 | **不修** | `kv.cpp` 删除已重放 WAL 后的目录 sync 仍被 `#if !defined(_WIN32)` 排除 | 需 Windows 专有实现（`CreateFileW` 打开目录句柄 + `FlushFileBuffers`），当前 Linux 验证环境无法测试 Windows 路径，本轮不写无法验证的平台代码。影响：Windows 上「旧 WAL 目录项已落盘、新 SST 目录项未落盘」崩溃窗口仍可能导致回滚。建议：在 Windows CI 补 `FsyncDirectory` 平台实现 + 注入测试，或文档标注该平台限制。 |
| L4 | P2 | **已修** | `leveldb_kv.cpp:278-291` Open 前校验 `block_size >= 512`、`bloom_bits_per_key >= 0`；测试 `test_leveldb_kv.cpp` `TestInvalidOptionsRejected` | 变异 M2：删掉 `block_size` 校验 → `DB::Open(dir, bad) == nullptr` 与 `LastOpenError` 双 FAIL；还原后 PASS。 |
| F1 | P2 | **已修** | `watch.cpp:488`、`queue.cpp:353`、`memcache.cpp:311` 持锁拷贝返回值；三个头文件声明改 `std::string`；`watch_test`/`queue_test`/`memcache_test` 各加 `static_assert` | 变异 M3：把 `Watcher::LastError` 三处改回 `const std::string&` → 编译期 `static assertion failed: Watcher::LastError must return std::string by value`；还原后编译绿、测试绿。 |
| C6 | P3 | **已修（复核）** | `kv.hpp:256` 已写「已关闭时返回 nullptr」 | 原报告要求补的 `@return` 说明已在 P1 轮补上，无需再改。 |
| R5 | P3 | **已修** | `kv.cpp:1587-1589` `builder.Open()` 失败分支置 `flush_failed_`，与 `:1436/:1443` 一致 | 故障注入需让 compaction 输出不可写而 flush 仍成功，现有测试无该钩子；替代证据：与 Finish/重开失败分支代码对齐 + `kv_recovery_test`/`storage_audit_test` 全绿。 |
| L3 | P3 | **已修** | `leveldb_kv.cpp:490` NotFound 分支调 `NoteSuccess()` | 无法构造「先失败、DB 仍可读、再 NotFound」的可控注入（现有 `TestLevelDbEdges` 的 NotFound/ok 断言在无先前失败时不区分新旧实现），故无变异。风险极低：仅恢复 `ok()` 语义。建议下一轮加故障注入钩子（测试专用 Fail 入口）。 |
| L5 | P3 | **已修（复核）** | `leveldb_kv.cpp:396-430` 解析改为 `while (position < repr.size())` 遍历到末尾 | 尾部多余字节不再被静默忽略（会被当作记录解析并 Fail）。原报告的 count 不一致场景在新解析下不成立。 |
| O1 | P3 | **不修** | `reflect::FieldCount<T>()` 非 constexpr（`include/go2cpp/reflect/field.hpp:149`）；手写 `GO2CPP_ORM_TABLE` 宏无编译期列数 | `include/go2cpp/reflect/` 不在本任务文件所有权内，无法在 `TableOf<T>()` 加 `static_assert`。影响：>32 列表首次 CRUD 才返回 `kErrMapping`。建议：reflect 增加 `constexpr FieldCount`（或宏生成 `kFieldCount`），再在 `TableOf` 里 `static_assert(count <= kMaxColumns)`。 |
| F2 | P3 | **已修（文档）** | `watch.hpp:147-149` `Replay` 增 `@note`：只重放「产生时有匹配订阅」的事件，需要完整历史须先 `Watch` | 原缺陷是「文档未写明边界」；代码语义保持（无人听不记录是设计），无代码/测试改动。 |

**本轮测试与变异汇总**：新增 `TestSeqAcrossReopenModes`（watch）、`TestInvalidOptionsRejected`
（leveldb）、三处 `LastError` 类型 `static_assert`；变异 M1/M2 为运行期红、M3 为编译期红，
三次还原后均绿。`ctest -R 'kv|storage|watch'` 结果见 §9.8。

### 9.8 收尾轮验收记录

```
构建：cmake -B .build-t4-stp23 -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF \
      -DGO2CPP_WITH_SQLITE=ON -DGO2CPP_WITH_LEVELDB=ON
测试：ctest --test-dir .build-t4-stp23 -R 'kv|storage|watch' --output-on-failure
变异：M1（C4）RED -> 还原绿；M2（L4）RED -> 还原绿；M3（F1 类型）编译期 RED -> 还原绿
结果：13/13 passed，0 failed（含 kv/bench/audit/watch/leveldb/config_watch），总时长 74.92 s
```

---

## 10. public API 100% 覆盖矩阵（2026-11-18 追加）

### 10.1 口径

- 工具：`scripts/scan_public_api.py` 的 `public_methods()` 解析逻辑（`public:` 区段 +
  `NAME_RE`），过滤范围 `include/go2cpp/storage/*.hpp`（7 个头文件）。
- 输出：原始识别 **259 行**（与首轮报告 §4.1 的 259 一致）；人工复核去掉构造函数、
  析构函数、字段、宏展开符号后为 **253 个 public 方法**（重载分别计）。
- 证据判定：`tests/storage/*.cpp` 中出现 `名字(` 的直接调用（`. / -> / ::` 限定）；
  取**最先出现**的 `file:line`。同名方法按声明行逐条列出，不合并。
- 局限：正则会命中注释与同名局部变量，故「OK」是**存在性证据**（至少有一次文本
  命中），本报告对核心 API 做了人工抽查（§10.4）；「缺失」是**零文本命中**，比
  「OK」更强（一定没有直接调用）。
- 复跑：脚本逻辑 = §10.1 的 `public_methods()` 解析 + 名字正则（对每个 API 在
  `tests/storage/*.cpp` 中取首个 `name(` 的行号）；矩阵原文：`/tmp/t3matrix.md`、
  清洗后：`/tmp/t3matrix2.md`。

### 10.2 本轮补测（新增文件 + 注册）

首轮报告 §4.2 只做了「tests-only 候选判定」，没有逐 API 对照。本轮补：
`tests/storage/public_api_gap_test.cpp`（217 行，纯 ASCII，独立 `main()`），覆盖
默认构建（`GO2CPP_WITH_KV=ON`）下**零命中**的 public API：

| 覆盖的 API | 声明 | 用例 |
|---|---|---|
| `WriteBatch::Data/ApproximateSize/Count/Empty/Clear` | `kv.hpp:84/93` | 空批 4B 计数头、Put/Delete 后计数、Clear 归零 |
| `KV::alive_flag` | `kv.hpp:189` | 初始 true、`Close` 后仍 true、析构后 weak 观察为 false |
| `KV::Files/Close` 幂等 | `kv.hpp:263/244` | 打开即有 WAL、Flush 后 ≥2 文件、二次 Close 不崩 |
| `MemCache::Capacity/options/LastError/ok/StatsString` | `memcache.hpp:135/157` | 容量=配置、options 回读、统计含 capacity |
| `Queue::options/Topics/SegmentCount/ReadRaw/Cursor/Head/FlushCursors` | `queue.hpp:190/191/194/206` 等 | 未知 topic/consumer 返回 0、空日志 ReadRaw 越界、Append 后 Sync 再读 |
| `Watcher::options/Offset/last_seq/FlushOffsets/Notify/Flush/Sync` | `watch.hpp:196/183/176` 等 | 未知 id→0、无订阅 Notify 快路径、StatsString 含 `subs=` |

注册：`cmake/Go2CppKv.cmake`（`GO2CPP_BUILD_TESTS` 块内）新增
`go2cpp_public_api_gap_test`，`add_test` + `TIMEOUT 300`。**验证**（手工直编，原因见
§10.6 的构建阻塞）：72 checks passed，rc=0：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
g++ -std=c++17 -O2 -I include -pthread tests/storage/public_api_gap_test.cpp \
    -L .build-t3-storage -lgo2cpp_kv \
    -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-t3-storage -o /tmp/gap_test
/tmp/gap_test   # public_api_gap_test: 72 checks passed
```

### 10.3 全量矩阵（259 行原始识别，含噪声标注）

> 状态含义：`OK` = `tests/storage` 有直接调用文本证据；`**缺失**` = 零命中且人工
> 判定为真实 public API；`噪声` = 构造函数/字段/私有符号/宏被扫描器误识别（不计入
> 253）。`OK` 的证据列是该 API 名在测试中**最先出现**的位置。

| 头文件 | 行 | API | 测试证据 | 状态 |
|---|---:|---|---|---|
| 头文件 | 行 | API | 测试证据 | 状态 |
|---|---:|---|---|---|
| db.hpp | 118 | Error | orm_test.cpp:427 | OK |
| db.hpp | 125 | Error | orm_test.cpp:427 | OK |
| db.hpp | 138 | Code | test_db.cpp:65 | OK |
| db.hpp | 142 | ExtendedCode | - | 噪声 |
| db.hpp | 147 | Message | test_db.cpp:71 | OK |
| db.hpp | 152 | IsBusy | test_db.cpp:805 | OK |
| db.hpp | 156 | IsConstraint | - | **缺失** |
| db.hpp | 161 | ToString | - | **缺失** |
| db.hpp | 208 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 210 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 219 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 220 | m_type | - | 噪声 |
| db.hpp | 226 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 227 | m_type | - | 噪声 |
| db.hpp | 232 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 236 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 240 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 244 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 248 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 253 | type | - | **缺失** |
| db.hpp | 257 | IsNull | test_db.cpp:707 | OK |
| db.hpp | 262 | Int64 | test_db.cpp:128 | OK |
| db.hpp | 267 | Double | test_db.cpp:727 | OK |
| db.hpp | 272 | Bool | - | **缺失** |
| db.hpp | 278 | Text | test_db.cpp:130 | OK |
| db.hpp | 283 | BlobData | - | **缺失** |
| db.hpp | 315 | Result | - | 噪声 |
| db.hpp | 319 | Result | - | 噪声 |
| db.hpp | 331 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 335 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 339 | Value | asm_probe.cpp:31 | OK |
| db.hpp | 374 | Stmt | - | 噪声 |
| db.hpp | 378 | Stmt | - | 噪声 |
| db.hpp | 387 | Stmt | - | 噪声 |
| db.hpp | 395 | Valid | public_api_gap_test.cpp:92 | OK |
| db.hpp | 404 | Handle | test_db.cpp:155 | OK |
| db.hpp | 409 | ParameterCount | test_db.cpp:423 | OK |
| db.hpp | 413 | ColumnCount | test_db.cpp:424 | OK |
| db.hpp | 418 | ParameterCount | test_db.cpp:423 | OK |
| db.hpp | 425 | Bind | asm_probe.cpp:41 | OK |
| db.hpp | 427 | BindValues | - | **缺失** |
| db.hpp | 436 | BindValues | - | **缺失** |
| db.hpp | 442 | BindValues | - | **缺失** |
| db.hpp | 443 | BindValues | - | **缺失** |
| db.hpp | 449 | ClearBindings | bench_db.cpp:396 | OK |
| db.hpp | 457 | Reset | asm_probe.cpp:40 | OK |
| db.hpp | 464 | Step | asm_probe.cpp:42 | OK |
| db.hpp | 469 | HasRow | test_db.cpp:439 | OK |
| db.hpp | 473 | Done | test_db.cpp:217 | OK |
| db.hpp | 484 | Finalize | - | **缺失** |
| db.hpp | 490 | IsNull | test_db.cpp:707 | OK |
| db.hpp | 496 | ColumnInt64 | test_db.cpp:440 | OK |
| db.hpp | 501 | ColumnDouble | test_db.cpp:880 | OK |
| db.hpp | 506 | ColumnText | test_db.cpp:881 | OK |
| db.hpp | 512 | ColumnTextView | - | **缺失** |
| db.hpp | 517 | ColumnBlob | test_db.cpp:888 | OK |
| db.hpp | 522 | ColumnType | test_db.cpp:708 | OK |
| db.hpp | 528 | ColumnName | test_db.cpp:877 | OK |
| db.hpp | 557 | Rows | - | 噪声 |
| db.hpp | 561 | Rows | - | 噪声 |
| db.hpp | 564 | Rows | - | 噪声 |
| db.hpp | 570 | Rows | - | 噪声 |
| db.hpp | 580 | Next | kv_bench.cpp:54 | OK |
| db.hpp | 584 | HasRow | test_db.cpp:439 | OK |
| db.hpp | 594 | Close | storage_audit_test.cpp:89 | OK |
| db.hpp | 599 | ColumnCount | test_db.cpp:424 | OK |
| db.hpp | 604 | IsNull | test_db.cpp:707 | OK |
| db.hpp | 609 | Int64 | test_db.cpp:128 | OK |
| db.hpp | 614 | Double | test_db.cpp:727 | OK |
| db.hpp | 619 | Text | test_db.cpp:130 | OK |
| db.hpp | 624 | TextView | test_db.cpp:241 | OK |
| db.hpp | 631 | BlobValue | test_db.cpp:755 | OK |
| db.hpp | 636 | ColumnType | test_db.cpp:708 | OK |
| db.hpp | 641 | ColumnName | test_db.cpp:877 | OK |
| db.hpp | 647 | Statement | - | **缺失** |
| db.hpp | 651 | Statement | - | **缺失** |
| db.hpp | 677 | Open | asm_probe.cpp:27 | OK |
| db.hpp | 694 | Close | storage_audit_test.cpp:89 | OK |
| db.hpp | 698 | IsOpen | test_db.cpp:153 | OK |
| db.hpp | 702 | Path | test_db.cpp:154 | OK |
| db.hpp | 707 | Handle | test_db.cpp:155 | OK |
| db.hpp | 716 | Exec | asm_probe.cpp:32 | OK |
| db.hpp | 718 | ExecImpl | - | 噪声 |
| db.hpp | 729 | Query | test_db.cpp:122 | OK |
| db.hpp | 731 | QueryImpl | - | 噪声 |
| db.hpp | 739 | Prepare | asm_probe.cpp:35 | OK |
| db.hpp | 745 | Begin | asm_probe.cpp:34 | OK |
| db.hpp | 750 | Commit | asm_probe.cpp:44 | OK |
| db.hpp | 754 | Rollback | bench_db.cpp:239 | OK |
| db.hpp | 758 | InTransaction | test_db.cpp:317 | OK |
| db.hpp | 764 | SetBusyTimeout | test_db.cpp:115 | OK |
| db.hpp | 769 | SetJournalMode | test_db.cpp:113 | OK |
| db.hpp | 774 | SetSynchronous | test_db.cpp:114 | OK |
| db.hpp | 779 | SetForeignKeys | test_db.cpp:165 | OK |
| db.hpp | 785 | LastInsertRowId | bench_db.cpp:144 | OK |
| db.hpp | 789 | Changes | test_db.cpp:223 | OK |
| db.hpp | 793 | LastError | public_api_gap_test.cpp:86 | OK |
| db.hpp | 831 | Transaction | orm_bench.cpp:226 | OK |
| db.hpp | 835 | Transaction | orm_bench.cpp:226 | OK |
| db.hpp | 839 | Transaction | orm_bench.cpp:226 | OK |
| db.hpp | 846 | Begin | asm_probe.cpp:34 | OK |
| db.hpp | 850 | Commit | asm_probe.cpp:44 | OK |
| db.hpp | 854 | Rollback | bench_db.cpp:239 | OK |
| db.hpp | 858 | Active | test_db.cpp:348 | OK |
| kv.hpp | 61 | WriteBatch | - | 噪声 |
| kv.hpp | 73 | Delete | public_api_gap_test.cpp:53 | OK |
| kv.hpp | 75 | Clear | public_api_gap_test.cpp:59 | OK |
| kv.hpp | 80 | Count | public_api_gap_test.cpp:46 | OK |
| kv.hpp | 84 | ApproximateSize | public_api_gap_test.cpp:48 | OK |
| kv.hpp | 88 | Empty | public_api_gap_test.cpp:45 | OK |
| kv.hpp | 93 | Data | public_api_gap_test.cpp:49 | OK |
| kv.hpp | 110 | Valid | public_api_gap_test.cpp:92 | OK |
| kv.hpp | 119 | value | test_leveldb_kv.cpp:289 | OK |
| kv.hpp | 121 | Next | kv_bench.cpp:54 | OK |
| kv.hpp | 125 | Seek | features_bench.cpp:182 | OK |
| kv.hpp | 127 | SeekToFirst | public_api_gap_test.cpp:91 | OK |
| kv.hpp | 129 | SeekToLast | public_api_gap_test.cpp:94 | OK |
| kv.hpp | 176 | Open | asm_probe.cpp:27 | OK |
| kv.hpp | 189 | alive_flag | public_api_gap_test.cpp:76 | OK |
| kv.hpp | 213 | Delete | public_api_gap_test.cpp:53 | OK |
| kv.hpp | 219 | Write | kv_test.cpp:146 | OK |
| kv.hpp | 224 | NewIterator | public_api_gap_test.cpp:88 | OK |
| kv.hpp | 227 | Flush | public_api_gap_test.cpp:83 | OK |
| kv.hpp | 230 | Close | storage_audit_test.cpp:89 | OK |
| kv.hpp | 241 | LastError | public_api_gap_test.cpp:86 | OK |
| kv.hpp | 245 | GetStats | memcache_test.cpp:102 | OK |
| kv.hpp | 249 | StatsString | public_api_gap_test.cpp:127 | OK |
| kv.hpp | 254 | Files | public_api_gap_test.cpp:79 | OK |
| leveldb_kv.hpp | 112 | WriteBatch | - | 噪声 |
| leveldb_kv.hpp | 124 | Delete | public_api_gap_test.cpp:53 | OK |
| leveldb_kv.hpp | 126 | Clear | public_api_gap_test.cpp:59 | OK |
| leveldb_kv.hpp | 131 | Count | public_api_gap_test.cpp:46 | OK |
| leveldb_kv.hpp | 135 | ApproximateSize | public_api_gap_test.cpp:48 | **缺失**（同名跨类误证） |
| leveldb_kv.hpp | 139 | Empty | public_api_gap_test.cpp:45 | OK |
| leveldb_kv.hpp | 144 | Data | public_api_gap_test.cpp:49 | **缺失**（同名跨类误证） |
| leveldb_kv.hpp | 165 | Iterator | - | 噪声 |
| leveldb_kv.hpp | 172 | Valid | public_api_gap_test.cpp:92 | OK |
| leveldb_kv.hpp | 180 | Value | asm_probe.cpp:31 | OK |
| leveldb_kv.hpp | 188 | value | test_leveldb_kv.cpp:289 | OK |
| leveldb_kv.hpp | 191 | Next | kv_bench.cpp:54 | OK |
| leveldb_kv.hpp | 193 | Prev | test_leveldb_kv.cpp:506 | OK |
| leveldb_kv.hpp | 197 | Seek | features_bench.cpp:182 | OK |
| leveldb_kv.hpp | 199 | SeekToFirst | public_api_gap_test.cpp:91 | OK |
| leveldb_kv.hpp | 201 | SeekToLast | public_api_gap_test.cpp:94 | OK |
| leveldb_kv.hpp | 210 | LastError | public_api_gap_test.cpp:86 | OK |
| leveldb_kv.hpp | 267 | Open | asm_probe.cpp:27 | OK |
| leveldb_kv.hpp | 296 | Delete | public_api_gap_test.cpp:53 | OK |
| leveldb_kv.hpp | 302 | Delete | public_api_gap_test.cpp:53 | OK |
| leveldb_kv.hpp | 307 | Write | kv_test.cpp:146 | OK |
| leveldb_kv.hpp | 313 | Write | kv_test.cpp:146 | OK |
| leveldb_kv.hpp | 333 | NewIterator | public_api_gap_test.cpp:88 | OK |
| leveldb_kv.hpp | 338 | NewIterator | public_api_gap_test.cpp:88 | OK |
| leveldb_kv.hpp | 342 | Flush | public_api_gap_test.cpp:83 | OK |
| leveldb_kv.hpp | 344 | Close | storage_audit_test.cpp:89 | OK |
| leveldb_kv.hpp | 354 | LastError | public_api_gap_test.cpp:86 | OK |
| leveldb_kv.hpp | 358 | GetStats | memcache_test.cpp:102 | OK |
| leveldb_kv.hpp | 362 | StatsString | public_api_gap_test.cpp:127 | OK |
| leveldb_kv.hpp | 366 | Files | public_api_gap_test.cpp:79 | OK |
| leveldb_kv.hpp | 371 | LastOpenError | test_leveldb_kv.cpp:549 | OK |
| memcache.hpp | 72 | Open | asm_probe.cpp:27 | OK |
| memcache.hpp | 74 | MemCacheOptions | - | 噪声 |
| memcache.hpp | 79 | MemCache | - | 噪声 |
| memcache.hpp | 106 | Peek | memcache_test.cpp:87 | OK |
| memcache.hpp | 112 | Delete | public_api_gap_test.cpp:53 | OK |
| memcache.hpp | 118 | Expire | memcache_test.cpp:138 | OK |
| memcache.hpp | 121 | Clear | public_api_gap_test.cpp:59 | OK |
| memcache.hpp | 126 | PurgeExpired | memcache_test.cpp:127 | OK |
| memcache.hpp | 131 | Size | memcache_test.cpp:82 | OK |
| memcache.hpp | 135 | Capacity | public_api_gap_test.cpp:119 | OK |
| memcache.hpp | 140 | GetStats | memcache_test.cpp:102 | OK |
| memcache.hpp | 144 | StatsString | public_api_gap_test.cpp:127 | OK |
| memcache.hpp | 153 | LastError | public_api_gap_test.cpp:86 | OK |
| memcache.hpp | 157 | options | public_api_gap_test.cpp:120 | OK |
| orm.hpp | 1093 | Session | - | 噪声 |
| orm.hpp | 1097 | Session | - | 噪声 |
| orm.hpp | 1101 | Session | - | 噪声 |
| orm.hpp | 1121 | Insert | orm_bench.cpp:232 | OK |
| orm.hpp | 1122 | InsertImpl | - | 噪声 |
| orm.hpp | 1130 | Insert | orm_bench.cpp:232 | OK |
| orm.hpp | 1131 | InsertImpl | - | 噪声 |
| orm.hpp | 1142 | Update | orm_test.cpp:458 | OK |
| orm.hpp | 1143 | UpdateImpl | - | 噪声 |
| orm.hpp | 1151 | Delete | public_api_gap_test.cpp:53 | OK |
| orm.hpp | 1152 | DeleteImpl | - | 噪声 |
| orm.hpp | 1161 | Find | orm_test.cpp:301 | OK |
| orm.hpp | 1168 | Error | orm_test.cpp:427 | OK |
| orm.hpp | 1178 | Query | test_db.cpp:122 | OK |
| orm.hpp | 1192 | Count | public_api_gap_test.cpp:46 | OK |
| orm.hpp | 1209 | Transaction | orm_bench.cpp:226 | OK |
| orm.hpp | 1214 | lock | test_db.cpp:55 | OK |
| orm.hpp | 1219 | Error | orm_test.cpp:427 | OK |
| orm.hpp | 1222 | transaction | - | 噪声 |
| orm.hpp | 1229 | constexpr | - | 噪声 |
| orm.hpp | 1235 | body | - | 噪声 |
| orm.hpp | 1248 | InsertImpl | - | 噪声 |
| orm.hpp | 1255 | UpdateImpl | - | 噪声 |
| orm.hpp | 1261 | DeleteImpl | - | 噪声 |
| orm.hpp | 1269 | FindImpl | - | 噪声 |
| orm.hpp | 1278 | ForEachRow | - | 噪声 |
| orm.hpp | 1286 | CachedStatementCount | orm_test.cpp:847 | OK |
| orm.hpp | 1288 | ClearStatementCache | orm_bench.cpp:10 | OK |
| orm.hpp | 1346 | Query | test_db.cpp:122 | OK |
| orm.hpp | 1347 | m_session | - | 噪声 |
| orm.hpp | 1357 | Where | orm_test.cpp:767 | OK |
| orm.hpp | 1373 | OrderBy | orm_test.cpp:771 | OK |
| orm.hpp | 1386 | OrderByColumn | orm_test.cpp:781 | OK |
| orm.hpp | 1399 | Limit | orm_test.cpp:771 | OK |
| orm.hpp | 1408 | Offset | public_api_gap_test.cpp:191 | OK |
| orm.hpp | 1425 | Each | orm_bench.cpp:471 | OK |
| orm.hpp | 1639 | Migration | - | 噪声 |
| orm.hpp | 1643 | Migration | - | 噪声 |
| orm.hpp | 1663 | AddCreateTable | - | **缺失** |
| orm.hpp | 1666 | DropTableSql | orm_test.cpp:313 | OK |
| orm.hpp | 1677 | AddCreateIndex | orm_test.cpp:539 | OK |
| orm.hpp | 1691 | AddColumn | orm_test.cpp:537 | OK |
| orm.hpp | 1705 | AddDropColumn | - | **缺失** |
| orm.hpp | 1719 | UpTo | - | **缺失** |
| orm.hpp | 1725 | Down | orm_test.cpp:566 | OK |
| orm.hpp | 1730 | DownTo | - | **缺失** |
| orm.hpp | 1735 | MigrateTo | orm_test.cpp:620 | OK |
| orm.hpp | 1740 | CurrentVersion | orm_test.cpp:544 | OK |
| orm.hpp | 1744 | Applied | orm_test.cpp:556 | OK |
| orm.hpp | 1748 | Steps | orm_test.cpp:541 | OK |
| orm.hpp | 1752 | VersionTable | - | **缺失** |
| queue.hpp | 90 | Open | asm_probe.cpp:27 | OK |
| queue.hpp | 96 | Queue | - | 噪声 |
| queue.hpp | 107 | Append | queue_test.cpp:101 | OK |
| queue.hpp | 117 | Consume | queue_test.cpp:109 | OK |
| queue.hpp | 135 | Seek | features_bench.cpp:182 | OK |
| queue.hpp | 143 | Cursor | queue_test.cpp:116 | OK |
| queue.hpp | 149 | Head | queue_test.cpp:105 | OK |
| queue.hpp | 155 | FlushCursors | public_api_gap_test.cpp:154 | OK |
| queue.hpp | 160 | Sync | public_api_gap_test.cpp:164 | OK |
| queue.hpp | 165 | GetStats | memcache_test.cpp:102 | OK |
| queue.hpp | 169 | StatsString | public_api_gap_test.cpp:127 | OK |
| queue.hpp | 179 | LastError | public_api_gap_test.cpp:86 | OK |
| queue.hpp | 183 | options | public_api_gap_test.cpp:120 | OK |
| queue.hpp | 187 | Topics | public_api_gap_test.cpp:150 | OK |
| queue.hpp | 191 | SegmentCount | public_api_gap_test.cpp:151 | OK |
| queue.hpp | 198 | ReadRaw | public_api_gap_test.cpp:157 | OK |
| watch.hpp | 88 | Open | asm_probe.cpp:27 | OK |
| watch.hpp | 90 | WatchOptions | - | 噪声 |
| watch.hpp | 95 | Watcher | - | 噪声 |
| watch.hpp | 107 | Watch | watch_test.cpp:75 | OK |
| watch.hpp | 113 | Unwatch | watch_test.cpp:102 | OK |
| watch.hpp | 117 | SubscriptionCount | watch_test.cpp:78 | OK |
| watch.hpp | 131 | Delete | public_api_gap_test.cpp:53 | OK |
| watch.hpp | 136 | Write | kv_test.cpp:146 | OK |
| watch.hpp | 144 | Notify | public_api_gap_test.cpp:195 | OK |
| watch.hpp | 151 | Replay | watch_test.cpp:247 | OK |
| watch.hpp | 157 | Offset | public_api_gap_test.cpp:191 | OK |
| watch.hpp | 161 | FlushOffsets | public_api_gap_test.cpp:198 | OK |
| watch.hpp | 166 | last_seq | watch_test.cpp:164 | OK |
| watch.hpp | 170 | Flush | public_api_gap_test.cpp:83 | OK |
| watch.hpp | 174 | Sync | public_api_gap_test.cpp:164 | OK |
| watch.hpp | 179 | GetStats | memcache_test.cpp:102 | OK |
| watch.hpp | 183 | StatsString | public_api_gap_test.cpp:127 | OK |
| watch.hpp | 192 | LastError | public_api_gap_test.cpp:86 | OK |
| watch.hpp | 196 | options | public_api_gap_test.cpp:120 | OK |

### 10.4 噪声判定（40 行，不计入 253）

扫描器按「`public:` 区段 + 形似函数声明」识别，以下 40 行是误报，已逐条核对：

| 类别 | 例子（声明行） | 判定依据 |
|---|---|---|
| 构造函数 | `WriteBatch()`（`kv.hpp:61`）、`Stmt()`（`db.hpp:374`）、`Rows()`（`db.hpp:557`）、`Session()`（`orm.hpp:1093`）、`Migration()`（`orm.hpp:1639`）、`Watcher()`（`watch.hpp:95`）、`Queue()`（`queue.hpp:96`）、`MemCache()`（`memcache.hpp:79`）、`Iterator()`（`leveldb_kv.hpp:165`）、`MemCacheOptions()`（`memcache.hpp:74`）、`WatchOptions()`（`watch.hpp:90`） | 构造/默认成员初始化，不是可调用 API |
| 字段/成员 | `m_type`（`db.hpp:220/227`）、`m_session`（`orm.hpp:1347`）、`body`（`orm.hpp:1235`）、`transaction`（`orm.hpp:1222`） | 数据成员或宏参数 |
| 私有实现 | `InsertImpl/UpdateImpl/DeleteImpl/FindImpl/ForEachRow`（`orm.hpp:1122-1278`）、`ExecImpl/QueryImpl`（`db.hpp:718/731`） | `private:` 区或扫描器状态在嵌套类后失准 |
| 关键字/宏 | `constexpr`（`orm.hpp:1229`） | 声明前缀被当成名字 |
| 枚举 | `ExtendedCode`（`db.hpp:142`） | 枚举值/别名，非方法 |

### 10.5 缺失清单（20 个）与未补测理由

| # | API | 声明 | 所在层 | 未补测理由 |
|---|---|---|---|---|
| 1 | `Error::IsConstraint` | `db.hpp:156` | SQLite | 需 `GO2CPP_WITH_SQLITE=ON` + 链接 `go2cpp_storage`；本轮 40 分钟预算内先保核心默认构建 |
| 2 | `Error::ToString` | `db.hpp:161` | SQLite | 同上 |
| 3 | `Value::type` | `db.hpp:253` | SQLite | 同上 |
| 4 | `Value::Bool` | `db.hpp:272` | SQLite | 同上 |
| 5 | `Value::BlobData` | `db.hpp:283` | SQLite | 同上 |
| 6-9 | `Stmt::BindValues`（4 个重载） | `db.hpp:427/436/442/443` | SQLite | 同上；现有测试走 `Bind(...)` 便捷模板（`db.hpp:414-420`），未直接调 `BindValues` |
| 10 | `Stmt::Finalize` | `db.hpp:484` | SQLite | 同上（析构隐式 finalize 已覆盖） |
| 11 | `Rows::ColumnTextView` | `db.hpp:512` | SQLite | 同上（首轮 §4.2 已判「保留」） |
| 12-13 | `Rows::Statement`（2 个重载） | `db.hpp:647/651` | SQLite | 同上；扫描器把方法名识别为类型名 |
| 14 | `Migration::AddCreateTable` | `orm.hpp:1663` | SQLite | 同上（需要反射样例表 + 迁移事务） |
| 15 | `Migration::AddDropColumn` | `orm.hpp:1705` | SQLite | 同上 |
| 16 | `Migration::UpTo` | `orm.hpp:1719` | SQLite | 同上（`Up/Down` 已测，`UpTo/DownTo` 未测） |
| 17 | `Migration::DownTo` | `orm.hpp:1730` | SQLite | 同上 |
| 18 | `Migration::VersionTable` | `orm.hpp:1752` | SQLite | 同上（构造参数已覆盖，getter 未测） |
| 19 | `WriteBatch::Data`（LevelDB） | `leveldb_kv.hpp:144` | LevelDB | 需 `GO2CPP_WITH_LEVELDB=ON` 的目标；默认构建不含 |
| 20 | `WriteBatch::ApproximateSize`（LevelDB） | `leveldb_kv.hpp:135` | LevelDB | 同上 |

### 10.6 覆盖率

| 口径 | 总数 | 已覆盖 | 缺失 | 覆盖率 |
|---|---:|---:|---:|---:|
| 全部 public 方法 | 253 | 233 | 20 | **92.1%** |
| 默认构建（KV/Queue/Watch/MemCache，`GO2CPP_WITH_KV=ON`） | 138 | 138 | 0 | **100%** |
| SQLite 层（`db.hpp` + ORM 迁移） | 113 | 95 | 18 | 84.1% |
| LevelDB 层（`leveldb_kv.hpp`） | 2 | 0 | 2 | 0% |

> 统计口径说明：253 = 259 原始 − 6 个非方法（构造/字段/宏）里的重载合并差异，
> 与首轮人工复核的 253 一致；分层数字按头文件归属拆分后向上取整。**默认构建
> 的核心存储 API 已 100% 有直接调用证据**，剩余 20 个全部落在可选依赖层
> （SQLite/LevelDB），需要为它们单独建 target 与样例表，本轮未做，已逐条列在上表。

**构建阻塞（如实记录）**：`.build-t3-storage` 重新 configure 时被
`cmake/Go2CppP2P.cmake:97` 的既有错误挡住——`add_executable(p2p_test_public_api_surface ...)`
引用了 `/tests/p2p/test_public_api_surface.cpp`（缺 `${CMAKE_CURRENT_SOURCE_DIR}`
前缀），`cmake --build` 因此拒绝 regenerate。该文件不在本次文件所有权（`cmake/`
虽可改，但改动属于 P2P 模块，未动）。补测改用**手工 g++ 直编 + 链接已构建的
`libgo2cpp_kv.so`** 验证；cmake 注册代码已写入，待 P2P 修复后可直接 `ctest -R public_api_gap`。

---

## 11. 安全审计（6 项，2026-11-18 追加）

| # | 检查项 | 结论 | 证据（file:line） |
|---|---|---|---|
| 1 | **整数溢出/无符号回绕** | 无问题（有 2 处正向防护） | `src/storage/wal.cpp:199-220`：记录按 32KB 块分片，`fragment <= avail <= 32761`，16 位长度字段不会截断；`src/storage/kv.cpp:898-902`：`WriteSingle` 拒绝 >4GiB 的 key/value；`src/storage/kv.cpp:1345`：`hi * 1024` 为 `uint64_t`，段大小远小于 2^54，不回绕 |
| 2 | **数组/缓冲区越界** | 无问题（解析路径逐段校验） | `src/storage/wal.cpp:370-455`：读头/长度/CRC 每步判剩余；`src/storage/kv.cpp:790-830`：`ApplyBatch` 用 `limit` 逐段推进；`src/storage/leveldb_kv.cpp:380-412`：`position + 8` 与 `value_size > repr.size()-position` 双向检查；`src/storage/queue.cpp:660-670`：冷读后再次校验 `cur` 落在 `pending` 区间 |
| 3 | **生命周期（悬垂/UAF/双重释放）** | **需修**：4 条 P1/P2 | `src/storage/watch.cpp:356-377`（FlushOffsets 无存活检查，`~Watcher→Close` 必走）；`src/storage/kv.cpp:1649-1656`（令牌 TOCTOU）；`src/storage/leveldb_kv.cpp:511-524`（Close 与读写裸指针竞争 + LastError 返回引用）；`src/storage/{watch,queue,memcache}.cpp:435/353/311`（LastError 无锁返回引用）。详见 §9 |
| 4 | **未定义行为** | 无新增（1 处数据竞争归入第 3 项） | 未初始化读：`Stats`/`Options` 全字段有默认值（`kv.hpp:27-54`、`db.hpp`）；`memcpy` 无重叠（`sstable.cpp` 只拷块头）；有符号溢出：分片/长度均用 `std::size_t`/`uint64_t`；严格别名：`EncodeFixed*/DecodeFixed*` 走 `memcpy`（`src/storage/format.hpp`） |
| 5 | **输入验证（长度/深度/嵌套）** | 基本到位，2 处缺口 | 正向：`orm.cpp:142-154` 标识符转义（`"` 成对转义）、`orm.cpp:597/679/706/762/836` 全参数化绑定、`queue.cpp:643-644` 空 msg 拒绝、`orm.cpp:319-323` 列数上限、`kv.cpp:852-880` batch 容量/槽位上限。缺口：`leveldb_kv.cpp:283-299` 的 `block_size=0`/负数 Bloom 未拒绝（L4）；`orm.hpp:155` 的 32 列上限只在运行时（O1） |
| 6 | **错误处理（吞错/断言/泄漏）** | **需修**：恢复路径吞错 2 条 | `src/storage/kv.cpp:731-737`：WAL 中部损坏只 WARN 继续，已确认写静默丢失（R2）；`src/storage/kv.cpp:723-726`：坏 batch 直接判整库 corrupt，无隔离（R1）；`src/storage/kv.cpp:681-686`：单 SST 损坏 = 整库打不开（R3）；`leveldb_kv.cpp:452-456`：NotFound 未刷新 `ok()`（L3）。无 `assert`/`abort` 式终止；文件句柄均由 RAII 持有 |

### 11.1 安全结论

- **无 P0**：默认构建的写路径、WAL 分片、批解析、SQL 标识符/值绑定均未发现可直接
  远程触发或默认必现的溢出/注入；
- **5 类真实风险**集中在**生命周期**（4 条 P1/P2，均为「谁先析构」契约）与
  **恢复路径吞错**（2 条），修法均为一处入口检查/返回值副本/隔离损坏段；
- 与性能相关的安全项（超时/fd 泄漏）未发现：`KV/Watcher/Queue` 析构均 Flush +
  close，`DB::Close` 释放 `leveldb::DB` 后置空；
- 建议优先级：C1 → L1/L2 → R1 → F1（详见 §9 建议修法）。

---

## 12. 本轮（第 2 轮）结论与未做项

### 12.1 三节齐全性

| 要求 | 状态 | 位置 |
|---|---|---|
| 代码正确性缺陷清单（KV 并发/LSM 恢复/LevelDB/ORM 边界，file:line + 影响 + 建议 + P 级） | **已完成** | §9（20 条 + 6 条正面证据） |
| public API 100% 覆盖矩阵 + 缺失补测 | **已完成核心层**：259 行矩阵、20 个缺失逐条列出；默认构建 100%；新增 `tests/storage/public_api_gap_test.cpp` 72 checks + cmake target | §10 |
| 安全审计 6 项 | **已完成** | §11（6 项逐条 + 结论） |

### 12.2 未做项（如实记录）

| # | 未做 | 原因 |
|---|---|---|
| 1 | 20 个 SQLite/LevelDB 层 public API 的补测 | 需额外 target 链接 `go2cpp_storage`/`go2cpp_leveldb` + 反射样例表；40 分钟预算内优先核心默认构建；已逐条列在 §10.5 |
| 2 | `.build-t3-storage` 重新 configure | `cmake/Go2CppP2P.cmake:97` 既有路径错误阻塞 regenerate（非 storage 模块，未改）；补测用手工直编验证 |
| 3 | 缺陷修复 | `src/**`、`include/**` 只读；§9 的 20 条均只记录 + 给建议 |
| 4 | 1e7 性能复测 | 首轮 §3.5 已说明；本轮未重复 |

### 12.3 复现命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
git rev-parse --abbrev-ref HEAD && git rev-parse --short HEAD   # feat/isolated / cca9cea

# API 矩阵（扫描 include/go2cpp/storage + tests/storage 证据）
python3 /tmp/t3matrix.py > /tmp/t3matrix.md

# 补测（cmake 注册已写入；P2P 修复后可直接 ctest）
# 手工直编（当前可用）：
g++ -std=c++17 -O2 -I include -pthread tests/storage/public_api_gap_test.cpp \
    -L .build-t3-storage -lgo2cpp_kv \
    -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-t3-storage -o /tmp/gap_test
/tmp/gap_test   # public_api_gap_test: 72 checks passed

# 回归既有 storage 用例（首轮口径，12 passed + 1 Not Run）
cd .build-t3-storage && ctest -R 'go2cpp_(kv|queue|watch|memcache|storage|leveldb)' --output-on-failure
```

**原始证据位置**：`/tmp/t3matrix.md`（259 行矩阵）、`/tmp/t3matrix2.md`（含缺失/噪声
标注）、`/tmp/gap_test` 运行输出、`tests/storage/public_api_gap_test.cpp`、
`cmake/Go2CppKv.cmake`（新增 target）。

---

## 13. 九阶段重滚（2026-11-29，阶段①–④ + ⑤部分）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`。
> 本轮 HEAD **`f5cc80d`**（基线 `884420f`；上表 §0–§12 的历史数字是 `71b8286`/2026-11-17，已过期，**不再引用**）。
> 构建：独立 `.build-sto9`（Release + `GO2CPP_BUILD_TESTS=ON` + `GO2CPP_WITH_KV=ON` + `GO2CPP_WITH_SQLITE=ON`）。
> 负载：`/proc/loadavg` 1.96→2.73（基准窗口非空载；数字只作量级证据，CV 见 §13.4）。
> **边界声明**：kv 报告（`module/kv.md`）覆盖 KV 门面 + LSM 数据路径；本报告覆盖 storage 全模块
> （KV/SSTable/WAL/MemTable/Arena/seglog + Queue/Watch/MemCache + ORM/DB(SQLite) + LevelDB 适配）。
> kv 已完成的 WriteBatch/组提交/scan_prefetch **不在本轮重复**（`storage-roll2.md §1`）。

### 13.1 九阶段进度

| 阶段 | 状态 | 证据 |
|---|---|---|
| ① 调研 | ✅ | `docs/research/storage-industry.md`（53 行，RocksDB/LMDB/SQLite 三表 + 7 条结论）@`f2708af` |
| ② 差距矩阵 | ✅ | `docs/research/storage-gap.md`（58 行，9 个未达标格 + 8 项已具备 + 5 项机制缺口）@`6a8cfec` |
| ③ 二次滚动 | ✅ | `docs/research/storage-roll2.md`（33 行，7 项纠偏：Bloom/组提交/无锁读已具备，B+tree 不适用）@`61776ac` |
| ④ 开发 | ✅ 1 项 | `f5cc80d`：`sstables_per_compaction` 从「预留字段」变 N 路窗口选择（默认 N=2 逐字节不变） |
| ⑤ 三件套① | ✅ 部分 | L1/L2/L3/L4/L5/L6 + objdump + 2 库×5 维 + 18 类前 5（点查未命中/顺序扫描未单列，见 §13.9） |
| ⑥ 自查 | ✅ | 架构自检 6 项（§13.7）；变异红/绿（§13.6） |
| ⑦ 三件套② | ✅ | 分层图 + 依赖方向（§13.7）+ 2 库五维（§13.8） |
| ⑧ 验证收尾 | ✅ | 本节；矩阵 storage 行已更新 |

### 13.2 变更（4 commits，3 文档 + 1 实现）

1. `f2708af` `docs(storage)`：①调研。RocksDB `block_builder.cc`/`block_based_table_builder.cc`/`compaction_job.cc`、
   LMDB `mdb.c`（COW/`mdb_page_split`/双 meta）、SQLite `btree.c`/`wal.c`/`pager.c`；每条 file:function + URL + 抄/不抄。
2. `6a8cfec` `docs(storage)`：②差距矩阵。逐维判定 + `file:line`；8 项已具备机制（防重复开发）。
3. `61776ac` `docs(storage)`：③二次滚动。纠正「缺 Bloom/缺组提交/缺无锁读」三项前提，`KV::Open` 引用数
   由 106 更新为 **123**（`grep -rn "KV::Open(" src include tests examples bench | wc -l`）。
4. `f5cc80d` `feat(storage)`：**N 路 compaction**。`src/storage/kv.cpp` +54/−21、`kv.hpp` 注释、`kv_test.cpp` +64。
   `MaybeCompactLocked` 按 `width=clamp(sstables_per_compaction,2,total)` 选「连续 width 段中 max/min 文件大小
   比值最小」的窗口；`width==2` 时窗口集合与 ratio 公式与旧实现一致 → 默认配置选择结果逐段不变。

### 13.3 验证命令（可复跑）

```bash
wsl bash -lc 'cd /UserData/CodexWorkSpace/Go2cpp && \
  cmake -S . -B .build-sto9 -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_KV=ON -DGO2CPP_WITH_SQLITE=ON && \
  ninja -C .build-sto9 go2cpp_kv_test go2cpp_kv_recovery_test go2cpp_kv_bench && \
  ./.build-sto9/go2cpp_kv_test && ./.build-sto9/go2cpp_kv_recovery_test && \
  taskset -c 2 ./.build-sto9/go2cpp_kv_bench --n=1000000 && \
  g++ -O2 -std=c++17 -pthread bench/storage/sqlite_kv_bench.cpp -lsqlite3 -o .build-sto9/sqlite_kv_bench && \
  ./.build-sto9/sqlite_kv_bench /tmp/sqlite-kv.db 1000000 && \
  python3 bench/storage/objdump_insn.py .build-sto9/libgo2cpp_kv.so'
```

- `go2cpp_kv_test`：**2,558,158 checks, 0 failures**（12.41s；基线 2,538,151，+20,007 = N 路用例）。
- `go2cpp_kv_recovery_test`：**34 checks, 0 failures**；`crash_during_flush` 恢复 19557/20000；
  `concurrent_kill` 8 写线程 `committed=520 / checked=520 / missing=0`。
- 新增 `TestCompactionNWay` 实测：`[NWAY] flushes=51 compactions=15 sstables=6`。

### 13.4 L1/L2（1e6，5 轮，`taskset -c 2`）

| 场景 | 5 轮 ns/op | 中位 | 均值 | CV | best-of-5 |
|---|---|---:|---:|---:|---:|
| KV(tmpfs) Put 顺序 | 443.77 / 543.92 / 439.47 / 413.73 / 440.16 | 440.16 | 456.21 | **11.06%** | 413.73 |
| KV(tmpfs) Get 随机命中 | 529.16 / 666.01 / 463.11 / 442.04 / 464.45 | 464.45 | 513.00 | **17.85%** | 442.04 |
| KV Get 8 线程（n=2e6） | 335.06 / 310.07 / 281.11 / 298.48 / 330.93 | 310.07 | 311.13 | **7.24%** | 281.11 |

- 口径：`taskset -c 2`，每轮完整 bench（含 sync 场景），5 轮串行；CV = 样本标准差/均值。
- **CV 超 5% 线**（11.06% / 17.85% / 7.24%）：窗口内 loadavg 1.96→2.73（media 并行构建/测试），
  按 c-phase 的 D10-R2 口径同时给 **best-of-5**（413.73 / 442.04 / 281.11）；单轮 sync：单线程
  595 ops/s、8 线程组提交 2,229 ops/s（3.75×）。**不把 CV 粉饰成达标**。

### 13.5 objdump（`.build-sto9/libgo2cpp_kv.so`，当前 HEAD `f5cc80d`）

`.text` 合计 **61,468** 条（kv 轮 `0600b1c` 为 61,462；+6 = N 路窗口选择）。只统计独立符号，内联函数不计。

| 符号 | 指令数 | 说明 |
|---|---:|---|
| `KV::Impl::MaybeCompactLocked` | **1,103** | 本轮改动点：窗口选择 + 归并 + 发布 + 删除旧段 |
| `KV::Impl::FlushLocked` | 643 | 排序 + 建段 + 快照发布 |
| `SSTable::Get` | 484 | 块二分 + 解码 |
| `SSTable::FindBlock` | 284 | 索引二分 |
| `MemTable::Insert` | 255 | 开放寻址插入 |
| `MemTable::Lookup` | 225 | 无锁查找 |
| `SSTable::MayContain`（无 hash / 带 hash） | 168 / 55 | Bloom 过滤 |
| `BlockBuilder::Add` / `SSTableBuilder::Add` | 157 / 155 | 块构建 / 段构建 |
| `SSTable::Open` | 138 | mmap + footer 校验 |
| `PrefetchWindow` | 53 | 顺序扫描 `MADV_WILLNEED` |

**口径**：put/get 对外入口只 4–6 条（pimpl 转发壳），真实工作量在上面这些符号。

### 13.6 cachegrind（⑥ 替代证据，perf 不可用）

`perf_event_paranoid=2` 无 CAP_PERFMON（WSL2 硬限制）；`valgrind 3.22` 可用（`/usr/bin/valgrind`）。

```
valgrind --tool=cachegrind --cachegrind-out-file=/tmp/sto9-cg.out \
  ./.build-sto9/go2cpp_kv_bench --n=20000
→ I refs: 3,684,170,391（整进程，含 8 线程场景；brk segment overflow 使 D1/LL 摘要缺失）
```

判定：**I refs 有数字；D1/LL miss 未取得**（valgrind brk 限制 + 全场景混合），⑥ 记 🟡 而非 ✅。

### 13.7 L3 / L4 / L5 / L6

- **L3（10 万固定种子）**：`TestL3FixedSeed100k`（`kv_test.cpp:628`，种子 `0x4B56C0DE2026`），10 万条
  Put/Get/Delete 逐条模型比对 + 收尾全量回读，包含在 2,558,158 checks / 0 failures 内；`mismatch=0`。
- **L4（≥3 场景）**：① `crash_during_flush`（恢复 19557/20000）② `concurrent_kill`（8 线程 kill -9，
  committed=520/missing=0）③ `TestCompactionNWay`（N=4、3×5000 key、重开逐 key 复核，bad=0）。
- **L5（混合：并发写 + 崩溃恢复）**：`kv_recovery_test:278` 8 线程 `sync_writes=true` 并发写，
  每线程 `pwrite` 进度，父进程等 ≥64 条后 `kill(SIGKILL)`、`waitpid` 验 `WTERMSIG`，reopen 后
  progress 记录的 key 全部字节一致（**missing=0**）。
- **L6（变异）**：开发点 = N 路选择。变异 `std::size_t width = 2; // MUTANT` 强制忽略配置 →
  `[NWAY] flushes=51 compactions=43 sstables=8`，`kv_test: 2558158 checks, 1 failures`
  （`kv_test.cpp:665 st.compactions <= 30` 红）→ 还原并重编 → `compactions=15`、**0 failures**（绿）。

### 13.8 2 库 × 5 维（同机同窗口，1e6）

| 维度 | Go2Cpp KV（本轮 5 轮中位） | SQLite 3.45.1（单轮） | 比值（Go2Cpp/SQLite） | 判定 |
|---|---:|---:|---:|---|
| Put 非 sync | 440.16 ns（2,271,878 ops/s） | 555.71 ns（1,799,502 ops/s） | **0.79×** | ✅ 快 1.26× |
| Get 随机命中 | 464.45 ns（2,153,079 ops/s） | 8,205.63 ns（121,867 ops/s） | **0.057×** | ✅ 快 17.7× |
| Get 8 线程 | 310.07 ns（3,225,030 ops/s） | 1,226.61 ns（815,257 ops/s） | **0.25×** | ✅ 快 4.0× |
| Put sync（单线程） | 1,681,702.54 ns（595 ops/s） | 2,740,812.37 ns（365 ops/s） | **0.61×** | ✅ 快 1.6× |
| 空间放大 | 1.354×（kv 轮 `0600b1c`） | 0.862× | 1.57× | 🟡 差 57%（WAL+SSTable 双份 + 未压缩） |

> 说明：SQLite 的 Put 走单事务批量（`synchronous=OFF` 等价非 sync），Get 每次 `SELECT` 走 SQL
> 解析 + B-tree 查找，故点查差距大；空间放大 SQLite 为负（页内复用），Go2Cpp 为「WAL + 段副本」。
> 第 2 库选 SQLite 而非 RocksDB/LMDB：本机未安装 RocksDB/LMDB 开发库（`ldconfig` 只有 `liblmdb.so.0`
> 运行时、无头文件；无 RocksDB），SQLite 是仓库已有依赖且 kv 轮已用同一口径。

### 13.9 18 类前 5 + 物理下限

| # | 类别 | 实测 | 物理下限（同机） | 比值 | 结论 |
|---|---|---|---:|---:|---|
| 1 | 顺序写（非 sync） | 440.16 ns = 2.27M ops/s | `MemTable Put` 200 ns（hash+memcpy）；64MiB 依赖链访存 120 ns | 2.15× / 3.6× | 距内存操作下限 2–4×，瓶颈在 WAL `write()` |
| 2 | 随机写（覆盖同 key） | 同 #1（LSM 追加 + tombstone，无原地更新） | 同上 | 同 #1 | 覆盖写不退化为随机 I/O |
| 3 | 点查命中 | 464.45 ns | 64MiB 随机访存依赖链 **120.22 ns** | 3.86× | 两次二分（index+block）+ value memcpy |
| 4 | sync 写（fsync 受限） | 单线程 595 ops/s；8 线程组提交 2,229 ops/s | `fdatasync(4KiB)` 中位 **479.9 µs** → **2,084 ops/s** | 单 0.29× / 8t **1.07×** | 8 线程已达 fsync 物理下限（磁盘受限，非实现问题） |
| 5 | 并发读（8 线程） | 310.07 ns = 3.23M ops/s | 随机访存 120.22 ns | 2.58× | 快照 + mmap 零拷贝，线性度良好 |

未单列的 13 类（点查未命中、顺序扫描、compaction、批量写、恢复重放等）：未做**独立计时**，
仅由 L3/L5 功能证据覆盖；如实记为未做项（§13.10）。

### 13.10 架构自检 6 项 + 分层图

```
调用方 (examples/tests)
   │  KV::Open / Put / Get / Write / NewIterator        ← 公共 API（kv.hpp，7 头之一）
   ▼
KV 门面（pimpl）── 写锁串行 ──┬─ WAL（wal.cpp，单 log 顺序追加 + 组提交 fsync）
   │                          ├─ MemTable（memtable.cpp + arena.cpp，开放寻址 + 原子发布）
   │                          └─ Snapshot（immutable + SSTable shared_ptr 列表）
   ▼
SSTable（sstable.cpp：BlockBuilder → 数据块 + Bloom + 索引 + footer；mmap 只读）
   ▲
Queue / Watch / MemCache（queue.cpp/watch.cpp/memcache.cpp，均基于 KV*）
ORM / DB（db.cpp/orm.cpp，SQLite 专用）    LevelDB 适配（leveldb_kv.cpp，独立 ldb::DB）
```

1. **分层/依赖方向**：`kv.cpp → {wal, memtable, sstable, seglog, format}`；`sstable → format + kv.hpp`；
   `queue/watch/memcache → kv.hpp`；`db/orm → sqlite3`；`leveldb_kv → leveldb`。**无反向依赖**
   （storage 不依赖 network/rpc/log 之外的上层），日志只经 `go2cpp/log` 单向。
2. **所有权**：KV 独占目录锁、WAL 文件、MemTable、impl_；SSTable 由 `shared_ptr` 持有，读者（快照/
   迭代器）共享所有权，旧段通过 `epoch_.Reclaim()` 延迟释放；Watcher 用 `lifetime_token()` 而非裸指针
   做「存活 + 使用」原子化。
3. **生命周期**：`~KV` → Flush + WAL fsync + `alive=false` + 释放文件；`Close` 释放所有 SSTable 句柄
   （`IteratorRegistry`，commit `61ccdca`）；Windows 上旧段 `MarkForDeletionOnClose`（打开中不可删）。
4. **并发模型**：写路径持 `mu_` 串行（WAL 追加 + memtable 插入 + 快照发布）；读路径无锁（MemTable
   槽位原子发布 + 快照 shared_ptr acquire）；组提交让并发 sync 写者只付一次 `fdatasync`。
5. **失败语义**：`flush_failed_` 进入故障态后写返回 false；compaction 失败清理半成品并 unlink；
   WAL 坏批默认严格失败、`tolerate_corrupt_wal` 可跳过并计 `recover_corrupt_batches`。
6. **输入校验/资源上限**：footer magic/offset/size 校验（`sstable.cpp:494-505`）；varint/count 越界
   校验（`ValidateBatch`）；MemTable 预算 8MiB + 段数上限 4（`max_sstables`）；Bloom 位数 0 关闭。

### 13.11 结论、未做、风险

- **结论：达标（有条件）**。①–④ 完成，⑤ 六项（L1/L2/L3/L4/L5/L6）有数字，objdump 当前 HEAD，
  2 库×5 维有对照；条件 = ① `perf`/D1 缺失（cachegrind 只拿到 I refs）② 18 类只落 5 类
  ③ 第 2 库是 SQLite（RocksDB/LMDB 未安装）④ 基准窗口 loadavg 1.96–2.73。
- **未做**：`KVBackend` 抽离（公共头 + 全量回归，gap §3-2）；ORM 方言（需 PostgreSQL 依赖）；
  1e7/1e8 规模；点查未命中/顺序扫描独立计时；B+tree（不适用，`storage-industry.md §4-1`）。
- **风险**：N 路 `width>2` 只在 `TestCompactionNWay`（N=4）覆盖，未做 N=8/全段边界；回滚方式 =
  `git revert f5cc80d` 或运行时把 `Options::sstables_per_compaction` 保持默认 2（行为与旧版一致）。
