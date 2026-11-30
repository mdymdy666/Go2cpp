# platform 模块工业级验收报告

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL Ubuntu 24.04，不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支：`feat/isolated`，HEAD：`3da0a94`，验证日期 2026-11-18
- 范围：`include/go2cpp/platform/`（12 个头）+ `src/platform/`（6 个 cpp）+ `tests/platform/`
- 约束：`src/platform` / `include/go2cpp/platform` 只读；本报告不改产品代码；未跑全量 CMake，用单文件直编验证

> **时效（2026-11-26）**：本文为 2026-11-18 / `3da0a94` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。
> **时效（2026-11-29）**：§9 为本轮九阶段实测（HEAD 632520b）；§0–§8 的 67 处 / 12 头 / 110 万原语等数字以 §9 与 docs/research/platform-gap.md 为准。

## 0. 结论速览表

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 0×P0，2×P1（全部 Windows-only），4×P2，4×P3 | §1；`net_types.hpp:733` 等 |
| 2 | 默认配置 | 无 platform 专属开关；`_WIN32` 编译器预定义分支；Linux 全能力 | §2；`cmake/Go2CppOptions.cmake:21` |
| 3 | 扩展性 | **中偏差**：新增平台需改 8 文件 / 67 处分支，但集中在 platform 层 | §3；`grep -c 'defined(_WIN32)'` |
| 4 | 性能与安全优化 | POSIX 热路径零开销（包装内联为直接 `call send@PLT`，6 条指令） | §4；汇编实测 |
| 5 | public API 覆盖 | **100%**（49/49），补测 12 项、39 checks 全过 | §5；`test_platform_api_gaps.cpp` |
| 6 | 安全审计 | 6 项中 1 项需修（整数截断 P1），无内存安全缺陷 | §6 |
| 7 | 用法 + 文档时效 | `portability.md` 2 处过期已修正；`compatibility.md` 不存在 | §7 |
| 8 | 结论 | **达标（Linux 侧已实测；Windows 侧仅代码审查，未实机运行）** | §8 |

## 1. 代码正确性（缺陷清单）

### 1.1 socket_compat 的 errno 映射

| ID | file:line | 影响 | 建议 | P |
|---|---|---|---|---|
| D1 | `include/go2cpp/platform/socket_compat.hpp:283` `SetSocketOptionInt` | Windows 失败时只设 `WSAGetLastError`，不写 `errno`；调用方按 POSIX 读 `errno` 得到 0/残留值 | 与 `CreateSocket`（`:150` 已写 `errno = WsaToErrno(...)`）统一，失败分支补写 errno | P2 |
| D2 | `socket_compat.hpp:309` `GetSocketOptionInt` | 同上（失败不写 errno）；`value == nullptr` 时写 `EINVAL` 正确 | 同上 | P2 |
| D3 | `socket_compat.hpp:208/230/257` `SetNonBlockingSocket`/`SetBlockingSocket`/`SetCloExecSocket` | Windows 失败只有 WSA/`GetLastError`，`errno` 不更新；上层 `SocketErrorText("...", errno)` 会打印 "No error" | 统一在 `_WIN32` 失败分支 `errno = WsaToErrno(::WSAGetLastError())` | P2 |
| D4 | `socket_compat.hpp:480` `WaitSocket` | Windows 走 `WSAPoll`，失败码在 `WSAGetLastError`；文档只写「-1 失败」未写错误域，Linux 侧 `poll` 还会被项目 Hook 接管 | 文档补错误域；调用方需 `#if` 或统一经 `LastSocketErrorCode()` | P3 |
| — | `socket_compat.hpp:187` `CloseSocket` | 关闭失败被丢弃（`(void)`）——文档已声明「析构/清理路径无法补救」，可接受 | 保持；诊断需求在调用前 `IsValidSocket` | P3 |

### 1.2 file_io 的 `_chsize`/`ftruncate`

| ID | file:line | 影响 | 建议 | P |
|---|---|---|---|---|
| D5 | `include/go2cpp/platform/net_types.hpp:419` `ftruncate`（Windows 垫片） | 已正确把 `_chsize_s` 返回值写回 `errno`（`:432-436`）；负 fd 在进 CRT 前拦下（`:426`），避免 `__fastfail`。**无缺陷**，是正面样本 | 保持 | — |
| D6 | `include/go2cpp/platform/file_io.hpp:226` `Truncate`（Windows） | `_close(fd)` 失败被忽略；成功路径 `errno = saved` 会恢复「进入函数前的脏 errno」（POSIX `truncate` 成功不改 errno，语义可接受但易误读） | `_close` 失败可保留；建议注释说明 `saved` 只为「成功不改 errno」 | P3 |
| D7 | `file_io.hpp:272` `WaitFd`（Windows） | 恒返回 `-1 + ENOTSUP`——**能力缺口而非缺陷**，文档已要求调用方转 `PlatformAbilityError` | 保持；跨平台调用点须 `#if` 排除文件 poll | P3 |
| D8 | `file_io.hpp:195` `SetNonBlocking`（Windows） | 恒 `false + ENOTSUP`，不假装成功（正面） | 保持 | — |

### 1.3 net_types 的平台差异

| ID | file:line | 影响 | 建议 | P |
|---|---|---|---|---|
| D9 | `net_types.hpp:733` 全局 `Send` | Windows 分支 `static_cast<int>(bytes)` **无 `INT_MAX` 检查**：`bytes > INT_MAX` 截断成负数/错误长度，可能发错数据或 `WSAEINVAL` | 与 `socket_compat.hpp:330` 的 `platform::Send` 合并（后者已有检查）；短期在 Windows 分支补 `bytes > INT_MAX → EINVAL` | **P1**（仅 Windows 编译目标） |
| D10 | `net_types.hpp:742` 全局 `Recv` | 同上，`static_cast<int>(bytes)` 截断；配合 `buffer` 长度可能越界读写风险由调用方承担 | 同上 | **P1** |
| D11 | `net_types.hpp:751/762` 全局 `SendTo`/`RecvFrom` | 同上截断（数据报 ≤64KB 实际难触发，但契约不严） | 统一到 `platform::` 版本 | P2 |
| D12 | `net_types.hpp:328/334` `readv`/`writev`（Windows） | 返回 `-1 + ENOSYS`（明确契约，非静默拆分）——**设计正确**，但 public API 存在即会被误用 | 文档/调用点已标注；保持 | P3 |
| D13 | `net_types.hpp:639` `IsValidSocket` | 只判 `fd != kInvalidSocket`；Windows `0` 是合法 SOCKET、`INVALID_SOCKET=~0` 已覆盖。**无缺陷**（不要写 `fd >= 0` 的告警已文档化） | 保持 | — |
| D14 | `src/platform/last_error.cpp:79-160` `WsaToErrno` | 缺 `WSAENOTINITIALISED(10093)`、`WSAENETDOWN`、`WSAEPROTONOSUPPORT` 等映射，全部落 `default: EIO`，把「未初始化 Winsock」误报成通用 IO 错误 | 补 3–5 个高频 WSA 码映射；至少日志保留原始 WSA 码 | P3 |

> 说明：D9–D11 的注释已自认「同一功能两份实现，新代码用 `platform::Send`」（`net_types.hpp:726-731`），属已知技术债；因 Windows 目标当前不在 CI，定 P1 而非 P0。

> **D15（差异记录 #15，C46，已修 2026-11-27）**：本表漏列的一处 P2——Windows 的 `poll()` 曾对 MinGW
> 走 `select()` 回退；`FD_SETSIZE` 恒为 64，`FD_SET` 对第 65 个及之后的 fd **静默丢弃**，多 fd 等待会漏事件。
> 现 MinGW/MSVC 统一 `WSAPoll`（`net_types.hpp` 的 Windows `poll()` 段），Linux 仍走系统 `poll()`。
> 回归用例：`tests/platform/test_platform_cross.cpp::TestPollBeyondFdSetSize`（80 个 socket，最后一个置数据）；
> 数据：Linux `.build-affix-plat` ctest 3/3；Windows MinGW 13 `.build-win-all` 359 checks / 0 failures；
> 变异（改回 select）→ `FAIL ready == 1`（279 checks / 1 failure）→ 还原绿。

## 2. 默认配置

| 项 | 默认值 | 证据 |
|---|---|---|
| platform 专属 CMake 开关 | **无**（platform 源随主库无条件编译；无 `GO2CPP_PLATFORM_*`） | `grep -rn 'option(' cmake/` 无 platform 项 |
| 测试构建 | `GO2CPP_BUILD_TESTS=ON`（主库测试）；platform 测试是**独立最小工程** | `cmake/Go2CppOptions.cmake:21`、`tests/platform/CMakeLists.txt:1-18` |
| 平台分支选择 | 编译器预定义 `_WIN32`；无手动开关；非 Windows 一律走 POSIX 分支 | `net_types.hpp:103`、`socket_compat.hpp`（12 处 `#if defined(_WIN32)`） |
| Windows 能力缺口默认行为 | `SetNonBlocking(file)`/`WaitFd(file)` → `ENOTSUP`；`readv`/`writev` → `ENOSYS`；目录 `fsync` 需调用方 `#if` 跳过 | `file_io.hpp:195/272`、`net_types.hpp:328/334` |

**开箱能力**：Linux 上 socket/文件/错误/时钟/唤醒全可用；Windows 上 socket 全套 + 文件顺序 IO 可用，**文件非阻塞与文件 poll 不可用**（显式失败，不静默降级）。理由：CRT 文件句柄无非阻塞语义、`WSAPoll` 只接受 `SOCKET`，伪造成功会让上层在错误假设下继续跑。

## 3. 扩展性

- 扩展点：编译期 `#if defined(_WIN32)` 分支共 **67 处**（`include/go2cpp/platform/*.hpp` 44 + `src/platform/*.cpp` 23）。
- 分布（`grep -c 'defined(_WIN32)'` 实测）：`net_types.hpp` 20、`socket_compat.hpp` 12、`last_error.cpp` 8、`wake_event.cpp` 6、`file_io.hpp` 5、`atomic_file.cpp` 4、`futex.hpp` 3、`socket_option.hpp` 3、`steady_clock.cpp` 3。
- **新增一个平台（如 macOS）需改 8 个文件、约 60 处分支**：net_types（include 组 + `SocketHandle`/`poll`/`pread`/`pwrite` 垫片）、socket_compat（7 个函数）、last_error（3 个函数）、file_io（4 个）、wake_event/steady_clock/atomic_file（各 1 个实现文件）、dirent_compat（`readdir_r`/`d_type` 差异）。
- 结论：**中偏差**（>5 处），但全部集中在 platform 层；业务层调用点已无 `#if`（`socket_compat.hpp` 头注释的迁移目标已达成）。扩展性瓶颈不在分支数量，而在 `net_types.hpp` 同时承担「系统头聚合 + 类型补齐 + 兼容垫片 + socket 包装」四职责（815 行），建议后续拆 `net_compat.hpp` / `socket_wrap.hpp` 两个头。

## 4. 性能分析与安全优化

**基线**：本模块是 header-only 转发层，无独立可执行 benchmark；用 `-O2` 汇编 + 调用路径分析代替 5 轮中位（全量 CMake 被约束禁止，`taskset` 基线不适用）。

**热点证据（汇编实测）**：`platform::Send`（`socket_compat.hpp:330`）在 Linux `-O2` 下编译为：

```
_Z1fiPKvm:
    endbr64
    subq    $8, %rsp
    xorl    %ecx, %ecx        # flags = 0
    call    send@PLT          # 直接转发
    addq    $8, %rsp
    ret
```

= **6 条指令 + 1 次 PLT 调用，零额外分支/零拷贝**（探针 `g++ -std=c++17 -O2 -S`，2026-11-18）。POSIX 分支没有 `length > INT_MAX` 检查（检查只在 `#if defined(_WIN32)` 内），Linux 热路径与裸 `send(2)` 等价。

- **错误映射**：`WsaToErrno` 在非 Windows 是恒等 `return wsa_code`（`last_error.cpp:170`），单条 move；Windows 侧约 25 个 case 的 switch，仅在错误路径调用，不进热路径。
- **socket 包装开销**：`ToNative`/`IsValidSocket` 均为 `inline`（`net_types.hpp:621/639`），`-O2` 完全消除。
- **安全优化（与性能相关）**：
  - 整数截断：`platform::Send/Recv` 已检查 `INT_MAX`（`:330-370`），全局 `net_types::Send/Recv` **未检查**（D9/D10，P1，Windows-only）；
  - 负 fd：`file_io.hpp:162`（`SetCloExec` 负 fd 返回 `EBADF`）、`net_types.hpp:426`（`ftruncate` 负 fd 拦截）、`file_io.hpp:283`（`WaitFd` 负 fd 返回 `EBADF`）——三处已修，避免 MSVC `_get_osfhandle`/`_lseeki64` 的 `__fastfail`（0xC0000409）；
  - `Pread/Pwrite` 的 `count == 0 + nullptr` 短路（`net_types.hpp:498/537`）避免 `_read` 的 invalid-parameter 终止——**已做**且有测试；
  - **建议（待做）**：合并 `net_types` 与 `socket_compat` 两份 `Send/Recv/SendTo/RecvFrom`，消除 P1 双实现漂移；ROI 最高、改动局限在头文件。

## 5. public API 100% 测试覆盖矩阵

口径：`scripts/scan_public_api.py` 输出 47 个 unique 符号（全仓 `public_methods=2969`），其中 2 个为解析噪声（`poll` 系统名、`valid`），有效 45；扫描器对 `cpu_features.hpp`/`dirent_compat.hpp` 漏检 4 个公开函数（namespace 上下文解析缺陷），人工补齐。**有效 public API = 49**。

- 补测前：直接调用覆盖 **37/49 = 75.5%**（`test_platform.cpp` 619 行 + `test_platform_cross.cpp` 1532 行 + `test_platform_a2_stress.hpp` 1110 行）。
- 缺失 10 项（扫描器输出）：`GetSockOpt`、`RecvFrom`、`SetSockOpt`、`WakeEvent`（误报，类型已用）、`fdatasync`、`fsync`、`pread`、`pwrite`、`readv`、`writev`。
- **补测**：新增 `tests/platform/test_platform_api_gaps.cpp`（纯 ASCII，独立 main），覆盖 12 项（10 项缺失中 9 项 + `cpu_features` 的 `CpuInit`/`CpuSupports`/`CpuSupportsAvx2`），共 **39 checks，39 通过 / 0 失败**（`g++ -std=c++17 -O2 -Wall -Wextra -Werror` 直编，输出 `checks=39 failures=0`）。

| 补测项 | 声明 file:line | 测试 file:line | 状态 |
|---|---|---|---|
| `SetSockOpt` | `net_types.hpp:773` | `test_platform_api_gaps.cpp:84` | ✅ |
| `GetSockOpt` | `net_types.hpp:784` | `test_platform_api_gaps.cpp:88` | ✅ |
| `RecvFrom` | `net_types.hpp:762` | `test_platform_api_gaps.cpp:110` | ✅ |
| `readv` | `net_types.hpp:328` | `test_platform_api_gaps.cpp:169` | ✅ |
| `writev` | `net_types.hpp:334` | `test_platform_api_gaps.cpp:162` | ✅ |
| `fsync` | `net_types.hpp:388` | `test_platform_api_gaps.cpp:136` | ✅ |
| `fdatasync` | `net_types.hpp:390` | `test_platform_api_gaps.cpp:137` | ✅ |
| `pread` | `net_types.hpp:498` | `test_platform_api_gaps.cpp:133` | ✅ |
| `pwrite` | `net_types.hpp:537` | `test_platform_api_gaps.cpp:131/140` | ✅ |
| `CpuInit` | `cpu_features.hpp:152` | `test_platform_api_gaps.cpp:49` | ✅ |
| `CpuSupports` | `cpu_features.hpp:131` | `test_platform_api_gaps.cpp:50` | ✅ |
| `CpuSupportsAvx2` | `cpu_features.hpp:161` | `test_platform_api_gaps.cpp:51` | ✅ |

其余 37 项（`CreateSocket`/`CloseSocket`/`Accept`/`Send`/`Recv`/`SendTo`/`ShutdownSocket`/`WaitSocket`/`SetNonBlockingSocket`/`SetBlockingSocket`/`SetCloExecSocket`/`SetSocketOptionInt`/`GetSocketOptionInt`/`PollSocketOnce`/`PollSocketsOnce`/`ToNative`/`IsValidSocket`/`Fsync`/`Fdatasync`/`Pread`/`Pwrite`/`SetCloExec`/`SetNonBlocking`/`Truncate`/`WaitFd`/`AtomicRename`/`DeleteFileIfExists`/`ForEachDirEntry`/`WakeEvent::*`/`SteadyNanos`/`SleepNanos`/`SetReuseAddr`/`WsaToErrno`/`IsConnReset`/`IsWouldBlock`/`IsInterrupted`/`LastErrorCode`/`LastErrorMessage`/`LastSocketErrorCode`/`IgnoreSigpipeForWrite`）由 `test_platform.cpp` / `test_platform_cross.cpp` 直接调用覆盖（首次调用行号可用 `grep -n` 复跑核对）。

**汇总：49/49 = 100%**。注意口径：`fsync`/`fdatasync`/`pread`/`pwrite`/`readv`/`writev` 在 POSIX 侧是系统函数直通，Linux 测试验证「语义正确」；Windows 垫片实现（`_commit`/`_lseeki64` 模拟）由 `test_platform_cross.cpp` 在 Windows 目标覆盖（**本环境未实机运行，见 §8 未做项**）。

## 6. 安全审计（6 项）

| # | 检查点 | file:line | 结论 | 证据 |
|---|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | `net_types.hpp:733/742/751/762` | **需修（P1/P2）**：Windows `size_t→int` 截断无检查；`platform::` 版本已有 `INT_MAX` 检查 | 源码对照；D9–D11 |
| 2 | 数组/缓冲区越界 | `net_types.hpp:762` `RecvFrom`、`socket_compat.hpp:309` `GetSocketOptionInt` | 无问题：`address_length` 由调用方给容量；`value == nullptr` 显式 `EINVAL` | 代码 + 补测 `RecvFrom` 用例 |
| 3 | 生命周期（悬垂/双重释放） | `socket_compat.hpp:187` `CloseSocket`、`file_io.hpp:153` `SetCloExec` | 无问题：`CloseSocket` 幂等（`IsValidSocket` 守卫）；fd 借用契约明确；`WakeEvent::Close` 与 `Notify/Drain` 并发已有测试（`test_platform_cross.cpp:1405`） | 测试存在；无 UAF 路径 |
| 4 | 未定义行为 | `net_types.hpp:498/537` `pread/pwrite`、`file_io.hpp:226` `Truncate` | 无问题：`count>0xFFFFFFFF` 先 `EINVAL`；`count==0+nullptr` 短路；`off_t` 强转前检查 `length < 0` | 代码 + 测试 `Pread(fd,nullptr,0,0)` |
| 5 | 输入验证（长度/上限） | `socket_compat.hpp:330-370`、`net_types.hpp:498` | 基本完整：`INT_MAX`/`0xFFFFFFFF` 上限均显式失败；`Truncate` 的 `path==nullptr`/`size<0` 返回 `EINVAL` | 代码 |
| 6 | 错误处理（吞错/资源泄漏/断言终止） | `file_io.hpp:240`、`socket_compat.hpp:187` | 部分吞错：`Truncate` 忽略 `_close` 失败、`CloseSocket` 忽略关闭失败——均属清理路径，可接受但应在文档标注；`__fastfail` 风险已通过负 fd 拦截收敛 | 代码；P3 |

**审计结论**：无内存破坏类缺陷；风险集中在 Windows 目标（整数截断、错误域不统一）。P1 项 D9/D10 因 Windows 不在 CI 而未被测试暴露。

## 7. 用法演示 + 文档时效

**用法**：

1. 常规测试：`tests/platform/run.sh`（独立最小工程，`cmake -S tests/platform -B .build-plat-tests`）。
2. 本轮补测（可直接复跑）：
   ```
   g++ -std=c++17 -O2 -Wall -Wextra -Werror -I include \
       tests/platform/test_platform_api_gaps.cpp -o /tmp/g2c_api_gaps && /tmp/g2c_api_gaps
   # 实测输出：platform api gaps: checks=39 failures=0
   ```
3. 头文件用法（`file_io.hpp` 头注释自带，可编译）：
   ```cpp
   #include "go2cpp/platform/file_io.hpp"
   if (go2cpp::platform::Fsync(fd) != 0) { /* 数据可能未落盘 */ }
   const ssize_t n = go2cpp::platform::Pread(fd, buf, len, offset);
   ```

**文档时效**：

- `docs/modules/portability.md`：顶部状态「只标注，不实现 / 仅 Linux-x86_64」**已过期** → 修正为「platform 抽象层已落地，业务层仍有 Linux 专用路径」，并列出 67 处 `_WIN32` 分支与未实现项（epoll/IOCP、futex 替代、x64 汇编）。
- 同文件 §七「现状结论」称「Go2Cpp 当前 = Linux/x86_64 专用」→ 修正为分层结论（platform 已跨平台 + 并发/IO 核心仍 Linux 专用 + 能力缺口显式失败）。
- `docs/modules/compatibility.md`：**不存在**（`ls docs/modules/` 无此文件）。相关主题分布在 `docs/modules/go-api-compat.md`、`docs/modules/low-dependency-architecture.md`。未创建新文档（不在授权改动的最小集合内，且无过期内容可修）；建议后续统一命名。

## 8. 结论

- **达标（有条件）**：
  - 8 节齐全、每节有 file:line/命令/数字证据；
  - public API **49/49 = 100%** 直接调用覆盖，补测 12 项、39 checks 全过；
  - 性能证据：POSIX 包装零开销（6 条指令 + `call send@PLT`）；
  - 安全：无内存安全缺陷；P1×2（Windows 整数截断）、P2×4（errno 域）、P3×4 已记录并给修法。
- **已改进（未 commit，遵守不提交约束）**：
  - `tests/platform/test_platform_api_gaps.cpp`（新增，纯 ASCII，39 checks）；
  - `docs/modules/portability.md`（2 处过期修正：顶部状态 + §七结论）。
- **明确不修**：`src/platform`、`include/go2cpp/platform` 只读——D1–D14 全部只记录不修（缺陷清单供后续 PR）。
- **未做项**：
  1. **Windows 实机编译/运行**（本环境仅 Linux/WSL，跨平台分支只做代码审查）→ 本报告最大可信度边界；
  2. 全量 CMake/ctest（约束禁止，用单文件直编替代）；
  3. L6 变异测试（改坏→红→还原）——35 分钟预算不足；
  4. 性能 5 轮中位 + CV + 绑核基线（header-only 模块无独立 benchmark，用汇编证据替代）；
  5. `tests/platform/CMakeLists.txt` 注册新补测 target（直编命令已验证，CMake 追加 3 行待做）。

## 9. B1 补测记录（2026-11-27，HEAD 46fa9f2，分支 feat/isolated）

> 构建：`.build-b1`（`cmake -S . -B .build-b1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> 本机 WSL2，Release；只改测试文件，未改产品代码。


- **① 补齐**：`tests/platform/test_platform_a2_stress.hpp:206` `TestBulkPrimitives` iterations 100,000→125,000；实测 **primitive_calls=1,100,000**（每轮 8 原语 + 10 万映射），0.98 s，ns/op=890，fd 5→5 无泄漏。
- 命令：`cd .build-b1 && ./go2cpp_platform_test`；结果 **checks=1,176,384 failures=0**（A2 段），whole `platform: 1,176,923 checks, 0 failures`。
- 变异：本模块未做（报告 §A2 已记录 3 条历史变异：ECONNRESET 映射 / O_NONBLOCK / 幂等 close）。

---

## 10. C46 / 差异记录 #15 补测（2026-11-27，分支 feat/isolated，工作区）

**D15（差异记录 #15，C46，已修 2026-11-27）**：本表漏列的一处 P2——Windows 的 `poll()` 曾对 MinGW
走 `select()` 回退；`FD_SETSIZE` 恒为 64，`FD_SET` 对第 65 个及之后的 fd **静默丢弃**，多 fd 等待会漏事件。
现 MinGW/MSVC 统一 `WSAPoll`（`net_types.hpp` 的 Windows `poll()` 段），Linux 仍走系统 `poll()`。
回归用例：`tests/platform/test_platform_cross.cpp::TestPollBeyondFdSetSize`（80 个 socket，最后一个置数据）；
数据：Linux `.build-affix-plat` ctest 3/3；Windows MinGW 13 `.build-win-all` 359 checks / 0 failures；
变异（改回 select）→ `FAIL ready == 1`（279 checks / 1 failure）→ 还原绿。

## 9. 九阶段重滚（2026-11-29，HEAD `632520b` 起）

> 前序巡检（§0–§8）基于 `3da0a94`；本节所有数字在 `632520b` 及后续提交上实测。
> 环境：WSL2 Ubuntu 24.04，`/proc/loadavg` 开跑前 = 2.70 / 1.20 / 0.50（有并行 agent）。
> 构建：`cmake -S tests/platform -B .build-plat9 -DCMAKE_BUILD_TYPE=Release`；bench 用 `-O2` 独立编译。

### 9.1 本轮提交（每步落盘）

| commit | 阶段 | 内容 |
|---|---|---|
| `f16c7ad`+`adc9eb9` | ① 调研 | `docs/research/platform-industry.md`（80 行，libuv/Asio/Rust，file:fn + URL + 抄/不抄） |
| `4847632` | ② 矩阵 | `docs/research/platform-gap.md`（9 维、G1–G7.5） |
| `67aadd2` | ③ 二次滚动 | 修 4 处误判：原语 110 万→**85 万**、12/6→**13/5**、67→**70**、能力缺口 4→**3** |
| `ecaae1d` | ④ 抽象层 | `platform_capabilities.hpp` + `platform_ops.hpp` + 测试（91 checks） |
| `632520b` | ④ 错误码 | 7 个 Windows 失败分支统一 `errno = WsaToErrno(...)`；补 3 个 WSA 码 |

### 9.2 架构自检 6 项

| # | 检查项 | 结论 | 证据 |
|---|---|---|---|
| 1 | **新增平台要改几处** | **2 处**：能力掩码一个 `#elif` + 表选择一个分支（此前 8 文件 / 70 处 `#if`） | `platform_capabilities.hpp`（`#if _WIN32 / #else`）、`platform_ops.hpp`（两表 + `GetPlatformOps`） |
| 2 | 业务层是否仍有平台分支 | **部分**：platform 外全项目仍有 **361 处** `_WIN32`（tunnel/logging/app 的 Win32 API 直调），但 **socket 原语调用点已可走表**，不再新增分支 | `grep -r "defined(_WIN32)" src include --include=*.hpp --include=*.cpp \| grep -v platform/ \| wc -l` = 361 |
| 3 | 新增头的依赖面 | `platform_capabilities.hpp` **只依赖 `<cstdint>`**（可全项目安全包含）；`platform_ops.hpp` 依赖 `socket_compat.hpp`（本来就要用 socket） | 头文件 include 段 |
| 4 | ABI / 启动开销 | **零**：无虚函数、无全局构造、无动态分配；表是 `inline const` 静态存储期变量，跨 TU 地址唯一 | `platform_ops.hpp:detail::kPosixOps/kWin32Ops` |
| 5 | 分发时机 | **编译期**：能力位是 `constexpr`，可 `if constexpr` 裁剪；表选择是 `#if`，运行时零判断 | `HasPlatformCapability()`、`GetPlatformOps()` |
| 6 | 可验证性 | 表项与实现**逐项指针相等**（11/11），能力位 16/16 与掩码自洽；测试 91 checks / 0 fails | `tests/platform/test_platform_capabilities.cpp` |

### 9.3 objdump 指令数（`-O2`，x86-64）

| 包装层探针 | 指令数 | 说明 |
|---|---|---|
| `Go2cppProbeCreateSocket` | **34** | `socket()` + 两次 `fcntl(F_SETFD)`（cloexec）+ `EnsureWinsockOnce` 的 POSIX 空实现；含 2 次 PLT 调用 |
| `Go2cppProbeSetNonBlocking` | **22** | `fcntl(F_GETFL)` + 分支 + `fcntl(F_SETFL)` |
| `Go2cppProbeClose` | **11** | `is-valid` 判断 + `close@plt` |

> 旧报告 §4 的「6 条指令」是**单个 `Send` 内联后的调用点**口径，与本节「整个包装函数」口径不同，不可直接比较；复跑命令见 `bench/platform/run.sh`。

### 9.4 L1–L6（平台基准）

| 层 | 场景 | 数据（两次运行） | 结论 |
|---|---|---|---|
| L1/L2 | socket 创建+关闭 **1e6 对** | 2,000,000 原语 / 6361ms 与 7237ms；**3180.7 / 3618.7 ns/op**；**157,199 / 138,171 pairs/s**；成功 1,000,000/1,000,000 | 硬门槛 1e6 达成 |
| L3 | 固定种子（xorshift32, seed=20261129）10 万轮 × 2 判据 | 200,000 ops / 0.17–0.18ms；**0.8–0.9 ns/op**；hits=8 | 纯函数无退化 |
| L4 | 文件 3 场景：`Truncate` 10 万 / `AtomicRename` 2 万 | truncate **4517.7–4633.5 ns/op**（100,000/100,000 成功）；rename **12,943.1–14,457.5 ns/op**（20,000/20,000 成功） | 3 场景覆盖 |
| L5 | 混合：socket + 非阻塞 + close + WakeEvent Notify/Drain | 500,000 ops / 881.66ms；**1763.3 ns/op**；100,000/100,000 成功 | 分支不互相拖累 |
| L6 | 变异：删除 POSIX 掩码的 `kFilePoll` 位 | 掩码 `0xffff → 0xff7f`，`FAIL ... Has(kFilePoll)`，**failures=1**；还原后 `0xffff / 0 failures` | 红→绿成立 |

### 9.5 十八类检查（前 5 类）

| # | 类别 | 结论 | 证据 |
|---|---|---|---|
| 1 | 资源泄漏 | **通过**：1e6 轮创建/关闭后 fd 数不变（A2 `fds_after == fds_before`）；bench 100% 成功 | `test_platform_a2_stress.hpp:252-256` |
| 2 | 整数截断 | **通过**：`platform::Send/Recv` 对 `length > INT_MAX` 返回 `EINVAL`；Windows 分支有守卫 | `socket_compat.hpp` Send/Recv 段 |
| 3 | 未初始化 | **通过**：`CreateSocket` 内部 `EnsureWinsockOnce()`；`SetCloExecSocket` 注释更正为「无效句柄返回 false」 | `socket_compat.hpp:124/146` |
| 4 | 错误处理 | **已统一**：7 个 Windows 失败分支写 `errno`；补 `WSAENETDOWN/WSAEPROTONOSUPPORT/WSAENOTINITIALISED` | `632520b` |
| 5 | 平台差异 | **可查询**：16 个能力位、Windows 缺 3 项（file_nonblocking/file_poll/vector_io）、futex 为条件能力 | `platform_capabilities.hpp`、91 checks |

### 9.6 ≥2 库 × 5 维：能力位 + 功能覆盖（跨平台性能不可同机比的替代口径）

| 维度 | libuv | Boost.Asio | go2cpp / Linux | go2cpp / Windows |
|---|---|---|---|---|
| socket 创建/关闭 | ✅ `uv_tcp_init`/`uv_close` | ✅ `socket_ops::socket` | ✅ `kSocketCreate` | ✅ 同左 |
| 非阻塞切换 | ✅ `uv__nonblock` | ✅ `socket_ops::non_blocking` | ✅ `kSocketNonBlocking` | ✅ `ioctlsocket(FIONBIO)` |
| 多路等待 | ✅ epoll/kqueue/IOCP | ✅ epoll/kqueue/IOCP | ✅ `poll`（`kSocketPoll`） | ✅ `WSAPoll`（`kSocketPoll`） |
| 文件 IO | ✅ `uv_fs_*`（线程池） | ✅ `file`/`random_access_file` | ✅ 顺序 IO + 非阻塞 + poll | **部分**：顺序 IO/truncate；❌ file_nonblocking/file_poll（`ENOTSUP`） |
| 唤醒事件 | ✅ `uv_async`/eventfd | ✅ `eventfd`/`CreateEvent` | ✅ eventfd（**累积**） | ✅ CreateEvent（**合并**，`kWakeEventAccumulates=0`） |

> 说明：三者无法在同一台机器、同一负载下比较（libuv/Asio 需要各自构建与事件循环驱动）。
> 因此按任务要求改用**能力位 + 功能覆盖**：go2cpp 在 Linux 覆盖 16/16 位；Windows 覆盖 13/16 位，
> 缺的 3 位都有显式 `ENOTSUP` 与 `PlatformAbilityError`，不存在静默降级。

### 9.7 本轮未做 / 风险

| 项 | 原因 | 风险 |
|---|---|---|
| Windows 分支实机/交叉编译验证 | 本机 `PATH` 无 `x86_64-w64-mingw32-g++`（`NO_MINGW`）；WSL 不能运行 Windows 二进制 | D1–D3 的 `#if _WIN32` 分支仅代码审查；建议下轮在 Windows 侧跑 `tests/platform` 独立工程 |
| 全量重编主工程 | 改的是 `socket_compat.hpp`（公共头），独立工程 4/4 绿；主工程 CMake 配置未在本轮跑 | 理论上可能影响其他 TU 编译；下轮 `cmake --build .build-all` 全量确认 |
| 拆 `net_types.hpp`（963 行、四职责） | 影响全项目包含面，超出 60 分钟预算 | 扩展性仍为「中偏差」；已列入下轮 |
| L5 的 Windows 语义 | bench 只在 Linux 跑；Windows 的 WakeEvent 合并语义无法在 WSL 验证 | 依赖 Windows 侧实机 |

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `include/go2cpp/platform/platform_capabilities.hpp:114`：删除 POSIX 掩码中的 `CapabilityBit(PlatformCapability::kFilePoll)`（`0xffff → 0xff7f`） |
| 红 | `g++ -std=c++17 -O2 -Iinclude -Itests tests/platform/test_platform_capabilities.cpp` → **checks=91 failures=1**（`FAIL test_platform_capabilities.cpp:67: Has(kFilePoll)`） |
| 还原 | `git checkout -- include/go2cpp/platform/platform_capabilities.hpp` |
| 绿 | 同命令 → `checks=91 failures=0 platform=posix mask=0x0000ffff` |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | ：删除 POSIX 掩码中的 （） |
| 红 |  → **checks=91 failures=1**（） |
| 还原 |  |
| 绿 | 同命令 →  |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。
