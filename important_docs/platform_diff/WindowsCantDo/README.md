# Windows 上确实没有的能力（已定案清单）

> **定位**：本目录只记录**补代码也解决不了**的能力缺口——不是「没实现」，不是「实现得慢」，
> 而是**这个平台在 API 层就不提供该语义**。每一项给出：能力定义 / 为什么没有 / 工业库怎么做 /
> 我们的处理 / 上层怎么感知 / 对用户的影响 / 怎么验证「确实不支持」。
> **与本目录配套**：`../platform_diff_P0_questions/`（Q01–Q09 的分析与决策选项）。

## 1. 与 `platform_diff_P0_questions/` 的分工（不要混用）

| 目录 | 回答什么 | 状态 |
|---|---|---|
| `platform_diff_P0_questions/` | 「这个能力在 Windows 上有没有等价？」→ **问题分析 + 选项 + 推荐** | 决策依据（保留原文供回溯） |
| **`WindowsCantDo/`（本目录）** | 「**已经定了**：Windows 没有，我们这么办」→ **定案的能力缺口清单** | 执行口径（代码按此落地） |

判定为「近似等价（有解）」的**整项**不进本目录（如 Q04 `/proc/<pid>/fd` 的**自身明细**、
Q05 的模块基址与文件映射名），它们留在模块文档里按「近似等价 + 补偿」处理。

但 Q04/Q05 是「一半可解、一半不可解」：**无解的那一半**（Q04 的跨进程句柄枚举、
Q05 的 `MEM_PRIVATE` 用途 + PE 无 build-id）仍按能力缺口记入本目录
（[08](08-proc-fd.md) / [09](09-proc-maps.md)）。本目录共 **10 项**（2026-11-11 核对：目录下实际有 `01`–`10` 共 10 份文件，第 10 份《自研栈切换》见 [10-stack-switch.md](10-stack-switch.md)）。

## 2. 我们的统一处理（**用户已定，不再讨论**）

1. **返回明确错误码**：`ErrorCode::kPlatformUnsupported`（值 23（`kLastBuiltinCode` 实际是 `65535`，见 `code.hpp:101`，**不是 22**）），
   由 `PlatformAbilityError`（`final : public Error`，`error.hpp:665`）携带：
   `PlatformAbilityError("<ability>", "<detail>")`，`Ability()` 返回能力名
   （`dir_fsync` / `ebpf` / `proc_sys` / `getloadavg` / `file_lock_advisory` / `sigaltstack` / `ld_preload`；Q04/Q05 的无解子项另用 `proc_fd_cross_process` / `proc_maps_private`（建议值，落地时以构造函数实参为准））；
2. **log error，但绝不静默**：`LogPlatformAbilityAndShouldContinue()`（`error.hpp:1391`）写 stderr，
   前缀 `[go2cpp][platform-ability]`，含能力名 + detail；禁止「返回成功」「返回 0/空」「返回空 TU」三种静默形态；
3. **开关**：config/环境变量 `GO2CPP_PLATFORM_ABILITY_LOG_ONLY` ∈ {`1`,`true`,`yes`,`on`} 时该函数返回 `true`
   （log 后继续，由调用方**显式**决定降级），未设/空/未知值返回 `false`——默认必须把错误抛给调用方；
4. **绝不静默丢弃**：这是本目录存在的理由。SQLite 的 `UNUSED_PARAMETER(syncDir)`（`os_win.c:4732`）
   是**反例**，它的用户永远不知道 Windows 上少了一次 fsync。

## 3. 新错误码的落点（**代码侧已落地**，本节只记契约）

| 位置 | 已落地的实现 |
|---|---|
| `include/go2cpp/error/code.hpp:91` | 枚举 `kPlatformUnsupported = 23`（`code.hpp:88` 的 `kOk = 22` 之后；`kLastBuiltinCode` 是 `65535`，与此无关）✅ |
| `code.hpp:32` 的分类表 | 加一行 `\| 23 \| 平台 \| kPlatformUnsupported（该平台没有此机制）` ✅ |
| `ErrorCategoryOf()`（`code.hpp:445-446`） | → `ErrorCategory::kInternal`（与 `kUnimplemented` 同族；**不新增分类**——区分靠码值 19/23，不靠分类） ✅ |
| 码名 switch（`code.hpp:541-542`） | 返回 `"PLATFORM_UNSUPPORTED"` ✅ |

> `kUnimplemented`（19）**不能复用**：它表示「本版本没做」（可以补代码）；
> 本目录的语义是「这个平台根本没有」（补代码无效）。两者混用会让「待办清单」和「永久缺口」分不开。

## 4. 九项索引

| # | 能力 | 对应问题 | 用户决策 | 上层感知 |
|---|---|---|---|---|
| [01](01-dir-fsync.md) | 目录 `fsync`（rename 的目录项持久化） | [Q07](../../platform_diff_P0_questions/Q07-dir-fsync.md) | **放弃**（Windows 侧整个废弃，参考 SQLite），但返回 `kPlatformUnsupported` + log | `kPlatformUnsupported` |
| [02](02-ebpf.md) | eBPF / kprobe 内核态探针 | [Q09](../../platform_diff_P0_questions/Q09-ebpf.md) | **返回错误**（`kPlatformUnsupported` + log，**不做空接口**） | `kPlatformUnsupported` |
| [03](03-proc-sys.md) | `/proc/sys/*` 内核参数调优 | [Q06](../../platform_diff_P0_questions/Q06-proc-sys.md) | **返回错误**（`kPlatformUnsupported` + log，**不做空接口**） | `kPlatformUnsupported` |
| [04](04-getloadavg.md) | `getloadavg` | [Q03](../../platform_diff_P0_questions/Q03-loadavg.md) | **返回错误**（`kPlatformUnsupported` + log，**不做空接口**） | `kPlatformUnsupported` |
| [05](05-file-lock-advisory.md) | 文件锁 **advisory** 语义 | [Q08](../../platform_diff_P0_questions/Q08-file-lock-advisory.md) | **上层 File 模块 errorcode `FileLocked`**（开发者按平台知道自己面对什么） | `FileErrorCode::FileLocked` |
| [06](06-sigaltstack.md) | `sigaltstack` + `SA_ONSTACK` | [Q02](../../platform_diff_P0_questions/Q02-sigaltstack.md) | 归 `PlatformAbilityError`（崩溃可诊断性降级） | 能力位 + `PlatformAbilityError` |
| [07](07-ld-preload.md) | `LD_PRELOAD` 透明拦截 | [Q01](../../platform_diff_P0_questions/Q01-ld-preload.md) | **能力可达、方式不同**（IOCP / `setsockopt`），只是不透明；业务走 `go2cpp::network` 显式 API | 能力位 `hook::enabled()==false` |
| [08](08-proc-fd.md) | `/proc/<pid>/fd` 的**跨进程**句柄枚举 | [Q04](../../platform_diff_P0_questions/Q04-proc-fd.md) | **返回错误**（跨进程序举报 `kPlatformUnsupported` + log）；自身明细走近似等价 | `kPlatformUnsupported` |
| [09](09-proc-maps.md) | `/proc/self/maps` 的 `MEM_PRIVATE` 用途 + PE build-id | [Q05](../../platform_diff_P0_questions/Q05-proc-maps.md) | **返回错误/替代键**（匿名区用途报 `kPlatformUnsupported` + log；build-id 用 PDB GUID+Age） | `kPlatformUnsupported` / `nullopt` |

> **05 与其余八项的差别**：「文件锁」这个能力本身**存在**（`LockFileEx`），缺的是 **advisory** 这一种语义。
> 所以它不返回 `kPlatformUnsupported`，而是用 File 模块自己的 `FileLocked`，让调用方按 errorcode 处理冲突。

## 5. 每份记录的七段（格式固定，缺一段视为未完成）

1. **能力是什么**（Linux 语义，精确到可写测试）
2. **为什么 Windows 没有**（API 层证据，不是「Windows 不行」）
3. **工业库怎么做**（≥2 个项目，带版本 + `文件:函数`）
4. **本项目的处理**（用户决策的落地口径）
5. **上层怎么感知**（返回哪个错误码 / 哪个 errorcode）
6. **对用户的影响**（功能降级 / 去掉 / 换模型）
7. **验证方式**（怎么测「确实不支持」而不是「实现错了」）

## 6. 维护约定

- **本目录只增不删**：某天 Windows 真提供了该能力（如 eBPF for Windows 进 OS），
  不删条目，改「状态：已获得，见 <链接>」，并保留原判定供回溯；
- **每条决策必须与 `platform_diff_P0_questions/` 的「用户最终决策」行一致**，不一致时以本目录为准并回改；
- **禁止把「近似等价」写进本目录**：有补偿方案的留在模块文档，这里只放「没有」；
- **验证方式必须可复现**：写清命令/断言/期望输出，禁止「我这边失败过」。
> **第 10 项**（不在上面九项索引里）：[10-stack-switch.md](10-stack-switch.md)——自研栈切换：栈溢出仅软件 stackguard、SEH 需 TEB 三字段改写、跨线程迁移的 `/O2` 陷阱、10 条接入硬约束。
