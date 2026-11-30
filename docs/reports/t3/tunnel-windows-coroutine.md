# tunnel Windows 协程支持方案（三方案对比 + Windows Fiber API 试点）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；`git log -1` 复核 **cd22027**（20:53，另一 agent 的 docs 提交；≥ 基线 a2819bd）。
- **只写**本文件 + 新增 `include/go2cpp/tunnel/win_fiber_runtime.hpp`（untracked）；**真树既有 src/include 零改动**。试点补丁只打在 Windows 副本树 `E:\CodexWorkspace\Go2Cpp-winfiber-src`（20:55 从真树工作树 rsync，当时 `server.hpp` 已含他人未提交改动）。**未 commit**。
- 试点构建：`.build-winfiber`（MSVC 2022 19.44 x64、TLS=OFF、tests=OFF）→ `tunnel-server.exe`/`tunnel-client.exe`，**0 error**。

## 一、结论

1. 现状：`server.hpp:177` 的 `#if !defined(_WIN32)` 排除 `FiberRuntime`；Windows 走 `server.cpp:1545` 的每连接线程分支 → 1000 并发 **6032 线程**（上轮 `tunnel-windows-verify.md`）。
2. **Fiber API 试点成功**：1000 并发 **100%**、server 峰值 **42 线程**（1 client 场景 **14 线程**）、**6.44 s**（线程模式基线 24.12 s）。
3. **推荐方案 3**（复用项目已有 `context_backend`）：Windows 不需新写运行时；`MakeContext/JumpContext` 已有 Fiber API 与 Win64 asm 双后端。方案 2（本次试点）可作过渡/备选。

## 二、三方案对比

| 方案 | 可行性（实测/代码事实） | 工作量 | 风险 |
|---|---|---|---|
| 1. ucontext | **不可行**：MSVC 无 `<ucontext.h>`；本机 MinGW-w64 13.2（winlibs、posix 线程模型）全树搜不到 `ucontext.h`；Cygwin 有但本项目不用。移植 ucontext 本质是写换栈 asm（=方案 3） | 高 | 高（自写 asm + TEB/SEH/栈兼容） |
| 2. Windows Fiber API | **可行，已试点**：`CreateFiberEx/SwitchToFiber/DeleteFiber`；切换往返 **118 ns**；建/删 1000 协程 6.0/10.5 ms | 中：~350 行运行时 + 3 处调用点 | 中：fiber 只能同线程建/跑/删；`thread_local` 不随 fiber 切换（调度器显式设置即可）；入口不能 return；**定时器粒度 4.4 ms（本机）→ 1–2 ms poll 退化，需 `timeBeginPeriod(1)`**（实测 1.96 ms）；MinGW `thread_local` 析构与 fiber 切换有堆损坏实证（用 POD 指针规避） |
| 3. Boost.Context / fcontext | **项目已内置，无需引入 Boost**：`src/concurrency/context_backend_win32.cpp`（Fiber API）+ `context_backend_win32_asm.cpp`/`ctx_switch_win64.asm`（Win64 MASM），统一原语 `go2cpp::detail::MakeContext/JumpContext`；CMake `go2cpp_fiber` 按 `GO2CPP_FIBER_BACKEND=native/asm` 选择；vendored coost 亦有 `_WIN32` 版 `context_x64.S/.asm` | **最低**：改 `coroutine.hpp` ~100 行（ucontext → 两原语、删 Windows 排除），Windows 后端已有 `go2cpp_fiber_cross_platform` 测试 | 低：Windows 栈由 `CreateFiber` 自管（栈池逻辑失效但无害）；`JumpContext` data 走 TLS 中转 |

## 三、试点结果（Windows Fiber API，MSVC x64）

| 场景 | server 峰值线程 | 成功率 | 耗时 |
|---|---|---|---|
| 线程模式基线（上轮报告，8 client×125） | 6032 | 1000/1000 | 24.12 s |
| **Fiber 试点 1000 并发（8 client×125，max-connections=4096）** | **42** | **1000/1000 = 100%** | **6.44 s** |
| **Fiber 试点 1000 并发（1 client×1000）** | **14** | 898/1000 = 89.8%（102×502） | 4.59 s |
| Fiber 试点 100 并发（8 client） | 42 | 100/100 | 0.50 s |

- 42 = 6 固定（2 accept + 4 worker）+ 8 控制会话的 mux 线程（receive/heartbeat/sender）+ 数据连接，**与并发连接数无关**；1 client 时 **14 ≈ Linux 协程 12**。
- 1 client 的 102×502 是单本地目标 accept 队列溢出（上轮单目标 1000 并发仅 40.4%，同源），非隧道缺陷；8 client 时 100%。
- 1000 并发默认 `max_connections=1000` 会多出 8×503（public+控制+数据连接超限）；调到 4096 即 100%。
- 压测陷阱：Windows Python **1000 线程 barrier 直接 BrokenBarrierError**；线程版脚本曾误报 96%/31 s，改 asyncio 单循环后 100%/0.50 s——**不要用 1000 OS 线程压 Windows**。

## 四、关键事实（移植必读）

1. 真树 `FiberRuntime` 已是 `concurrency::CoroutineRuntime` 派生（`coroutine.hpp`），Windows 桩只是线程回退；`m_fiber_mode` 在 `server.cpp:1303`、`client.cpp:249` 两处关闭。
2. 项目已有跨平台换栈原语（方案 3 的现成基础），Windows 默认 native 后端就是 `CreateFiber`；asm 后端可 `-DGO2CPP_FIBER_BACKEND=asm` 切换。
3. Windows 上 `LastSocketError()` 返回 WSA 码（10035≠EAGAIN）必须归一为 errno，否则 `FiberSocketStream` 非阻塞读 100% 走错误分支（试点已改副本）。
4. `ThreadCreationAvailable()` 在 Windows 无 RLIMIT，原实现每连接 create+join 一次探测线程；协程化时须短路。
5. 残余阻塞点：协程内 `MuxSession::SendPayload` → `TcpConn::WriteAll`（`mux.cpp:763`）同步写会卡 worker；本次 1000 并发 100% 未触发，慢客户端/发送缓冲满时仍有风险（Linux 同源，未改）。

## 五、工作量与风险

- 方案 3（推荐）：**1–2 人日**——改 `coroutine.hpp` ~100 行 + 删 Windows 桩/`#if` + Windows 构建/压测/ctest + Linux tunnel 回归。
- 方案 2（合并本试点）：**2–3 人日**——运行时收编进 `concurrency`、MinGW 验证、TLS 交互、错误码归一、`ThreadCreationAvailable`、`timeBeginPeriod` 配对、延迟/线程数回归。
- 方案 1：不可行，不估。
- 风险：①TLS 连接仍线程模式（现有约束）；②`timeBeginPeriod(1)` 进程级副作用需与 Stop 配对；③fiber 栈 32 KiB 未验证（试点用 64 KiB）；④MinGW `thread_local` 析构 + fiber 堆损坏（用 POD 指针规避）；⑤mux 同步写（见四.5）。

## 六、复现（试点树，未合并）

```text
rsync -a --delete --exclude .git --exclude ".build*" --exclude "build-*" /UserData/CodexWorkSpace/Go2cpp/ /mnt/e/CodexWorkspace/Go2Cpp-winfiber-src/
# 副本树补丁（真树不改）：server.hpp 3 处 + server.cpp 3 处，见下
cmake -S E:\CodexWorkspace\Go2Cpp-winfiber-src -B ...\.build-winfiber -G "Visual Studio 17 2022" -A x64 -DGO2CPP_WITH_TLS=OFF -DGO2CPP_BUILD_TESTS=OFF
cmake --build ...\.build-winfiber --config Release -j 8 --target tunnel_server tunnel_client
python .dsh_tmp\_winfiber_stress_keep.py 1000   # 8 client；WF_CLIENTS=1 为 1 client 场景
```

副本树补丁点：`server.hpp` ①Windows 分支 include `win_fiber_runtime.hpp` 并删线程桩；②`LastSocketError` 归一 `platform::WsaToErrno`。`server.cpp` ③`m_fiber_mode` 去 `#if !defined(_WIN32)`；④`ThreadCreationAvailable` Windows 直接 true；⑤`Start(4, 64U*1024U)`。
