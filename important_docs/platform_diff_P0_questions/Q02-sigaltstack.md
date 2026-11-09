# Q02 · `sigaltstack` + `SA_ONSTACK`

> **状态**：已决策（见 `WindowsCantDo/`）｜ **关联**：`platform_diff_code/by-module/concurrency.md`（fiber 栈）、`13-equivalence-matrix.md` #59~60（SIGSEGV）、`09-diagnostics.md`
> **一句话**：Linux 能在**栈已经耗尽**时把 `SIGSEGV` 投递到一块备用栈上，所以 handler 还能打日志、扩栈；Windows 的 VEH 在**同一块已耗尽的原栈**上运行，只有 `_resetstkoflw()`，没有备用栈。

## 1. Linux 语义（精确定义）

- **机制**：`sigaltstack(&ss, NULL)` 注册一块不小于 `MINSIGSTKSZ` 的备用栈；`sigaction` 带 `SA_ONSTACK` 时，内核在投递信号前把栈指针切到该栈再进 handler；`sigaltstack(NULL, &cur)` 回读 `SS_ONSTACK`/`SS_DISABLE` 可判定当前是否已在备用栈上。
- **可写成测试的边界**（三条）：
  1. 栈溢出（`si_addr` 落在 guard page）时 handler **仍能执行**：可 `write(2)` 到预开 fd、`backtrace()`、再 `mprotect` 扩栈或 `siglongjmp`；
  2. handler 内再次触发 `SIGSEGV`（未加 `SA_ONSTACK`）→ 内核直接终止，无嵌套；
  3. 备用栈是**线程级**资源（与 `pthread_attr_setstack` 的线程栈分开），fiber 切换不影响它。
- **本项目的用法**：`include/go2cpp/concurrency/scheduler/scheduler.hpp:262-274` —— 每 fiber 初始提交 128 KiB（`fiber.hpp:299 DefaultStackSize`）、预留 8 MiB（初始 `PROT_NONE`），`SIGSEGV` handler 以 64 KiB 为粒度向下 `mprotect`，上限是预留区；`scheduler.hpp:271-274` 明写退化路径「不安装 SIGSEGV handler，也不使用 sigaltstack」。

## 2. Windows 为什么没有（API 层证据）

- 异常分发由内核在**当前线程栈**上构建 `EXCEPTION_RECORD`/`CONTEXT` 并调用 handler：`AddVectoredExceptionHandler`（Windows XP+）、`SetUnhandledExceptionFilter`（Windows 2000+）都**没有**「切换到备用栈」的参数——对比 `sigaction` 的 `SA_ONSTACK`，这是机制缺失，不是配置缺失。
- 栈溢出时内核投递 `EXCEPTION_STACK_OVERFLOW`（0xC00000FD），handler 在**已耗尽的原栈**上跑；可用手段只有两个：
  - `_resetstkoflw()`（CRT，VS2005/CRT 8.0+）把 guard page 复位；
  - `SetThreadStackGuarantee`（Windows Vista / Server 2008+）在溢出**之前**预留一段栈给异常处理用——它是「预留」，不是「另一块栈」。
- 没有 API 能给线程换异常栈：`SetThreadContext`（Windows 2000+）改的是被调试线程的上下文（需 `SuspendThread`/`GetThreadContext`），不在异常分发路径上；fiber 是用户态切换、**共享线程栈**，换 fiber 栈等于换 `RSP`，内核异常分发不认。

## 3. 查过的工业实现（4 个，源码均在本机 `/tmp/refsrc/`）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **CPython** | 3.8.2 | `Python/pythonrun.c:1631 PyOS_CheckStack`：`__try { alloca(PYOS_STACK_MARGIN * sizeof(void*)); } __except (GetExceptionCode()==STATUS_STACK_OVERFLOW ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { _resetstkoflw(); }`；`Modules/faulthandler.c:455-460` 只有 `HAVE_SIGALTSTACK` 才加 `SA_ONSTACK`，`:478` Windows 改走 `AddVectoredExceptionHandler`；`:1152` `faulthandler._stack_overflow()` 的编译条件正是 `HAVE_SIGALTSTACK && HAVE_SIGACTION` | 官方承认 Windows 只能「**探测 + 复位**」，不能「换栈」；`_stack_overflow()` 在 Windows 上根本不存在 |
| **libuv** | 1.53.0 | `src/win/thread.c:123-132` 只把 `stack_size` 页对齐，`:148 _beginthreadex(NULL, (unsigned)stack_size, ...)`；全库无 sigaltstack / 异常栈代码 | 栈大小是**创建参数**，运行期不可换；溢出只能靠 guard page 撞 |
| **Boost** | 1.83 | `libs/context/include/boost/context/windows/protected_fixedsize_stack.hpp:51 VirtualAlloc(0, size__, MEM_COMMIT, PAGE_READWRITE)` + `:56 VirtualProtect(vp, page_size, PAGE_READWRITE \| PAGE_GUARD, ...)`（源码注释还留着 `/*PAGE_NOACCESS*/` 的旧写法）；POSIX 同名文件 `:41-48` 走 `mmap` | fiber 栈只加 **guard page**，溢出即 AV；Boost.Context 全族没有备用栈 |
| **SDL2** | 2.32.4 | `src/thread/windows/SDL_systhread.c:84 STACK_SIZE_PARAM_IS_A_RESERVATION`、`:92 _beginthreadex` / `:97 CreateThread` | 同 libuv：栈大小是创建参数；SDL2 对崩溃不做任何捕获 |

> 补充（只做了 grep、未逐行读，故不入表）：libevent 2.1.8 全树 grep `sigaltstack`/`SA_ONSTACK` **0 命中**——它连 POSIX 侧的备用栈都没做。

## 4. 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| 固定栈 + 大初始栈（128 KiB → 1 MiB） | 深一层的调用链不再踩穿 | 每 fiber 提交量 ×8；10 万 fiber = 100 GiB 提交 | 可接受（配合 reserve/commit 分离） |
| 每 fiber 独立线程 | 每线程有独立 OS 栈，可用 `SetThreadStackGuarantee`（Vista+） | 线程内核对象 ~64 KiB + 默认 1 MiB 保留，创建 ~50–100 µs | 只在 <1000 并发可行，GMP 模型退化 |
| 栈探针（CPython 式 `alloca` + `__except`） | 在**溢出前**抛可捕获异常 | 需要固定插入点（递归入口/调度边界）；`alloca`/大栈帧可能跳过 | 只能把「崩」变「可诊断」 |
| `SetThreadStackGuarantee` | 溢出后还有 N KiB 给 SEH 用 | 线程级、必须在溢出前调用；对 fiber（共享线程栈）**无效** | 不可用于 fiber |

## 5. 产品影响

- Windows 上 `fiber_stack_growable` 因「非 Linux/x86_64」恒为 `false`（`scheduler.hpp:271-274`），每个 fiber 只有 **128 KiB 固定栈**，且**没有** SIGSEGV handler。
- 同一份业务代码：Linux 能长到 8 MiB 并在溢出时打印现场；Windows 深一层递归就 `EXCEPTION_STACK_OVERFLOW`，进程被 WER 收走，**拿不到「哪个 fiber、栈用了多少」**。
- 影响面：深递归的解析器/序列化器（`reflect`、`bento` 的递归遍历）、`test_stack_overflow` 类用例、以及崩溃现场诊断（`09-diagnostics.md` 的 dump 采集）。

## 6. 需要决策的点（给选项，不要只问「怎么办」）

| 选项 | 代价 | 影响面 |
|---|---|---|
| **① 固定栈 + 大初始栈**（Windows 默认 1 MiB；`VirtualAlloc(MEM_RESERVE)` 8 MiB + `MEM_COMMIT` 按需） | 虚拟地址不紧张（64 位），但提交量 ×8，cache/页表压力上升 | 零新机制；仍是「进程崩」而不是「fiber 降级」 |
| **② 每 fiber 独立线程** | 线程创建/切换成本、内核对象内存 | 只适合小并发；GMP 的 P/M 模型在 Windows 退化 |
| **③ 限制递归深度 + 栈探针 + 文档化** | 要改递归路径；`alloca` 不可控的栈消耗仍测不到 | 把「进程被杀」变成「fiber 失败可上报」；需新增 `stack_overflow` 错误码 |

## 7. 推荐

**选 ①+③ 的组合。**

理由：② 的代价与 goroutine 数量级不匹配（10 万级 fiber 不可能一线程一个）；Windows 没有可换的异常栈（§2），所以「growable stack」在 Windows **结构性不可得**，只能退到「够大的固定栈 + 溢出前探针」。① 用 reserve/commit 分离，既保留 8 MiB 虚拟上限又只提交 128 KiB 起步；③ 采用 CPython 已验证的 `alloca + __except(STATUS_STACK_OVERFLOW) + _resetstkoflw` 模式，在调度边界（resume 前后）探测，溢出前抛 `stack_overflow` 让 fiber 失败而不是进程死。

**落地要求**：`SchedulerConfig::fiber_stack_growable` 在 Windows 上必须**回读为 false** 并作为能力位暴露；`supports_growable_stack()` 返回 false 时文档不得再宣称 8 MiB 可用栈——这是「静默撒谎」，比报错更糟（`windows-semantics-audit.md:57` 已有同类教训）。

**用户最终决策（2026-11-10）**：归 **`PlatformAbilityError`**（崩溃可诊断性降级）——`supports_growable_stack() == false`，文档不得再宣称「Windows 上可用 8 MiB 栈」。详见 [`WindowsCantDo/06-sigaltstack.md`](../platform_diff/WindowsCantDo/06-sigaltstack.md)。
