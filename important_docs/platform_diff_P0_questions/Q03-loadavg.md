# Q03 · `getloadavg`

> **状态**：已决策（见 `WindowsCantDo/`）｜ **关联**：`platform_diff/09-diagnostics.md` §10、`13-equivalence-matrix.md` #48/#48a、`platform_diff_code/by-module/tooling.md:772`
> **一句话**：Linux 的 load average 是「可运行 + 不可中断睡眠」任务数的 1/5/15 分钟指数衰减平均；Windows **没有「可运行队列长度」的公开指标**，libuv 直接返回 0，CPython 干脆不提供这个函数。

## 1. Linux 语义（精确定义）

- **接口**：`getloadavg(double avg[3], int nelem)`（glibc）；`/proc/loadavg` 的前三个字段与它同源。
- **语义**：内核每 5 秒（`LOAD_FREQ`）采样一次就绪队列长度 + `TASK_UNINTERRUPTIBLE` 任务数，按 `exp(-5/60)`、`exp(-5/300)`、`exp(-5/900)` 做 EWMA，分别得到 1/5/15 分钟值。
- **可写成测试的边界**：
  1. 空闲机器返回 `0.00 0.00 0.00`；N 个纯 CPU 忙线程跑在 N 核上稳态 ≈ `N.00`；
  2. 值可以**大于 CPU 数**（排队），这是它与「CPU 使用率」最本质的区别；
  3. 卡在 D 状态（如 NFS 挂死）的任务也计入——Windows 无对应状态；
  4. `nelem < 3` 时只填前几项，返回实际填充数。

## 2. Windows 为什么没有（API 层证据）

- **没有公开的「可运行队列长度」**：调度器在内核里维护每优先级就绪队列（`KiReadySummary` 等），但**不导出**，也没有文档化的查询接口。
- 公开 API 全都给不出这个量：`GetSystemTimes`（Windows 2000+）只给 idle/kernel/user **累计时间**；`GetProcessTimes`（Windows 2000+）是单进程；`GetSystemInfo`（Windows 2000+）只给核数/页大小。
- **最接近的是 PDH 的 `\System\Processor Queue Length`**：瞬时就绪线程数。取法 `PdhOpenQueryW` + `PdhAddCounterW`（XP+，本地化计数器名）或 `PdhAddEnglishCounterW`（Vista+，英文名）+ `PdhCollectQueryData`；首次采样无值，必须采两次。它**不是 EWMA、不含不可中断等待**。
- `NtQuerySystemInformation(SystemProcessorPerformanceInformation)` 未文档化，且返回的仍只是 idle/kernel/user/dpc/interrupt 时间，**没有 run-queue 长度**。

## 3. 查过的工业实现（3 个，源码均在本机 `/tmp/refsrc/`）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/util.c:273-276`：`void uv_loadavg(double avg[3]) { /* Can't be implemented */ avg[0]=avg[1]=avg[2]=0; }`；Linux 侧 `src/unix/linux.c:2514` 读 `/proc/loadavg`，失败回落 `sysinfo()` | 上游**直接放弃**；返回 0 会让「按负载自适应」的逻辑永远判「空闲」——比报错更糟，`tooling.md:772` 已明令「不要用 `uv_loadavg`」 |
| **CPython** | 3.8.2 | `Modules/posixmodule.c:11749 #ifdef HAVE_GETLOADAVG` → `:11761 os_getloadavg_impl`（`:11765 getloadavg(loadavg, 3)`）；Windows 不定义该宏，方法表里**没有这一项** | 它选择「函数不存在」（调用即 `AttributeError`），比返回 0 诚实；本项目应照此：**给不出就说给不出** |
| **SDL2** | 2.32.4 | `src/cpuinfo/SDL_cpuinfo.c:668 SDL_GetCPUCount`——只暴露核数，全库无任何运行时负载接口 | 生态里做并发的库用**核数**做静态配置（线程数/缓冲数），不做运行期负载反馈；说明「没有 loadavg 也能做并发库」 |

## 4. 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| PDH `\System\Processor Queue Length` + 自算 EWMA | 瞬时就绪队列，语义最接近「排队」 | 无 D 状态；要两次采样；本地化系统需 `PdhAddEnglishCounterW`（Vista+）；引入 `pdh.dll` 依赖 | 可近似，但要自己实现 1/5/15 分钟衰减 |
| CPU 使用率（`GetSystemTimes` 差分） | 0..1 的忙碌比例 | 量纲不同（loadavg 可 > 核数）；不含 IO 等待 | 语义不同，但**对自适应参数的决策等价** |
| 自己数调度器队列 | 精确到本进程 | 系统级/跨进程无解 | 只够本进程用 |
| 返回 0（libuv 的做法） | 不改接口 | 「空闲」判断永远成立 → 满速/满并发 | **明确排除** |

## 5. 产品影响

- **现状**：`src/` 里**没有** `getloadavg` 调用（全仓 grep 只在文档命中）；`13-equivalence-matrix.md` #48 把它记为「未实现 #6（`os/monitor/cpu_monitor.cpp:12`、`os/proc.cpp:345/385` 死代码）」。
- **判定已先行**：`09-diagnostics.md` §10 判「不可能」；`tooling.md:772` 已写「不要用 `uv_loadavg`」。
- **风险点**：一旦 Windows 侧图省事把 `uv_loadavg` 接成默认实现，`os/monitor` 的负载曲线会是**恒 0 的假数据**——`windows-semantics-audit.md:57` 已经踩过同类坑（`ProcessStats` 全 0，解读成「进程很干净」）。
- **用户可见**：Windows 上「按负载自适应」的并发/限流参数要么不生效、要么得换成 CPU 利用率近似（曲线形状与 Linux 不同，容量规划文档要写明）。

## 6. 需要决策的点（给选项，不要只问「怎么办」）

| 选项 | 代价 | 影响面 |
|---|---|---|
| **① PDH `Processor Queue Length` + 自算 EWMA** | 引入 PDH 依赖（`pdh.dll`）；两次采样与查询句柄生命周期；本地化计数器名问题 | 指标语义最接近（都反映「排队」），但需新增 EWMA 状态与单测 |
| **② CPU 使用率（`GetSystemTimes` 差分）替代** | 与 loadavg 量纲/含义不同，API 文档必须写清 | 决策等价、零新依赖（Win2000+）、可跨版本；`os/monitor` 现有 CPU 采集已就绪 |
| **③ 不支持**（`ENOTSUP` + `supports_loadavg()==false`） | 自适应逻辑在 Windows 关闭 | 最诚实；产品少一个能力，但不会撒谎 |

## 7. 推荐

**选 ②，接口形态取 ③。**

理由：(a) §3 三家证据一致——libuv 放弃、CPython 不提供、SDL2 只用核数，说明在 Windows 上重建 loadavg 的**成本/收益不成立**；(b) 本项目用到 loadavg 的地方是「自适应参数」而不是对外指标，CPU 利用率是**决策等价**输入；(c) ② 只需 `GetSystemTimes`（Windows 2000+），而 ① 会把 `pdh.dll` 拖进最小依赖集，违反 L0–L4 分层「`ldd` 零无关库」的要求；(d) 接口必须**能表达「给不出」**：`std::optional<std::array<double,3>> loadavg()`，Windows 返回 `nullopt`，**绝不返回 0**——与 `uv_loadavg` 的做法明确切割。

**落地要求**：`os/monitor` 的负载曲线在 `nullopt` 时显示「不支持（Windows）」而不是 0；`13-equivalence-matrix.md` #48 已按 R5 拆成 **#48（`/proc/stat`+`getrusage`，近似等价）/ #48a（`getloadavg`，**不可能等价**）**——「CPU 使用率替代」是**替代方案**，不是近似。

**用户最终决策（2026-11-10）**：**返回错误**（`kPlatformUnsupported` + log，**不做空接口**）——Windows 返回 `kPlatformUnsupported`，**绝不返回 0**（libuv 的 0 是反模式）。详见 [`WindowsCantDo/04-getloadavg.md`](../platform_diff/WindowsCantDo/04-getloadavg.md)。（上文的 `std::optional`/`nullopt` 是决策前的候选形态，以本行的 `kPlatformUnsupported` + 出参不变为准）
