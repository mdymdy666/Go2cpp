# os 三件套①（2026-11-29，HEAD `39612ab`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp`。
- 环境：WSL2 Ubuntu，`/proc/loadavg` 0.27–0.58（5 轮期间），`.build-os9`（Release，gcc 13），未绑核（容器内无 `taskset` 独占核）。
- 产物：`tests/os/bench_os_syscalls.cpp`（独立 main，手工编译）、`tests/os/probe_os_l5.cpp`（一次性探针，不入库）、
  `include/go2cpp/os/dir.hpp` + `src/os/dir.cpp` 的 `StatManyInDir/StatMany`（④，commit `39612ab`）。

## 1. 架构 4 项 + 自检 6 项

### 1.1 分层与依赖方向（无环）

```
monitor/（eBPF/HTTP 快照）        supervisor / pool（策略、配额、重启）
        │                                   │
        └──────────────┬────────────────────┘
                       ▼
   Process（生命周期/信号/stdio）   Channel/MQ/SHM/Pty（IPC 句柄）
                       │
                       ▼
   File / Dir（按 fd / 按路径）  ←  dir 只依赖 file 的 FileStatus/OsError
                       │
                       ▼
   raw_syscall.hpp / raw_io.hpp（syscall 封装、EINTR 重试）
```

依赖方向单向向下；`dir` 不依赖 `proc`，`file` 不依赖 `dir`；`os.hpp` 仅聚合。无环（`grep -n '#include "go2cpp/os/' src/os/*.cpp` 人工核对）。

### 1.2 所有权/借用（8 行）

| 对象 | 持有者 | 借用/弱引用 | 失效点 |
|---|---|---|---|
| `File` | 调用方 | 无 | `Close()`/析构；之后读写 EBADF |
| `Process` | 调用方 | 无 | `Wait` 后 `Kill` 返回 ESRCH；析构不隐式 wait |
| `MessageChannel` | `Process` 的 `Impl` 独占 | `stdin/stdout/stderr_channel()` 返回引用 | `CloseChannels()` 后读写 `kClosed` |
| `SharedMemory` | 调用方 | `SharedRingBuffer::ring()` 借用 | `Unlink` 只删名字，映射活到 `Close` |
| `MessageQueue` | 调用方 | 无 | `Close` 幂等 |
| `Pty` | 调用方 | `AsyncIoBinding` 持 `shared_ptr` 快照 | `Release*/Close*` 幂等 |
| `Supervisor/Pool` | 调用方 | `ManagedSpec` 值拷贝 | `Stop/Shutdown` 后 `Submit` 拒绝 |
| `StatBatchEntry`（新增） | `out` vector 独占 | 无（`struct stat` 按值） | 随 vector 生命周期 |

### 1.3 拷贝次数（实测口径）

- `Spawn`：`ProcessOptions` 按 `const&` 传入，但 `argv/env` 每个元素一次 `std::string` 构造；fork 前再建 `char*[]`（`proc.cpp:723` 附近）。
  一次 spawn 的字符串拷贝 ≈ argv 元素数 + env 元素数（继承环境下 env 只建指针，不拷贝值）。
- `StatManyInDir`：`names` 每项一次 `std::string` 拷贝进结果（`name` 回传），`out` 一次 `reserve`；**无路径字符串拼接**（相对 `fstatat`）。
  `StatMany` 每项一次 `path` 拷贝 + 一次 `StatPath`（内部 `path.c_str()` 无额外拷贝）。
- 未用 malloc 计数实测（时间预算），按代码路径计；③ 报告里标「估算」。

### 1.4 扩展点计数

| 扩展点 | 接口 | 新增一种实现改动处数（已核） |
|---|---|---|
| 进程后端 | `ProcessBackend`（`proc.hpp:553`）+ `DefaultProcessBackend()`（`:574`）+ 平台 TU | **2 处** |
| 通道后端 | `ChannelRegistry::Register`（`channel.hpp:566/572/578`） | **1–2 处** |
| Supervisor 条件 | `Condition` 虚接口（`supervisor.hpp:106-131`） | **1 处** |
| 批量 stat（新增） | `StatManyInDir`/`StatMany` 两个自由函数，无注册表 | **0 处**（新增能力不扩展旧实现） |

### 1.5 自检 6 项

| # | 检查 | 结论 |
|---|---|---|
| 1 | 分层是否无环 | ✅（上图，只向下依赖） |
| 2 | 公共头是否泄漏平台类型 | 🟡 `struct ::stat`/`mode_t`/`pid_t` 直接暴露（POSIX-only 约定，windows 桩在 `dir.cpp`/`proc_win.cpp`） |
| 3 | 所有权是否成表 | ✅ 1.2 |
| 4 | 错误模型是否统一 | ✅ `FileStatus`（os errno）与 `Result<T>/ProcError`（proc）两套，边界清晰 |
| 5 | 扩展点是否 ≤2 处 | ✅ 1.4 |
| 6 | 新增 API 是否有 Windows 桩 | ✅ `dir.cpp` 的 `StatManyInDir/StatMany` 返回 `ENOSYS` |

## 2. objdump 指令数（`libgo2cpp_os.so`，Release `-O3`）

| 符号 | 指令数 | `.text` 字节 |
|---|--:|--:|
| `go2cpp::os::StatPath` | **362** | 0x5b3 |
| `go2cpp::os::StatMany` | **396** | 0x675 |
| `go2cpp::os::StatManyInDir`（新增，④） | **581** | 0x995 |
| `go2cpp::os::Spawn`（自由函数，转发） | **138** | 0x21b |
| `go2cpp::os::Process::Spawn`（fork/exec 主路径） | **610** | 0xc22 |

- 全库 call 点：`fork` 1、`fstatat` 1、`stat` 2（stat+lstat）；`execve` 0 —— 走 `syscall(SYS_execve)`（`proc.cpp:842`），不经 libc PLT。
- **无前后对比**：`StatMany*` 是新增符号；旧档 `docs/reports/asm-os.md`（11-07）只有 4 处 `objdump` 关键词、无本 HEAD 数据。
  倍数关系可参考：批量 N 项时 `StatManyInDir` 固定 581 + N 次 libc `fstatat`，`StatPath` 每项 362 指令。

### 2.1 callgrind Ir（⑥ 的替代证据，无 PMU）

`valgrind --tool=callgrind` 跑 `probe_os_ir`（1000 次 `StatPath` + 10×100 项 `StatManyInDir`；另 2 次 spawn）：

| 路径 | 执行 Ir | 口径 |
|---|--:|---|
| `StatPath` | **47 / 次** | 函数自身执行指令（静态 362 条中只走到成功路径） |
| `StatManyInDir` | **115 / 项** | 10 次调用共 1,000 项；含 name 拷贝 + `fstatat` + push |
| `Process::Spawn` | **407 / 次** | **仅父进程侧**；fork 子进程与 execve 不在父进程统计内（callgrind 限制） |

总 Ir：stat 场景 5,724,372、spawn 场景 5,457,234（含动态链接/启动）。**这是 L2 模拟值，不是 PMU**；
WSL2 `perf_event_paranoid=2` 下不可得真 PMU，报告按「替代证据」记，不与工业库 Ir 直接比。

## 3. L1 / L2 / L3

| 等级 | 内容 | 数字 |
|---|---|---|
| L1 | `go2cpp_os_test`（25 场景） | `[os] failures=0`；A2 单轮 `checks=134`、`operations=1,189,900`、20.2 s |
| L2 | spawn | 5 轮 × 50 次 = **250 次** spawn，中位 **990.34 µs**、CV 4.62%（未做 1e5：1e5×1 ms≈100 s，超本轮预算，用 stat 补规模） |
| L2/L3 | stat | 5 轮 × 2 万 = **10 万次** `StatPath`，中位 **1,111.27 ns**、CV 1.86% |
| L3 | 随机 10 万 | `ScenarioRandomFileOps100k`（seed `0x20261128b0`），`mismatch=0`（旧记录复跑仍绿，见 `go2cpp_os_test` 场景 24） |

## 4. L4 场景（≥3）与 L5 混合

- L4：25 个场景（`test_os_file.cpp:1302 main`），含小/大/空文件、ENOENT、关闭后 EBADF、并发 pread、混合管线、随机 10 万、批量 stat。
- L5（`probe_os_l5`，HEAD `39612ab` 编译运行）：

```
[l5] crash ok=1 status=signaled(SIGSEGV)
[l5] eof out=hello status=exited(3)
```

  覆盖：① 子进程被 `SIGSEGV` 杀死 → `signaled(SIGSEGV)`；② `exit 3` + stdout 管道读到 EOF → `out=hello status=exited(3)`；
  ③ 正常 spawn/回收（bench 250 次全成功）。**未覆盖**：超时阶梯（`Run` 的 TERM→KILL）与 PTY 混跑。

## 5. L6 变异（④ 新增代码）

| 步骤 | 操作 | 输出 |
|---|---|---|
| 改坏 | `src/os/dir.cpp:633` `follow_symlink ? 0 : AT_SYMLINK_NOFOLLOW` → `0` | — |
| 红 | `cmake --build .build-os9 --target go2cpp_os_test` + 运行 | `[os] FAILED: l1 nofollow is link size 2`；`[os] failures=1` |
| 还原 | 恢复 `AT_SYMLINK_NOFOLLOW`；`grep -c MUTATION` = 0 | `[statmany] names=8 results=2 failures=0`；`[os] failures=0` |

## 6. 18 类对照前 5 类 + 物理下限

| # | 类 | os 入口 | 实测 | 物理下限（推导） |
|---|---|---|---|---|
| 1 | 进程启动 | `Process::Spawn` | 610 指令 + 990 µs | 1×`clone`/`fork` + 1×`execve` + 若干 `pipe2/fcntl/dup3`；syscall 数不能低于 3 |
| 2 | 进程回收 | `Process::Wait` | 610 中的 wait 段 | 1×`wait4`（阻塞）；不可再少 |
| 3 | 路径 stat | `StatPath` | 362 指令 / 1,111 ns | 1×`stat` 或 `lstat`；内核路径解析是下限 |
| 4 | 批量 stat | `StatManyInDir` | 581 指令 / 974 ns/项 | **N×`fstatat`**，不是一次 syscall；下限 = N（目录 open 摊薄） |
| 5 | 目录遍历 | `ReadDir` | 未单测指令 | 1×`open`+`getdents64`×⌈entries/32⌉ + `close` |

**未能给「前后指令数」的类**：18 类中的 6–18（信号、PTY、SHM、MQ、socketpair、fd 传递等）本轮未做；不编造。

## 7. 5 维 × 2 库（libuv / Boost.Process）

同机探针 `boost::process::system`（v1，`/usr/include/boost/process.hpp`）+ `uv_spawn`/`uv_fs_stat`；
进程启动都是「继承 stdio + spawn + wait」同口径。

| 维度 | os | libuv | Boost.Process | os/libuv | os/Boost | ≤1.1× |
|---|--:|--:|--:|--:|--:|---|
| spawn（µs） | 990.34 | 1,372.14 | 1,021.34 | **0.72×** | **0.97×** | ✅ |
| stat（ns） | 1,111.27 | 1,152.09 | N/A（无 stat API） | **0.96×** | — | ✅ |
| ENOENT（ns） | 829.19 | 809.17 | N/A | 1.02× | — | ✅ |
| 批量 stat（ns/项，100 项） | 974.15 | N/A（无批量 API） | N/A | 自对照 loop 1,117.88 → **0.87×** | — | ✅（自对照） |
| 稳定性 CV | spawn 4.62% / stat 1.86% | spawn 6.89% / stat 1.87% | spawn 3.75% | — | — | ✅（<5%） |

- **结论**：可测维度全部 ≤1.1×（0.72/0.96/1.02/0.97），CV 均 <5%。
- **未达标项（如实）**：**「2 库 × 5 维」不成立**——Boost.Process 是进程库，没有 stat/目录 API，5 维里只能覆盖 spawn（1/5）；
  libuv 覆盖 4/5（无批量 stat）。不把 std::filesystem 冒充 Boost 的 stat 维。
- 环境限制：无 `perf_event`（WSL2），本表为 `steady_clock` 墙钟 + 5 轮中位；未绑核，loadavg 0.27–0.58。

## 8. 结论与未做

- ⑤ 部分达成：架构 4 项 + 自检 6 项、objdump（5 符号）、L1/L2/L3、L4、L5（崩溃/信号/EOF）、L6 变异、18 类前 5、
  libuv 4 维 + Boost 1 维且 ≤1.1×。
- **未做**：⑮ 的 Boost 其余 4 维（库无 API）；spawn 1e5（≈100 s）；18 类后 13 类；5 轮以外重复（只 5 轮）。
  ⑥ 已用 callgrind 补执行 Ir（§2.1），但无真 PMU。
