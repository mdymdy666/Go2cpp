# Windows 跨平台 + 公网自动驾驶计划

> 定时任务：每 30 分钟一轮（`schedule-81c3c114`）。真树 `/UserData/CodexWorkSpace/Go2cpp`。
> 本文是每轮的**唯一入口**：先读「当前轮次 / 下一步队列 / 无法实现清单」，再动手。
> 用户目标（2026-11-08）：**全模块跨平台 Windows，至少两轮三件套；跨平台高性能、多功能、自适应配置的公网设施**。

## 0. 决定性事实（2026-11-08 18:20 实测）

| 项 | 结论 | 证据 |
|---|---|---|
| **Windows 真机（宿主机）** | ✅ **可用，是主验收环境** | 宿主机即 Windows：CMake `D:\Program Files\CMake\bin\cmake.exe`、MinGW `D:\MinGW_win64\mingw64\bin\g++.exe`、**MSVC cl.exe** `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe`、Windows SDK、Python 3.12、Git |
| **代码同步** | ✅ | `rsync -a --exclude='.git' --exclude='.build-*' ... /UserData/CodexWorkSpace/Go2cpp/ /mnt/e/CodexWorkspace/Go2Cpp/`（152 MB） |
| **真机构建** | ⚠️ configure OK（8.1 s），build 在 5% 暴露 3 个真 bug | `sha256.cpp` 的 `__builtin_cpu_supports("sha")`、`steady_clock.cpp` 的 `CreateWaitableTimerExW`/`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`、`winsock2.h` 必须先于 `windows.h` |
| WSL 交叉编译（辅助） | ✅ | MinGW-w64 13-posix + `--sysroot ~/mingw-root`，用于快速 `-fsyntax-only` 批量扫描（244 cpp） |
| **Windows 侧 MinGW** | ❌ **不可用** | `D:\MinGW_win64` 是 **GCC 8.1.0**：缺 `std::from_chars` 浮点（GCC 11+）、`std::filesystem` 不完整、`WSAPOLLFD`/`inet_pton` 未声明——编不了 C++17 项目 |
| **MSVC（真机主路径）** | ✅ | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207` + Windows SDK 10.0.26100；CMake generator `Visual Studio 17 2022 -A x64` |

### 0.1 MSVC 首编暴露的三个根因（都证明「MSVC 分支从未被编译」）

| # | 现象 | 根因 | 修法 |
|---|---|---|---|
| M1 | `fec_controller.hpp:129` 报「语法错误: return」，连锁崩到 `corecrt.h`，**595 条 `error C`** | 源文件 UTF-8 无 BOM + 大量中文注释，**MSVC 默认按 GBK 解析** → 注释字节被当代码 | 加 **`/utf-8`**（加后 `error C` 归零） |
| M2 | `cl : error D8021: 无效的数值参数"/Wextra"`（每个 vcxproj 一条） | CMake 把 **GCC 专用 `-Wall -Wextra -Wpedantic` 无条件传给 MSVC** | `if(MSVC)` 分支给 `/W4 /permissive-`；`cmake/*.cmake` 28 文件 197 处选项变量化 |
| M3 | 72 条 `error C` 集中在 `ssize_t` | MSVC 的 CRT 不提供 POSIX `ssize_t` | `net_types.hpp` 补 `typedef SSIZE_T ssize_t` |
| M4 | `LNK2001`（`hash::IEEETable` 等 `extern const` 表） | `WINDOWS_EXPORT_ALL_SYMBOLS` **不导出数据符号**，项目无 `dllexport` 宏体系 | MSVC 下 `BUILD_SHARED_LIBS=OFF`（**必须只作用于 MSVC**，否则会改变 Linux 的 `.so` 形态） |
| M5 | `fiber.cpp` 的 `mmap/mprotect/munmap` 不存在 | Windows 无这类 API | `#if defined(_WIN32)` 内用 `VirtualAlloc/VirtualProtect/VirtualFree`；Linux 一行未动，growable stack 仍只在 Linux/x86_64 |
| `tc netem` 公网注入 | ❌ | `id -u=1000`、`CapEff=0`、`sudo` 要密码 → 改用 `include/go2cpp/net/simulated_network.hpp`（用户态，107,187 checks） |

> **结论修正（2026-11-08 18:38）**：此前「Windows 运行验证不可行」的结论**作废**——
> 那是只查了 `C:\Program Files\Microsoft Visual Studio\2022\`（空壳）就下的判断，
> 实际 VS 2022 BuildTools 在 `C:\Program Files (x86)\...`、Community 在 `D:\Program Files\...`，
> 且 MinGW 与 CMake 都在 PATH 上。**Windows 真机就是主验收环境**，交叉编译降级为辅助扫描手段。

## 1. 复现命令

```bash
# 1) 装交叉工具链（一次性，不需要 root，约 300 MB）
python3 scripts/windows/install_mingw_cross.py

# 2) 单文件语法检查（最快的全模块扫描方式）
~/mingw-root/usr/bin/x86_64-w64-mingw32-g++-posix --sysroot=$HOME/mingw-root \
  -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -fsyntax-only src/xxx.cpp

# 3) 完整交叉构建（小 profile，先跑通工具链再扩）
cmake -S . -B .build-win \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_WITH_BENTO=OFF -DGO2CPP_WITH_MCP=OFF -DGO2CPP_WITH_APP=OFF
cmake --build .build-win -j8
```

## 2. 轮次队列（每轮只做一项，做完更新本文件）

| 轮 | 任务 | 验收（可复跑） | 状态 |
|---|---|---|---|
| **R1** | 工具链 + CMake toolchain + 本计划 | 探针编译出 `pei-x86-64` | ✅ 2026-11-08 18:22 |
| **R2** | 全模块 `-fsyntax-only` 扫描（244 个 cpp） | 报告 `docs/reports/windows-syntax-scan.md`：**153 通过 / 91 失败** | ✅ 2026-11-08 18:35 |
| **R2.5** | **真机构建修 3 个 bug**：`sha256` 的 `__builtin_cpu_supports("sha")`、`steady_clock` 的 `CreateWaitableTimerExW`/宏、`winsock2` 顺序 | Windows 侧 `go2cpp_platform`/`go2cpp_hash` 构建 **exit 0**（主 agent 复跑） | ✅ `23b4164` 2026-11-08 19:25 |
| **B1** | **G2 接线调研**（阶段 1-2，只读） | `docs/reports/g2-reorder-wiring-plan.md`（69 行） | ✅ `5d0052c` |
| **B1'** | **G2 接线实装**（阶段 3-5） | `ctest -R bento` **63/63**；A/B：retx −8%、fast −7%、pto −12%、loss1 p99 52→8 ms；**但 loss10 255→310 ms 负收益 → 默认 OFF** | ✅ `5884ae2` 2026-11-08 19:26 |
| **B2** | **G4 接线调研**（阶段 1-2，只读） | `docs/reports/g4-fec-adaptive-plan.md`（60 行） | ✅ `d11672d` |
| **B2'** | **G4 接线实装**（阶段 3-5） | 默认 OFF 逐字节一致（groups 0/1250、bytes 0/435,000）；`ctest -R bento -j1` 63+1skip；0% 开销 14.5%→8.2%、10% p99 393→317 ms（**3 轮、轮间极差 20%，不作定论**） | ✅ `b2ee60a` 2026-11-08 19:57 |
| **B3** | **G1-C1 协议层**（`kCapArrivalTime` + ACK 到达时间表编解码） | 357 checks；`ctest -R bento` **65 项 100%**；旧格式六组输入 `diff` 为空 | ✅ `09b5eab` 2026-11-08 20:09 |
| **R3a** | **socket 四件替换**（`sys/socket.h`/`netinet/in.h`/`arpa/inet.h`/`netdb.h` → `platform/net_types.hpp`），范围限 network/p2p/tunnel/rpc（**避开 bento/os** 以免与 G2 冲突） | Linux `ctest -R 'network\|p2p\|rpc\|tunnel'` 全绿 + Windows 交叉失败数下降 | 🏃 子 agent `f5a461dc` |
| **R3b-1** | **`sys/un.h` 8 个文件**（最大卡点：gateway/address/address_resolve/tls_transport/http/socket/sse/websocket） | Windows 交叉该 8 文件 `sys/un.h` 错误清零 + Linux `ctest -R 'network\|app'` 不回归 | 🏃 子 agent `650d2480` |
| **R3b-2** | 5 类 POSIX 依赖清零（`sys/uio.h`/`poll.h`/`ifaddrs.h`/`netinet/tcp.h`/`SIGPIPE`）+ 顺带修 WSAPoll 后端 5 bug、`http.cpp` 跨平台 | Linux `ctest -R 'network\|p2p\|rpc\|tunnel'` **14/14**；Windows 交叉 49 cpp **PASS 28→37 / FAIL 21→12** | ✅ `c6ae174` 2026-11-08 19:59 |
| **R3c** | `os`/`debug`/`distributed` 的 POSIX 部分 | Windows 交叉 19→0；Linux 30/31（1 项既有失败有基线对比） | ✅ `17655e1` 2026-11-08 20:58 |
| **R3d** | bento(17)/app(3)/p2p(4) + `context_backend_win32.cpp` 的 `nothrow` 真 bug | Windows 交叉清零 + Linux bento/p2p 不回归 | 🏃 子 agent `a84b678d` |
| **R4** | **MSVC 构建适配**（`/utf-8`、`/Wextra`、`ssize_t`、静态库、VirtualAlloc 栈、POSIX-only 排除） | 错误 **595 → 17**（CMake 层清零 D8021/LNK）；剩余 4 类见下 | 🔄 主体完成（`1e8ecfe5` 产出 44 文件，主 agent 接手验收） |
| **R4b** | 剩余 17 个：futex(8)/poll(5)/syscall.h(1)/unistd.h(3) | MSVC **0 error** + `ctest -C Release` 首跑 | 🏃 子 agent `bdb1b47b` |
| **R3e** | **链接期缺口**：os 的 14 个 Windows 空 TU 但 CMake 未排除 → 全量链接会缺符号 | Windows **全量链接**（不再只 `-fsyntax-only`）通过 | ⏳ R4 之后 |
| **R5** | **完整 Winsock 移植**（`rpc/transport.cpp` 25 处、`p2p/turn_server.cpp` 16 处、`p2p/transport.cpp`） | 这三个模块在 Windows 下真能用（不再排除） | ⏳ 独立多轮任务 |
| **R3d** | bento 收尾（`link.hpp` 的 socket 头、`channel.cpp` 残余） | 同上 | ⏳ 后续轮次 |
| **R4** | B 类符号：`platform/posix_compat`（`O_CLOEXEC`/`pread`/`S_ISLNK`/`SIGPIPE`/`uid_t`） | B 类清零 | ⏳ |
| **R5** | D 类真 bug：`context_backend_win32.cpp` 缺 `<new>`、`filepath.cpp` `detail`、`SplicePipe` | 5 处全修 | ⏳ |
| **R6** | C 类：第三方库 `#if` 排除 + 文档记「需 Windows 版」 | 相关文件不再因缺库失败 | ⏳ |
| **R7–R8** | 按模块收尾（os/bento/storage/tunnel/media），每轮 1–2 模块 | 各模块 0 error | ⏳ |
| **R9** | CMake 全量交叉构建（先小 profile 再扩到 bento/mcp） | `.build-win` 生成 exe/dll，0 error | ⏳ |
| **R10–R14** | **第一轮三件套**（代码/单测/文档）：每模块补 Windows 分支测试 + 文档 | 每模块三件齐；文档写清「哪些分支只在 Windows 编译」 | ⏳ |
| **R15–R18** | **第二轮三件套**（复查后的版本：边界 + 静态检查 + 文档对齐） | 二次报告 | ⏳ |
| **并行 A** | 公网 G2 重排直方图接线（`ReliableChannel` 判丢） | 模拟器矩阵：丢包 1/5/10% 重传率下降 | ⏳ |
| **并行 B** | 公网 G4 FEC 控制器接线（自适应冗余度） | 0%/10% 丢包冗余度自动匹配 | ⏳ |
| **并行 C** | G1 反馈通道 C1（`kCapArrivalTime` + ACK 时间表编解码） | 单测：往返一致 + 旧格式兼容 | ⏳ |

## 3. 无法实现清单（如实记录，不粉饰）

| # | 做不到的项 | 根因（实测） | 替代方案 / 后续 |
|---|---|---|---|
| W1 | ~~Windows 运行期验证~~ **已解决（2026-11-08 18:38）** | 宿主机即 Windows，有 MinGW + MSVC + CMake + SDK | 直接在 `E:\CodexWorkspace\Go2Cpp` 构建并跑 `ctest`；WSL 侧 rsync 同步源码 |
| W2 | **MSVC 专有行为**（`/W4`、`__declspec`、`#pragma warning`） | VS2022 目录是空壳（无 `cl.exe`） | MinGW 覆盖 `#if defined(_WIN32)` 分支；MSVC-only 差异写进文档，待真机验证 |
| W3 | **`tc netem` 内核级公网注入** | `CapEff=0`、`sudo` 需密码 | 已用 `include/go2cpp/net/simulated_network.hpp` 替代（丢包/延迟/抖动/乱序/限速，同种子可复现） |
| W4 | **SIGSEGV 增长栈在 Windows** | `fiber.cpp` 的 growable 栈依赖 Linux `SIGSEGV` + `sigaltstack`；Windows 用 `CreateFiber` 固定栈 | 文档标注「Windows 强制固定栈」；若需增长栈需改用 `VirtualAlloc` 保留 + `PAGE_GUARD`（独立任务） |

## 4. 每轮固定动作

1. 读本文件 §2 找到第一个 `⏳`；
2. 只做这一项；编码类拆给子 agent（prompt 必须含「简化中文思考」约束、授权路径、独立 build 目录、不 commit）；
3. 主 agent 验收（复跑命令 + 抽查 diff）→ 指名文件提交；
4. 更新 §2 状态与「轮次记录」；
5. 汇报五段式，≤10 行。

## 4.5 验收铁律（2026-11-09 起，**高于本文件其它所有内容**）

> 用户定调：**语义完全一致是跨平台的最高标准，绝对不允许跨平台语义差距**。
> 完整规范见 `docs/correctness-standards.md` §六。本文件内所有任务，凡涉及
> `#if defined(_WIN32)` / `#else` 平台分支的，**必须**满足：
> 1. 同一用例在 Linux/Windows 跑出**相同结果**（对照测试，不是「都能跑」）；
> 2. 给「Linux 语义 → Windows 语义 → 零差异理由」映射表 + 错误码映射表；
> 3. 覆盖「缓冲区不足/超时/部分成功/并发」四类边界；
> 4. commit 附「语义等价审查」结论。
> **不接受**：`ENOSYS` 占位、`std::mutex` 替代 futex、非原子模拟原子、标志位静默置 0、
> 循环调用掩盖边界差异。发现即打回重做。

## 4.6 文档主线（2026-11-09 起，**当前重心**）

> 用户定调：**语义完全一致是跨平台最高标准**；后续要求「参考越多越好 + 支持 Win7」，
> 再要求「所有 Linux 相关代码都要在开源库（带版本）找到等价实现并给出迁移方案」。

### 4.6.1 两套文档（分工明确，不重复）

| 文档 | 粒度 | 规模 | 状态 |
|---|---|---|---|
| **`important_docs/platform_diff/`** | **API 语义层**（48 类系统调用 × Windows 等价 × 三档判定） | **15 章 + README + 台账 + 交叉检查 = 18 文件，约 4400 行** | R2.5 补全完成；R2.6 正在修 10 处矛盾/8 处过时 |
| **`important_docs/platform_diff_code/`** | **代码点级**（3302 个 Linux 代码点 → 开源库 `文件:函数` → 迁移方案） | README + INVENTORY（844 行，452 文件逐文件清单） | 刚建；`src/concurrency` 135 点正在分析 |

### 4.6.2 参考项目（9 个，源码在 `/tmp/refsrc/`）

libuv **1.53.0**、SQLite **3.8.2**、SDL2 **2.32.4**、curl **8.5.0**、zlib **1.3.2**、
libevent **2.1.8**、OpenSSL **4.0.3**、CPython **3.8.2**、boost **1.83**（含 Asio 1.28.2）。

下载方式：`archive.ubuntu.com` 的 pool 目录 HTTP 直连（`deb-src` 未启用、WSL 内 GitHub 不通）。

### 4.6.3 三档判定（**唯一合法**）

`等价` / `近似等价（须论证）` / `不可能等价（须论证）`。
第四档（「降级可接受」/「等价可选」/「部分等价」等）**一律非法**——R2.6 正在收敛残留。

### 4.6.4 交叉审查发现的硬伤（R2.5）

| 项 | 数量 |
|---|---:|
| 判定矛盾（同项在不同章判成不同档） | **10** |
| 事实错误（行号/版本/算术） | **10** |
| 过时数据（与当前代码相反） | **8** |
| 行号抽查相符率 | **67%**（24 处仅 16 对） |
| 三档外的措辞种类 | **9** |

最严重的三条：① `timeBeginPeriod` 文档说「未使用」，实际 `futex.hpp:211-217` **无条件调用且不 `timeEndPeriod`**（代码 bug）；② 台账自称「第四档只在禁止说明」——自审失效；③ `13` 章「48+4=60」算术不成立。

### 4.6.5 文档分析挖出的真实代码 bug（**文档的副产品**）

| # | 位置 | 问题 |
|---|---|---|
| 1 | `cmake/Go2CppModules.cmake:355` | `if (CMAKE_SYSTEM_NAME STREQUAL "Linux")` 内层再判 `if(WIN32)` **永远不可达** → `hook_win32_stub.cpp` **从未被编进去** |
| 2 | `src/debug/debug_server.cpp:1442` | `ProcessStats` 在 Windows 读 `/proc` 失败 → **返回全 0 假数据** |
| 3 | `src/platform/steady_clock.cpp:102-141` | 高精度 timer 是**静态单例** → 并发 `SleepNanos` 互相取消、`INFINITE` 可能**永久挂住** |
| 4 | `src/network/socket.cpp:1155/1229` | `accept`/`connect` 判 `errno`，但 Winsock 写 `WSAGetLastError()` → **非阻塞路径不可用** |
| 5 | `src/platform/futex.hpp:211-217` | `timeBeginPeriod(1)` **无条件调用且不配对 `timeEndPeriod`** → 全局功耗副作用 |

> 这 5 条都**不是**「编译错误」，而是**语义/逻辑 bug**——只有逐行读代码才能发现。

## 5. 轮次记录

- **2026-11-08 18:15–18:25（R1）**：确认 Windows 交叉编译可行（MinGW 13-posix + `--sysroot`），
  落地 `scripts/windows/install_mingw_cross.py`、`cmake/toolchains/mingw-w64.cmake`、本计划；
  探针 `pei-x86-64` 317 KB。
- **2026-11-08 18:25–18:35（R2）**：244 个 cpp `-fsyntax-only` 扫描 → 153 通过 / 91 失败，
  错误分 A/B/C/D 四类（A 类 POSIX 头缺失 71 处为主因），报告 `docs/reports/windows-syntax-scan.md`。
- **2026-11-08 18:36–18:40（R2.5）**：**修正结论**——宿主机就是 Windows 且工具链齐全
  （CMake/MinGW/MSVC/SDK）。同步 152 MB 到 `E:\CodexWorkspace\Go2Cpp`，真机 configure 8.1 s 通过，
  build 在 5% 暴露 3 个真 bug（都在「从未被编译过的 `_WIN32` 分支」里）。派子 agent 修。
- **2026-11-08 19:25（R2.5 完成）**：`23b4164` 修好 3 个 bug——SHA-NI 改 CPUID 手动检测
  （`cpuid_sha_ni=1`、FIPS 标准摘要）、`SleepNanos` 改 `GetProcAddress` 动态解析
  （5 ms→avg 5.191 ms / max_late 0.478 ms，退化会 ~15.6 ms）、新建 `platform/net_types.hpp`。
  主 agent 复跑 Windows `go2cpp_platform`/`go2cpp_hash` 构建 exit 0。
- **2026-11-08 19:28（R3a 启动 + B1 完成）**：G2 接线方案落盘 `5d0052c`（69 行，精确到行），
  实装 agent `ad2e1520` 在跑（先补 UdpProxy 乱序注入 → 5 点接线 → A/B）；
  R3a agent `f5a461dc` 在跑（socket 四件替换，避开 bento/os）。
- **2026-11-08 19:24（R3a 完成）**：`491229e` 替换 18 文件 / 35 处 socket 四件头；
  Linux `ctest -R 'network|p2p|rpc|tunnel'` **14/14**；Windows 交叉 **PASS 26→35 / FAIL 35→26**，0 回归。
- **2026-11-08 19:26（B1' 完成）**：`5884ae2` G2 接入，`ctest -R bento` **63/63**；
  A/B 有收益（retx −8%/fast −7%/pto −12%/loss1 p99 52→8 ms）但 loss10 与带延迟负收益，
  **默认 OFF 是正确的**——这是「接了但默认不开」的诚实结论。
- **2026-11-08 19:30（B2' + R3b-1 启动）**：G4 实装 `0e6c1fa6`（等 G2 提交后开盘，满足串行约束）、
  R3b-1 `650d2480`（sys/un.h 8 文件，动 network/app，不碰 bento）。
- **2026-11-08 19:40（R3b-1 完成）**：`04c1824` Windows Unix socket 适配——MinGW 13 **自带 `<afunix.h>`**
  （布局与 POSIX 逐字节一致，sizeof=110），顺带发现 `windows.h` 的 `#define Yield() SwitchToThread()`
  会劫持 `Scheduler::Yield` → `#undef Yield`。全树 Windows 交叉 PASS 166→168。
- **2026-11-08 19:59（R3b-2 完成）**：`c6ae174` 5 类 POSIX 依赖清零；Linux 14/14；
  Windows 交叉 49 cpp **PASS 28→37 / FAIL 21→12**；顺带修 2 个真 bug（WSAPoll 后端 5 处、`http.cpp` 跨平台）。
- **2026-11-08 19:57（B2' 完成）**：`b2ee60a` G4 自适应 FEC，默认 OFF 逐字节一致；
  0% 丢包开销 14.5%→8.2%、10% p99 393→317 ms，但 **3 轮且轮间极差 20%，数据不作定论**。
- **2026-11-08 20:09（B3 完成）**：`09b5eab` G1-C1 ACK 到达时间表——357 checks、`ctest -R bento` 65 项 100%、
  旧格式六组输入 `diff -u` 为空。**设计偏差**：`kAckPayloadMaxBytes` 保持 73 未 +64B，改为
  「SACK 块与时间表共享 16 个 4B 单元」（nblocks + m ≤ 16）——因为既有
  `test_fast_retransmit.cpp:256/282` 锁定了 73 这个值，改 137 会挂 2 条断言且该文件不在授权内。
  代价：SACK 打满 16 块时时间表 m=0（有意取舍，已写进注释）。
- **2026-11-09 09:12（R4 主体验收）**：`1e8ecfe5` 结束但无最终汇报（按「无产出结束」规则接手）——
  工作区 44 文件成果有效：CMake 28 文件 197 处选项变量化、`net_types.hpp` 补 `ssize_t`、
  `fiber.cpp` 用 VirtualAlloc 替代 mmap、`filepath.cpp`/`base64.cpp`/`deflate_writer.hpp` 修 MSVC 兼容。
  MSVC 错误 **595+78+1+2 → 17**。
- **2026-11-09 09:35（R4b 启动）**：剩余 17 个全是「POSIX 设施缺条件编译」：
  futex 8（`channel.cpp:178/191`，Windows 降级 `std::mutex`，**Linux 分支不动**）、
  poll 5（`relay/splice_pipe.cpp`，改用 net_types 的 `poll→WSAPoll`）、
  `sys/syscall.h` 1（`network/io.cpp`，epoll 部分 `#if __linux__`）、
  `unistd.h` 3（tests/config）。派 `bdb1b47b`。
- **2026-11-08 20:58（R3c 完成）**：`17655e1` os/debug/distributed 交叉 19→0（22 文件 +530/−5）。
  **基线对比**：`go2cpp_debug_module_demo` 的 `[FAIL] 应采集到事件` 在 `8fbb30a` 干净 worktree 上
  8 次跑同样失败 6 次，改后也是 6/8 —— 证明是既有高频时序失败，非本次引入（不是「顺手放过」，
  而是有对照）。**同时发现链接期缺口**：os 14 个文件在 Windows 是空 TU，但 CMake 未排除，
  `-fsyntax-only` 看不出来、全量链接会缺符号 → 列为 R3e。
- **2026-11-08 20:10（协作问题记录）**：G4 的提交 `b2ee60a` **夹带了** G1-C1 在
  `cmake/Go2CppBento.cmake` 里的 3 行测试注册（并行 agent 同改一文件、提交时未按路径前缀过滤）。
  当时该 commit 引用了尚未提交的 `test_protocol_ack_time.cpp`，历史不自洽；已由 `09b5eab`
  补上源文件使 HEAD 自洽。**教训**：并行 agent 同改 `cmake/*.cmake` 时，提交必须按
  「文件 + 内容块」核对，不能只看文件级 ownership。

