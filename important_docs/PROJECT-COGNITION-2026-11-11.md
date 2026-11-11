# Go2cpp 项目初始映像（2026-11-11 · 接手基线）

> **定位**：接手 agent 的**唯一事实入口**。读完这一篇就能开工；每条结论带复跑命令或 `文件:行`。
> **替代**：`docs/plans/project-cognition-2026-11-08.md`（那份基线是 HEAD `152b6c7`，已过时 200+ 提交）。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`。**判据只有一条**：`git rev-parse --show-toplevel`。
> **HEAD**：`da81ee2`（2026-11-11 16:53 实测）。
> ⚠️ `E:\CodexWorkspace\Go2Cpp` 是同名旧副本，**没有 `.git`**；它的 `src/` 内容不同（`kv.cpp` md5 都不同），
> **在那边改代码 = 改了不生效**，且不会报任何错。路径长得像、目录内容像，都**不是**判据。

---

## 0. 开工前三条判据（不许猜）

```bash
cd /UserData/CodexWorkSpace/Go2cpp && git rev-parse --show-toplevel   # 必须是 /UserData/CodexWorkSpace/Go2cpp
git log --oneline -1                                                  # 必须能对上父 agent 给的 HEAD
git status --short                                                    # 必须知道有哪些「别人的未提交改动」
```

**2026-11-11 实测的工作区状态**（我接手时就这么脏，不是我的改动）：

| 文件 | 状态 | 归属 |
|---|---|---|
| `collab/jinshan-requests.md` | M（+221 行，需求清单 v2） | 前一位 agent 未提交 |
| `include/go2cpp/json/parser.hpp` | M（+20 行） | 前一位 agent 未提交 |
| `include/go2cpp/json/view.hpp` | M（+3−2） | 前一位 agent 未提交 |
| `tests/bench/gen/tools_bench.pb.cc` 等 3 个 | ??（未跟踪） | 生成物/临时文件 |

**规则**：提交时必须 `<具体文件>`，不许 `git add -A` / 裸 `git commit`；这 3 个 M 不是我的，**不要碰**。

---

## 1. 项目是什么（一句话 + 与 Go 的三个根本差异）

**Go2Cpp = 把 Go 的并发模型（GMP + 有栈协程）带到 C++17。**
核心卖点一句话：**C++ 也能 `go func()`** —— `read()` 看起来是同步阻塞调用，实际自动 park 协程、让出 worker 线程。

与 Go 的差异**是所有设计约束的源头**（`codex.md` §0）：

| 维度 | Go | Go2Cpp | 后果 |
|---|---|---|---|
| 调度 | 抢占式（异步抢占点） | **纯协作式**（只有显式 park/yield 点） | 长计算饿死同 P 的 G；**持锁 park 是 Go 不存在的死锁形态** |
| 栈 | 可增长（复制搬迁） | **固定栈**（默认 128 KiB），Linux 额外支持 SIGSEGV 按需增长 | Windows 上 growable stack **物理不可用**（见 §5.4-06） |
| 阻塞拦截 | runtime 内置 netpoll | **Linux 靠 LD_PRELOAD hook**；Windows 无等价物 | 「同步写法 + 高并发」这个卖点在 Windows **不自动成立**，业务必须走显式 IO API |

**分层**（`ArchitectureDiagram/diagrams/G0-overview.md`，实线只许向下）：

```
L5 应用协议  http / websocket / sse / http2（HPACK→帧→流状态机→连接层）/ quic（picoquic 薄封装）
L4 网络基础  socket / address / streams / bytearray / Transport（Memory/Fiber/TLS）
L3 IO 后端   io（IOManager+epoll ET）/ io_backend / fd_manager / hook
L2 并发原语  channel / sync / future / context / error
L1 GMP 调度  scheduler（Task=G / P / M / worker_loop / sysmon）/ fiber
L0 地基层    Fiber / FiberBin / ParkingCondition / Timer
横切         log / config / go() / defer / FiberLocal / thread_policy / os / metrics
调试         debug（只读观察，整体删掉框架行为不变）
```

---

## 2. 规模（2026-11-11 实测，命令可复跑）

| 项 | 数值 | 复跑 |
|---|---:|---|
| `src/` | **181,402 行** / 246 个 `.cpp` | `find src -type f \( -name "*.cpp" -o -name "*.hpp" \) \| xargs wc -l \| tail -1` |
| `include/` | **123,410 行** / 413 个 `.hpp` | 同上换 `include` |
| `tests/` | **278,269 行** / 503 个 `.cpp` | 同上换 `tests` |
| 实现合计 | **304,812 行**（src+include） | — |
| `src/` 一级目录 | **31 个**（不是 32；`os/monitor` 是 `os` 的子模块） | `ls -d src/*/ \| wc -l` |
| `include/go2cpp/` 一级条目 | 79 个（含 `.hpp` 转发头与 `go2cpp/<module>/` 目录） | `ls -1 include/go2cpp \| wc -l` |
| 全仓源文件（src/include/tests/app/user/mcp/tools） | 1,575 个 | — |
| CMake 模块 | 24 个常驻 target + p2p/app/cache 等条件 target | `cmake/Go2CppModules.cmake` |

> **与口述数字的差异**：用户记忆中「src/ 32 个模块、1795 个源文件」。实测 31 个目录、1,575 个源文件。
> 差异来自口径（是否把 `os/monitor` 单列、是否含 `third_party/`、是否含 `.py/.sh/.go`）。**以本表为准**。

---

## 3. 模块矩阵（按「跨平台风险」排序，不是按行数）

完整 31 行矩阵见本轮调研输出；这里只留**决策相关**的部分。

| 风险档 | 模块 | 关键事实 |
|---|---|---|
| **极高**（改了上层全错） | `platform`（960 行 src / 2,535 行 inc，**72 处 `_WIN32`**）、`concurrency`（21,916 行，36 处） | `platform` 是**零依赖底座**（futex/`WaitOnAddress`/wake_event/steady_clock/atomic_file）；`concurrency` 的 fiber 后端是当前战场 |
| **高**（Windows 能力缺口集中） | `os`（16,492 行，43 处）、`network`（20,247 行，36 处） | `os` Windows 侧是**显式失败实现**（符号全、返回 ENOSYS/kUnsupported），不是真实实现；`network` 的 `hook` 在 Windows 退化为 stub |
| **中**（默认 OFF 或整模块跳过） | `bento`（37,806 行，**最大模块**，默认 OFF）、`media`、`tunnel`、`p2p`、`rpc`、`storage/kv` | 见 §5.2 的「模块级跳过」表 |
| **低**（纯算法/纯逻辑） | `json` `compress` `hash` `encoding` `container` `math` `frame` `reflect` `bufio` `path` | 无 `_WIN32` 或仅 CPU 特性分支；跨平台靠「不依赖平台」 |

**结构上最反常的 4 件事**（都是真实坑，不是设计优雅问题）：

1. **`cmake/Go2CppModules.cmake:6-25` 把平台门槛写在文件最前面**：只支持 Linux x86_64 或 Windows x64，其他平台直接 `FATAL_ERROR`。
2. **一个 `src/concurrency/` 目录拆成 6 个独立库目标**（context/channel/scheduler/fiber/sync/future），依赖顺序被显式编码在 CMake 里。
3. **最大模块 `bento` 默认 OFF**（`cmake/Go2CppBento.cmake:17`）——不加 `-DGO2CPP_WITH_BENTO=ON`，改完**不生效且没有任何报错**。
4. **测试接线分散在 8 个 cmake 文件**：`Go2CppTests.cmake` 只覆盖一部分；bento/app/distributed/error/frame/reflect/relay/rpc/tunnel 各在自己的 cmake 里注册，`error`/`rd_net` 走 `add_subdirectory` 独立工程。**这是「漏跑测试」的头号成因**（§7）。

---

## 4. 构建与测试基线（2026-11-11 实测，必须带 profile）

**命令环境硬约束**：禁止 PowerShell；Linux 侧一律 `wsl bash -lc "..."`；Windows 侧杂务写 Python 脚本到 `.dsh_tmp/` 再执行（禁 `python -c`）。

### 4.1 两个 profile，两套基线（数字不同，别混用）

| profile | 配置 | ctest 数 | 实测结果（2026-11-11） |
|---|---|---:|---|
| **`.build-p3`**（默认主力） | Release、`GO2CPP_BUILD_TESTS=ON`、**`BENTO=OFF`**、`APP=OFF`、`MCP=OFF`、`P2P=ON`、`TUNNEL=ON`、`RPC=ON`、`KV=ON` | **284** | **283 passed / 1 failed / 3 skipped**（失败 `go2cpp_os_kernel_monitor_root`，**单跑 Passed 9.43s** → 并行 flaky） |
| **`.build-p3-bento`**（全量） | 同上 + **`BENTO=ON` + `APP=ON`** | **352** | **349 passed / 3 failed / 3 skipped**；3 个失败串行单跑**全部 Passed**（`go2cpp_debug_module_demo` 0.31s / `bento_peer_hub` 3.19s / `rd_net_cross_platform` 0.01s）→ 均为并行 flaky |

> **「全量」不是 `.build-p3`**：它 `BENTO=OFF`，最大的 37,806 行模块**根本不在 ctest 里**。
> 报「全绿」必须写清 profile，否则数字没有意义（这条前人已踩过：`--target go2cpp_tests` 只有 1 个测试目标）。

### 4.2 验证纪律（硬性，来自 2026-11-10 两次漏测）

```bash
cmake --build <build> --target all -j8     # 不是 --target go2cpp_tests
ctest --test-dir <build> -j4
```

**为什么必须 `--target all`**：`tests/error/`、`tests/rd_net/`、`tests/distributed/` 是
`add_subdirectory` 接入的**独立工程**，各有自己的 target；大杂烩目标**带不上它们**。
已因此漏掉 `error_enhanced_test`（3 轮）和 `error_platform_ability`（1 轮）。

### 4.3 并行噪声（必须单跑复验）

机器负载到 20+ 时，性能/时序断言必然抖。已知 flaky：

| 用例 | 断言 | 现象 |
|---|---|---|
| `go2cpp_os_kernel_monitor_root` | `wait_p50_us >= 512` 类内核直方图契约 | 并行 Failed，单跑 Passed（本轮复现） |
| `rd_net_event_loop` | `max < 5000us` | 并行偶发 |
| `media_capture` / `go2cpp_debug_module_demo` | 时序 | 并行偶发 |

**判据：单跑三次，全过就不是回归。**

---

## 5. 当前主线：Windows 跨平台收尾

用户定调（2026-11-09，`docs/correctness-standards.md` §六）：**语义完全一致是最高标准，绝对不允许跨平台语义差距**。
「编译通过」不算通过；commit 必须附「语义等价审查」结论。

### 5.1 已经真的闭合的（有 commit + 实测，不是文档声称）

| # | 修复 | 影响 | commit |
|---|---|---|---|
| 1 | `FiberTrampoline` 读错 Transfer 源 | 26 个并发用例恢复，失败 69→43 | `644438f` |
| 2 | `E:` 盘 exe 不能写 `C:` 盘 `%TEMP%` | 失败 43→37 | `95df0a7` |
| 3 | `wsa_poll` 从未注册 | Windows io 后端原本为空 | `fdc86f7` |
| 4 | `ScanChunk` 无条件把 `\` 当转义符 | Windows 上所有含 `\` 的 Glob 返回空 | `fdc86f7` |
| 5 | `CleanWindows` 的 `..` 回退残留分隔符 | 产出 `a\\c` | — |
| 6 | `CreateFiber` 从不 `DeleteFiber` | 句柄泄漏 621→0 | `8a78153` |
| 7 | `net` 层从未 `WSAStartup` | 3 个 distributed 用例全灭 | `5c0ed17` |
| 8 | **R1 永久忙循环**（`timeout_ms==0` → `WSAPoll` 立即返回 → `remaining` 不递减） | 5s 烧满 CPU、整机卡死 | `9b8eb21` |
| 9 | R6 前缀饥饿（300 fd 时永远收不到第 300 个） | 778ms → 22ms | `9b8eb21` |
| 10 | 目录 fsync 静默成功 | 承诺「掉电后仍在」但未刷目录项 | — |
| 11 | `MEM_RESERVE` 未计入可寻址范围 | arena 预留区合法指针被误判野指针 | — |
| 12 | `go2cpp_distributed_trace_test` 缺 `go2cpp_rpc` 链接 | 全量构建失败（既有 bug，因从未 `--target all` 才没暴露） | — |
| 13 | **`os` 五组 API 零符号 → 显式失败** | 引用即 `LNK2019` 的模块（MessageQueue/`File::Open`/`ReadDir`/`DefaultProcessBackend`/`Shm`）现在符号齐全、返回 `ENOSYS` | — |

**已建立的 Windows 机制**（可直接复用，不必重写）：
`WaitOnAddress` futex（**不降级为事件对象**，比 Go 1.4 先进一代）、`WSASendMsg`/`WSARecvMsg`、
`AtomicRename`（`MoveFileExW` + `MOVEFILE_WRITE_THROUGH` + 10×100ms 重试）、`SocketHandle`（`uintptr_t`）、
`io_backend_wsa_poll`、`proc_win.cpp`（`CreateProcessW`）、`context_backend_win32.cpp`（`CreateFiber`）。

### 5.2 仍未闭合的（按风险排序，2026-11-11 复核实测）

**(a) 五个模块「零目标或零符号」—— 跨平台真正的大缺口**

| 模块 | 现状 | 证据 |
|---|---|---|
| `media` | **整目标跳过**：`if (WIN32) message(...); return()` | `cmake/Go2CppMedia.cmake:27-30` |
| `tunnel` | **整目标跳过**：`if (WIN32) message("...POSIX sockets only"); return()` | `cmake/Go2CppTunnel.cmake:28-30` |
| `storage`（`go2cpp_kv`） | ✅ **已拆门**（`f06415a`）：Windows 构建/链接通过，`kv_test` **52675 checks 全过**；同批修了「打开中文件不能删」的测试缺陷 | `cmake/Go2CppKv.cmake` 的 Windows 分支 |
| `p2p` | MSVC 下 `set(GO2CPP_WITH_P2P OFF)` | `CMakeLists.txt:70-74` |
| `rpc` | MSVC 下 `set(GO2CPP_WITH_RPC OFF)` | 同上 |
| `debug`（DebugServer） | `if (NOT WIN32)` 只排 `debug_server.cpp` + `diagnostic_agent.cpp` | `cmake/Go2CppModules.cmake:498` |

> ⚠️ **结论：ctest 通过率不是跨平台完成度的度量**——不存在的模块不会失败。
> 这 6 个模块要逐项决策：**适配 / 明确标注「Windows 不支持 + 理由 + 能力位」**，不能停在「没构建所以没测试」。

**(b) `os` 的 Windows 侧是「显式失败」不是「实现」**
`src/os/file.cpp:12-1565`、`mq.cpp`、`shm.cpp`、`dir.cpp`、`channel.cpp` 全部是同一模式：
注释写「Windows 空实现（设计性不支持）」，所有入口返回 `ENOSYS`/`kUnsupported`。
**这是正确的一步**（比 LNK2019 好），但**不是可用实现**。Windows 进程后端仍缺 **~2,200 行**（`proc.cpp` 2,455 行全在 `#if !defined(_WIN32)` 里）。

**(c) 五个「文档说已落地、代码零命中」**
2026-11-11 grep 实测（对照 `6acc315` 那次 12 项的清单）：

| API | 现状 | 证据 |
|---|---|---|
| `SyncDirectory` | **零命中** | src/include 无；`coordinator_snapshot.cpp:225` 仍 `#if !defined(_WIN32)` 静默跳过 |
| `supports_dir_fsync` | **零命中** | 能力位只有 9 个（`os/error_bridge.hpp:463-605`），无此项 |
| `SysctlGet` / `sysctl` | **零命中** | — |
| `LoadAverage` 公开 API | **零命中**（只有 `os/monitor/cpu_monitor.cpp:13` 内部读 `/proc/loadavg`） | — |
| `File::Lock` / `FileLocked` | **零命中** | `distributed/lock.cpp:48` 是分布式租约锁，非文件锁 |

**其余 7 项已真实落地**：eBPF 降级（`net_ebpf_monitor.cpp:13` 双分支）、`/proc/pid/fd` 枚举（`proc.cpp:546`）、
`/proc/self/maps`（`fiber.cpp:3433-3459`）、`sigaltstack`（`fiber.cpp:561`）、`hook`（`hook.cpp:63` + `hook_win32_stub.cpp`）、
`AtomicRename`（`atomic_file.cpp:39-84`）、`PlatformUnsupported` 工厂（`error.hpp:1026`）。
→ **教训仍然成立**：文档说「已修复」必须去代码里 grep，但**也不能反过来把「查不到」当「不存在」**（先确认符号名/平台分支）。

**(d) IOCP 后端：设计完成、实测有硬结论，但决定延后**
硬结论：监听 socket 上零字节 `WSARecv` 返回 `10057 WSAENOTCONN` → **监听 fd 不能走零字节投递**；
Go 用 `AcceptEx` 解决。**明确否决**「10ms `WSAPoll` 轮询监听 fd」（那是 R1 同类忙循环）。
当前 `wsa_poll` 能工作，IOCP 是**性能优化**不是正确性修复。
（`WindowsCantDo/` 之外，这条记在 `WINDOWS-BRANCH-AUDIT.md` C.25。）

### 5.3 Windows fiber 后端（最活跃的战场，`da81ee2` 刚动过）

**问题**：Windows 的 `CreateFiber`/`SwitchToFiber` **线程绑定**，而 G 会跨 M 迁移。
`SwitchToFiber` 失败时**静默 NO-OP**（无返回值、不设 `LastError`）→ 要么永久挂起，要么在错误栈上执行。

**当前两条路**：

| 后端 | 开关 | 状态 |
|---|---|---|
| `native`（`CreateFiber`） | **默认** | 双信号判 NO-OP + 拒绝跨线程 resume + 切线程根 fiber；崩溃降级为挂起，**不是终局** |
| `asm`（自研 `ctx_switch_win64.asm`） | `GO2CPP_FIBER_BACKEND=asm` | `e2766be` 骨架 + `da81ee2` 修「元数据槽被覆盖（main 前崩）」；**POC 已证明可跨线程迁移**（同一栈、tid 变了） |

**asm 后端的三个硬限制**（`WindowsCantDo/10-stack-switch.md`，实测）：
1. C++ 异常不能跨上下文传播（项目用 `ErrorPtr` 不用异常，影响可控）；
2. 栈耗尽与野指针写坏**都是 `0xC0000005`**，只能软件 stackguard 区分；
3. growable stack 接不上（VEH 不触发、`PAGE_GUARD` 只是 AV）——**这是与 Linux 的真实语义差距**。

**下一步（C.22/C.24 给出的方向，已批准）**：`MakeContext` 用调用方 `stack_bottom`、`JumpContext` 写 `g_payload` + `set_teb_range` + `go2cpp_ctx_jump`、TEB 改写 RAII 化、`MakeContext` 的 64 KiB 下限删除。

### 5.4 平台能力缺口（`WindowsCantDo/` 10 项，已定案「不可能等价」）

目录 fsync / eBPF / `/proc/sys` / `getloadavg` / advisory 文件锁 / `sigaltstack` / `LD_PRELOAD` /
跨进程 fd 枚举 / `/proc/self/maps` 匿名区用途 / 自研栈切换的栈溢出检测。

**影响验收最大的 3 项**：
1. **`LD_PRELOAD`**（`07`）：「同步写法 + 高并发」核心卖点在 Windows **不自动成立**，业务必须走显式 IO；
2. **栈能力**（`06`+`10`）：固定 128 KiB、溢出即崩溃且无法诊断，asm 后端默认未启用；
3. **eBPF**（`02`）：诊断面板的 syscall 延迟直方图 / futex 争用 / TCP 重传 / 文件 IO 延迟**整块缺失**。

---

## 6. 卡点（前人踩过，别重走）

| # | 卡点 | 真相 |
|---|---|---|
| K2 | `/tmp/refsrc/` 已丢失 | 所有「开源库 `文件:行`」引用**当前无法就地复核**；要精确复核按 `platform_diff/12-reference-projects.md` 附录 A 重下 |
| K3 | `#42`/`#43` 上游 API 限制 | `io.cpp` token 32 位装不下 64 位 `SOCKET`；OpenSSL `SSL_set_fd(int)`。**不修，记录** |
| K4 | **84 个 `.build-*` 目录** | 占磁盘、易混 profile；清理到 3-5 个（本轮实测 84） |
| — | **「futex 降级为 `std::condition_variable`」是明确禁止的** | `wake_event` 的 `NativeHandle` 被 `io_backend_wsa_poll` 当内核句柄用，cv 没有句柄可返回 |
| — | **不许用 `10ms WSAPoll` 轮询监听 fd** | 与 R1 同类忙循环；要么 `AcceptEx`，要么监听 fd 不进 `io_backend` |

---

## 7. 文档地图（读什么、哪些已过时）

**必读顺序**（本项目 agent 入口约定）：

1. `important_docs/WORKING-NOTES.md` —— **实时工作记忆**，会话恢复第一件事
2. `AI_COLLAB.md` —— 协作规范 + 教训（1955 行，**只读最近 200 行 + 2026-11-11 教训节**）
3. `codex.md` —— 主题版设计约束/陷阱/性能基线（1750 行）
4. `docs/plans/phase2-plan.md` —— 当前主线与进度（420 行）
5. `important_docs/platform_diff/WINDOWS-BRANCH-AUDIT.md` —— 1740→1809 行，C.1-C.27
6. `important_docs/platform_diff/WindowsCantDo/` —— 10 份能力缺口
7. 本文

**辅助**：`docs/modules.md`（模块索引）、`ArchitectureDiagram/diagrams/G0-G11`（分层/下钻图）、
`docs/correctness-standards.md` §六（跨平台语义等价）、`docs/NEXT-STEPS.md`（**2026-10-18 的旧交接**，只作历史）。

**已知过时 / 不可信**：

| 文档 | 问题 |
|---|---|
| `docs/plans/project-cognition-2026-11-08.md` | HEAD `152b6c7` 基线，规模/状态均过时（本文替代） |
| `docs/NEXT-STEPS.md` | 2026-10-18，113 用例时代 |
| `docs/INDEX.md` | 盘点基准 `eaf5889`（2026-11-03），文档数已变 |
| `codex.md` §0「ctest 113/113」 | 与现值（284/352）不符 |
| `WORKING-NOTES.md` §1 | 最后更新 2026-11-10，未含 `da81ee2`/`e2766be`/`6acc315` |

---

## 8. 开发纪律（硬约束，违反即事故）

| # | 规则 |
|---|---|
| 1 | **禁止 PowerShell**。Linux/WSL → `wsl bash -lc "..."`；Windows 杂务 → 写 `.dsh_tmp/*.py` 再 `python`（禁 `python -c`） |
| 2 | **真树判据只有 `git rev-parse --show-toplevel`**；`E:\CodexWorkspace\Go2Cpp` 是旧副本 |
| 3 | **测试隔离**：`python .dsh_tmp/isolate.py <exe>` + `GO2CPP_TEST_CPU=<核号>`（Job Object 限 CPU/内存/时间） |
| 4 | **验证**：`--target all` + `ctest -j4`；并行失败必须单跑复验 |
| 5 | **提交**：`git add <具体文件>` + `git commit -m "..." <具体文件>`；**禁 `git add -A` / 裸 commit**；提交前 `git status` 核对 |
| 6 | **编码陷阱**：`.asm` 与新增测试 `.cpp` **必须纯 ASCII**（无 BOM UTF-8 在 936 代码页按 GBK 解析，会吞 `extern "C"` 块） |
| 7 | **新增测试必须变异验证**：改坏被测代码 → 必须红 → `git checkout -- <file>` 恢复 → 绿；「打印 + 人工看」不算测试 |
| 8 | **参考 Go**：行为标准 **Go 1.27**（`/usr/local/go/src`），看不懂时查 **Go 1.4**（`/UserData/CodexWorkSpace/GoSrc/go14/src`）；冲突以 1.27 为准 |
| 9 | **共享头文件**（`error.hpp`/`reflect.hpp`/`json/parser.hpp`）同一时刻只 1 个 agent 改；并行 agent 独立 build 目录 |
| 10 | **改 ctest 集合必须同步** `docs/testing.md` + `README.md`，否则 `docs_consistency` 必红 |

---

## 9. 我的判断：下一步做什么（按 ROI，不是按文档顺序）

**第一优先：把「不存在的模块」变成「有明确结论的模块」。**
理由：现在 6 个模块在 Windows 上根本没构建，ctest 数字看起来漂亮（283/284）但**不度量它们**。
最小可交付：每个模块要么适配、要么在 `WindowsCantDo/` 加一条「不支持 + 理由 + 能力位 + 调用方降级方式」。
**验收**：`cmake -G "Visual Studio 17 2022" -A x64` 在 Windows 侧 configure 后，
`ctest -N` 里能看到该模块的「显式 unsupported 测试」（而不是 0 个用例）。

**第二优先：asm fiber 后端从「能跑」到「默认可用」。**
现在 `da81ee2` 刚把「main 前崩」修掉，**还没有跨平台回归证据**。
必须先拿到：asm 后端在 Windows 上跑完 scenario 1-2 之后的**全部失败清单**（不是「崩了就停」），
再决定是否把默认从 `native` 切到 `asm`。**切换前 Linux 侧必须零回归**（Linux 不走该后端，但要确认没改坏公共头）。

**第三优先：失败传播（把「静默挂起」变成「报错」）。**
`sync` 从 `0xC0000409` 变成 **300s 静默超时**——形态更差。
`mark_context_switch_aborted` 只标 `Failed`，没有任何 `notify_terminal`。
这是「不崩溃」之后的必补项，且与后端选择无关（native 也需要）。

**第四优先：os Windows 真实实现（进程后端 ~2,200 行）。**
属功能缺口不是 bug（不影响现有测试），但决定「Windows 能不能跑业务」。

**明确不做**（除非用户改口）：公网 P0（用户已暂停）、`#44` Json 析构优化（P2、收益上限 20%）、
`#42/#43` 上游限制、重写 `futex`、`10ms` 轮询 IOCP。

---

## 10. 本轮验证记录（可复跑）

| 项 | 命令 | 结果 |
|---|---|---|
| 真树确认 | `git rev-parse --show-toplevel` | `/UserData/CodexWorkSpace/Go2cpp` |
| HEAD | `git log --oneline -1` | `da81ee2` |
| 增量构建 | `cmake --build .build-p3 --target all -j8` | **exit 0**，100% |
| 全量 ctest（BENTO=OFF） | `ctest --test-dir .build-p3 -j4` | **284 tests / 283 passed / 1 failed / 3 skipped** |
| 失败单跑 | `ctest -R "^go2cpp_os_kernel_monitor_root$"` | **Passed 9.43s** → 并行 flaky，非回归 |
| 全量 ctest（BENTO=ON） | `ctest --test-dir .build-p3-bento -j4` | **352 tests / 349 passed / 3 failed / 3 skipped**；失败 3 个串行单跑全 Passed |
| Windows kv 拆门 | `ctest -R ^go2cpp_kv_test$`（TMP 指向 E:） | **Passed 1.49s**；直接跑 exe：**52675 checks / 0 failures** |
| kv 变异 | `KV::Impl::Put` 改恒 false | **49635 FAIL / rc=1**；恢复后 0 failures |

---

*本文由接手 agent 于 2026-11-11 建立。后续每轮实质性变更应更新 §4/§5，并在 `AI_COLLAB.md` 追加记录。*
