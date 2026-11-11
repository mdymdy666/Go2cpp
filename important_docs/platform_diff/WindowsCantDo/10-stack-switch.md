# Windows 自研栈切换：限制与接入约束

> **状态**：POC 已验证（跨线程迁移 PASS），**尚未接入 `src/concurrency/`**。
> **POC 位置**：`E:\CodexWorkspace\Go2Cpp-poc`（独立 CMake + MASM，不入库）。
> **实测环境**：MSVC 19.44 / MASM ml64 / Windows 10.0.26200。
> **全部结论来自实测**，不是推断；每条附可复现命令或输出。
>
> 复现：
> ```
> python E:\CodexWorkspace\Go2Cpp-poc\.dsh_tmp\_build_thread.py
> python E:\CodexWorkspace\Go2Cpp-poc\.dsh_tmp\_run_poc.py
> ```

## 1. 栈溢出:OS 不给 STATUS_STACK_OVERFLOW,只能软件 stackguard

| 实验 | 结果 |
|---|---|
| 自管栈无限递归,不设防 | **0xC0000005(访问违例)**,VEH 完全不触发 |
| 栈底一页设 `PAGE_GUARD` | 仍 **0xC0000005**(guard 页被内核消耗后继续越界) |
| 临时改写 TEB 栈字段后再递归 | 仍 **0xC0000005**,拿不到 `0xC00000FD` |
| 软件 stackguard(每层比较 RSP 与栈底) | **可检测**,命中 depth=5 后 exit(70) |

结论:自管栈上"栈耗尽"与"野指针写坏"**无法从异常码区分**。Windows 的 growable stack
(`PAGE_GUARD` + TEB 更新)只在系统管理的线程栈上生效,自管栈接不上。
Go 同样靠软件 stackguard —— 这不是退而求其次,而是唯一可行路径。

## 2. SEH:必须临时改写 TEB 三字段,且必须严格对称恢复

自管栈上,**同一函数内** `try { throw } catch` 都失败,进程以 `0xE06D7363` 终止
(异常分发器只认 TEB 的 `StackBase`/`StackLimit`,而它们仍指向线程原栈)。

改写后完全正常:

| 字段(gs 偏移) | 含义 | 写入值 |
|---|---|---|
| `0x08` | StackBase | 上下文栈的高地址端 |
| `0x10` | StackLimit | 上下文栈的低地址端(可留 1 页余量) |
| `0x1478` | DeallocationStack | 栈分配基址 |

实测:跨 5 层 throw/catch、RAII 析构 6 次、二次 throw(int)、切回主上下文后主栈 SEH 仍正常。

**必须对称恢复**:`capture` 与 `set` 三个字段必须一一对应。实测中 `StackLimit` 少恢复
`0x1000` 就会让后续异常分发以 `0x80000001`(guard page)或 `0xC0000005` 失败。
建议做成 RAII(进入 fiber 前设置、离开/异常路径恢复)。

## 3. 跨线程迁移:可行,但有两个 /O2 陷阱

实测 T1(17764)→T2(42736)→T1(17764),fiber 的 `GetCurrentThreadId()` 正确变化,
T2 上 TLS 读到 T2 的值、SEH 成功,T1 的 TEB 与 SEH 无污染 —— **跨线程迁移成立**。

但 Release(/O2) 下必须处理:

1. **TLS 基址缓存**:/O2 会把当前线程 TLS 数组指针缓存在非易失寄存器里,上下文切换
   原样保存/恢复 → fiber 迁移到 T2 后仍用 T1 的 TLS 基址,读到 T1 的 `thread_local`。
   实测:A 在 T2 上读到 T1 的 `tls_slot`(0xAAAA 而不是 0x2222)。
   **约束**:跨切换的 TLS 访问必须经 noinline 访问器(每次重新取基址),或者保证
   jump 前后不在同一函数内跨调用缓存 TLS 地址。
2. **thread_local 指针的常量传播**:编译器不知道 `go2cpp_ctx_jump` 会换栈并从另一条路径
   返回,会把 `thread_local` 指针的读取折叠成常量。实测 Release 下 `g_current` 变 FOREIGN、
   最终 AV。**约束**:切换函数必须 `noinline`,跨切换的 thread_local 指针声明为 `volatile`,
   并在 jump 两侧加 `_ReadWriteBarrier()`。

## 4. C++ 异常不能跨上下文传播

不同栈之间无法 unwinder 展开。`JumpContext` 内不能捕获目标上下文抛出的异常。
项目用 `ErrorPtr` 而非异常传播错误,影响可控。

## 5. 接入时需要一并删除/重写

- `CreateFiber` / `SwitchToFiber` / `DeleteFiber` / `ConvertThreadToFiber` 整套;
- `kMinFiberStackBytes`(64 KiB)下限需要重新评估:自管栈无内核对象开销,但 1 页栈
  连 `/GS` cookie 的栈帧都放不下,建议保留一个小下限(如 16 KiB)并实测;
- `SwitchToThreadRoot` 改写为「切到本线程的根上下文」;
- `MakeContext` 使用调用方 `stack_bottom`(需校验可写;`PAGE_NOACCESS` 应报错)。

## 6. 接入时必须同时满足的硬约束（清单）

按 `src/concurrency/context_backend_win32.cpp` 的接入点逐条对应：

| # | 约束 | 违反后果 | 对应位置 |
|---|---|---|---|
| 1 | `JumpContext` 必须 `noinline` | `/O2` 把 `thread_local` 指针读取折叠成常量，`g_current` 变 FOREIGN → `0xC0000005` | `context_backend_win32.cpp` |
| 2 | 跨切换的 `g_payload` / `g_current` 读写走 `noinline` 访问器或 `volatile` | 同上 | 同上 |
| 3 | `jump` 两侧加 `_ReadWriteBarrier()` | 编译器重排跨切换的读写 | 同上 |
| 4 | 跨切换的 TLS 访问走 `noinline` 访问器（每次重取基址） | `/O2` 缓存 TLS 数组指针 → fiber 到 T2 后仍读 T1 的 `thread_local` | 所有 `thread_local` 使用点 |
| 5 | TEB 三字段改写做成 **RAII**（进入设 target、离开含异常路径恢复） | `StackLimit` 少恢复 `0x1000` → 后续异常分发 `0x80000001` / `0xC0000005` | `JumpContext` |
| 6 | `MakeContext` 校验 `stack_bottom` 可写 | 传 `PAGE_NOACCESS` 时首次写入即 AV | `MakeContext` |
| 7 | `kMinFiberStackBytes` 保留小下限（**16 KiB**），不要降到 1 页 | 1 页连 `/GS` cookie 的栈帧都放不下，实测被打爆 | `MakeContext` |
| 8 | 删除 `CreateFiber`/`SwitchToFiber`/`DeleteFiber`/`ConvertThreadToFiber` 整套 | 混用两套机制会让状态机无法推理 | `context_backend_win32.cpp` |
| 9 | `SwitchToThreadRoot` 改写为「切到本线程的根上下文」 | 旧实现依赖 `CreateFiber` 的 root fiber 语义 | 同上 |
| 10 | **`.asm` 与新增测试 `.cpp` 一律纯 ASCII** | UTF-8 中文注释让 `ml64` 报 `A2008`/`A2044`；无 BOM UTF-8 在 936 代码页下被按 GBK 解析，`extern "C"` 块会被吞掉、符号全部找不到 | 构建 |

> 第 10 条是**实测踩到的坑**：POC 里 `ctx.h` 带中文注释且无 BOM，导致所有
> `go2cpp_ctx_jump` 调用报 `C2039: 不是 global namespace 的成员`，排查了两轮。

## 7. 与 Linux 的真实语义差距（必须在模块文档里标注）

| 能力 | Linux | Windows（自研栈） | 处理 |
|---|---|---|---|
| 栈溢出检测 | `SIGSEGV` + guard page 按需提交 | **无法与野指针写坏区分**（都是 `0xC0000005`） | 软件 stackguard |
| growable stack | `mmap` + 按需提交 | **接不上**（VEH 不触发、`PAGE_GUARD` 也是 AV） | 预分配或软件检查 |
| 跨上下文异常传播 | `swapcontext` 同样不支持 | 同 | 项目用 `ErrorPtr`，影响可控 |
| 跨线程迁移 | 原生支持 | **可行**（POC 实测 PASS），但有上面 10 条约束 | 必须遵守约束 |

## 8. 已知限制的落地方式

本项目对「平台做不到」的统一约定是**返回 `ErrorPtr`**，不是空实现、不是静默降级：

- 栈溢出**无法检测** → 不做「假装检测」，靠软件 stackguard + 文档说明；
- growable stack **接不上** → 显式降级为固定栈，并在 `Scheduler` 初始化时**打印已知警告**
  （现有实现已这样做：`[go2cpp] warning: growable fiber stack unavailable ...`）；
- 跨上下文异常 → `JumpContext` 不承诺能捕获目标上下文的异常，文档写明。

## 3.1 回归测试 `ctx_tls_trap`：守住「裸 `thread_local` 跨切换」

POC 里加了 `src/tls_trap.cpp`（target `ctx_tls_trap`），同一份源码两种配置实测：

| 配置 | `naive`（裸 `thread_local`） | `fixed`（`noinline` 访问器） | 判定 |
|---|---|---|---|
| **Release `/O2`** | 在 T2 上读到 **`0x1111`**（期望 `0x2222`）→ **错误，复现了陷阱** | `0x2222` → 正确 | **符合预期** |
| **Debug `/Od`** | `0x2222` → 通过 | `0x2222` → 通过 | **符合预期** |

**作用**：有人把跨切换的 TLS 访问改回裸 `thread_local` 时，**Release 下会立刻红**。

### 必须如实说明的覆盖边界（变异验证）

把 `fixed` 的 `noinline` 去掉后，**Release 下 `fixed` 仍读到 `0x2222`，用例仍然 PASS**。

**所以这个测试守住的是「裸 `thread_local` 跨切换」这个根因，它守不住「`noinline` 被删」。**
后者仍需**代码审查**。

> 这条边界比测试本身更重要：它防止了「有测试就放心」的错觉。
> 接入时如果只依赖这个回归测试，而没人审查 `noinline`，陷阱仍会重新出现。

### 接入时的等价物

POC 在 `E:\CodexWorkspace\Go2Cpp-poc`（不在仓库），项目的 CTest 跑不到它。
**接入 `src/concurrency/` 时，这个测试的等价物应落在
`tests/concurrency/test_context_switch.cpp`**，并在那时接进 CTest。

### 失败时的诊断信息（接入时照抄这个做法）

`ctx_tls_trap` 在 Release 下 `naive` 失败时，不是只打印「读到 `0x1111` 而不是 `0x2222`」，
而是直接给出根因与修法：

```
[fail] naive(裸 thread_local): thread_local 读到了别的线程的值(0x1111,期望 0x2222)。
       这几乎一定是 /O2 把「当前线程 TLS 数组基址」缓存在非易失寄存器里,
       而 ctx_jump 会把非易失寄存器原样保存/恢复 —— fiber 迁移到 T2 后
       仍在用 T1 的 TLS 基址,于是读到了 T1 的 thread_local 实例。
       修法:跨 ctx_jump 的 thread_local 访问必须走 __declspec(noinline)
       访问器(每次调用重新取基址),不要用裸 thread_local 变量;
       JumpContext 本身也必须 noinline,两侧加 _ReadWriteBarrier()。
       详见 docs/windows-stack-switch-limits.md 第 3 节。
```

`fixed` 万一也失败，会打印**另一段**诊断并明确说「连 `noinline` 也失败，
问题不止 TLS 基址缓存」——避免把读者引向错误方向。

> **这条做法值得推广到整个项目**：这类陷阱的失败现象（「某个 `thread_local` 值不对」）
> 与根因（`/O2` 缓存 TLS 基址）之间距离极远，**没有诊断的话几乎不可能定位**。
> 失败信息应该直接指向根因和修法，而不是让人从数字差异去猜。
