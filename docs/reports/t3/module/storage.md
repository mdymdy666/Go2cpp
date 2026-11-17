# T3 模块审查：storage（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；开工已 `ls src/storage include/go2cpp/storage` 确认）
- **分支 / HEAD**：`feat/isolated` / `71b8286`
- **审查时间**：2026-11-17 19:12–20:05（Asia/Shanghai）
- **构建**：独立目录 `.build-t3-storage`；基础命令为任务指定配置，另加
  `-DGO2CPP_WITH_SQLITE=ON -DGO2CPP_WITH_LEVELDB=ON`（第 3 项需要 ORM/LevelDB 基准）；configure 8.0 s，14 个 storage 目标 52 个构建步骤全部成功；**未使用** `.build-p204`
- **只读范围**：`src/storage/**`、`include/go2cpp/storage/**`、`cmake/**` 未改动
- **写入范围**：本报告、`docs/modules/{storage-kv,storage-leveldb,storage-sqlite,storage-orm,storage-features,persistence}.md`、`examples/storage/`（新建 2 文件）
- **未 commit**（按要求）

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
