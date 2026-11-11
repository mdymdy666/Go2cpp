# 06 · `sigaltstack` + `SA_ONSTACK`

> **决策**：归 `PlatformAbilityError`（**崩溃可诊断性降级**）。Windows 上不安装 SIGSEGV handler、栈不可增长；
> 溢出时不是「fiber 降级」而是「进程被 WER 收走」。
> **关联**：[Q02](../../platform_diff_P0_questions/Q02-sigaltstack.md)、`../08-signals.md`、`../09-diagnostics.md`
## 1. 能力是什么（Linux 语义）

- **机制**：`sigaltstack(&ss, NULL)` 注册一块 ≥ `MINSIGSTKSZ` 的备用栈；`sigaction` 带 `SA_ONSTACK` 时，
  内核在投递信号前把栈指针切到该栈再进 handler；`sigaltstack(NULL, &cur)` 回读 `SS_ONSTACK`/`SS_DISABLE`
  可判定当前是否已在备用栈上。
- 可写测试的边界：① 栈溢出（`si_addr` 落在 guard page）时 handler **仍能执行**：可 `write(2)` 到预开 fd、
  `backtrace()`，再 `mprotect` 扩栈或 `siglongjmp`；② handler 内再次触发 `SIGSEGV`（未加 `SA_ONSTACK`）
  → 内核直接终止，无嵌套；③ 备用栈是**线程级**资源，fiber 切换不影响它。
- 本项目用法：`scheduler.hpp:262-274` —— 每 fiber 初始提交 128 KiB（`fiber.hpp:299 DefaultStackSize`）、
  预留 8 MiB（初始 `PROT_NONE`），`SIGSEGV` handler 以 64 KiB 粒度向下 `mprotect`，上限是预留区。
## 2. 为什么 Windows 没有（API 层证据）

- 异常分发由内核在**当前线程栈**上构建 `EXCEPTION_RECORD`/`CONTEXT` 并调用 handler：
  `AddVectoredExceptionHandler`（XP+）、`SetUnhandledExceptionFilter`（Win2000+）都**没有**「切换到备用栈」的参数——
  对比 `sigaction` 的 `SA_ONSTACK`，这是机制缺失，不是配置缺失。
- 栈溢出时内核投递 `EXCEPTION_STACK_OVERFLOW`（0xC00000FD），handler 在**已耗尽的原栈**上跑；可用手段只有两个：
  `_resetstkoflw()`（CRT，VS2005/CRT 8.0+）复位 guard page；`SetThreadStackGuarantee`（Vista+）在溢出**之前**预留一段栈
  ——它是「预留」，不是「另一块栈」。
- 没有 API 能给线程换异常栈：`SetThreadContext`（Win2000+）改的是被调试线程的上下文（需 `SuspendThread`），
  不在异常分发路径上；fiber 是用户态切换、**共享线程栈**，换 fiber 栈等于换 `RSP`，内核异常分发不认。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **CPython** | 3.8.2 | `Python/pythonrun.c:PyOS_CheckStack`（**L1631**）：`__try { alloca(...); } __except(GetExceptionCode()==STATUS_STACK_OVERFLOW) { _resetstkoflw(); }`；`Modules/faulthandler.c` 只在 `HAVE_SIGALTSTACK` 时加 `SA_ONSTACK`（**L455–460**），Windows 改走 `AddVectoredExceptionHandler`（**L478**），`_stack_overflow()` 的编译条件正是 `HAVE_SIGALTSTACK && HAVE_SIGACTION`（**L1152**） | 官方承认 Windows 只能「**探测 + 复位**」不能「换栈」；`_stack_overflow()` 在 Windows 上根本不存在 |
| **libuv** | 1.53.0 | `src/win/thread.c:123-132` 只把 `stack_size` 页对齐，**L148** `_beginthreadex(NULL, (unsigned)stack_size, ...)`；全库无 sigaltstack / 异常栈代码 | 栈大小是**创建参数**，运行期不可换；溢出只能靠 guard page 撞 |
| **Boost** | 1.83 | `libs/context/include/boost/context/windows/protected_fixedsize_stack.hpp`：`VirtualAlloc(0, size__, MEM_COMMIT, PAGE_READWRITE)`（**L51**）+ `VirtualProtect(vp, page_size, PAGE_READWRITE \| PAGE_GUARD, ...)`（**L56**） | fiber 栈只加 **guard page**，溢出即 AV；Boost.Context 全族没有备用栈 |
| **SDL2** | 2.32.4 | `src/thread/windows/SDL_systhread.c`：`STACK_SIZE_PARAM_IS_A_RESERVATION`（**L84**）、`_beginthreadex`（**L92**）/`CreateThread`（**L97**） | 同 libuv：栈大小是创建参数；SDL2 对崩溃不做任何捕获 |
## 4. 本项目的处理（用户最终决策：归 `PlatformAbilityError`）

1. **现状（2026-11-11 核对）**：**没有** `supports_growable_stack()` 能力位（`include/`、`src/` grep 0 命中）；`SchedulerConfig::fiber_stack_growable` 默认 `true`（`scheduler.hpp:274`）且**没有** Windows 回读改写；降级事实由**编译期**提示表达（`fiber.cpp:100` 的 `#pragma message`、`:102` 的 `#warning`），**不是**启动期 `LOG_WARN`。原口径（待补）：
   并在启动日志里打一行 `LOG_WARN`「growable stack unavailable on win32; fixed 128 KiB per fiber」；
2. **崩溃诊断降级标记**：`diagnostic_agent`/崩溃报告在 Windows 上附加 `PlatformAbilityError("sigaltstack")`，
   含义是「本平台的崩溃现场可诊断性低于 Linux」，**不是**「本次崩溃是平台错误」；
3. **不撒谎**：文档不得再宣称「Windows 上 fiber 栈可长到 8 MiB」；该位为 false 时，任何展示「可用栈 8 MiB」的 UI
   都必须改成「固定 128 KiB」；
4. 可能的补偿（**不是等价**）：① reserve/commit 分离（`VirtualAlloc(MEM_RESERVE)` 8 MiB + 按需 `MEM_COMMIT`）；
   ② 调度边界栈探针（CPython 式 `alloca + __except`）；③ `SetThreadStackGuarantee`（仅对**线程**有效，对 fiber **无效**）。
   三者都只在「把进程被杀变成 fiber 失败」这一维度改善，**拿不到「溢出瞬间的现场」**；
5. 崩溃 handler 仍保留（`SetUnhandledExceptionFilter` dump），但不得声称「能扩展到 8 MiB」。
## 5. 上层怎么感知

- 目标契约（未落地）：能力位 `supports_growable_stack() == false`（唯一权威判定）+ 调度器初始化时一条 `LOG_WARN`（不是每次 fiber 都打）；现有实现只有编译期告警；
- 诊断/崩溃路径：`PlatformAbilityError` 携带 `ability="sigaltstack"`，报告标注
  「stack-overflow diagnostics degraded on win32」；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1`：仅影响「是否把该标记升级为错误返回」；能力位与日志不变。
## 6. 对用户的影响

- Windows 上每个 fiber 只有 **128 KiB 固定栈**且**无 SIGSEGV handler**：同一份业务代码，Linux 能长到 8 MiB
  并在溢出时打印现场，Windows 深一层递归就 `EXCEPTION_STACK_OVERFLOW`，进程被 WER 收走，
  **拿不到「哪个 fiber、栈用了多少」**；
- 影响面：深递归的解析器/序列化器（`reflect`、`bento` 递归遍历）、`test_stack_overflow` 类用例、崩溃现场诊断；
- 功能不丢失，**可诊断性降级**——这是归 `PlatformAbilityError` 而不是 `kPlatformUnsupported` 的原因：
  调用方没有被拒绝某个操作，只是「出事时线索更少」。
## 7. 验证方式（证明「确实不支持」，不是「实现错了」）

- **`supports_growable_stack()`**：Windows `false`、Linux `true`；若 Windows 为 true，是能力位写错。
- **`SchedulerConfig::fiber_stack_growable` 回读**：`false`（即使配置传 true）——抓「配置接受但实现不生效」的静默谎言。
- **深递归测试**：Windows 触发 `0xC00000FD`；报告含 `PlatformAbilityError`，**不含**「8 MiB 可用栈」字样——
  区分「能力缺失」与「实现 bug」：报告内容就是被测对象。
- **是否安装 SIGSEGV handler**：Windows 上断言**没有**该路径（能力位 false 时不得注册）——防「注册了但不会触发」的死代码被当成已实现。
- **Linux 对照**：溢出时能打印 fiber id + 栈用量，并可扩栈——证明测试有效。
- **栈探针（若实现）**：探针在**溢出前**触发，返回 fiber 级失败而非进程死——这是补偿手段的验收，不等于 sigaltstack 等价。
