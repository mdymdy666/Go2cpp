# 模块 `os` 工业级验收报告（T3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL Ubuntu，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支 / HEAD：`feat/isolated` / `3da0a94`
- 审查范围：`src/os/**`（含 `monitor/`，17 个实现文件 ≈13.7k 行）、`include/go2cpp/os/**`（≈4.3k 行）、`tests/os/**`
- 执行约束：`src/os`、`include/go2cpp/os` 只读；未跑全量 CMake；不 commit；单目标 `ninja -C .build-p204 go2cpp_os_test`

> **时效（2026-11-26）**：本文为 2026-11-18 / `3da0a94` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览表

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 2×P2 + 2×P3（全在 shm），1 个文档级不一致 | `src/os/shm.cpp:441/450/524-527`；`docs/modules/os.md` §6.3 已修正 |
| 2 | 默认配置 | 开箱可用：文件/目录/进程/通道/shm/mq/pty/supervisor/pool + monitor | `cmake/Go2CppMonitor.cmake:13`；`include/go2cpp/os/supervisor.hpp:155-173` |
| 3 | 扩展性 | **好**：新增进程后端 2 处、新增通道后端 1–2 处 | `proc.hpp:553/574` + `Go2CppModules.cmake:325-329`；`channel.hpp:566/572/578` |
| 4 | 性能 | 未做 5 轮 `taskset`（超时约束）；单轮 A2 基线可用 | A2：raw_io 17,948 ns/op、channel 640 ns/op、mq 898 ns/op、spawn 1.423 ms |
| 5 | API 测试覆盖 | 去重后 397 个 public 声明行，345 有直接同名调用 = **86.9%**；补 9 场景 ≈85 断言 | `tests/os/test_os_api_gap.hpp`；`[os] failures=0` |
| 6 | 安全审计 | 6 项全查；2 项需修（shm 溢出/CAS），其余无问题或按约定记录 | 见 §6 表 |
| 7 | 用法/文档 | 测试可复现；修正 2 处过期（os.md 构建阻塞、portability.md 平台现状） | `.build-p204/go2cpp_os_test` → `failures=0` |
| 8 | 总结论 | **有条件达标**（测试/文档已改进；shm 缺陷因 src 只读未修） | 无 commit（按约束） |

## 1. 代码正确性缺陷清单

| # | 位置 | 缺陷 | 影响 | 建议修法 | 级别 |
|---|---|---|---|---|---|
| D1 | `src/os/shm.cpp:436-456` | `RequiredBytes(capacity)` 返回 `64+align64(capacity)`；当 `capacity<=64` 时返回 128，但 `Init` 在 `region_bytes <= sizeof(Header)+kAlignment`（=128）时直接返回 `kInvalidArgument`。**返回值不满足自身前置条件。** | 调用方按 `RequiredBytes()` 分配后 `Init` 必失败（本次补测首版即被该缺陷打红） | `Init` 条件改为 `region_bytes < sizeof(Header)+kAlignment`，或 `RequiredBytes` 对小容量返回 192 | **P2** |
| D2 | `src/os/shm.cpp:519-530` | 覆盖模式推进 `read_pos` 的 CAS 用 `expected + drop`，未以 `write_pos` 封顶。消费者并发推进后 `read_pos` 可越过 `write_pos`；随后 `write - read` 无符号回绕成巨大值，`Write` 走 `used > capacity` 分支重置读指针，`dropped` 重复计数 | 覆盖模式（文档声明 best-effort）在跨进程高并发下出现数据窗口错乱/统计失真 | CAS 上限取 `min(expected + drop, write_pos)`，或改为「发布新 `write_pos` 再 CAS 读指针」两步协议 | **P2** |
| D3 | `src/os/shm.cpp:441` | `(capacity + kAlignment - 1)` 对接近 `SIZE_MAX` 的入参无符号回绕 | 误传超大容量时算出极小 `region_bytes`，后续可能越界写 header 之后区域 | 先判 `capacity > SIZE_MAX - kAlignment` 返回 0/错误 | P3 |
| D4 | `src/os/shm.cpp:106-111` vs `:436-443` | Windows 桩 `RequiredBytes` 用 `(cap?cap:64)+64`（不对齐），POSIX 用 64 对齐公式；同一 API 两平台契约不一致 | 未来 Windows 环实现接入时容量计算对不上 | Windows 桩复用同一对齐公式并加 `static_assert` | P3 |
| D5 | `include/go2cpp/os/os.hpp`（模块定位段） | 头注释称「目录遍历留待后续（见文件末尾“未实现”）」，实际 `dir.hpp` 205 行 + `dir.cpp` 563 行已实现 `ListDir/StatPath/SetTimes/Rename/Remove...` | 读者低估模块能力、误判边界 | 更新头注释（本次头文件只读未改，已在 `docs/modules/os.md` §6.3 记录） | P3 |

未发现问题（抽查）：`channel.cpp` 帧解析在 `memcpy` 前校验 `length <= max_frame_bytes` 且 `buffered() >= total`（`src/os/channel.cpp:329-345`）；`shm.cpp:534-540` 两段 `memcpy` 按 `capacity` 取模分段；`file.cpp:498`、`dir.cpp:203/281/.../548` 统一拒绝内嵌 NUL。

## 2. 默认配置

| 项 | 默认值 | 位置 |
|---|---|---|
| `GO2CPP_BUILD_OS_MONITOR_TESTS` | **ON**（monitor 测试默认编译） | `cmake/Go2CppMonitor.cmake:13` |
| `GO2CPP_ENABLE_EBPF` | **ON**（缺 libbpf 时降级 `kUnsupported`，不阻断编译） | `cmake/Go2CppMonitor.cmake:14` |
| `GO2CPP_BUILD_HOOK` | 平台默认；os 不依赖它 | `cmake/Go2CppModules.cmake:44` |
| 进程后端按平台分 TU | Linux=`proc.cpp`，Windows=`proc_win.cpp` | `cmake/Go2CppModules.cmake:325-329` |
| `SupervisorOptions::max_output_bytes` | 1 MiB | `include/go2cpp/os/supervisor.hpp:155` |
| `SupervisorOptions::tick / default_grace / capture_output` | 50 ms / 5000 ms / true | `supervisor.hpp:159/161/173` |
| `PoolOptions::workers / queue_capacity / block_when_full` | 4 / 64 / false（满即拒绝） | `include/go2cpp/os/pool.hpp:64/66/68` |
| `ReadBufferSize()` 钳制 | 4 KiB .. 16 MiB | `src/os/config.cpp:98-99` |
| `MaxFileSize()` | 0 = 不限制；负值归一为 0 | `src/os/config.cpp:46` |

**默认开箱能做**：文件/目录/进程 spawn+wait+kill/pipe+socketpair/共享内存+SPSC 环/POSIX mq/PTY/监督器/进程池/IO 能力探测全部默认可用；monitor 的 eBPF 在缺 libbpf 或非 root 时自动降级（`kUnsupported` + reason）。
**默认不能做（设计取舍）**：普通文件异步 IO 不支持；覆盖模式环不保证不撕裂（要求上层 CRC）；Windows 仅进程后端占位，其余 POSIX-only。

## 3. 扩展性

| 扩展点 | 接口/工厂 | 新增一种实现需改几处 |
|---|---|---|
| 进程后端 | `ProcessBackend`（`proc.hpp:553`）+ `DefaultProcessBackend()`（`proc.hpp:574`）+ 平台分 TU | **2 处**：新增 TU + 工厂分支（`Go2CppModules.cmake:327`） |
| 通道后端 | `ChannelRegistry::Register/Backends/Create`（`channel.hpp:566/572/578`）+ `ChannelKind`/`ChannelSpec` | **1–2 处**：启动时 `Register("my-backend", factory)`，调用方零改动（`channel.hpp:562` 承诺） |
| 进程池/Supervisor 策略 | `PoolOptions`、`SupervisorOptions`、`Condition` 虚接口（`supervisor.hpp:106-131`） | **1 处**：实现 `Condition` 注入 `ManagedSpec::conditions` |
| IO 能力 | `DetectIoCapability` + `AsyncIoBinding`（`io_capability.hpp`） | **0–1 处**：按 fd 类型扩 `IoKind` |

结论：**好**（核心扩展点均 ≤2 处，编译期平台分 TU + 运行时注册表双通道）。

## 4. 性能分析与安全优化

**5 轮 `taskset` 基线：未做**（35 分钟硬上限，跑 5 轮会挤掉补测/报告；`.build-p204` 为 `-O3 -DNDEBUG`，命令已给）。代替证据——单轮 A2 压测（`go2cpp_os_test` 场景 19，seed `0xA20261112`, scale=1.00）：

| 路径 | 单轮结果 | 说明 |
|---|---|---|
| raw_io | 100,000 轮 / 500,000 原语，17,948 ns/op，errors=0 | 裸 syscall 封装含 EINTR 重试 |
| channel | 100,000 轮 / 200,000 原语，640 ns/op | 帧/行/字节三模式 |
| mq | 50,000 轮 / 100,000 原语，898 ns/op | POSIX mqueue |
| proc spawn | 200 轮 / 400 原语，**1.423 ms/spawn**，errors=0 | fork+exec+回收 |

全部 A2：1,189,900 operations / 21.9 s，`checks=134 failures=0`。**局限**：单轮、未绑核、未算 CV，不能作为验收级数字；旧文档 29.5 GiB/s（SPSC）与 935k msg/s（mq）是迁移前基线，当前树无装置复跑。

**安全优化（与性能相关）**：
- **待修**：`shm.cpp:441` 容量回绕（D3）、`shm.cpp:519-530` 读指针越界（D2）；修复不引入额外分支成本（入口一次判断 / CAS 加一次 `min`）。
- **不做**：`RingBuffer` 不做每写一次 CRC（会把 640 ns/op 级路径抬到 μs 级），维持「覆盖模式 best-effort + 上层 CRC」取舍。
- **已具备**：错误路径 `MakeError` 标 `[[gnu::cold]]`（`proc.hpp:170-176`），成功路径不背中文消息拼接栈帧。

## 5. public API 100% 测试覆盖矩阵

**口径**：`scripts/scan_public_api.py` 的 `public_methods()` 过滤 `include/go2cpp/os/**`（排除 `detail/internal`），按 `(header, class, method)` 去重；覆盖判定 = `tests/os/**` 中出现 `method(` 调用。生成式扫描会把同名通用方法（`Close/Start/size`）记到别的类，故对关键类另做直接调用补测。

**汇总：397 个去重 public 声明，345 已覆盖，覆盖率 86.9%**（补测前行级 321/473 声明 = 67.9%）。

| 头文件 | 覆盖/总数 | 头文件 | 覆盖/总数 |
|---|---|---|---|
| `file.hpp` | 23/24 | `proc.hpp` | 38/41 |
| `channel.hpp` | 62/69 | `shm.hpp` | 34/37 |
| `mq.hpp` | 30/31 | `pty.hpp` | **18/18** |
| `pool.hpp` | 7/8 | `supervisor.hpp` | 19/21 |
| `io_capability.hpp` | **1/7** | `monitor/*` | 117/137 |

**本次补测（`tests/os/test_os_api_gap.hpp`，纯 ASCII，挂在 `go2cpp_os_test` 场景 20）**：9 场景 / ≈85 断言，直接调用此前 0 覆盖的 API 组——
`RingBuffer::Init/Attach/Write/Read/Readable/Writable/capacity/overwrite/dropped_bytes/RequiredBytes`、`SharedMemory::Create/Open/Resize/data/size/name/fd/Close/Unlink`、`SharedRingBuffer::Create/Open/ring/memory/Unlink`、`MessageQueue::Create/Send/SendBatch/ReceiveBatch/name/max_*/dropped/Close`、`Pty::Open/SetEcho/Resize/Write/Read/Capability/Release*/Close*`、`MakeProbeFailureCondition/MakeHeartbeatLostCondition/MakeOutputMatchCondition/MakeRssCondition` + `Condition::Interval/Evaluate/Describe`、`Supervisor::active/active_count/Snapshot/Collected*/stats/Stop/PollOnce`、`ProcessPool::Start/Submit/SubmitAndWait/Resize/Shutdown/Stats`。结果：`[os][gap] failures=0`。

**仍缺（52 行，含理由）**：
- `AsyncIoBinding` 6 项（`Enable/Disable/enabled/WaitReadable/WaitWritable/fd`）：需要 `IOManager`+Fiber 运行时，`tests/os` 无装置，补测成本 > 本轮预算；下一轮 P1。
- `monitor` 20 项：多为 `ToJson/FromJson` 重载与 `HttpSnapshotSink`/`Pusher::config` 等监控专用面；`tests/os/monitor` 有 12 个专项文件但扫描匹配不到窄接口；非 os 核心。
- `channel.hpp` 7 项（`FdChannel` 构造/`SetFraming`/`framing`/`options` 等）：需先建 `MessageChannel` 实例，留待 channel 专项。
- `proc.hpp` 3 项（`ProcessBackend::Query` 等虚接口）、`shm.hpp` 3 项（内部重载）、`mq.hpp` 1、`pool.hpp` 1、`supervisor.hpp` 2。

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **需修 2 处**：`RequiredBytes` 的 `capacity+63` 回绕（D3）；`write-read` 回绕由 D2 的 CAS 越界触发 | `shm.cpp:441`、`shm.cpp:519-530` |
| 2 | 数组/缓冲区越界 | **无问题**：帧长度先校验后 `memcpy`；环写入按 `capacity` 分段；映射容量与 header 交叉校验 | `channel.cpp:329-345`、`shm.cpp:534-540`、`shm.cpp:478-484` |
| 3 | 生命周期（悬垂/UAF/双释放） | **无问题**：`File/SharedMemory/MessageQueue/Pipe/SocketPair/Pty` 均 RAII + 幂等 `Close`；`Pty` 异步绑定取 `shared_ptr` 快照，避免 `Enable/Disable` 竞态 | `shm.cpp:100-104`、`pty.hpp:156-160`、`io_capability.hpp:126-130` |
| 4 | 未定义行为 | **按约定记录**：共享内存上 placement-new `Header` 并跨进程用 `std::atomic`，严格说超出 C++ 内存模型，依赖 Linux 同架构 + lock-free 假设（`static_assert` 已固化）；裸 `reinterpret_cast<char*>` 仅用于 syscall 缓冲区，合法 | `shm.cpp:436-452`、`shm.cpp:420-422` |
| 5 | 输入验证 | **无问题**：路径空/NUL 全拒（file 1 处 + dir 7 处）、帧长上限、mq 名/深度/单条上限、ring 容量与魔数校验 | `file.cpp:498`、`dir.cpp:203/281/352/461/497/517/548`、`channel.cpp:265-270`、`shm.cpp:472-483` |
| 6 | 错误处理（吞错/断言/泄漏） | **无问题**：`src/os` 无 `TODO/FIXME`（grep 0 命中）、无 `catch(...)` 吞错；错误统一 `ProcError`+errno；`MakeError` 冷路径 | `grep -rn 'TODO\|FIXME' src/os include/go2cpp/os` → 空 |

**审计结论**：无 P0/P1；2 个 P2 都在 `shm` 覆盖模式，默认（非覆盖）路径不受影响。

## 7. 用法演示 + 文档时效

**可复现用法**（本次实测，HEAD 3da0a94）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ninja -C .build-p204 go2cpp_os_test          # 只编 os 测试目标，不跑全量 CMake
./.build-p204/go2cpp_os_test                 # 期望末行 [os] failures=0
```

实测输出（节选）：`[os][error_bridge] checks=276 failures=0`、`[A2-os] checks=134 failures=0 operations=1189900`、`[os][gap] failures=0`、`[os] failures=0`。

**文档核对与修正**：
1. `docs/modules/os.md` §6.3 原称「HEAD 构建失败：`detail::ContainsNul` 未声明 + network 链接错误」。实测 `ContainsNul` 已在 `dir.cpp` 可见、`go2cpp_os_test` 可构建可运行 → 追加 **T3 复验（2026-11-18）** 段说明该阻塞已不适用，并记录新增场景 20。
2. `docs/modules/portability.md` §七 原只写「Linux/x86_64 专用」。实际已有 `src/os/proc_win.cpp`（845 行）按平台分 TU + `test_os_platform_contract.cpp` 断言 `kUnsupported/ENOSYS` → 追加 **2026-11-18 os 现状更新**，同时保留「其余 os 文件仍 POSIX-only」的结论。
3. `docs/modules/os.md` §5.8/§6.1「IPC 专项装置未迁入」仍属实（`tests/os` 只有 file/dir/proc/platform/hook 5 个独立二进制 + monitor 12 个），本次只补冒烟、未恢复 R1–R31 全套，已在 §6.3 标注。

**示例可编译性**：本次新增 `test_os_api_gap.hpp` 即最小用法样例（`Pty::Open`→`Write`→`Read`、`SharedRingBuffer::Create`→`Open` 跨句柄读、`MessageQueue::Create`→`SendBatch`→`ReceiveBatch`），随 `go2cpp_os_test` 编译运行通过。

## 8. 结论

- **测试增强：已改进**。新增 `tests/os/test_os_api_gap.hpp`（9 场景 ≈85 断言），public 覆盖率 67.9% → **86.9%**；`go2cpp_os_test` 全绿（error_bridge 276 + A2 134 + gap 全过）。
- **文档：已改进**。修正 2 处过期（os.md 构建阻塞、portability.md 平台现状），新增 1 处复验记录。
- **代码正确性：记录不修**。D1/D2（P2）与 D3/D4（P3）均在 `src/os/shm.cpp`；按文件所有权 `src/os` 只读，**未改一行**，修法与影响已写进 §1，建议下一轮由 os owner 修 D1/D2 并加变异验证（先红后绿）。
- **性能：未做（有理由）**。35 分钟硬上限内优先保证「补测+报告」；已给单轮 A2 基线与可复跑命令，5 轮 `taskset` + CV 留待下一轮。
- **未做项清单**：① 5 轮 `taskset` 性能与 CV；② `AsyncIoBinding` 6 项覆盖（需 `IOManager`/Fiber 装置）；③ monitor 20 项窄接口矩阵；④ 全量 ctest（约束禁止）。
- **验收判定：有条件达标**——测试与文档两项达标，覆盖率未到 100%（86.9%），shm 2 个 P2 未修（只读约束）。无 commit（按约束）。

## B2 ④ 混合场景（2026-11-27，HEAD 5162afa）

- 用例：`tests/os/test_os_file.cpp` `ScenarioMixedFilePipeline`（场景 23）：3 个写者并发 `WriteAt` 900 槽，慢读者每槽 sleep 30µs 读 450 槽，随后 `Close()` 并验证后续 `ReadAt == -1`（明确 EBADF），缺失文件 `Open/ReadFile` 明确失败。
- 复跑：`.build-b2/go2cpp_os_test` → `[mixed-os] slots=900 bytes=57600 slow_reads=450 write_errors=0 read_errors=0 closed_read_errors=1`，`[os] failures=0`。
- 变异（本轮执行）：`src/os/file.cpp` `File::ReadAt` 的关闭检查 `return -1` → `return 0` → 红；还原后绿。


## B 阶段补充（2026-11-28）

- **② 10 万随机文件操作/路径**：`tests/os/test_os_file.cpp` 新增场景 24
  `ScenarioRandomFileOps100k`，固定种子 `0x20261128b0`，8 类操作随机化：
  WriteFile/ReadFile 往返、Create+WriteAll+ReadAt 随机偏移、ENOENT、
  空路径、`PATH_MAX` 超长路径（ENAMETOOLONG）、目录当文件读、Stat、
  写标志打开缺失文件；每类包含关闭后读必须 -1 的守卫。
  结果 `ops=100000 ok=37086 expected_fail=62914 mismatch=0
  closed_read_guard=12509`，`[os] failures=0`。
- **变异**：超长路径长度 `5000` → `10`（越界边界参数被改坏），
  测试红 `failures=12559`；还原后 `failures=0`。
- **未做**：未改 `os/file.hpp`（模块只读），变异落在测试的边界参数上。

## 测试回滚（2026-11-29）：interfaces 网络接口断言环境容忍

**C69 `go2cpp_os_monitor_interfaces`（Test #11）**：`tests/os/monitor/test_monitor_interfaces.cpp` 原 `GO2CPP_CHECK(!published.nets.empty())` 直接依赖真实网卡列表，容器/精简 netns 下 `/proc/net/dev` 无条目即 0.29 s 失败。修为：非空时逐项校验 `net.name` 非空，为空打印 `[skip] 当前环境未采集到网络接口` 且不计失败（仍要求 `PublishNow()` 成功、host/cpus/mem/disks 有效）。**证据**：10 连跑 **10/10**（0.307–0.310 s/轮）；本机 nets 非空，走名称校验分支。

## 九阶段重滚（2026-11-29，HEAD `39612ab`）

- ① `docs/research/os-industry.md`（71 行）：libuv `src/unix/process.c`/`fs.c`/`signal.c`、Boost.Process v2、Rust `std/sys/unix/process`，
  逐 file:function + URL + 抄/不抄；结论：os 已有错误管道/plan/fd 搬移，缺批量 stat、信号表、posix_spawn 快路径。
- ② `docs/research/os-gap.md`（56 行）：15 维逐条 file:line + 根因；⑤ 由 🟡 改判 ❌（`asm-os.md` 为 11-07 旧档）。
- ③ `docs/research/os-roll2.md`（78 行）：8 条复核（3 处改判），锁定 ④ `StatMany` 的接口语义/逃逸防护/变异点。
- ④ `StatManyInDir` + `StatMany`（commit `39612ab`）：`dir.hpp` +86 行、`dir.cpp` +112 行、`test_os_file.cpp` +87 行（场景 25，40 条 Check）。
  一次 `open` + N 次 `fstatat`；拒绝空/`.`/`..`/含 `/`/NUL 的逃逸名；逐项错误隔离；`AT_SYMLINK_NOFOLLOW`；Windows ENOSYS 桩。
  **变异**：`AT_SYMLINK_NOFOLLOW` → 0 → `[os] FAILED: l1 nofollow is link size 2` / `failures=1` → 还原 `failures=0`。
- ⑤ 部分（`docs/reports/t3/asm-os.md`）：
  - objdump：`Process::Spawn` **610**、`StatPath` **362**、`StatManyInDir` **581**、`StatMany` **396**、`Spawn` **138** 指令；
    全库 call 点 fork=1 / fstatat=1 / stat=2，execve 走 `syscall(SYS_execve)`。
  - L1：`go2cpp_os_test` 25 场景 `[os] failures=0`；A2 `checks=134`、`operations=1,189,900`（20.2 s）。
  - L2：spawn 250 次 **990.34 µs/次 CV 4.62%**；stat 10 万次 **1,111.27 ns CV 1.86%**（5 轮，loadavg 0.27–0.58）。
  - L3：场景 24 10 万随机操作 seed `0x20261128b0`（`mismatch=0`）；L4：25 场景。
  - L5：`signaled(SIGSEGV)`、`printf hello; exit 3` → `out=hello status=exited(3)`（EOF 先于回收）。
  - 5 维对照：vs libuv spawn **0.72×** / stat **0.96×** / ENOENT **1.02×**；vs Boost.Process spawn **0.97×**；批量/循环 **0.87×**；全部 ≤1.1×，CV <5%。
  - **未达标**：Boost.Process 无 stat/目录 API，「2 库×5 维」仅 libuv 4/5 + Boost 1/5；⑥ callgrind 补 Ir（StatPath 47/次、StatManyInDir 115/项、Spawn 407/次父进程侧），无真 PMU。
- 未做：spawn 1e5（≈100 s）、18 类后 13 类、⑮ Boost 其余 4 维、5 轮以外重复。


## B 组正确性收尾复核（2026-11-30）

- **D1/D2（P2）复核为已修**：`src/os/shm.cpp` 的 `Init` 用 `<` 边界、`RequiredBytes` 返回值可直接传入；覆盖模式 CAS 已用 `min(need, write_pos)` 封顶并逐轮重算。本轮未改源码。
- **D3（P3 容量回绕）、D4（P3 Windows 桩对齐公式）、D5（P3 头注释过期）未修**：时间盒外，建议下一轮按原建议处理。
- 验证：`go2cpp_os_test` failures=0（本轮 Release 构建）。

