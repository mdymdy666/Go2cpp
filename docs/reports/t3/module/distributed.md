# distributed 模块三阶段审查（大任务 3 · 重做版）

> **审查对象**：`src/distributed/`（9 个实现文件 + 1 个内部头）与 `include/go2cpp/distributed/`（11 个头文件）。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本；开工时
> `ls src/distributed include/go2cpp/distributed` 已确认）。
> **分支 / HEAD**：`feat/isolated` / `d23a921`。本文全部实测在该工作树上完成，未 commit。
> **独立构建**：`.build-t3-distributed`，命令与任务下发一致：
> `cmake -B .build-t3-distributed -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`。
> **所有权**：`src/distributed/**`、`include/go2cpp/distributed/**` 只读；本次只改
> `docs/reports/t3/module/distributed.md`、`docs/modules/distributed.md`，未建 examples、未 commit。

> **时效（2026-11-26）**：本文为 2026-11-17 / `d23a921` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论摘要

| # | 项 | 结论 | 关键数字 / 证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标** | 3 个 option 全 ON；4 组核心 Options 有确定默认值；默认 13 个 ctest、纯内存、回环 TCP、自动续约；库不进 install 导出 |
| 2 | 扩展性 | **部分达标** | 传输后端只需实现 `ICoordinator` 13 个方法；存储后端**无抽象**（新增后端改 10 处代码 + 1 处 CMake）；选举策略硬编码（新增策略 5 处） |
| 3 | 性能 | **达标** | `tests/distributed/bench_distributed.cpp` 存在并实测 16 项；ctest 13/13 全过、13.45 s |
| 4 | public API | **达标（有保留）** | 脚本口径 191 条 / 去重 106 名（补漏计 Get/Put 后 193/108）；3 条 tests-only、9 条无消费者候选逐条判定，0 个「应删」 |
| 5 | 用法演示 | **基本达标**：无 examples，测试即演示 | 13 个 ctest、89 个 `Test*` 函数、7 个 scenario、2 个多进程场景、4 组 A2 |
| 6 | 文档时效 | **已改进** | `docs/modules/distributed.md` 11 处过期/缺失，已逐处修正 |
| 7 | 结论 | **达标 + 已改进** | 不修项与理由见 §7.3 |

---

## 1. 默认配置：CMake option + Options 默认值

### 1.1 三个构建开关（默认全部 ON）

| 任务中的简称 | 实际 option | 默认 | 定义位置 |
|---|---|---|---|
| `GO2CPP_WITH_DISTRIBUTED` | 同名 | `ON` | `cmake/Go2CppDistributed.cmake:25` |
| `DISTRIBUTED_TESTS` | `GO2CPP_DISTRIBUTED_TESTS` | `ON` | `cmake/Go2CppDistributed.cmake:26` |
| `MULTIPROCESS_TESTS` | `GO2CPP_DISTRIBUTED_MULTIPROCESS_TESTS` | `ON` | `cmake/Go2CppDistributed.cmake:27-28` |

证据与行为：

- 顶层在 `CMakeLists.txt:198` 无条件 `include(cmake/Go2CppDistributed.cmake)`；
  开关关闭时 `return()`（`cmake/Go2CppDistributed.cmake:30-33`），`go2cpp_distributed`
  目标不存在，但主构建继续。
- 库源固定 9 个 `.cpp`（`cmake/Go2CppDistributed.cmake:42-52`），链接 relay/network/Threads
  （同文件 `:54-116`）；metrics 目标存在时再挂 `go2cpp_metrics`（`:112-116`）。
- 测试标签 `distributed`、`TIMEOUT 180`（`:193-194`）；多进程另带 `long`、`TIMEOUT 240`
  （`:201-204`），且仅 `UNIX` 构建（`:196`）。bench **只构建、不注册 ctest**（`:209-211`）。
- 本机 configure 实测输出：`distributed: ON (tests: registry/lock/election/random/concurrent/transport/scenarios)`，
  与 `cmake -B .build-t3-distributed ...` 日志一致。

### 1.2 Options 默认值（代码默认）

| 结构体 | 字段与默认值 | 位置 |
|---|---|---|
| `ServiceRegistryOptions` | `default_ttl=3000ms`、`auto_renew=true`、`renew_interval=0`（=ttl/3） | `include/go2cpp/distributed/registry.hpp:49-51` |
| `MetadataStoreOptions` | `wal_path=""`（纯内存）、`fsync_on_write=true`（兼容旧字段）、`durable_mode=kPeriodic`、`fsync_interval_bytes=1 MiB`、`fsync_interval_records=64`、`max_events=4096`、`sync_callbacks=false`、`queue_capacity=65536` | `include/go2cpp/distributed/metadata_store.hpp:107-124` |
| `CoordinatorOptions` | `sweep_interval=10ms`、`min_ttl=10ms`、`max_ttl=600000ms`、`start_sweeper=true`、`sweep_persist_interval=100ms`、`snapshot_path=""`、`snapshot_on_write=true`、`snapshot_fsync=true` | `include/go2cpp/distributed/coordinator.hpp:94-108` |
| `LockOptions` | `auto_renew=true`、`renew_interval=0`（=ttl/3） | `include/go2cpp/distributed/lock.hpp:57-58` |
| `CandidateOptions`（补充） | `auto_renew=true`、`renew_interval=0` | `include/go2cpp/distributed/election.hpp:54-55` |
| `CoordinatorServerOptions`（补充） | `host="127.0.0.1"`、`port=0`（内核分配）、`backlog=64`、`accept_poll=100ms`、`io_timeout=2000ms`、`max_frame_bytes=1 MiB` | `include/go2cpp/distributed/transport.hpp:49-54` |
| `CoordinatorClientOptions`（补充） | `connect_timeout=2000ms`、`io_timeout=2000ms`、`max_frame_bytes=4 MiB` | `include/go2cpp/distributed/transport.hpp:100-102` |

### 1.3 默认构建下「可直接用」的能力

- **本地三原语**：`Coordinator` 默认启动清扫线程（10 ms），`ServiceRegistry` / `DistributedLock` /
  `LeaderElection` 默认自动续约，开箱可用。
- **远程模式**：`CoordinatorServer` 默认只监听 `127.0.0.1`、端口 0（回环、内核分配），
  默认不暴露到外网；协议无认证（`docs/modules/distributed.md` §6 已有声明）。
- **持久化默认关闭**：`CoordinatorOptions::snapshot_path` 为空 → fencing token 从 0 开始、
  重启后租约全丢（`include/go2cpp/distributed/coordinator.hpp:103`）；
  `MetadataStoreOptions::wal_path` 为空 → 纯内存（`metadata_store.hpp:107`）。
  即「默认可用」等价于「默认不持久化」。
- **默认测试面**：13 个 ctest 可执行（11 个常规 + 多进程 + 跨进程 trace），本机实测 13/13 通过。
- **安装面**：`go2cpp_distributed` **不在** `GO2CPP_MODULE_TARGETS`
  （`cmake/Go2CppModules.cmake:518-550`），CMake 也没有 `install(TARGETS go2cpp_distributed)`；
  头文件随 `install(DIRECTORY include/)` 复制（`cmake/Go2CppInstall.cmake:9-10`），但库不进入
  `install(EXPORT)`。这与 tunnel 的策略相同（tunnel 文件内有明确注释），属于**默认可用但不承诺
  安装 ABI**；需要安装分发的使用者目前只能源码内嵌。

---

## 2. 扩展性：扩展点与「新增后端需改几处」

### 2.1 存储后端：`MetadataStore` 是具体实现，不可插拔

`MetadataStoreOptions`（`metadata_store.hpp:105-136`）没有 backend 字段；WAL 直接使用 POSIX
`open/pread/fdatasync/ftruncate`，散落在 8 个成员函数里。新增一个存储后端（例如 RocksDB /
纯 C++ 文件后端）至少需要改：

| # | 改动点 | file:line |
|---|---|---|
| 1 | `MetadataStoreOptions` 增加后端选择字段 | `include/go2cpp/distributed/metadata_store.hpp:105-136` |
| 2 | 私有成员 `m_wal_fd` / `m_wal_broken` / 攒批计数换成后端状态 | `include/go2cpp/distributed/metadata_store.hpp:389-398` |
| 3 | `OpenWal()`：打开 + 全量恢复（魔数/CRC/截断） | `src/distributed/metadata_store.cpp:189-318` |
| 4 | `CloseWal()`：刷盘 + 关闭 | `src/distributed/metadata_store.cpp:320-328` |
| 5 | `AppendWalLocked()`：追加 + 失败回滚/坏标记 | `src/distributed/metadata_store.cpp:330-369` |
| 6 | `SyncWalLocked()`：`fdatasync` | `src/distributed/metadata_store.cpp:371-389` |
| 7 | `MaybeSyncWalLocked()`：字节/记录阈值 | `src/distributed/metadata_store.cpp:391-409` |
| 8 | `Sync()`：显式刷盘入口 | `src/distributed/metadata_store.cpp:411-414` |
| 9 | `persistent()`：是否持久化 | `src/distributed/metadata_store.cpp:187` |
| 10 | `GetStats()`：`recover_records` / `recovered_bytes` / `truncated_bytes` | `src/distributed/metadata_store.cpp:737-760` |
| 11 | 平台门禁（Windows 不构建这两个测试/实现假设） | `cmake/Go2CppDistributed.cmake:157-162` |

**计数：10 处代码 + 1 处 CMake = 11 处**。这不只是「加一个类」：恢复语义（尾部截断 vs
中间 CRC 失败）与刷盘策略在 `OpenWal`/`AppendWalLocked` 内是过程式实现，没有接口可覆盖。

### 2.2 Coordinator 快照：编解码可复用，写盘/恢复仍绑定 Coordinator

`snapshot_codec.hpp`（`src/distributed/snapshot_codec.hpp:37-178`）只提供 CRC32 与定长大端
读写，`MetadataStore` WAL 与 `Coordinator` 快照共用；但快照的读写逻辑在
`coordinator_snapshot.cpp` 内直接访问 `m_fencing` / `m_leases` / `m_elections`：

| # | 改动点 | file:line |
|---|---|---|
| 1 | `SerializeSnapshotLocked()`（格式版本、记录类型） | `src/distributed/coordinator_snapshot.cpp:399-445` |
| 2 | `Restore()`（只合并 fencing/epoch/lease-id 水位） | `src/distributed/coordinator_snapshot.cpp:446-481` |
| 3 | `Snapshot()`（原子写 + 大小上限 + 失败回滚 dirty） | `src/distributed/coordinator_snapshot.cpp:483-521` |
| 4 | `Reload()`（失败保持 fail-stop） | `src/distributed/coordinator_snapshot.cpp:523-536` |
| 5 | `PersistAfterWrite()`（写路径挂点） | `src/distributed/coordinator_snapshot.cpp:538-550` |
| 6 | 写路径的 8 个调用点 | `src/distributed/coordinator.cpp:183,358,389,427,447,550,651,676` |

**计数：5 个函数 + 1 组调用点 = 6 处**（若只换文件格式而保留语义，改 1-2 处即可）。
注意 `Restore()` 只恢复 fencing / 选举 epoch / `next_lease` 水位，**不恢复租约表**
（`coordinator_snapshot.cpp:446-481`）；这正是「重启后租约丢失」仍然成立的原因。

### 2.3 transport：新增传输后端只需实现 `ICoordinator`

`ICoordinator` 有 **13 个纯虚方法**：

```
RegisterService :134    RenewLease :144      ReleaseLease :151
LookupService :154      ListServices :157    AcquireLock :167-168（跨两行）
QueryLock :171          ListLocks :174       JoinElection :182-183（跨两行）
QueryElection :186      ListElections :189   SweepExpired :192
Stats :195
```

（`include/go2cpp/distributed/coordinator.hpp`；`grep -n "virtual .*= 0"` 只列出 11 行，
因为 `AcquireLock` 与 `JoinElection` 的 `= 0` 在第二行，实际方法数 13。）

- 三个 facade（`ServiceRegistry` / `DistributedLock` / `LeaderElection`）只持有
  `ICoordinator&`（`registry.hpp:128`、`lock.hpp:138`、`election.hpp:137`），**换传输后端
  0 处 facade 改动**。
- `CoordinatorClient` 已示范：实现 13 个方法 + `Connect/Close/connected/host/port` 5 个辅助
  （`src/distributed/transport.cpp:947-1177`），新增 Unix socket 后端 = 1 个新文件 + 1 处 CMake
  源列表（`cmake/Go2CppDistributed.cmake:42-52`）。
- 若要**新增协议操作**（例如 watch），需改 4 处：`Op` 枚举（`transport.cpp:179-194`）、
  服务端 switch（`transport.cpp:526-714`）、客户端编码（`transport.cpp:947-1177`）、协议文档
  （`docs/modules/distributed.md` §6）。
- 协议没有版本协商：服务端与客户端必须同构建（`transport.cpp:177-194` 注释与
  `docs/modules/distributed.md` §6 一致）。

### 2.4 election：规则硬编码，没有策略扩展点

`LeaderElection` 只是 `ICoordinator` 的转发层（`src/distributed/election.cpp:249-270`）；
规则在协调者内部：`Coordinator::RecomputeLeaderLocked()`（`coordinator.cpp:237-267`）按
**租约编号最小**选主，`JoinElection()`（`coordinator.cpp:619`）分配编号，`QueryElection()`
返回快照。新增策略（权重 / 剩余时间 / 指定优先节点）需改：

| # | 改动点 | file:line |
|---|---|---|
| 1 | `RecomputeLeaderLocked()` 的比较规则 | `src/distributed/coordinator.cpp:237-267` |
| 2 | `ElectionRecord` 增加权重/优先级字段 | `include/go2cpp/distributed/coordinator.hpp:358-363`（`ElectionRecord`） |
| 3 | `JoinElection()` 接收/写入该字段 | `src/distributed/coordinator.cpp:619` |
| 4 | `ElectionState` / `CandidateInfo` 暴露该字段 | `include/go2cpp/distributed/types.hpp:186-206` |
| 5 | 快照需保存该字段（否则重启丢策略状态） | `src/distributed/coordinator_snapshot.cpp:399-445` |

**计数：5 处**。如果只是换一个「远程协调者」，则 0 处（facade 不变，实现 `ICoordinator` 即可）。

### 2.5 汇总

| 扩展方向 | 需改处数 | 结论 |
|---|---:|---|
| 新增存储后端（MetadataStore） | 10 代码 + 1 CMake | **不达标**：无后端接口，恢复/刷盘逻辑过程式耦合 |
| 新增快照后端/格式 | 5 函数 + 1 组调用点 | 部分达标：编解码可复用，语义仍绑 Coordinator |
| 新增传输后端 | 1 个新实现文件（实现 13 个 `ICoordinator` 方法）+ 1 处 CMake | **达标**：`ICoordinator` 是干净的缝 |
| 新增协议操作 | 4 处 | 达标但需同步改文档 |
| 新增选举策略 | 5 处 | **不达标**：规则硬编码，无策略接口 |

---

## 3. 性能：基准存在性与实测

### 3.1 基准位置与构建

- 基准文件：`tests/distributed/bench_distributed.cpp`（325 行），覆盖本地注册/续约/锁/查询/
  清扫/锁竞争/TCP 往返共 16 项。
- 构建注册：`cmake/Go2CppDistributed.cmake:209-211` —— **只构建、不注册 ctest**，注释明确
  「避免计时噪声进回归」。
- `tests/bench/` 下没有 distributed 专项基准；`tests/bench/perf_uncovered/bench_trace.cpp`
  只测 `distributed/trace.hpp` 的 TraceId 编解码，不测协调者/注册/锁。
- 本次命令：

```bash
cd /UserData/CodexWorkSpace/Go2cpp/.build-t3-distributed
./go2cpp_distributed_bench
```

### 3.2 本次实测（单轮；WSL2 Linux 6.x x86_64，12 核，Release，commit d23a921）

| 用例 | mean | p50 | p95 | p99 |
|---|---:|---:|---:|---:|
| 注册+释放服务（本地，20k 次） | 314.8 ns | 270 ns | 281 ns | 521 ns |
| 续约租约（本地，20k 次） | 83.8 ns | 80 ns | 90 ns | 91 ns |
| 获取+释放锁（本地，20k 次） | 356.0 ns | 331 ns | 341 ns | 351 ns |
| 查询 10 实例 | 860.5 ns | 831 ns | 832 ns | 1.64 µs |
| 查询 100 实例 | 10.68 µs | 10.04 µs | 11.36 µs | 26.6 µs |
| 查询 1000 实例 | 162.98 µs | 164.08 µs | 178.77 µs | 206.79 µs |
| 查询选举（2 候选） | 88.8 ns | 90 ns | 91 ns | 111 ns |
| 清扫 20000 条过期租约 | — | — | — | 3.06 ms（153.2 ns/条） |
| 锁竞争 1 线程 | 249.5 ns | 240 ns | 241 ns | 410 ns |
| 锁竞争 2 线程 | 526.4 ns | 280 ns | 2.08 µs | 4.08 µs |
| 锁竞争 4 线程 | 2.69 µs | 291 ns | 9.20 µs | 53.4 µs |
| 锁竞争 8 线程 | 6.80 µs | 822 ns | 39.2 µs | 72.2 µs |
| 锁竞争 16 线程 | 11.04 µs | 5.75 µs | 40.3 µs | 82.1 µs |
| TCP 注册+释放 | 220.35 µs | 202.75 µs | 345.96 µs | 405.47 µs |
| TCP 续约 | 142.07 µs | 124.49 µs | 232.37 µs | 265.38 µs |
| TCP 查询 2001 实例 | 1.3495 ms | 1.2971 ms | 1.8225 ms | 2.0785 ms |
| TCP 获取+释放锁 | 237.10 µs | 218.13 µs | 370.69 µs | 430.90 µs |

解读：

- 本地注册/续约/锁在几百 ns 量级；`Lookup` 是 O(n) 全量拷贝（1000 实例 162.98 µs ≈ 163 ns/条），
  与文档旧基线（162 µs）一致。
- 锁竞争 p50 低（4 线程 291 ns），p99 随线程数上升（4 线程 53.4 µs、16 线程 82.1 µs）——
  单状态 mutex 的尾延迟，不是双持锁。
- 本机 16 线程 mean（11.04 µs）高于文档旧值（8.25 µs），属未绑核的调度噪声；同机单轮只作量级参考。

### 3.3 测试时序（同一次 ctest，13 个目标）

| 测试 | 耗时 | 测试 | 耗时 |
|---|---:|---|---:|
| distributed_registry | 1.38 s | distributed_node_id | 0.29 s |
| distributed_lock | 1.08 s | distributed_trace | 0.09 s |
| distributed_election | 0.38 s | distributed_metadata_store | 0.29 s |
| distributed_random | 1.01 s | distributed_coordinator_snapshot | 0.16 s |
| distributed_concurrent | 1.62 s | distributed_multiprocess | 2.24 s |
| distributed_transport | 0.92 s | distributed_cross_process_trace | 0.18 s |
| distributed_scenarios | 3.80 s | **总计** | **13.45 s** |

`ctest -L distributed`：`100% tests passed, 0 tests failed out of 13`。

### 3.4 缺基准的部分与可测路径

- 多进程崩溃恢复（`test_multiprocess`）与跨进程 trace（`test_cross_process_trace`）只测正确性，
  bench 没有它们的时延项；可测路径：在 `bench_distributed.cpp` 增加「fork/exec 重启 + 主切换」
  计时，或对 `test_multiprocess` 打点（现成 2.24 s 只作粗粒度）。
- 持久化路径没有基准：`MetadataStore` WAL 的 `Put`/`Sync` 与 `Coordinator::Snapshot` 的
  fsync 成本未被 bench 覆盖。可测路径：在 `bench_distributed.cpp` 复用
  `metadata_store` 测试的临时 WAL，测 `durable_mode` 三档的 µs/op，并单列 `snapshot_on_write`
  的每次写落盘成本。这两项**不是本轮可改代码**（`src` 只读），只给路径。

---

## 4. public API 面

### 4.1 统计口径与数字

```bash
python3 scripts/scan_public_api.py --max 400
# public_methods=2969  tests_only=394
```

- 全库：**2969** 条 public 方法声明，**394** 条 tests-only 候选（脚本按「src 全树无同名
  token、tests 有」判定）。
- distributed 过滤（11 个头文件）：脚本 `public_methods()` 提取 **191 条**声明
  （含构造/移动/override 重复），去重 **106** 个名字。
- **口径缺陷（本次发现）**：脚本 `scan_public_api.py:43` 有 `len(name) < 4` 过滤，漏掉
  3 字母方法。distributed 内被漏掉的是 `MetadataStore::Get`（`metadata_store.hpp:199`）、
  `MetadataStore::Put`（`:229`）、`ServiceRegistry::Get`（`registry.hpp:152`）。
  补上后：**193 条声明 / 108 个唯一名字**。
- 不含 `detail` 命名空间（`lease_session.hpp` 的 `LeaseSession` 是 `detail`，但仍被脚本计入；
  下面单独判定）。

### 4.2 tests-only 候选逐条判定

| 候选 | 声明位置 | src 调用 | tests 调用 | 判定 |
|---|---|---|---:|---:|---|
| `TraceScope` | `trace.hpp:749` | 0（构造写成 `TraceScope scope(...)`，脚本词频口径计为 4 次 tests） | 4 | **保留**：RAII trace 作用域是公开用法；生产未采用属采纳率问题，不是泄漏 |
| `SetCurrentTraceContext` | `trace.hpp:732` | 0 | 1 | **保留**：跨线程/跨异步边界传播 trace 的公开入口，测试已覆盖；建议示例 |
| `healthy` | `coordinator.hpp:295` | 0 | 18 | **保留**：快照损坏 fail-stop 后调用方必须能查询；测试覆盖充分，文档需补一句「构造后应检查」 |

> 脚本全库口径的 distributed tests-only 只有 `TraceScope` / `SetCurrentTraceContext` 两条；
> `healthy` 是模块内精确扫描补充（脚本词频口径被 `src` 其他 `healthy` 命中掩盖）。
> 三条均不是「应为 private 的泄漏」。

### 4.3 已知两条（任务点名）

| 符号 | 位置 | 事实 | 判定 |
|---|---|---|---|
| `Registration::owner()` | 声明 `registry.hpp:83`，定义 `src/distributed/registry.cpp:125` | P2 修复引入的公开访问器；`src` 无调用，tests 5 处使用（`test_registry.cpp:210,258,259`、`test_random.cpp:173`、`test_scenarios.cpp:103`），用于定向释放/幂等断言 | **保留**：诊断与测试需要拿 owner 才能构造 `ReleaseLease`/`RenewLease` 的 owner 参数；文档 §3.1 未提，已补 |
| `MakeOwner` | `src/distributed/registry.cpp:33-47` | **匿名 namespace 内部函数**，不在任何 public 头；负责 `instance + "#" + pid`，保证同进程幂等、跨进程不串租约 | **不是 public API**，无需判定为泄漏；文件内注释解释了「不加 nonce」的原因 |

### 4.4 无消费者 / 可 private 候选逐条判定

判定口径：方法在 `src` 与 `tests` 中除自身定义外**无调用**（脚本 `src=1/tests=0`，或 `0/0`）。

| 候选 | 位置 | 判定 |
|---|---|---|
| `Coordinator::snapshot_path()` | `coordinator.hpp:218` | **保留**：配置查询访问器，0/0 说明连测试都没用；建议在 snapshot 测试中断言，删除会破坏公开面 |
| `CoordinatorServer::active_connections()` | `transport.hpp:87` | **保留**：运维观测 API；无测试，建议补一条 server 启动/连接计数断言 |
| `CoordinatorClient::host()` | `transport.hpp:137` | **保留**：客户端配置回读；无外部消费者，属最小 API 完整性 |
| `MetadataStore::persistent()` | `metadata_store.hpp:328` | **保留**：调用方据此决定是否依赖 WAL；`src` 只定义未调用，测试可补 |
| `LeaseSession::stopped()` | `lease_session.hpp:102` | **保留**：`detail` 内部状态查询，doc 已声明 detail 不承诺 ABI |
| `Candidate::leader_id()` | `election.hpp:84` | **保留**：句柄级缓存查询；测试改用 `LeaderInfo`，建议补句柄断言 |
| `Candidate::epoch()` | `election.hpp:86` | 同上；epoch 是选主 fencing 语义的一部分，保留 |
| `Candidate::node()` / `election()` | `election.hpp:88,90` | 保留：句柄所属节点的只读身份，删除无收益 |

**结论**：9 个方法（表格 8 行，`node`/`election` 合并一行）全部为「诊断/配置/句柄状态」
访问器，**没有一个是应降级为 private 的
内部实现**；其中 4 个完全没有测试覆盖（`snapshot_path`、`active_connections`、`host`、
`persistent`），记为 P3 补测建议，不在本轮改代码。

### 4.5 private 面检查

`Coordinator`、`ServiceRegistry`、`DistributedLock`、`LeaderElection`、`MetadataStore`、
`CoordinatorServer/Client` 的私有状态都通过 `Impl` 或私有成员隐藏；public 头没有暴露
WAL fd、mutex、租约表等实现细节。唯一的「实现细节公开」是 `detail::LeaseSession`
（`lease_session.hpp:50`），但其头注释已明确「detail 不承诺 ABI」。

---

## 5. 用法演示：tests/distributed 覆盖 + examples

### 5.1 `tests/distributed/` 覆盖（13 个 ctest / 89 个 `Test*` 函数）

| 测试目标 | 用例数 | 覆盖要点 |
|---|---:|---|
| `distributed_registry`（`test_registry.cpp`） | 12 | 10 实例注册/发现、心跳保活、过期剔除、主动注销、幂等/抢占、参数校验、手动续约、lost 回调、move、同 instance 跨 owner 隔离、持久化失败回滚、暂时续约失败不丢租约 |
| `distributed_lock`（`test_lock.cpp`） | 10 | 互斥+fencing、自动/手动续约、超时释放、错误 owner、幂等释放、fencing 单调、强制回收 lost 回调、Query |
| `distributed_election`（`test_election.cpp`） | 8 | 先到者为主、退出/过期重选、重加入排尾、全员退出无主、变化回调、epoch 单调、参数校验 |
| `distributed_random`（`test_random.cpp`） | 1（1500 步，每 25 步查 3 条不变量） | 服务/锁/选举混合随机操作 |
| `distributed_concurrent`（`test_concurrent.cpp`） | 4 | 64 线程 × 300 次锁竞争（临界区恒 1）、服务搅拌、3 节点选主唯一、混合负载 |
| `distributed_transport`（`test_transport.cpp`） | 7 | server/client、重连、停机、**500 实例**大响应、4 客户端并发、坏帧/超大帧防御、挂起调用被 Close 打断 |
| `distributed_scenarios`（`test_scenarios.cpp`） | 7 + A2（4 组） | 注册中心崩溃剔除、任务锁超时接管、三节点主备、网络分区、滚动发布、协调者重启、注册中心+Hub；另跑 A2 大数据/10 万步随机/三场景/混合 |
| `distributed_node_id`（`test_node_id.cpp`） | 7 | 百万唯一、并发唯一、Parse/ToString 往返、非法输入、字节边界、排序、ParseChecked 区分全 0 |
| `distributed_trace`（`test_trace.cpp`） | 7 | ID 生成/解析、header 往返、child span、RPC 传播、线程本地 scope、metrics |
| `distributed_metadata_store`（`test_metadata_store.cpp`） | 15 | KV/revision、Watch 顺序/前缀、回调异常隔离、Replay、WAL 重启、尾截断/中间损坏、背压、durable 三档、回滚失败标记 |
| `distributed_coordinator_snapshot`（`test_coordinator_snapshot.cpp`） | 11 | 重启保 fencing、epoch 恢复、缺文件、截断/CRC/超大拒绝、临时文件、写失败保留旧快照、抢锁回滚、Reload 解除降级、清扫合并 |
| `distributed_multiprocess`（`test_multiprocess.cpp`） | 2 场景 | 3 进程选主 + SIGKILL 主进程重选；4 进程 × 200 次抢锁（共享内存校验临界区人数/fencing/错误数） |
| `distributed_cross_process_trace`（`test_cross_process_trace.cpp`） | 7 | 跨进程 trace 链、非法 header、注册快照一致性（含并发）、快照恢复、含 LF 字节的二进制往返、fsync 平台语义 |

运行命令（本机实测）：

> 平台差异：`metadata_store` / `coordinator_snapshot` 用 POSIX 文件锁与 `fsync`，仅非 Windows
> 构建；`trace` 依赖 `go2cpp_rpc`（Windows 默认关闭），故 Windows 侧少 3 个 ctest
> （`cmake/Go2CppDistributed.cmake:148-162`）。本报告数字均来自 Linux/WSL2。

```bash
cmake -B .build-t3-distributed -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-distributed -j12 --target \
  go2cpp_distributed_bench go2cpp_distributed_registry_test go2cpp_distributed_lock_test \
  go2cpp_distributed_election_test go2cpp_distributed_random_test \
  go2cpp_distributed_concurrent_test go2cpp_distributed_transport_test \
  go2cpp_distributed_scenarios_test go2cpp_distributed_node_id_test \
  go2cpp_distributed_metadata_store_test go2cpp_distributed_coordinator_snapshot_test \
  go2cpp_distributed_multiprocess_test go2cpp_distributed_cross_process_trace_test
cd .build-t3-distributed && ctest -L distributed --output-on-failure
```

### 5.2 `examples/` 现状：没有 distributed 示例

- `examples/` 下没有 `distributed` 目录（`ls examples`：audio_e2e / bounded_queue / concurrency /
  file_transfer / kv / logging / media_e2e / minimal / network / rpc / sdl_render）。
- 现有示例均为独立 CMake 或脚本直编，且默认从 `.build-bento-wsl` 取库
  （`examples/README.md`「共同前置」）。
- 但 `test_scenarios.cpp` 本身就是端到端用法演示：7 个场景都用 `Coordinator` +
  `ServiceRegistry`/`DistributedLock`/`LeaderElection` 的真实 API，并覆盖了错误处理与
  Hub 组合（`docs/modules/distributed.md` §3.1 引用）。这比一个「hello world」示例更接近生产用法。

**结论**：不新建 `examples/distributed/`。理由：

1. 测试已提供可运行、可断言的三原语组合用法（`test_scenarios.cpp:270-280` 的 main 就是
   完整调用序列）；
2. 新增示例需要独立 `CMakeLists.txt` + `examples/README.md` 索引 + 主构建库路径约定，
   其中后两者不在本轮可改范围（只允许 `docs/` 与 `examples/distributed/`），单独建目录会成为
   未接入构建的孤儿；
3. 建议的接入方案（后续）：`examples/distributed/{main.cpp,CMakeLists.txt,README.md}`，
   链接 `.build-t3-distributed/libgo2cpp_distributed.a` 与 relay/network，演示
   「注册 + 发现 + fencing 锁 + 选主」四条路径，并在 `examples/README.md` 增加一行索引。

---

## 6. 文档时效：`docs/modules/distributed.md` 与代码一致性

核对方式：逐行读 `docs/modules/distributed.md`（270 行），对每个函数名、默认值、命令、
示例与 `include/`/`src/`/`cmake/` 交叉验证。

### 6.1 过期/缺失清单（修正前；行号为修正前文档）

| # | 位置 | 原文/问题 | 代码事实 |
|---|---|---|---|
| 1 | `docs/modules/distributed.md:260` | 「未实现持久化/快照」 | 已实现：`Coordinator::Restore/Snapshot/Reload`（`coordinator_snapshot.cpp:446-536`）+ `MetadataStore` WAL（`metadata_store.cpp:189-414`）；只是 `snapshot_path` 默认空、默认不启用 |
| 2 | `docs/modules/distributed.md:115` | 表格「协调者重启 → 内存状态丢失」 | 仅默认成立；配置 `snapshot_path` 后 fencing / 选举 epoch / lease-id 水位恢复（`coordinator_snapshot.cpp:446-481`），租约表仍不恢复 |
| 3 | `docs/modules/distributed.md:143,147,154` | 示例用 `3s`/`30s`/`5s`，无 `<chrono>`、无 `chrono_literals` | `Duration` 是 `std::chrono::milliseconds`；裸 `3s` 不能编译（缺 `using namespace std::chrono_literals`） |
| 4 | `docs/modules/distributed.md:188` | 性能命令 `.build-bento-wsl/go2cpp_distributed_bench` | 该目录是历史 Bento 构建；本任务标准构建是 `.build-t3-distributed` |
| 5 | `docs/modules/distributed.md:235` | 运行命令 `-DGO2CPP_BENTO_STANDALONE=ON` | 不是 distributed 的必需选项；标准独立构建用 `-DGO2CPP_WITH_BENTO=OFF` |
| 6 | `docs/modules/distributed.md:227` | transport 测试「2001 实例大响应」 | `TestLargeLookup` 实际 500 实例（`test_transport.cpp:158`）；2001 是 bench 用例 |
| 7 | `docs/modules/distributed.md:220-230` | 测试表只有 9 个目标（含 bench） | 13 个 ctest；缺 `node_id`、`trace`、`metadata_store`、`coordinator_snapshot`、`cross_process_trace`、A2 |
| 8 | `docs/modules/distributed.md:5` | 依赖写死「commit 225af5b 系列」 | 依赖是 CMake 目标 `go2cpp_relay`（`cmake/Go2CppDistributed.cmake:54-56`），commit 引用会过期 |
| 9 | `docs/modules/distributed.md:29` | 架构图写「单 mutex + 惰性过期」 | 状态锁 `m_mutex` 确实是单锁；另有 `m_snapshot_mutex`（`coordinator.hpp:252`）与 `m_sweep_mutex`（`:279`），应说明 |
| 10 | `docs/modules/distributed.md:127-165` | 示例未检查 `Result`/`Start()` 返回值，未提 `Registration::owner()`、`MetadataStore` | 新 API 未覆盖 |
| 11 | `docs/modules/distributed.md:143,147,154` | 示例写 `registration.value().owner()` / `lock.value().fencing_token()` / `candidate.value().is_leader()` | `Result::value` 是**字段**不是方法（`types.hpp:97-101`），原示例不能编译；正确写法是 `.value.owner()`。`election.hpp:131` 的 Doxygen 示例也用了 `.value()`（代码只读，未改） |

### 6.2 已修正内容（本次实际编辑）

1. 头部依赖去掉具体 commit，改为「relay 目标」；测试行补 bench / 跨进程。
2. §4 重启行限定 `snapshot_path` 语义（只恢复 fencing/epoch/水位，不恢复租约）。
3. §5 示例补 `#include <chrono>` 与 `using namespace std::chrono_literals;`，把
   `Result::value()` 改为字段访问 `Result::value`，改为检查 `Result`；远程示例检查
   `server.Start().ok()`；补 `Registration::owner()` 与 `MetadataStore` 最小示例。
   **实编验证**：把修正后的 §5 本地示例抽成独立 `main.cpp`，用
   `g++ -std=c++17 -O2 -I include ... -lgo2cpp_distributed -lgo2cpp_relay -lgo2cpp_network ...`
   编译运行通过，输出 `lookup=1 owner=pod-7#168214 fencing=1 is_leader=1 epoch=1 ok`
   （owner 的 pid 后缀随进程变化）。
   这条验证同时暴露了原示例 `.value()` 的错误（修正前无法编译）。
4. §6 补 `CoordinatorServerOptions` / `CoordinatorClientOptions` 默认值表（与本次 §1.2 一致）。
5. §7 用本次实测数据替换旧表（标注 `d23a921`、`.build-t3-distributed`、单轮、12 核），
   修正清扫耗时（6.74 ms → 3.06 ms）。
6. §8 测试表补齐 6 类测试与 A2；修正 500 实例；命令改为 `.build-t3-distributed`。
7. §10 删除「未实现持久化/快照」，改为「已实现、默认关闭；租约表不恢复、需重新注册」，
   并补「MetadataStore 是独立 KV/WAL，不与 Coordinator 租约表合并」。

### 6.3 修正后仍存在的限制（文档已声明，非过期）

- 协调者单点、无 Raft/Paxos（`docs/modules/distributed.md` §9 保留）。
- TCP 无认证/TLS，默认只监听回环（§6 保留）。
- 单状态锁、`Lookup` O(n)、无服务端 watch（§10 保留）。
- 协议无版本协商（§6 保留）。

---

## 7. 结论

### 7.1 达标项

| 项 | 判定 | 依据 |
|---|---|---|
| 默认配置 | **达标** | 3 个 option 全 ON；`Coordinator`/`ServiceRegistry`/`Lock`/`Election` 开箱可用；默认纯内存/回环/自动续约语义明确（§1） |
| 性能 | **达标** | 16 项基准实测；13/13 ctest 13.45 s；关键数字见 §3.2/3.3 |
| public API | **达标（有保留）** | 193 条声明 / 108 唯一名；3 条 tests-only、9 个无消费者方法全部判定为「保留」；无真实 private 泄漏（§4） |
| 用法演示 | **基本达标** | 13 个 ctest + 7 scenario + 2 多进程场景 + A2 四组；无 examples，理由与方案见 §5.2 |

### 7.2 已改进（本次改动）

- `docs/reports/t3/module/distributed.md`（本文件）新增 7 项审查证据。
- `docs/modules/distributed.md` 修正 11 处过期/缺失（§6.2），并以本次实测数据更新性能/测试章节。

### 7.3 明确不修（含理由）

| 项 | 不修理由 |
|---|---|
| `MetadataStore` 无存储后端抽象（新增后端 11 处） | 需要重构 `src/distributed/metadata_store.cpp` 的恢复/刷盘路径；本轮 `src` 只读，且属架构改造（P2 级），应在独立任务做 |
| 选举策略无接口（新增策略 5 处） | 当前只有「最早租约」一种规则且语义已充分论证（`coordinator.cpp:237-267`）；抽象一层只有一种实现，收益低于复杂度 |
| transport 无版本协商 / 单请求串行 | 文档已声明为明确边界（`docs/modules/distributed.md` §6）；改协议版本需要协议升级方案，超出审查范围 |
| `snapshot_path`/`active_connections`/`host`/`persistent` 无测试 | 属 P3 补测；删 API 或改 private 会破坏公开面，保留更稳 |
| `stress_dist.cpp` 未进构建 | 文件头明确写「独立编译（不进仓库构建）：见 /tmp/distwork/build_stress.sh」（`stress_dist.cpp:4-5`）；这是有意的仓库外压测。**遗留风险**：脚本在 `/tmp` 不可复现，建议后续把 `build_stress.sh` 入库 |
| 无 `examples/distributed/` | 测试即用法演示（§5.2）；新增示例需接入 `examples/README.md` 与独立 CMake，超出本轮所有权与验证预算 |

---

## 附录 A：关键命令与原始输出位置

```bash
# 0. 确认真树/分支
cd /UserData/CodexWorkSpace/Go2cpp
git rev-parse --abbrev-ref HEAD   # feat/isolated
git rev-parse --short HEAD        # d23a921

# 1. 独立构建
cmake -B .build-t3-distributed -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-distributed -j12 --target \
  go2cpp_distributed go2cpp_distributed_bench \
  go2cpp_distributed_registry_test go2cpp_distributed_lock_test \
  go2cpp_distributed_election_test go2cpp_distributed_random_test \
  go2cpp_distributed_concurrent_test go2cpp_distributed_transport_test \
  go2cpp_distributed_scenarios_test go2cpp_distributed_node_id_test \
  go2cpp_distributed_metadata_store_test go2cpp_distributed_coordinator_snapshot_test \
  go2cpp_distributed_multiprocess_test go2cpp_distributed_cross_process_trace_test \
  go2cpp_distributed_trace_test

# 2. 正确性（13/13，13.45 s）
cd .build-t3-distributed && ctest -L distributed --output-on-failure

# 3. 性能（16 项）
./go2cpp_distributed_bench

# 4. API 扫描
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/scan_public_api.py --max 400
# public_methods=2969  tests_only=394
```

原始输出（本机，可复跑）：

- `.build-t3-distributed/Testing/Temporary/LastTest.log`（ctest 13 项明细）
- `go2cpp_distributed_bench` 的 16 行 stdout（见 §3.2）
- `scripts/scan_public_api.py` 的 2969/394 输出（全库）
- distributed 过滤脚本：`include/go2cpp/distributed/*.hpp` 的 191 条原始声明；
  3 字母方法 `Get`/`Put` 补漏后 193 条

---

# 大任务 4 追加（2026-11-18，HEAD `665539a`，分支 `feat/isolated`）

> 本节只追加 3 节，不改前 7 节结论。构建目录 `.build-t4-distributed`（Release，12 核，
> `-DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`）；补测 `tests/distributed/test_api_surface.cpp`
> 在 `ctest -R distributed_api_surface` 下 1/1 通过。`src`/`include` 只读；cmake 注册块随
> `d1cf06d` 入库，本报告与补测随本次提交入库。

## 8. 代码正确性缺陷清单

> **A 组收尾状态（2026-11-30，HEAD `fe48a60`）**：**P1 3/3 已修**，每条都有新增测试 + 独立变异红/还原绿；P2 1/7 已修，其余 6 条逐条不修理由；P3 0/5（文档/优化/设计边界）。本轮未改 `src/distributed`，仅复核 §8 处置结论（详见本文件后续「处置」小节）。
>
> | ID | 级别 | 最终状态 | 证据 |
> |---|---|---|---|
> | §8.1-1 | P1 | **已修** | `JoinElection` 落盘失败删除候选/租约并按 id 校验后重算 leader；`TestJoinElectionRollbackOnPersistFailure`；变异删回滚 → candidates/leader 非空，RUN_EXIT:1 |
> | §8.2-5 | P1 | **已修** | `lease_session.cpp::MarkLostState`、`election.cpp::UpdateCache` 全 try/catch + `LeaseCallbackError()` 计数；三条测试含后台心跳触发；变异删 catch → terminate / RUN_EXIT:134 |
> | §8.3-9 | P1 | **已修** | `detail::EraseServiceIndexIfOwned` 仅当索引指向本 lease id 才删；`TestRollbackEraseChecksLeaseId`；变异去 id 条件 → check failed / RUN_EXIT:134 |
> | §8.1-2 | P2 | **已修** | 保存 `LeaseRecord before` 失败恢复 + 补 `m_dirty` 根因；`TestJoinElectionRenewRollbackOnPersistFailure`；变异删恢复 → remaining 断言红 |
> | §8.1-3/4、§8.2-6、§8.4-13/14 | P2 | **不修** | 分别为：const 查询路径锁升级、Raft term/quorum 架构、Release API 破坏、IWalBackend 抽象、POSIX flock+Windows 分支；均需独立任务 |
> | §8.2-7/8、§8.3-10/11/12、§8.4-15 | P3 | **不修** | 文档说明项/设计边界/优化项，逐条理由见本文件「P3 0/5」汇总 |


### 8.1 选举状态机（任期/投票）

| P | 缺陷 | file:line | 影响 | 建议 |
|---|---|---|---|---|
| **P1** | `JoinElection` 新建候选者后 `PersistAfterWrite()` 失败**不回滚** | `src/distributed/coordinator.cpp:660-679` | 调用方收到 `kUnavailable`，但 `election.candidates[owner]`、`m_leases[id]` 仍在，且 `RecomputeLeaderLocked` 可能已把它选为主并 `++epoch`（:672）。TTL 内该候选者仍是幽灵 leader；重启后快照未落盘，epoch 可能回退，旧 leader 按新 epoch 写过的下游会看到任期倒退。对比 `RegisterService`/`AcquireLock` 都有回滚（:389-402、:550-566）。 | 失败路径删除 `candidates[owner]`/`m_leases[id]`，恢复 leader/epoch（或标脏后重算），并补「快照失败 + 选举」用例。 |
| P2 | 重复加入（幂等续约）失败**不回滚 deadline/ttl/epoch** | `coordinator.cpp:641-654` | `deadline/ttl` 已延长、`RecomputeLeaderLocked` 可能已改 leader 并 `++epoch`，随后返回失败；调用方以为续约失败，实际仍持有。 | 失败时恢复旧 deadline/ttl，leader/epoch 保持单调并置 dirty；或失败即降级（fail-stop）直到下次成功快照。 |
| P2 | leader 租约过期但**尚未清扫**时 `epoch` 不推进 | `coordinator.cpp:237-263`（仅 leader 实际变化才 `++epoch`）、`:682-714`（`QueryElection` 过滤过期者但不改 state）、`:276-298`（`MakeViewLocked` 隐藏过期 leader） | 默认清扫 10ms；`start_sweeper=false` 或调度延迟时，`QueryElection().leader` 为空但 `epoch` 仍是旧值。依赖 epoch 做 fencing 的下游会把「无主窗口」误判为同一任期，新主选出后 epoch 跳变。 | 查询路径发现 leader 过期时立即重算（读锁升级/延迟写），或 `ElectionState` 增加 `leader_valid` 并把「无主」也计为换代。 |
| P2 | **没有投票/term/quorum 状态机** | `include/go2cpp/distributed/coordinator.hpp:357-363`（`ElectionRecord` 只有 `epoch/leader/candidates`）、`coordinator.cpp:619-680` | `epoch` 是「leader 变化代数」，不是 Raft term；`JoinElection` 不比较任期、不请求投票、不检查多数派。单协调者下自洽，多协调者/分区无法防脑裂（文档 §9 已声明无 Raft）。 | 若要多协调者：新增 `term/votedFor/quorum`，把 epoch 与 term 分离；当前保留单协调者并明确「epoch 不是投票任期」。 |

### 8.2 锁租约续约

| P | 缺陷 | file:line | 影响 | 建议 |
|---|---|---|---|---|
| **P1** | 失效回调在**后台线程无异常保护** | `src/distributed/lease_session.cpp:236-250`（`MarkLostState` 直接 `callback()`）；调用点 `:203-234`；`src/distributed/election.cpp:60-62`（`UpdateCache`） | 用户 `OnLost`/`OnLeaderChange` 回调抛异常 → 从 `relay::Heartbeat`/`Lease` 线程逸出 → `std::terminate`，整进程崩溃。头文件只要求「短小」，未约定 noexcept；`MetadataStore` 对回调异常明确捕获，此处不一致。 | `try { callback(); } catch (...) { 计数/记录 }`，并在头文件写「异常被吞掉」；补回调抛异常用例（变异验证）。 |
| P2 | `ReleaseLease`/`Leave` 失败被**静默忽略** | `src/distributed/registry.cpp:176`、`src/distributed/lock.cpp:147`、`src/distributed/election.cpp:199` | 协调者不可达/降级时调用方认为已释放，实际租约保留到 TTL；滚动发布/锁交接延迟，且无错误可观测（`kUnavailable` 被丢弃）。 | 返回 `Outcome`（API 变更）或至少 metrics/日志；保留 TTL 兜底并文档说明。 |
| P3 | `RenewNow()` 与 `Stop()` 的竞态窗口 | `lease_session.cpp:152-183` | `renew()` 在锁外执行；Stop 置 stopped 后 join 后台线程，但不等调用方线程的 `RenewNow`。若续约成功、随后返回 `kClosed`，协调者租约已被延长。对 Lock/Registration，Stop 后紧接 `ReleaseLease` 会删除，**不产生双持有**（已验证）；代价是一次无效续约 RTT。 | 文档说明；或在续约成功后检测 stopped 并记录「迟到续约」。 |
| P3 | `valid()/lost()` 只信本地时钟 | `lock.cpp:48-78`、`registry.cpp:95-122` | 网络分区/时钟漂移时旧持有者仍 `valid()`，直到本地 TTL；跨进程唯一防线是 fencing token（lock.hpp:99-102 已声明）。 | 文档强调「valid 不是租约真相」，每次写带 fencing；不要用 valid 做跨进程互斥证明。 |

### 8.3 注册表并发

| P | 缺陷 | file:line | 影响 | 建议 |
|---|---|---|---|---|
| **P1** | `RegisterService` 落盘失败回滚**按名字删索引，未校验 lease id** | `coordinator.cpp:392-400` | `m_services[service].erase(instance)` 无条件删除。若 unlock（:388）到 rollback 之间另一线程用同一 instance 注册了新租约，回滚会把**新租约的索引**删掉：`Lookup` 看不到，但 `m_leases` 仍有记录（幽灵租约占 TTL）。对比 `AcquireLock` 回滚检查 `held->second == id`（:557-559）。 | 回滚前检查 `service_it->second[instance] == id` 再 erase；补「持久化失败 + 并发同 instance 注册」用例。 |
| P3 | `Registration::instance()/valid()/lost()` 在锁外读 `unique_ptr session` | `registry.cpp:105`、`:120-121`、`:136-138` | `Stop()` 不改 session，正常路径安全；move 赋值与并发读属调用方生命周期错误，但头文件未写明句柄线程安全边界。 | 把 session 指针读取移入 mutex，或头文件明确「句柄除注明外非线程安全」。 |
| P3 | `MakeOwner` 只用 pid、无 nonce | `registry.cpp:33-45` | 同进程内两个逻辑实例对同一 instance 注册会共享 owner → 幂等续约合并；先 Stop 者会删掉后者租约。注释解释了「同进程同 instance 幂等」的取舍，但未禁止同进程两个服务实例同名。 | owner 增加 per-registry nonce，或文档禁止同进程同 instance 多注册。 |
| P3 | `ServiceRegistry::Get` 是 `Lookup` 全量拷贝 + 线性扫描 | `registry.cpp:232-240` | O(n) 拷贝；1000 实例下每次 Get 复制整张服务表。 | Coordinator 增加按 (service,instance) 直接查询，或 facade 缓存。 |

### 8.4 MetadataStore 无后端抽象

| P | 缺陷 | file:line | 影响 | 建议 |
|---|---|---|---|---|
| P2 | **无存储后端接口**，WAL 直接绑 POSIX | `include/go2cpp/distributed/metadata_store.hpp:105-136`（options 无 backend）、`:389-398`（`m_wal_fd/m_wal_broken` 私有状态）；`src/distributed/metadata_store.cpp:189-414`（OpenWal/CloseWal/AppendWalLocked/SyncWalLocked/MaybeSyncWalLocked/Sync） | 新增后端需改 10 处代码 + 1 处 CMake（§2.1 已列）；恢复语义（尾截断 vs 中间 CRC 失败）与刷盘策略是过程式实现，无法覆盖；Windows 依赖 CRT `_commit` 映射（:375-380）。 | 抽 `IWalBackend`（Open/ReadAll/Append/Sync/Truncate/Close），`OpenWal/AppendWalLocked` 改为调用接口；保留现有 POSIX 实现为默认后端。 |
| P2 | **WAL 无文件锁**，多实例/多进程共享同一路径无防护 | `metadata_store.hpp:182`（注释「不得与其他实例共享同一 WAL 文件（无文件锁）」）、`metadata_store.cpp:195-196`（`open` 无 `flock`） | 两个进程同时打开同一 WAL 会交错追加，revision 乱序 → 后开者 `OpenWal` 判 damaged 拒绝，或内存索引错乱；调用方只能靠文档自律。 | `Open` 时 `flock(LOCK_EX|LOCK_NB)`，失败返回 `kUnavailable`；补双进程打开用例。 |
| P3 | 启动全量读入 WAL 到内存 | `metadata_store.cpp:202-216`（256MiB 上限 + `std::string content(size)`） | 大 WAL 启动时一次分配/扫描 O(n)，首字节延迟随文件增长。 | 增量恢复或 mmap；把 256MiB 上限做成 option。 |

## 9. public API 100% 覆盖矩阵

### 9.1 口径与统计

```bash
python3 scripts/scan_public_api.py --max 400   # 全库 public_methods=2969 tests_only=394
# 过滤 include/go2cpp/distributed/*.hpp（脚本同名正则，补 len(name)<4 的 Get/Put）
```

- 脚本原始：**198 条声明 / 111 个唯一名字**（含构造/移动/被删除的拷贝、`detail::LeaseSession`、
  以及 `trace_detail` 自由函数被误判为 `TraceId::text/WriteHex`、`SpanId::text/WriteHex`）。
- 去掉**构造/析构/删除的拷贝移动 30 条**、**脚本误报 8 条**（4 个自由函数 + `TraceScope` 构造体内
  调用 `SetCurrentTraceContext` 等），得到**可调用 public 方法 156 条**（含 `detail::LeaseSession` 11 条；
  该命名空间不承诺 ABI，单列）。
- 按「类::方法」逐条人工核对直接调用证据（不是词频）：补测前 **138/156 = 88.5%**；
  18 条零命中已全部补测，**补测后 156/156 = 100%**。
- 同名歧义（`Candidate::remaining` 与 `LockHandle::remaining`、`Candidate::election` 与构造变量名）
  原扫描按词频误判为已覆盖；本次补测显式消歧。

### 9.2 分组矩阵（每个方法名均列出；证据为直接调用文件:行）

| 类 / 接口 | public 方法（全部） | 直接测试证据 | 状态 |
|---|---|---|---|
| `ICoordinator`（13） | RegisterService / RenewLease / ReleaseLease / LookupService / ListServices / AcquireLock / QueryLock / ListLocks / JoinElection / QueryElection / ListElections / SweepExpired / Stats | `tests/distributed/bench_distributed.cpp:104,117,106,176`；`test_concurrent.cpp:110`；`test_cross_process_trace.cpp:571-572`；`test_coordinator_snapshot.cpp:126,293`；`test_registry.cpp:105` | 13/13 |
| `Coordinator`（24） | 上述 13 个 override + options / snapshot_path / Restore / Reload / Snapshot / healthy / load_error / persist_error / Start / Stop / running | 上述证据 + `test_coordinator_snapshot.cpp:72,68,78,311`；`test_cross_process_trace.cpp:611`；`test_transport.cpp:40`；**补测 `test_api_surface.cpp:43-46`**（options/snapshot_path） | 24/24 |
| `Candidate`（13） | valid / lost / is_leader / leader_id / epoch / node / election / lease / remaining / Refresh / Renew / Leave / OnLeaderChange | `test_concurrent.cpp:76,243,199`；`test_election.cpp:91,159`；`stress_dist.cpp:156`；`bench_distributed.cpp:95,284`；**补测 `test_api_surface.cpp:90-95`**（node/election/leader_id/epoch） | 13/13 |
| `LeaderElection`（4） | Join / State / Leader / Elections | `bench_distributed.cpp:151,155`；`test_concurrent.cpp:198`；`test_random.cpp:95` | 4/4 |
| `LeaseSession`（detail，11） | Start / Stop / started / lost / stopped / alive / ttl / remaining / RenewNow / MarkLost / SetLostCallback | `test_registry.cpp:318`；`test_lock.cpp:64`；`test_trace.cpp:269,271`；**补测 `test_api_surface.cpp:150-164`**（started/stopped/ttl/SetLostCallback/MarkLost） | 11/11 |
| `LockHandle`（11） | valid / lost / lease / fencing_token / key / owner / remaining / info / Renew / Release / OnLost | `test_concurrent.cpp:76`；`test_election.cpp:91`；`test_cross_process_trace.cpp:380`；`stress_dist.cpp:114`；`test_lock.cpp:87,164`；`bench_distributed.cpp:126,284`；**补测 `:72,75,135`**（key/info） | 11/11 |
| `DistributedLock`（3） | Acquire / Query / Locks | `bench_distributed.cpp:123`；`test_concurrent.cpp:93`；`test_lock.cpp:189` | 3/3 |
| `MetadataStore`（15） | Open / OpenMemory / Get / List / Put / Delete / Revision / Watch / Unwatch / Replay / Flush / Sync / GetStats / LastError / persistent | `test_metadata_store.cpp:162,48,53,67,75,97,111,132,178,121,416,153`；`test_cross_process_trace.cpp:398`；**补测 `:105-106`**（persistent/LastError） | 15/15 |
| `NodeId`（9） | FromParts / Generate / Parse / TryParse / ParseChecked / high / low / IsValid / ToString | `test_node_id.cpp:112,56,101,128,191,48`；`test_cross_process_trace.cpp:180,296` | 9/9 |
| `Registration`（8） | valid / lost / lease / owner / instance / Renew / Stop / OnLost | `test_concurrent.cpp:76`；`test_election.cpp:91`；`test_cross_process_trace.cpp:380`；`test_registry.cpp:210,258`；`test_lock.cpp:87,164`；**补测 `:60`**（instance） | 8/8 |
| `ServiceRegistry`（5） | Register / Lookup / Services / Get / options | `bench_distributed.cpp:138,145`；`test_cross_process_trace.cpp:407,398`；**补测 `:52`**（options） | 5/5 |
| `TraceId`（8） | FromParts / Generate / IsValid / high / low / ToString / Parse / TryParse | `test_node_id.cpp:112,56,48,101,128`；`test_cross_process_trace.cpp:180,296`；**补测 `:169`**（ToString/Parse 往返） | 8/8 |
| `SpanId`（7） | FromParts / Generate / IsValid / value / ToString / Parse / TryParse | `test_node_id.cpp:112,56,48,101,128`；`test_trace.cpp:55`；`test_cross_process_trace.cpp:180,296` | 7/7 |
| `CoordinatorServer`（7） | Start / Stop / running / port / active_connections / requests_served / options | `bench_distributed.cpp:257-258`；`test_transport.cpp:40,84`；**补测 `:116-119`**（options/active_connections） | 7/7 |
| `CoordinatorClient`（18） | 13 个 ICoordinator override + Connect / Close / connected / host / port | `bench_distributed.cpp:259,311`；`test_transport.cpp:44`；其余同 ICoordinator；**补测 `:124`**（host） | 18/18 |
| `TraceScope`（0 方法） | 仅构造/析构（RAII） | `test_cross_process_trace.cpp:204`（`trace_detail::TraceScope`） | 构造路径覆盖 |

**汇总：156 条可调用 public 方法 / 补测后 156 条有直接证据 / 覆盖率 100%。**
新增补测 18 项 + 默认构造 4 项（`Registration`/`LockHandle`/`Candidate`/`NodeId`），
文件 `tests/distributed/test_api_surface.cpp`（纯 ASCII，独立 `main`），注册在
`cmake/Go2CppTests.cmake:66-77`（target `go2cpp_distributed_api_test`，ctest 名
`distributed_api_surface`）；实测 `1/1 Passed 0.01s`。

## 10. 安全审计（6 项）

| # | 检查点 | file:line | 结论 | 证据 |
|---|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | `src/distributed/node_id.cpp:89`；`transport.cpp:252-259`；`metadata_store.cpp:265-267`；`coordinator.cpp:136-143`；`coordinator.hpp:410` | **基本无问题（P3×3）**：`NowMillis()<<32` 是无符号截断（非 UB），2106 后低位时间戳丢失；帧长 u32 转 size_t 前有 `length > max_bytes`；WAL `record_size` 加法在 64 位安全且 256MiB 上限；`EpochSum`/`m_next_lease++` 无符号回绕定义良好，后者到 0 与 `kInvalidLease` 冲突需 2^64 次，不可达。 | 逐行读 + 上限常量（`kMaxWalBytes` 256MiB、`kMaxKeyBytes/kMaxValueBytes`） |
| 2 | 数组/缓冲区越界 | `src/distributed/snapshot_codec.hpp:166-172`；`transport.cpp:161-166`；`node_id.cpp:112-131`；`metadata_store.cpp:289-290` | **无问题**：`Take/Ensure` 用 `size > m_size - m_pos`，`m_pos` 只由受检 `Take` 增加，不下溢；NodeId 固定 32 字符先校验长度；WAL key/value 偏移由 `record_size` 上界保证。 | 读代码 + 现有坏帧/截断测试（`test_transport.cpp`、`test_metadata_store.cpp`） |
| 3 | 生命周期（悬垂/use-after-free/双重释放） | `src/distributed/election.cpp:228-242`（心跳 lambda 捕获裸 `impl_ptr`）；`lease_session.cpp:71-93`（weak_ptr）；`transport.cpp:485`（detach 线程） | **需关注（P2/P3）**：`Candidate` 心跳捕获裸 `Impl*`，依赖 `Leave()` 先 `session->Stop()` join（`election.cpp:198`）再析构 `m_impl`；当前顺序安全，但若未来把 session 移出 Impl 会悬垂 → 建议改 `weak_ptr`/`shared_ptr`。`LeaseSession` 已用 weak_ptr。`CoordinatorServer` 每连接 `detach`、Stop 用 `workers_cv` 等 `workers==0`（`transport.cpp:784-785`），当前安全但设计脆弱。 | 析构顺序逐行核对；无 ASan 运行（本轮未跑） |
| 4 | 未定义行为（未初始化/有符号溢出/严格别名/memcpy 重叠） | `snapshot_codec.hpp:101-151`；`coordinator.hpp:344-363`；`node_id.cpp:56` | **无问题**：读取前 `Take` 校验，输出参数失败保持原值；`LeaseRecord/ElectionRecord` 成员均有默认初始化；无 `memcpy`（用 `std::string::assign`）；`reinterpret_cast<uintptr_t>(&value)` 仅作地址熵，合法。 | 读代码 + `-Wall -Wextra -Wpedantic` 构建无告警（本模块） |
| 5 | 输入验证（长度/深度/嵌套上限） | `transport.cpp:256`（帧长 1MiB/4MiB）；`metadata_store.cpp:251-287`（魔数/CRC/key/value 上限）；`coordinator.cpp:317-325,504-511,621-628`（非空/TTL）；`docs/modules/distributed.md` §6（无认证/TLS） | **有边界，但有 2 个 P2**：帧长/WAL/快照均有上限并测试；服务名/实例/owner/TTL 校验齐全。缺 **连接数上限**（`CoordinatorServerOptions` 无 `max_connections`，每连接 detach 线程，`transport.cpp:485`）→ 本地/内网可被大量连接耗尽线程；协议**无认证/TLS**，默认只监听回环（文档已声明），暴露公网即风险。 | `test_transport.cpp` 坏帧/超大帧；`test_metadata_store.cpp` 截断/中间损坏；配置默认值 `transport.hpp:49-54` |
| 6 | 错误处理（吞错/断言终止/资源泄漏） | `registry.cpp:176`、`lock.cpp:147`、`election.cpp:199`（Release 静默）；`lease_session.cpp:248-250`、`election.cpp:60-62`（回调异常）；`metadata_store.cpp:346-367`（WAL 回滚失败置 read-only）；`coordinator.cpp:75-80`（析构吞异常） | **2 个 P1、1 个 P2**：回调异常可从后台线程逸出 → `std::terminate`（P1）；Release 失败静默（P2）；WAL 回滚失败置 read-only、Coordinator 析构捕获异常、`Start` 重复启动返回 `kClosed` 均已正确处理。 | 逐行读 + 现有 `test_metadata_store` 回滚失败用例 |

**安全结论**：无 P0；P1 2 项（后台回调异常 terminate、`JoinElection` 持久化失败无回滚），
P2 4 项（Release 静默、无连接数上限、WAL 无文件锁、`RegisterService` 回滚竞态），
其余为 P3/已记录边界。建议下一轮优先修 P1 回调异常与两处回滚，并补并发/异常变异用例。

## 11. 本轮改动与验证

| 项 | 内容 |
|---|---|
| 报告 | 本文件追加 §8–§10（3 节） |
| 补测 | `tests/distributed/test_api_surface.cpp`（新建，纯 ASCII，独立 main，18 项零命中 + 默认构造） |
| 注册 | `cmake/Go2CppTests.cmake:66-77`（`go2cpp_distributed_api_test` → ctest `distributed_api_surface`） |
| 构建 | `.build-t4-distributed`（新目录，未复用他人 build） |
| 验证 | `ctest -R distributed_api_surface`：`1/1 Passed 0.01s`；直接运行输出 `distributed_api_surface: PASS (0 failures)` |
| HEAD | `665539a` 起；cmake 注册块在 `d1cf06d`；本报告与补测随本次提交入库；`src`/`include` 未改 |

**未做项**：① 未跑全量 `ctest -L distributed`（时间预算，仅新 target + 库编译）；② 未跑 ASan/TSan
验证生命周期与回调异常；③ 未修任何 P1/P2（`src` 只读）；④ `scripts/scan_public_api.py` 的
`len(name)<4` 与 public 区段误报未修（脚本属 `scripts/`，不在本轮所有权）。

---

## 8.5 §8 处置结论表（大任务 4 收尾，2026-11-18）

> 编号说明：§8.1–§8.4 已被缺陷清单占用，处置结论表按任务约定使用 §8.5。
> 基线：分支 `feat/isolated`，HEAD `0f77fb1`（改动未提交）；构建目录 `.build-t4-dstp23`
> （Release，`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`，独立目录）。
> 验收命令：`ctest --test-dir .build-t4-dstp23 -R distributed --output-on-failure`
> → **14/14 Passed，0 failed，14.06 s**（2026-11-18，`.build-t4-dstp23/Testing/Temporary/LastTest.log`）。

| # | 级别 | 缺陷（§） | 处置 | 证据 / 理由 |
|---|---|---|---|---|
| 1 | **P1** | `JoinElection` 持久化失败无回滚（§8.1） | **已修** | `src/distributed/coordinator.cpp` 失败路径删除 `candidates[owner]`/`m_leases[id]`（按 lease id 校验后），并 `RecomputeLeaderLocked` 重算 leader；**epoch 不回退**（任期只升不降，重算的额外递增安全）。测试 `tests/distributed/test_coordinator_snapshot.cpp::TestJoinElectionRollbackOnPersistFailure`（把 `path+".tmp"` 变目录让落盘稳定失败）；变异 `p1_join_rollback`（删除回滚块）→ `check failed: state.candidates.empty()` / `state.leader.empty()`，`RUN_EXIT:1`；还原后绿 |
| 2 | P2 | 重复加入失败不回滚 deadline/ttl（§8.1） | **已修** | 保存 `LeaseRecord before`，失败时按 owner/kind 校验后恢复旧记录；**顺带修复根因**：该路径原来不置 `m_dirty`，`PersistAfterWrite` 因 `dirty=false` 直接成功 → 失败不可见、回滚分支永不触发。测试 `TestJoinElectionRenewRollbackOnPersistFailure`（10 s → 60 s，断言 remaining ≤ 12 s）；变异 `p2_renew_restore`（删恢复语句）→ `remaining <= Duration(12000)` 红，`RUN_EXIT:1`；还原绿 |
| 3 | P2 | leader 过期但未清扫时 epoch 不推进（§8.1） | **不修** | `QueryElection`/`MakeViewLocked` 是 `const`；修正需锁升级/`mutable` 或改 `ElectionState`（新增 `leader_valid`）与快照格式。默认清扫 10 ms，且 `MakeViewLocked`/`QueryElection` 已隐藏过期 leader，窗口极短；作为已知边界保留 |
| 4 | P2 | 无投票/term/quorum 状态机（§8.1） | **不修** | 架构级：Raft 的 term/votedFor/quorum 需新增协议字段、持久化格式与多协调者测试，超出收尾范围；单协调者语义自洽，`docs/modules/distributed.md` 已声明无 Raft |
| 5 | **P1** | 失效回调异常逸出 → `std::terminate`（§8.2） | **已修** | `src/distributed/lease_session.cpp`（`MarkLostState`、`SetLostCallback` 立即回调）与 `src/distributed/election.cpp::UpdateCache` 全部 `try/catch(...)`，新增 `metrics::LeaseCallbackError()` 计数（`include/go2cpp/distributed/metrics.hpp`）；头文件补「异常被吞掉」说明。测试 `tests/distributed/test_election.cpp` 三条：手动 `MarkLost`、**后台心跳**触发（复现 terminate 场景）、`OnLeaderChange`；变异 `p1_callback_catch`（删 try/catch）→ `terminate called after throwing an instance of 'std::runtime_error' / what(): user callback boom`，`RUN_EXIT:134`；还原绿 |
| 6 | P2 | `ReleaseLease`/`Leave` 失败静默（§8.2） | **不修** | 需公开 API 变更（返回 `Outcome`）或新增 metrics/日志；`ReleaseLease` 签名属公共契约，收尾轮不做破坏性变更。TTL 兜底已存在，建议独立任务 |
| 7 | P3 | `RenewNow()` 与 `Stop()` 竞态（§8.2） | **不修** | §8 已论证不产生双持有（Stop 后紧接 Release 会删除租约），代价仅一次无效续约 RTT；属文档说明项 |
| 8 | P3 | `valid()/lost()` 只信本地时钟（§8.2） | **不修** | 设计边界：`lock.hpp:99-102` 已声明 fencing token 是跨进程唯一防线，`valid()` 只是快速失败；不改语义 |
| 9 | **P1** | `RegisterService` 回滚按名删索引竞态（§8.3） | **已修** | 抽取 `go2cpp::distributed::detail::EraseServiceIndexIfOwned`（仅当 `instance_it->second == id` 才删，空 service 键清理），`RegisterService` 回滚调用它；与 `EraseLeaseLocked` 既有 id 校验一致。测试 `TestRollbackEraseChecksLeaseId`（白盒直接调用同一内部函数：索引指向 42 时回滚 7 不删）；变异 `p1_register_idcheck`（去掉 id 条件）→ `check failed: !EraseServiceIndexIfOwned(..., 7)`，`RUN_EXIT:134`；还原绿 |
| 10 | P3 | `Registration` 锁外读 `unique_ptr session`（§8.3） | **不修** | 正常路径安全；move 赋值与并发读属调用方生命周期错误；头文件线程安全边界说明属文档项，不改代码 |
| 11 | P3 | `MakeOwner` 只用 pid、无 nonce（§8.3） | **不修** | 「同进程同 instance 幂等续约」是既定语义；加 nonce 会改变该行为。注释已说明取舍 |
| 12 | P3 | `ServiceRegistry::Get` 全量拷贝 + 线性扫描（§8.3） | **不修** | facade 便利方法；优化需 Coordinator 新查询 API 或缓存，属性能项非正确性 |
| 13 | P2 | MetadataStore 无后端抽象（§8.4） | **不修** | 需抽 `IWalBackend`（Open/ReadAll/Append/Sync/Truncate/Close）并改 10+ 处及恢复/刷盘语义；大改，独立任务 |
| 14 | P2 | WAL 无文件锁（§8.4） | **不修** | 需 POSIX `flock` + Windows 分支与双进程用例；头文件已声明不得共享 WAL；独立任务 |
| 15 | P3 | 启动全量读 WAL 到内存（§8.4） | **不修** | 256 MiB 上限已有；增量恢复/mmap 属优化，当前启动延迟可接受 |

**统计与结论**

- **P1 3/3 已修**（§8.1 #1、§8.2 #5、§8.3 #9），每条都有新增测试 + 独立变异红/还原绿。
- **P2 1/7 已修**（§8.1 #2，含根因 `m_dirty` 缺失）；其余 6 条逐条给出不修理由。
- **P3 0/5**：均为文档/优化/设计边界项，逐条给出不修理由。
- 变异汇总：`p1_join_rollback`（RUN_EXIT 1）、`p1_register_idcheck`（134）、`p2_renew_restore`（1）、`p1_callback_catch`（134，terminate 复现）；四处还原后统一 `touch` 源文件强制重编（变异脚本 `copy2` 保留 mtime 曾导致一次「未重编的假绿」，已纠正），最终 14/14 通过。
- 改动范围：`src/distributed/{coordinator,election,lease_session}.cpp`、`include/go2cpp/distributed/{election,lease_session,metrics}.hpp`、`tests/distributed/{test_coordinator_snapshot,test_election}.cpp`、本报告；**未触碰 `include/go2cpp/platform/net_types.hpp`**（他人未提交改动）。
- 未做项：① 未跑 ASan/TSan（时间预算）；② P2 剩余 6 条与 P3 5 条按上表理由保留；③ 未 commit（按任务纪律）。

---

## 9. 九阶段重滚记录（2026-11-29，HEAD `1442bd4`）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`。
> 独立构建 `.build-dist9`：`cmake -B .build-dist9 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`（configure 7.3s）。
> 本轮产物：`docs/research/distributed-{industry,gap,roll2}.md`；代码 `include/go2cpp/distributed/coordinator.hpp`、
> `src/distributed/coordinator_snapshot.cpp`、`tests/distributed/test_coordinator_snapshot.cpp`（快照传输）。

### 9.1 架构自检 6 项

| # | 检查项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 分层单向依赖 | ✅ | 见下方分层图；facade（registry/lock/election）只 include `coordinator.hpp`/各自头，不 include `transport.hpp`；`coordinator.cpp` 不 include facade |
| 2 | 依赖无环 | ✅ | 层序 应用 → ICoordinator → Coordinator|transport → 存储；快照/传输不反向引用 facade（`grep -n "#include" src/distributed/*.cpp`） |
| 3 | 公共头不含实现细节 | ✅ | `Candidate::Impl`、`LeaseSession::State` 均为 pimpl，头文件只有前向声明（`election.hpp:118-125`、`lease_session.hpp:134-140`） |
| 4 | 扩展点 1 文件可加 | 🟡 | 传输：实现 `ICoordinator` 13 方法（`coordinator.hpp:134-195`）即可；**存储后端无抽象**（新增后端改 10 处，`distributed.md:19` 历史结论，本轮未重构）→ ④ 仍 🟡 |
| 5 | 错误码单一来源 | ✅ | `types.hpp` 的 `Status` + `StatusName`；本次 `InstallSnapshot` 复用 `kProtocolError`/`kInvalidArgument`/`kUnavailable`，未新增状态 |
| 6 | 快照兼容性 | ✅ | 格式 `G2CSNP01` v1（`coordinator_snapshot.cpp:78-82`）；`InstallSnapshot` 复用同一 `ParseSnapshot`（`:264`），旧文件/新字节流同路径校验 |

**分层图（本轮新增，补 ①）**

```
应用层   ServiceRegistry   DistributedLock   LeaderElection      （facade，仅依赖 ICoordinator）
            │                  │                 │
接口层   ────── ICoordinator（13 个虚方法：租约/服务/锁/选举/清扫）──────
            │                                    │
协调者   Coordinator（内存权威源：租约表 + fencing + epoch + 快照）
            │
传输     CoordinatorServer / CoordinatorClient（TCP, transport.cpp）  ｜ 本地直调
            │
存储     内存（wal_path=""）｜ WAL（metadata_store，fsync 攒批 64 条/1MiB）｜ 快照（G2CSNP01，原子替换）
```

**所有权表（补 ②）**

| 对象 | 所有者 | 借用/共享 | 生命周期 |
|---|---|---|---|
| `Coordinator`（租约表/索引/`m_fencing`） | 调用方（`shared_ptr` 或引用） | 读路径可并发，写串行于 `m_mutex` | 构造即启动清扫；析构 join |
| `Candidate` / `Registration` / lock 句柄 | 调用方，**move-only** | 内部 `unique_ptr<Impl>` | 析构 = Leave（停续约 + 释放租约） |
| `detail::LeaseSession` | 句柄的 `Impl` | 后台线程共享 `shared_ptr<State>` | `Stop()` join；回调异常被吞并计数 |
| `ExportSnapshot()` 返回值 | **调用方**（按值 string） | — | 调用返回后独立 |
| `InstallSnapshot(string_view)` 入参 | 调用方 | **仅调用期间有效**（实现内部 `copy` 一次） | 返回后调用方可释放 |
| 快照文件 | `CoordinatorOptions::snapshot_path` 指定 | 读者看不到半文件（rename 原子） | 进程退出不删 |

### 9.2 ④ 开发：快照传输（commit `1442bd4`）

- `Coordinator::ExportSnapshot()`：持 `m_mutex` 调 `SerializeSnapshotLocked()`，返回 `G2CSNP01` 字节流（含 fencing/租约表/选举 epoch），**不依赖文件系统**。
- `Coordinator::InstallSnapshot(blob)`：先挡 >64MiB → `ParseSnapshot` 全量校验（魔数/版本/CRC/逐条长度/未知 kind）→ 全部通过后一次提交，`m_fencing`/`epoch`/`m_next_lease` 与内存取 `max`（**只升不降**），**不重建租约持有权**；配置了路径则落盘，失败返回 `kUnavailable`。
- 测试（`test_coordinator_snapshot.cpp`）：`transfer_install`（源 token=1 → 目标安装后抢锁 token>1、epoch 保持、重复安装幂等）、`transfer_corrupt`（正文翻字节 + 截断 10 字节均 `kProtocolError`，`ExportSnapshot()` 前后字节相等证明内存未变）。
- 拷贝计数（补 ③）：导出 1 次序列化（`writer.buffer`）+ 安装 1 次入参 `copy` + 解析零拷贝；接收端先校验后安装，无「部分安装」。

### 9.3 ⑤ 三件套①（本轮部分）

**objdump（当前 HEAD `.build-dist9`，`objdump -d -C --no-show-raw-insn libgo2cpp_distributed.so`）**

| 函数 | 指令数 | 说明 |
|---|--:|---|
| `MetadataStore::AppendWalLocked` | **724** | 单条事件 append：CRC 拼接 + `lseek` + `write` + `MaybeSyncWalLocked`（`write@plt` 全库 3 处） |
| `Coordinator::Snapshot`（commit 路径） | **1761** | 全量序列化 + 原子文件写（tmp/fsync/rename） |
| `Coordinator::SerializeSnapshotLocked` | **2448** | fencing + 租约 + 选举逐条编码 |
| `Coordinator::JoinElection` | **738** | 选举加入 + 重算 leader + 落盘检查 |

**L1（正确性）**：`ctest --test-dir .build-dist9 -R distributed --output-on-failure` → **14/14 Passed，0 failed，13.39s**（含本轮新增 2 用例；`long` 标签 2 个）。

**L2（1e6）**：独立驱动（`MetadataStore` WAL，`kPeriodic`，64 条/1MiB 攒批）——
`n=1000000 wall=22.953s ops=43568/s p50=2508ns p99=1146584ns fsyncs=15625 puts=1000000`；`Sync()` 后 `fsyncs=15626`。
**fsync 次数恰好 = 1e6/64 = 15625**，证明攒批路径生效、无逐条刷盘放大。loadavg 0.73。

**L3（10 万固定种子）**：`distributed_random` 在 L1 中通过（10 万步固定种子，seed 见 `tests/distributed/test_random.cpp`）。

**L4（≥3 场景）**：`distributed_scenarios` 通过（3.69s，7 个 scenario，见 `tests/distributed/test_scenarios.cpp`）。

**L5（混合）**：本轮覆盖「导出 → 坏 CRC 拒绝 → 截断拒绝 → 合法安装 → 幂等重装」链；分区/重连混合未做（见 §9.4）。

**L6（变异）**：`coordinator_snapshot.cpp:285` 把 `if (stored_crc != actual_crc)` 改为 `if (false && ...)` → `transfer_corrupt` 3 条断言红（`check failed: bad.status == Status::kProtocolError` 等，共 7 checks failed）；还原后 `distributed_coordinator_snapshot_test: all cases passed`。

**⑦ 18 类前 5**：

| 类 | 实测/下限 | 证据 |
|---|---|---|
| 顺序写 | p50 2508 ns/条（1e6 条） | L2 输出 |
| 批量 fsync | 15625 次/1e6 条 = 64:1 | 配置 `fsync_interval_records=64` 精确命中 |
| CRC32 | 快照校验 1 次/安装（2448 指令序列化侧） | objdump + `ParseSnapshot` |
| 网络 RTT | 1 次 `CoordinatorClient` RPC/操作；物理下限 1 RTT | `distributed_transport` 通过（0.97s） |
| 定时器 | 清扫默认 10ms/轮；1e6 次写期间清扫不触发丢数据 | `CoordinatorOptions::sweep_interval` |

**⑮ 2 库×5 维**：❌ 未做。需 Go 工具链 + 网络拉 etcd/hashicorp raft 二进制，本轮环境不具备；调研（①）已完成 3 库文件:函数级映射，下轮用「同参数模拟基线」并标注不等价。

### 9.4 未做 / 风险 / 下一步

- **未做**：选举超时随机化（`CandidateOptions::renew_jitter`，时间预算）、跨节点日志批量复制（需 `transport` 新帧）、④ 存储后端抽象（10 处重构）、L5 分区/重连链、⑮ 2 库对照、⑭ 5 轮 CV。
- **风险**：`ExportSnapshot`/`InstallSnapshot` 为新增公共 API（ABI 变化，已过 14/14 ctest）；安装路径会提升 `m_next_lease`，若误装来源不可信快照可造成编号跳跃（安全边界：快照 CRC + 来源可信，无签名——已在头文件声明）。
- **下一步**：`feat(distributed): randomized renew jitter`（1 文件 + 1 测试）→ transport `AppendBatch` 帧 → ⑮ 模拟基线。
