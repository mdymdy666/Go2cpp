# 04 · `getloadavg`

> **决策**：**返回错误**（`kPlatformUnsupported` + log），**绝不返回 0、绝不做空实现**。
> （0 会被读成「系统全空闲」，这是 libuv 的反模式）。
> **关联**：[Q03](../../platform_diff_P0_questions/Q03-loadavg.md)、`../09-diagnostics.md` §10、`../13-equivalence-matrix.md` #48
## 1. 能力是什么（Linux 语义）

- **接口**：`getloadavg(double avg[3], int nelem)`（glibc）；`/proc/loadavg` 前三个字段与它同源。
- **语义**：内核每 5 秒（`LOAD_FREQ`）采样「就绪队列长度 + `TASK_UNINTERRUPTIBLE` 任务数」，
  按 `exp(-5/60)`、`exp(-5/300)`、`exp(-5/900)` 做 EWMA，得到 1/5/15 分钟值。
- 可写测试的边界：① 空闲机器 `0.00 0.00 0.00`，N 个纯 CPU 忙线程跑在 N 核上稳态 ≈ `N.00`；
  ② 值**可以大于 CPU 数**（排队）——这是它与「CPU 使用率」最本质的区别；③ 卡在 D 状态（如 NFS 挂死）的任务也计入
  ——Windows **无对应状态**；④ `nelem < 3` 只填前几项并返回实际填充数。
## 2. 为什么 Windows 没有（API 层证据）

- **没有公开的「可运行队列长度」**：调度器在内核里维护每优先级就绪队列（`KiReadySummary` 等），但**不导出**，
  也没有文档化查询接口。
- 公开 API 都给不出这个量：`GetSystemTimes`（Win2000+）只给 idle/kernel/user **累计时间**；
  `GetProcessTimes`（Win2000+）是单进程；`GetSystemInfo`（Win2000+）只给核数/页大小。
- **最接近的是 PDH `\System\Processor Queue Length`**：瞬时就绪线程数，取法 `PdhOpenQueryW` + `PdhAddCounterW`
  （XP+，本地化计数器名）或 `PdhAddEnglishCounterW`（Vista+）；首次采样无值，必须采两次。
  它**不是 EWMA、不含不可中断等待**，还要把 `pdh.dll` 拖进最小依赖集。
- `NtQuerySystemInformation(SystemProcessorPerformanceInformation)` 未文档化，返回的仍只是 idle/kernel/user/dpc/interrupt 时间。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/util.c:uv_loadavg`（**L273**）：函数体只有注释 `/* Can't be implemented */` + `avg[0]=avg[1]=avg[2]=0`（L274–276） | **反模式**：返回 0 让「按负载自适应」永远判空闲。本项目明令禁止（`tooling.md:772` 已写「不要用 `uv_loadavg`」） |
| **CPython** | 3.8.2 | `Modules/posixmodule.c`：`#ifdef HAVE_GETLOADAVG`（**L11749**）→ `os_getloadavg_impl`（L11761，内部 `getloadavg(loadavg,3)`）；Windows 不定义该宏，方法表里**没有这一项** | **正面例子**：给不出就不提供（调用即 `AttributeError`），比返回 0 诚实 |
| **curl** | 8.5.0 | 同一类「能力缺失」用专用码：`lib/asyn-ares.c` 4 处 `CURLE_NOT_BUILT_IN`（L835/L907/L936/L965） | 「明确报不支持」在工业库里是标准做法 |
| **SDL2** | 2.32.4 | `src/cpuinfo/SDL_cpuinfo.c:SDL_GetCPUCount`（**L668**）——只暴露核数，全库无运行时负载接口 | 并发库用**核数**做静态配置，不做运行期负载反馈——「没有 loadavg 也能做并发库」 |
## 4. 本项目的处理（用户最终决策：**返回错误**——`kPlatformUnsupported` + log，**不做空接口**）

1. **接口尚未落地（2026-11-11 核对）**：全树 grep `LoadAverage` 只命中注释里的能力名举例（`error.hpp:656/673/1017`），无函数声明/定义。本条是「补接口 + 定口径」；落地后在 Windows 上 `LOG_ERROR` + 返回 `kPlatformUnsupported`；
   **出参保持调用前原值**，一个字节都不许写；
2. **明令禁止**把 `uv_loadavg` 或任何「自己数线程数」的实现接成默认路径——那是假数据源；
3. CPU 利用率（`GetSystemTimes` 差分）是**另一个显式指标**，可以提供，但**不得**冒充 loadavg：
   API 名、单位、文档都必须分开（量纲不同：loadavg 可 > 核数、含 IO 等待）；
4. 能力位 `supports_loadavg()` **尚未存在**（2026-11-11 核对）；`src/os/monitor` 的负载曲线在该位为 false 时显示「不支持（Windows）」，
   不是画一条 0 的线；
5. 现状核对：`src/` 里**没有** `getloadavg` 调用（只在文档命中），本条是**补接口 + 定口径**，不是改造现有调用点。
## 5. 上层怎么感知

- 目标契约（接口待补）：返回值 `ErrorCode::kPlatformUnsupported`，`PlatformAbilityError("getloadavg")`；能力位 `supports_loadavg()` 尚未存在；
- 监视器：`os/monitor` 的 `LoadAvg` 字段标 `unavailable` + 原因「平台不提供」，**不是 0.0**；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1`：log 后返回「不可用」状态（`nullopt` 语义），仍打 error 日志。
## 6. 对用户的影响

- 「按负载自适应」的并发/限流参数在 Windows 上**关闭**（要么固定值，要么改用 CPU 利用率——后者是换模型，
  曲线形状与 Linux 不同，容量规划文档必须写明）；
- 用户可见：诊断面板的 load 曲线为空并标注「不支持（Windows）」，而不是一条恒 0 的假曲线；
- 这一项「不做」成本很低（本项目没有真实调用点），但**做错成本很高**（假 0 会污染所有自适应决策）。
## 7. 验证方式（证明「确实不支持」，不是「实现错了」）

- **`LoadAverage(&out)`**：Windows 返回 `kPlatformUnsupported`；若返回 `kOk` 且 `out=={0,0,0}`，是「静默假数据」，判失败。
- **出参**：调用前填哨兵值（如 `-1.0`），返回后仍是 `-1.0`——抓「出参被写 0」，这比返回值更容易漏测。
- **返回 0 的检测**：断言出参**未被修改**（不是断言 `!=0`，因为 Linux 空闲时本来就是 0）。
- **Linux 对照**：空闲机器 < 0.01、N 核满载 ≈ N——证明测试有效且语义理解正确。
- **monitor 层**：显示「不支持」枚举，曲线**不画 0 线**——区分 UI 语义与数据语义。
- **依赖检查**：`dumpbin /imports` 无 `pdh.dll`——证明没偷偷接 PDH（那条「近似」路线已被否）。
