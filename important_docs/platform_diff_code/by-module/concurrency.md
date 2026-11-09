# concurrency · `src/concurrency` 代码级迁移分析（8 文件 / 135 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数` → 迁移方案**。
> futex/mutex/condvar/sem 的**语义层论证**（返回值差异、惊群、owner 语义、超时基准）
> 已在 [`../../platform_diff/04-threading.md`](../../platform_diff/04-threading.md) §1–§3 完成，
> **本文不重复**，只在需要时引用具体小节。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；
> 本项目真树：`/UserData/CodexWorkSpace/Go2cpp`（`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`src/concurrency`（8 文件 / 135 点），逐文件对账见 §0.1。
> **本文档引用了 `P0_questions` 的决策**：Q02（`sigaltstack` / growable stack）——决策原文见 [`../../platform_diff_P0_questions/README.md`](../../platform_diff_P0_questions/README.md)。

---

## 0. 口径与覆盖对账

### 0.1 135 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价/近似/不可能/不需） |
|---|---:|---|---|
| `src/concurrency/fiber.cpp` | 46 | F1–F7（§1.2–§1.8） | 1 / 27 / 2 / 16 |
| `src/concurrency/sync.cpp` | 29 | S1–S4（§2.2–§2.5） | 1 / 13 / 0 / 15 |
| `src/concurrency/parking_condition.cpp` | 26 | P1–P6（§3.2–§3.7） | 0 / 12 / 3 / 11 |
| `src/concurrency/channel.cpp` | 16 | C1–C5（§4.2–§4.6） | 1 / 8 / 0 / 7 |
| `src/concurrency/scheduler.cpp` | 12 | SC1–SC4（§5.2–§5.5） | 0 / 7 / 0 / 5 |
| `src/concurrency/context_backend.cpp` | 4 | CB1（§6.1） | 0 / 0 / 0 / 4 |
| `src/concurrency/context_backend_win32.cpp` | 1 | CBW1（§7.1） | 0 / 0 / 0 / 1 |
| `src/concurrency/timer.cpp` | 1 | T1（§8.1） | 0 / 0 / 0 / 1 |
| **合计** | **135** | 7 组 | **3 / 67 / 5 / 60** |

> 每组正文都带「行号清单」，行号之和等于上表点数；可逐行对账，不存在「抽样代表」。

### 0.2 判定口径（本模块专用，避免「都算等价」的灌水）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 1:1 语义的 API，替换后不需要调用方补偿 | `sysconf(_SC_PAGESIZE)`→`GetSystemInfo().dwPageSize`；`__builtin_ia32_pause`→`YieldProcessor` |
| **近似等价** | 能对齐主语义，但**参数/返回值/对象模型/超时基准**至少一项不同，必须写补偿 | `futex`→`WaitOnAddress`；`mmap(PROT_NONE)`→`VirtualAlloc(MEM_RESERVE)` |
| **不可能等价** | 目标平台**没有对应能力**，只能改写算法或显式不移植 | `futex_waitv`（多地址原子等待）；`sigaltstack`；ELF `Phdr`/GNU build-id |
| **不需迁移** | 该代码点是**条件编译指令行本身**（`#if/#elif/#else`）、**Windows 侧已有实现**，或**纯注释引用** | 8 个文件里的 `#if defined(__linux__)` 行；`fiber.cpp:45-71` 垫片；`timer.cpp:261` 注释 |

**为什么不把「已落地」单列一档**：`channel.cpp`/`sync.cpp`/`parking_condition.cpp` 的 futex 路径
已在 `include/go2cpp/platform/futex.hpp`（`FutexWaitWord`:275、`FutexWakeOne`:386、`FutexWakeAll`:402）
落地（`04-threading.md` §1.8 有验收数据）。本文仍按「近似等价」计，因为**等价性结论**不因是否落地而改变；
落地状态写在每个点的「迁移方案」里。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文引用路径相对于它） |
|---|---|---|
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` |
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **libevent** | **2.1.8** | `/tmp/refsrc/libevent-2.1.8-stable/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **OpenSSL** | **4.0.3** | `/tmp/refsrc/openssl-4.0.3/` |

> 所有 `文件:函数` 均已在上述源码树里 `read`/`grep` 确认存在；行号为该版本源码的真实行号。

---

## 1. `src/concurrency/fiber.cpp`（46 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **F1** 栈映射创建 | 527, 796, 1253, 1268 | 4 | 内存映射（mmap） | 近似等价 ×4 |
| **F2** 页保护 | 1197, 1259, 1273, 1300, 1443 | 5 | 内存映射（mprotect） | 近似等价 ×5 |
| **F3** 释放 | 323, 538, 811, 817, 830, 974, 1262, 1275, 1345 | 9 | 内存映射（munmap） | 近似等价 ×9 |
| **F4** Windows 兼容垫片 | 41, 43, 45, 54, 69 | 5 | 平台分支（已有实现） | 不需迁移 ×5 |
| **F5** 映射头 | 101 | 1 | 内存映射（头） | 近似等价 ×1 |
| **F6** 平台分支指令 | 27, 30, 72, 85, 100, 202, 268, 408, 3156, 3307 | 10 | 平台分支 | 不需迁移 ×10 |
| **F7** 其它系统接口 | 87, 93, 416, 537, 568, 3174, 3187, 3214, 3231, 3328, 3424, 3612 | 12 | 信号/页大小/proc/ELF/dl | 等价 ×1、近似 ×8、不可能 ×2、不需 ×1 |
| **合计** | — | **46** | — | 1 / 27 / 2 / 16 |

### 1.2 F1 栈映射创建（527, 796, 1253, 1268：4 点）

**原代码**（growable 备用栈 / arena / 逐栈预留 / 固定栈，四种形态）

```cpp
// :527  SIGSEGV 备用栈：必须独立匿名映射（堆元数据此时可能已被踩坏）
void* memory = ::mmap(nullptr, kGrowableStackAltStackSize,
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
// :796  arena：一次预留 N 个等大槽，整段 PROT_NONE
mapping = ::mmap(nullptr, slots * slot_size, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
// :1253 growable 逐栈：整段 PROT_NONE 预留，只提交顶部窗口
mapping = ::mmap(nullptr, reserve, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
// :1268 固定栈：直接 RW，末尾一页改 guard
mapping = ::mmap(nullptr, mapping_size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
```

**开源库等价实现**：**boost 1.83** `libs/context/include/boost/context/posix/protected_fixedsize_stack.hpp:basic_protected_fixedsize_stack::allocate`
（`mmap` 整段 + `mprotect(PROT_NONE)` 做 guard 页）
↔ **boost 1.83** `libs/context/include/boost/context/windows/protected_fixedsize_stack.hpp:basic_protected_fixedsize_stack::allocate`
（`VirtualAlloc(0, size__, MEM_COMMIT, PAGE_READWRITE)` + `VirtualProtect(..., PAGE_READWRITE|PAGE_GUARD)`）。
另参 **OpenSSL 4.0.3** `crypto/mem_sec.c:537-566`（`VirtualAlloc` 提交 + `VirtualProtect(PAGE_NOACCESS)` 夹逼 guard 页）。

**等价性**：`近似等价`，四处必须补偿的差异：

1. **预留 vs 提交**：Linux `PROT_NONE` 只占虚拟地址（`MAP_NORESERVE` 连 overcommit 记账都免），
   Windows `VirtualAlloc(MEM_RESERVE)` 才是同义；boost 的 Windows 版直接 `MEM_COMMIT`，
   **不区分**「预留不提交」。本项目已在 `fiber.cpp:45-52` 垫片里按 `prot == PROT_NONE`
   分别走 `MEM_RESERVE` / `MEM_COMMIT|MEM_RESERVE`——这个分支必须保留，否则 arena
   「一次预留 512MiB」会立刻提交物理页。
2. **`VirtualProtect` 不会把 RESERVE 变 COMMIT**（本项目 `fiber.cpp:61-65` 已显式补
   `VirtualAlloc(MEM_COMMIT)`；这是从 `PROT_NONE` 转到 RW 时最容易漏的一步，漏了就是 100% 访问违例）。
3. **对齐粒度**：`VirtualAlloc` 的 `lpAddress` 必须 **64KiB（`dwAllocationGranularity`）** 对齐，
   而 Linux `mmap` 只需页对齐（4KiB）。本项目把 `mapping` 整段交出、槽内偏移自己算，所以对齐
   只在「整段 base」上要求，**当前实现安全**，但任何「按 4KiB 切一段单独 VirtualAlloc」的改动都会失败。
4. `MAP_NORESERVE` 无对应——Windows 的 reserve 天然不提交，语义反而更接近，**无需补偿**。

**迁移方案**：
1. 把 `fiber.cpp:45-71` 的 `mmap/mprotect/munmap` 垫片原样提升为 `include/go2cpp/platform/mmap.hpp`
   （`prot==PROT_NONE → MEM_RESERVE`；RW → `MEM_COMMIT|MEM_RESERVE`；`mprotect` 补 COMMIT），
   `fiber.cpp` 只 `#include` 它，删掉本文件的 5 个宏与 3 个 inline 函数；
2. `MAP_NORESERVE` 在 Windows 侧定义为 `0`（现状已如此），并在头文件注释里写明「reserve 不提交」；
3. 单测：`VirtualQuery` 断言 `MEM_RESERVE` 区 `State==MEM_RESERVE`、`Protect==PAGE_NOACCESS`，
   `VirtualProtect` 后 `State==MEM_COMMIT`（这两条在 Linux 上测不出来）。

### 1.3 F2 页保护（1197, 1259, 1273, 1300, 1443：5 点）

**原代码**

```cpp
// :1197 arena 新槽：只提交顶部初始窗口
if (::mprotect(static_cast<char*>(m_mapping) + m_reserve - m_initial_usable,
               m_initial_usable, PROT_READ | PROT_WRITE) != 0) { ... }
// :1259 逐栈 growable：同上
if (::mprotect(static_cast<char*>(mapping) + reserve - usable,
               usable, PROT_READ | PROT_WRITE) != 0) { ::munmap(mapping, reserve); ... }
// :1273 固定栈：末尾一页 PROT_NONE 当 guard
if (::mprotect(mapping, page, PROT_NONE) != 0) { ... }
// :1300 回收：增长区重新 PROT_NONE（否则复用后溢出静默写坏内存）
if (::mprotect(reinterpret_cast<void*>(committed), initial - committed,
               PROT_NONE) != 0) { return false; }
// :1443 SIGSEGV handler 内按几何增长提交
if (::mprotect(reinterpret_cast<void*>(new_low), committed - new_low,
               PROT_READ | PROT_WRITE) != 0) { growable_stack_fatal(sig); }
```

**开源库等价实现**：**boost 1.83** `libs/context/include/boost/context/{posix,windows}/protected_fixedsize_stack.hpp`
（`mprotect(PROT_NONE)` ↔ `VirtualProtect(PAGE_GUARD)`）；
**OpenSSL 4.0.3** `crypto/mem_sec.c:555/565`（`VirtualProtect(PAGE_NOACCESS, &flOldProtect)` 前后夹逼）。

**等价性**：`近似等价`。① `PROT_NONE` ↔ `PAGE_NOACCESS` 逐位同义；② 但 **`PAGE_GUARD` ≠ `PAGE_NOACCESS`**：
`PAGE_GUARD` 只允许「第一次访问」触发一次异常，异常处理返回后该页自动解除 guard；`PROT_NONE` 是**持续**拒绝。
本项目的 arena/growable 用「`mprotect` 提交后再 `mprotect` 回 PROT_NONE」做**可重复复用的 guard**，
必须用 `PAGE_NOACCESS`，**不能**用 boost Windows 版的 `PAGE_GUARD`（它是一次性的）。
③ `VirtualProtect` 的 `lpflOldProtect` 参数无 Linux 对应，传 `&old` 即可。

**迁移方案**：
1. `platform/mmap.hpp` 里 `mprotect` 实现照现状（`PROT_NONE → PAGE_NOACCESS`，其余 `PAGE_READWRITE`），
   **禁止**改成 `PAGE_GUARD`（一次性语义会破坏 arena 槽复用）；
2. `:1300` 的「回收即回 PROT_NONE」在 Windows 是 `VirtualProtect(committed, len, PAGE_NOACCESS, &old)`，
   **保留**：这是防「复用后静默越界」的唯一屏障；
3. `:1443` 在 Windows 不存在（growable stack 只在 `__linux__ && __x86_64__` 启用，见 F6），
   故该点在 Windows 侧**不参与编译**，只需把 `#if defined(GO2CPP_FIBER_GROWABLE_STACK)` 推广到
   「Windows 也可用 VEH 实现」时再补（见 §1.8.4 的说明）。

### 1.4 F3 释放（323, 538, 811, 817, 830, 974, 1262, 1275, 1345：9 点）

**原代码**（同族 9 处，形态一致）

```cpp
// :974 arena 整体回收（锁外，避免一次 512MiB munmap 卡住建栈）
for (auto& arena_ptr : retired) {
    ::munmap(arena_ptr->base, arena_ptr->mapping_size);
}
// :1345 逐栈缓存已满 / reset 失败：整段释放
if (m_mapping != nullptr) {
    ::munmap(m_mapping, m_mapping_size);
    m_mapping = nullptr;
}
// :323 / :538 / :811 / :817 / :830 / :1262 / :1275 均为错误路径回滚
```

**开源库等价实现**：**boost 1.83** `protected_fixedsize_stack::deallocate`（POSIX: `::munmap(vp, sctx.size)`；
Windows: `::VirtualFree(vp, 0, MEM_RELEASE)`）；**OpenSSL 4.0.3** `crypto/mem_sec.c` 的 `sh.map_result` 释放同理。

**等价性**：`近似等价`，**有一条会直接导致崩溃的差异**：

| 项 | `munmap` | `VirtualFree(MEM_RELEASE)` |
|---|---|---|
| 子区间释放 | **允许**（把一段大映射切出一块还回去） | **禁止**：必须整段、必须 `lpAddress` 等于 `VirtualAlloc` 返回的 base |
| 长度参数 | 必填 | 必须传 0 |
| 释放后访问 | 访问即 SIGSEGV | 访问即访问违例（一致） |

→ 本项目 `:1202`/`:1310` 的注释「绝不能单独 munmap arena 内部的一段」在 Linux 上是**优化约束**，
在 Windows 上是**硬约束**（单独 `VirtualFree` 会返回 FALSE 并泄漏整段映射）。

**迁移方案**：
1. `platform/mmap.hpp` 的 `munmap(addr, len)` 在 Windows 只接受「整段 base + 忽略 len」，
   内部加一条 debug 断言「addr 必须在已登记映射表里且是一整段」（可复用一个轻量 registry）；
2. 9 处调用点**不改逻辑**，但 `:1262`/`:1275` 的「mprotect 失败后 munmap 整段」要保持
   `reserve`/`mapping_size` 原值传递（若传了子区间长度，Windows 会失败）；
3. arena 的 `retired` 批量释放（`:974`）必须继续放在锁外：`VirtualFree` 同样会做 TLB shootdown，
   持锁释放 512MiB 会把其它线程的建栈卡住百余 µs（Linux 实测数据在源码注释里）。

### 1.5 F4 Windows 兼容垫片（41, 43, 45, 54, 69：5 点）

**原代码**

```cpp
// :41-43 宏垫片
#define MAP_ANONYMOUS 0
#define MAP_NORESERVE 0
#define MAP_FAILED nullptr
// :45 mmap → VirtualAlloc（按 prot 分流）
inline void* mmap(void* /*hint*/, std::size_t length, int prot, int /*flags*/,
                  int /*fd*/, long long /*offset*/) noexcept { ... }
// :54 mprotect → VirtualProtect（+ 必要的 MEM_COMMIT）
inline int mprotect(void* addr, std::size_t length, int prot) noexcept { ... }
// :69 munmap → VirtualFree(MEM_RELEASE)
inline int munmap(void* addr, std::size_t /*length*/) noexcept { ... }
```

**开源库等价实现**：**boost 1.83** `windows/protected_fixedsize_stack.hpp`；**OpenSSL 4.0.3**
`crypto/mem_sec.c:537-566`；**SDL2 2.32.4** `src/stdlib/SDL_malloc.c:1416`（`VirtualAlloc(MEM_RESERVE|MEM_COMMIT)` 基准形态）。

**等价性**：`不需迁移`——这 5 个点**就是本项目已经落地的那一半**（Windows 分支），
语义对照见 §1.2/§1.3/§1.4；它们不需要「迁移」，只需要**搬家**（提升到 `platform/mmap.hpp`）。

**迁移方案**：见 §1.2 第 1 条（原样提升 + 加 registry 断言），不重复。

### 1.6 F5 映射头（101：1 点）

**原代码**

```cpp
#if !defined(_WIN32)
#include <sys/mman.h>  // mprotect/mmap：growable stack 后端（Linux only）
#include <unistd.h>
#endif
```

**开源库等价实现**：**boost 1.83** `posix/protected_fixedsize_stack.hpp` 顶部同样
`extern "C" { #include <sys/mman.h> }`；Windows 侧对应 `windows/protected_fixedsize_stack.hpp` 只
`#include <windows.h>`。

**等价性**：`近似等价`——`<sys/mman.h>` 提供的 `PROT_*`/`MAP_*` 常量在 Windows 必须由
`platform/mmap.hpp` 自备（现状 `fiber.cpp:37-43` 已备 6 个宏），且 `MAP_FAILED` 是 `(void*)-1`
而 Windows 习惯用 `nullptr`（本项目选 `nullptr`，因为 `VirtualAlloc` 失败返回 `NULL`）。

**迁移方案**：`#include <sys/mman.h>` 与 `<unistd.h>` 一起移入 `platform/mmap.hpp` 的 POSIX 分支，
`fiber.cpp` 不再直接包含任何 POSIX 头。

### 1.7 F6 平台分支指令（27, 30, 72, 85, 100, 202, 268, 408, 3156, 3307：10 点）

**原代码**（逐行列出，均为条件编译指令）

| 行 | 内容 | 作用 |
|---|---|---|
| 27 | `#if defined(_WIN32)` + `<windows.h>` | Windows 头门 |
| 30 | `#if defined(_WIN32)`（垫片块） | 进入 F4 垫片 |
| 72 | `#endif  // _WIN32` | 垫片块结束 |
| 85 | `#if defined(__linux__) && defined(__x86_64__)` | 启用 `GO2CPP_FIBER_GROWABLE_STACK` |
| 100 | `#if !defined(_WIN32)` | `<sys/mman.h>`/`<unistd.h>` 门 |
| 202 | `#if defined(__linux__) && defined(__x86_64__)` | 直连 `go2cpp_context_jump` 汇编 |
| 268 | `#if defined(__linux__) && defined(__x86_64__)` | `JumpContextFast` 直连 |
| 408 | `#if defined(_WIN32)` | `query_native_page_size` 分流 |
| 3156 | `#if defined(_WIN32)` | `MigrationReadSelfExecutablePath` 分流 |
| 3307 | `#if defined(_WIN32)` | `MigrationReadMappedRanges` 分流 |

**开源库等价实现**：**boost 1.83** `protected_fixedsize_stack.hpp` 用同一套手法
（`posix/` 与 `windows/` 两份同名类，调用方零分支）；**libuv 1.53.0** 用 `src/unix/*` 与 `src/win/*` 两份实现。

**等价性**：`不需迁移`——分支指令本身不含系统调用，它就是「已条件化」的证据。

**迁移方案**：保持；建议按 boost 的做法把 `#if` 收敛到**头文件选择**（`platform/mmap.hpp` 内部
`#if`，`fiber.cpp` 不再出现 `_WIN32`），这样 F4 的 5 个宏不必暴露在业务文件里。

### 1.8 F7 其它系统接口（12 点，逐点给四件）

#### 1.8.1 `src/concurrency/fiber.cpp:87`（`<ucontext.h>` / `ucontext_t`）

**原代码**

```cpp
#if defined(__linux__) && defined(__x86_64__)
#define GO2CPP_FIBER_GROWABLE_STACK 1
#include <ucontext.h>
...
const auto* context = static_cast<const ucontext_t*>(raw_context);   // :1384
```

**开源库等价实现**：**CPython 3.8.2** `Modules/faulthandler.c:faulthandler_exc_handler`（用
`EXCEPTION_POINTERS->ContextRecord` 取 `CONTEXT*`，Windows 侧同构于 `ucontext_t`）。

**等价性**：`近似等价`——`ucontext_t` 是「信号上下文 + 通用寄存器 + 浮点状态」的 Linux 结构；
Windows VEH 给的 `CONTEXT` 语义一致但**寄存器命名与布局完全不同**（`Rip/Rsp/Rbp` vs `REG_RIP`），
且 `CONTEXT` 必须按 `CONTEXT_AMD64` 对齐。`uc_mcontext.gregs[REG_RSP]` ↔ `ContextRecord->Rsp` 一行可换，
其余仅用于诊断输出。

**迁移方案**：Windows 侧不引入 `ucontext.h`；在 `platform/` 定义
`using NativeContext = CONTEXT;` + `native_stack_pointer(ctx)`/`native_ip(ctx)` 两个取值函数，
`fiber.cpp` 里 2 处（`:1384` 及后续）改为调用这两个函数；growable stack 本身在 Windows 不启用（见 §1.8.4）。

#### 1.8.2 `src/concurrency/fiber.cpp:93`（`#pragma message` 降级提示）

**原代码**

```cpp
#if defined(_MSC_VER)
#pragma message("go2cpp: growable fiber stack requires Linux/x86_64; falling back to fixed-size stacks (default 128 KiB)")
#else
#warning "go2cpp: growable fiber stack requires Linux/x86_64; falling back to fixed-size stacks (default 128 KiB)"
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/internal.h:34`（同类「平台能力缺失就在头文件里显式声明」的写法）；
**boost 1.83** `boost/context/detail/config.hpp`（`BOOST_CONTEXT_USE_MAP_STACK` 的能力探测）。

**等价性**：`不需迁移`——两个分支都已存在，MSVC 走 `#pragma message`，GCC/Clang 走 `#warning`。

**迁移方案**：无。仅建议把文案里的 `requires Linux/x86_64` 改成「Windows 用 VEH 可另行实现」，与 §1.8.4 对齐。

#### 1.8.3 `src/concurrency/fiber.cpp:416`（`sysconf(_SC_PAGESIZE)`，热路径页大小）

**原代码**

```cpp
#else
    const int saved_errno = errno;
    const long raw_page_size = ::sysconf(_SC_PAGESIZE);
    if (raw_page_size <= 0) { ... }
    errno = saved_errno;
```

**开源库等价实现**：**CPython 3.8.2** `Modules/mmapmodule.c:my_getpagesize`（
`GetSystemInfo(&si); return si.dwPageSize;`）；**boost 1.83** `libs/context/src/windows/stack_traits.cpp:48`
（同一 `GetSystemInfo`，POSIX 版在 `src/posix/stack_traits.cpp:42` 用 `sysconf(_SC_PAGESIZE)`）；
**SQLite 3.8.2** `src/os_win.c:sqlite3_os_init`（`:5409` `osGetSystemInfo` 取 `dwPageSize`/`dwAllocationGranularity`）。

**等价性**：`等价`——`dwPageSize` 就是页大小（x86-64 上 4096），项目现状 `fiber.cpp:408-413` 已经这样实现。
**一个必须记住的差别**：`dwPageSize` 用于「页保护」，`dwAllocationGranularity`（64KiB）用于
「VirtualAlloc 的 base 对齐」——二者不能混用（SQLite 同时取两个值正是这个原因）。

**迁移方案**：已落地（`:408-413`）。建议把 `query_native_page_size` 整体搬进 `platform/page_size.hpp`，
让 `fiber.cpp:3424`（§1.8.11）复用同一份，避免两处 `sysconf` 各自带 errno 保存/恢复逻辑。

#### 1.8.4 `src/concurrency/fiber.cpp:537`（`sigaltstack` 备用信号栈）

**原代码**

```cpp
void* memory = ::mmap(nullptr, kGrowableStackAltStackSize,
                      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
if (memory == MAP_FAILED) { return false; }
stack_t alt{};
alt.ss_sp = memory;
alt.ss_size = kGrowableStackAltStackSize;
if (::sigaltstack(&alt, nullptr) != 0) { ... }
```

**开源库等价实现**：**无**。CPython 3.8.2 的 `faulthandler`（`Modules/faulthandler.c:433 faulthandler_enable`）
在 Windows 侧只装 `AddVectoredExceptionHandler`，**不建备用栈**——因为 Windows 的 VEH/SEH 在**故障线程自己的栈**上执行，
没有「信号备用栈」这个概念。

**等价性**：`不可能等价`（能力缺失，不是参数差异）。Linux 的 `sigaltstack` 解决的是「栈溢出时
handler 没有栈可用」；Windows 对应的手段是「VEH + 保证故障栈仍有可用页」（`PAGE_GUARD` 增长），
两者不是同一机制。

**迁移方案**：**不移植**，并让这条路径在 Windows 编译期消失：
1. `GO2CPP_FIBER_GROWABLE_STACK` 已限定 `__linux__ && __x86_64__`（`:85`），所以 `:527/:537` 在 Windows 根本不编译——**这是正确的处置**，不要为了「全平台一致」硬造一个 Windows 备用栈；
2. 若将来要在 Windows 做「栈按需增长」，正确路线是 **VEH + `PAGE_GUARD`**（`EXCEPTION_GUARD_PAGE` 异常里 `VirtualAlloc(MEM_COMMIT)` 后返回 `EXCEPTION_CONTINUE_EXECUTION`），参考 boost 的 `PAGE_GUARD` 用法（`windows/protected_fixedsize_stack.hpp`）与 CPython 的 VEH 注册；
3. 文档需明确：Windows 固定栈（默认 128KiB，`fiber.cpp:90-97`）是**能力上限**，不是缺陷。

> **已决策（见 [`Q02`](../../platform_diff_P0_questions/Q02-sigaltstack.md)）**：固定栈 + 大初始栈（reserve 8 MiB / commit 128 KiB 起步，**已是现状**），文档化「深递归会爆栈」；Windows 不追求 growable stack（`sigaltstack` 类备用栈机制**结构性不可得**）。
> 代码落地要求：`SchedulerConfig::fiber_stack_growable` 在 Windows 上**回读为 false**，能力位 `supports_growable_stack()` 返回 false；文档不得再宣称 Windows 有 8 MiB 可用栈（`windows-semantics-audit.md:57` 的「静默撒谎」是同类教训）；溢出前探针（`alloca` + `__except(STATUS_STACK_OVERFLOW)` + `_resetstkoflw`）只作 `stack_overflow` 错误上报的可选补充；**不允许静默降级**。

#### 1.8.5 `src/concurrency/fiber.cpp:568`（`sigaction(SIGSEGV)`）

**原代码**

```cpp
struct sigaction action {};
action.sa_sigaction = &growable_stack_segv_handler;
sigemptyset(&action.sa_mask);
action.sa_flags = SA_SIGINFO | SA_ONSTACK;
if (::sigaction(SIGSEGV, &action, nullptr) != 0) { ... }
```

**开源库等价实现**：**CPython 3.8.2** `Modules/faulthandler.c:478`
（`fatal_error.exc_handler = AddVectoredExceptionHandler(1, faulthandler_exc_handler);`，
同一函数 `:433 faulthandler_enable`）。

**等价性**：`近似等价`，四点差异：
① `sigaction` 是**替换**信号处置，VEH 是**链**（先注册先调用），可能被别的 handler 先处理；
② 返回值语义：`sigaction` 返回 0/-1，`AddVectoredExceptionHandler` 返回 `PVOID` 句柄（NULL = 失败，且要 `RemoveVectoredExceptionHandler` 注销）；
③ `SA_ONSTACK` 无对应（见 §1.8.4）；
④ **最有价值的同构点**：handler 里 `mprotect` 提交后直接 `return` 让内核重试 fault 指令（`fiber.cpp:1455-1456` 注释）
↔ VEH 里 `VirtualAlloc(MEM_COMMIT)` 后返回 `EXCEPTION_CONTINUE_EXECUTION`——**语义完全一致**，这也是 Windows 版可行的根据。

**迁移方案**：随 `GO2CPP_FIBER_GROWABLE_STACK` 一起不启用；若启用，新增
`platform/segv_handler.hpp`：POSIX 走 `sigaction`，Windows 走 `AddVectoredExceptionHandler(1, ...)`，
handler 内统一 `commit_range(low, high)` 抽象，返回 `bool`（true = 已修复，可重试）。
**风险**：VEH 的第一个参数（`FirstHandler=1`）会插到链首，必须确认不与 CRT/调试器冲突（需 Windows 实测）。

#### 1.8.6 `src/concurrency/fiber.cpp:3174`（`readlink("/proc/self/exe")`）

**原代码**

```cpp
char buffer[4096];
const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
if (length <= 0) { return {}; }
buffer[length] = '\0';
return std::string(buffer, static_cast<std::size_t>(length));
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:97 uv_exepath`
（内部 `GetModuleFileNameW` + UTF-16→UTF-8）。

**等价性**：`等价`（主语义），两点差异：① 返回的是 Win32 路径（`\` 分隔、可能带 `\\?\` 前缀）；
② `uv_exepath` 的 `size` 是 in/out，缓冲区不足返回 `UV_ENOBUFS`，而 `readlink` 是截断。
本项目用 4096 缓冲 + 判 `n >= 4096` 失败（`:3160`），与 libuv 的截断语义**不同但更安全**。

**迁移方案**：Windows 分支已实现（`:3156-3171`，`GetModuleFileNameW` + `WideCharToMultiByte(CP_UTF8)`）。
建议改为直接调 `uv_exepath`（若引入 libuv）或把该函数搬进 `platform/path.hpp`，
让 `MigrationReadSelfExecutablePath` 只有一份实现。

#### 1.8.7 `src/concurrency/fiber.cpp:3187`（`realpath` + `PATH_MAX`）

**原代码**

```cpp
char resolved[PATH_MAX];
if (::realpath(path.c_str(), resolved) != nullptr) {
    return std::string(resolved);
}
return path;
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3075 fs__realpath`（`:3548 uv_fs_realpath` 的 Windows 实现，
用 `GetFinalPathNameByHandleW` 解析真实路径）。

**等价性**：`近似等价`——① `realpath` 要求路径**存在**且解析符号链接；`GetFinalPathNameByHandleW`
要求先 `CreateFileW(FILE_FLAG_BACKUP_SEMANTICS)` 拿到句柄，**对不存在的路径直接失败**（与 `realpath` 同）；
② `PATH_MAX` 是 4096（Linux），Windows `MAX_PATH` 是 260——**长路径会截断/失败**，必须用 `\\?\` 前缀或
`GetFinalPathNameByHandleW` 的 `VOLUME_NAME_NT` 结果；
③ `realpath` 返回绝对路径，`fs__realpath` 返回的可能是 `\\?\C:\...` 形式（需去前缀）。

**迁移方案**：Windows 分支新增
`std::string NormalizeModulePath(const std::string&)`：`GetFullPathNameW` → 若存在则
`CreateFileW` + `GetFinalPathNameByHandleW` → 去 `\\?\` 前缀；失败时原样返回（与现状 `:3190` 一致）。
**不要**用 `MAX_PATH` 静态缓冲：模块路径可能超 260。

#### 1.8.8 `src/concurrency/fiber.cpp:3214`（`Elf64_Phdr` 遍历）

**原代码**

```cpp
for (int index = 0; index < info->dlpi_phnum; ++index) {
    const Elf64_Phdr& header = info->dlpi_phdr[index];
    if (header.p_type != PT_LOAD || header.p_memsz == 0) { continue; }
    const auto begin = span.base + static_cast<std::uintptr_t>(header.p_vaddr);
    const auto end = begin + static_cast<std::uintptr_t>(header.p_memsz);
```

**开源库等价实现**：**无同构实现**。PE 没有 program header；等价信息在
`IMAGE_NT_HEADERS.OptionalHeader` + `IMAGE_SECTION_HEADER[]`（`VirtualAddress`/`Misc.VirtualSize`/`Characteristics`）
里。可参考 **OpenSSL 4.0.3** `crypto/dso/dso_win32.c:576-588`（`CreateToolhelp32Snapshot` + `Module32First`
枚举模块的能力，但**不解析 PE 段**）。

**等价性**：`不可能等价`——ELF `PT_LOAD` ↔ PE section 的**语义不同**：
① ELF 一个 `PT_LOAD` 可覆盖多个 section 且 `p_vaddr` 是**相对基址的偏移**；PE section 的 `VirtualAddress` 是**相对 ImageBase 的 RVA**（形式接近，但段粒度/对齐/`FileAlignment` 规则不同）；
② ELF 有 `p_memsz`（含 .bss）与 `p_filesz` 之分，PE 用 `VirtualSize` + `SizeOfRawData` 表达，`.bss` 由 `Characteristics` 隐含；
③ PE 还有「一个 section 映射多页、按 `SectionAlignment` 对齐」的额外规则。

**迁移方案**：新增 `platform/module_ranges.cpp`：
1. 用 `CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId())` 枚举模块（拿 `modBaseAddr`/`modBaseSize`）；
2. 对每个 base 读 `IMAGE_DOS_HEADER` → `IMAGE_NT_HEADERS64` → `IMAGE_SECTION_HEADER[]`，
   产出 `[ImageBase + VirtualAddress, + max(VirtualSize, SizeOfRawData))` 区间，**对齐到页**；
3. 模块 key 用 `mod.szModule`/`szExePath`（替代 `dlpi_name`），hash 用 PE 的 `TimeDateStamp` + `SizeOfImage`（替代 GNU build-id）。
**验收**：随机取 20 个「模块内地址」，与 `VirtualQuery(MEM_IMAGE)` 的 `AllocationBase` 结果必须一致。

#### 1.8.9 `src/concurrency/fiber.cpp:3231`（`dl_iterate_phdr`）

**原代码**

```cpp
std::vector<MigrationModuleSpan> spans;
::dl_iterate_phdr(&MigrationCollectModule, &spans);
return spans;
```

**开源库等价实现**：**boost 1.83** `libs/log/src/windows/event_log_backend.cpp:152`
（`EnumProcessModules`）；**curl 8.5.0** `src/tool_doswin.c:665-671`
（`CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0)` + `Module32First`）；
**OpenSSL 4.0.3** `crypto/dso/dso_win32.c:576-588`（动态 `GetProcAddress` 版，兼容老系统）。

**等价性**：`近似等价`——① 三者都能枚举「已加载模块 + 基址」，但**没有回调式 API**
（`dl_iterate_phdr` 是 push 模型，Windows 是「先拿快照再遍历」pull 模型），需要把回调改成返回 `vector`；
② `dlpi_addr`（load bias）无对应：Windows 的 `modBaseAddr` 就是**实际加载基址**，`ImageBase` 只在 PE 头里，
计算 RVA 时不要重复加；③ 枚举**不含** vDSO/vsyscall 这类伪模块，也不含 `dlopen` 但未 `RTLD_NODELETE` 的边缘情况；
④ 快照有 TOCTOU（枚举期间 `LoadLibrary` 会漏），`dl_iterate_phdr` 持 `dl_load_lock` 无此问题。

**迁移方案**：按 §1.8.8 的 `platform/module_ranges.cpp` 实现（`CreateToolhelp32Snapshot` 路线，
比 `EnumProcessModules` 少一次 `OpenProcess`，且不需要 `PROCESS_QUERY_INFORMATION` 权限）；
枚举结果按基址排序（`dl_iterate_phdr` 本身按加载顺序，二者都不保证有序，调用方 `MigrationFindModuleForAddress`
是线性扫描，顺序不影响正确性）。

#### 1.8.10 `src/concurrency/fiber.cpp:3328`（`/proc/self/maps`）

**原代码**

```cpp
std::ifstream maps("/proc/self/maps");
if (!maps || ranges == nullptr) { return false; }
std::string line;
while (std::getline(maps, line)) {
    unsigned long long begin = 0, end = 0;
    if (std::sscanf(line.c_str(), "%llx-%llx", &begin, &end) == 2 && end > begin) {
        ranges->emplace_back(begin, end);
    }
}
```


> **已决策（见 `Q05`）**：`fiber.cpp:3328` 的 `/proc/self/maps` 用 `VirtualQuery` 遍历替代，过滤条件改 `State != MEM_FREE`（arena 的 `MEM_RESERVE` 预留不能判野指针）；**匿名区用途**不可解，只按区间判定。
**开源库等价实现**：**CPython 3.8.2** `Modules/_winapi.c:1647 _winapi_VirtualQuerySize_impl`
（`VirtualQuery(address, &mem_basic_info, sizeof(mem_basic_info))`，逐个 region 走）。
本项目 `:3315-3325` 已有 Windows 版（`VirtualQuery` 循环 + `MEM_COMMIT` 过滤）。

**等价性**：`近似等价`——① `/proc/self/maps` 给的是**VMA**（含 `PROT_NONE` 的预留区），
`VirtualQuery(MEM_COMMIT)` 只给**已提交**区；若调用方需要「地址是否落在任何映射内」，
必须同时接受 `MEM_RESERVE`（否则 arena 的 `PROT_NONE` 预留会被判成野指针）；
② maps 每行还带权限/偏移/路径，`MEMORY_BASIC_INFORMATION` 只有 `Protect`/`Type`/`AllocationBase`；
③ 性能：maps 是一次 `read` + 解析（~几十 µs），`VirtualQuery` 循环要遍历整个地址空间（几十万次，
**毫秒级**）——两者都是冷路径（指针审计），可接受。

> **已决策（见 `Q05`）**：模块/文件映射的归属用 `EnumProcessModulesEx` + `GetMappedFileNameW` 可解；`MEM_PRIVATE` 的「谁映射的」不可解——API 文档写清「只保证区间与权限，不保证用途」。

**迁移方案**：`MigrationReadMappedRanges` 的 Windows 分支**保留**，但把过滤条件从
`mbi.State == MEM_COMMIT` 改为 `mbi.State != MEM_FREE`（含 RESERVE），并在调用方
`MigrationInMappedRanges` 里区分「映射内」与「可读写」（若审计需要写权限，再查 `Protect`）。
**这是当前实现的一个真实缺口**（现只收 MEM_COMMIT），若将来在 Windows 上做指针审计必须修。

#### 1.8.11 `src/concurrency/fiber.cpp:3424`（`sysconf(_SC_PAGESIZE)`，迁移对齐）

**原代码**

```cpp
std::size_t MigrationRoundUpStackSize(std::size_t size) {
    const long page = ::sysconf(_SC_PAGESIZE);
    const auto page_size = page > 0 ? static_cast<std::size_t>(page) : 4096U;
    const std::size_t aligned = (size + page_size - 1U) & ~(page_size - 1U);
    return aligned == 0 ? page_size : aligned;
}
```

**开源库等价实现**：同 §1.8.3（**CPython 3.8.2** `Modules/mmapmodule.c:my_getpagesize`、**boost 1.83**
`libs/context/src/windows/stack_traits.cpp:48`、**SQLite 3.8.2** `src/os_win.c:sqlite3_os_init`）。

**等价性**：`等价`——纯页大小查表；差异只在「Windows 的栈对齐还要考虑 `dwAllocationGranularity`」：
`CreateFiber` 的 `dwStackSize` 会被系统按**提交页**向上取整（见 `context_backend_win32.cpp` 头注释表），
所以这里用 4KiB 对齐是**保守正确**的，不会比系统要求更松。

**迁移方案**：与 §1.8.3 合并成一个 `platform/page_size.hpp`（`native_page_size()` + `native_allocation_granularity()`）；
`MigrationRoundUpStackSize` 只调 `native_page_size()`，Windows 下不再出现 `sysconf`。

#### 1.8.12 `src/concurrency/fiber.cpp:3612`（`/proc/self/maps` 失败文案与降级）

**原代码**

```cpp
std::vector<std::pair<std::uint64_t, std::uint64_t>> mapped_ranges;
if (!MigrationReadMappedRanges(&mapped_ranges)) {
    return fail("无法读取 /proc/self/maps，指针审计不可用");
}
```

**开源库等价实现**：**CPython 3.8.2** `Modules/_winapi.c:1647`（`VirtualQuery` 失败即返回 `NULL`，
调用方 `OSError`）；**libevent 2.1.8** `event_iocp.c:66 loop`（IOCP 取包失败即 `break` 并 `event_warnx`，
同样是「失败即降级 + 告警」的写法）。


> **已决策（见 `Q05`）**：失败文案按平台改写（Windows = `VirtualQuery` 遍历失败 + `GetLastError`）；判定仍是**近似等价**（模块/文件映射可解，匿名区用途不可解），不升级为「不可能」。
**等价性**：`近似等价`——文案与失败语义都是「平台专属」的：Linux 读不到 maps 意味着
`/proc` 未挂载或权限异常；Windows 的 `VirtualQuery` 失败意味着地址空间遍历异常（几乎不会发生）。
两者的降级动作相同（`fail(...)`，审计不可用），但**文案必须改**，否则会在 Windows 上误导排查方向。

**迁移方案**：把文案抽成 `platform` 提供的 `describe_memory_enum_failure()`：
POSIX 返回「无法读取 /proc/self/maps」；Windows 返回「VirtualQuery 遍历失败（GetLastError=…）」。
`fail()` 的语义（返回 false + 记录诊断）不变。

---

## 2. `src/concurrency/sync.cpp`（29 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **S1** 平台分支指令 | 61, 68, 113, 446, 522, 538, 541, 566, 568, 620, 697, 797, 819, 868 | 14 | 平台分支 | 不需迁移 ×14 |
| **S2** futex 头 + 裸 syscall | 70, 71, 72, 97, 99, 107, 109 | 7 | futex/syscall | 近似等价 ×7 |
| **S3** futex 封装与调用点 | 64, 532, 540, 544, 689 | 5 | futex/syscall | 近似 ×4、不需 ×1 |
| **S4** 其它 | 57, 118, 584 | 3 | 平台分支/编译器/condvar | 近似 ×2、等价 ×1 |
| **合计** | — | **29** | — | 1 / 13 / 0 / 15 |

### 2.2 S1 平台分支指令（14 点）

**原代码**（逐行）

| 行 | 内容 | 作用 |
|---|---|---|
| 61 | `#if defined(_WIN32)` | 引入 `platform/futex.hpp` |
| 68 | `#if defined(__linux__)` | futex 头 + `WaitFutex`/`WakeFutex` 定义块 |
| 113 | `#endif // __linux__` | 同上结束 |
| 446 | `#if defined(__linux__)`（`WaitNode::Wake`） | native 快路径无锁唤醒 |
| 522 | `#if defined(__linux__) \|\| defined(_WIN32)` | `WakeNativeLocked` 共用代际握手 |
| 538 | `#if defined(__linux__)`（`AdvanceFutexSeqLocked`） | 推进代际 + 唤醒一个 |
| 541 | `#elif defined(_WIN32)` | 同一逻辑的 `FutexWakeOne` |
| 566 | `#if defined(__linux__)`（`WakeLocked` native 分支） | 普通线程唤醒 |
| 568 | `#elif defined(_WIN32)` | 同上 |
| 620 | `#if defined(__linux__)`（`WaitNative`） | futex 等待主循环 |
| 697 | `#elif defined(_WIN32)` | `WaitOnAddress` 同构循环 |
| 797 | `#if defined(__linux__)`（`Reset` native 快路径） | 清 `futex_waiters` |
| 819 | `#if defined(__linux__)`（`Reset` 普通路径） | 同上 |
| 868 | `#if !defined(__linux__) && !defined(_WIN32)` | macOS 等退回原生条件变量 |

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c`（Linux/Windows 双实现同文件，
`:130 SDL_SemWait_atom`）；**libuv 1.53.0** `src/unix/thread.c` ↔ `src/win/thread.c`（两份实现，调用方零分支）。

**等价性**：`不需迁移`——条件编译指令本身即隔离层；`04-threading.md` §1.8 已记录
`channel.cpp`/`sync.cpp`/`parking_condition.cpp` 的 futex 分支已换成 `WaitOnAddress`。

**迁移方案**：保持；建议把 `:522` 的「linux || _WIN32 共用一套代际握手」写成注释级契约
（现状已有注释），因为这是全文件**最容易被误改**的一处（把 Windows 也塞进 `#if __linux__` 会直接丢唤醒）。

### 2.3 S2 futex 头 + 裸 syscall（70, 71, 72, 97, 99, 107, 109：7 点）

**原代码**

```cpp
#include <linux/futex.h>      // :70
#include <sys/syscall.h>      // :71
#include <unistd.h>           // :72

int WaitFutex(std::atomic<std::uint32_t>* word, std::uint32_t expected) {
    return static_cast<int>(::syscall(SYS_futex,
                                      reinterpret_cast<std::uint32_t*>(word),
                                      FUTEX_WAIT_PRIVATE, expected, nullptr,
                                      nullptr, 0));                       // :97-100
}
int WakeFutex(std::atomic<std::uint32_t>* word, int n) {
    return static_cast<int>(::syscall(SYS_futex,
                                      reinterpret_cast<std::uint32_t*>(word),
                                      FUTEX_WAKE_PRIVATE, n, nullptr, nullptr, 0)); // :107-109
}
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:130 SDL_SemWait_atom` /
`:154 SDL_SemWaitTimeout_atom`（`WaitOnAddress` + `InterlockedCompareExchange`，`:142`/`:187` 两处调用，
`:171-173` 注释原文给出「虚假唤醒 → 每次重算超时」铁律）。

**等价性**：`近似等价`（语义论证见 `04-threading.md` §1.1–§1.3，此处只补**本文件特有**的两点）：

1. 本文件的 `WaitFutex` **无超时**（`nullptr`）→ `WaitOnAddress` 传 `INFINITE`，`04 §1.4 #5` 的
   纳秒/毫秒差异**不影响**这条路径；
2. `WakeFutex` 的返回值在本文件**全部被丢弃**（`:540` 是 `(void)WakeFutex(...)`），
   所以「`WaitOnAddress` 无唤醒计数」不构成阻塞——这与 `futex_mutex.hpp`（依赖返回值）**不同**，
   后者才是 `04-threading.md` §1.8 标记「待单独重写」的原因。

**迁移方案**：已落地——`sync.cpp:538-545` 的 Windows 分支用
`platform::FutexWakeOne`（`include/go2cpp/platform/futex.hpp:386`），等待侧在 `:697-762`
用 `platform::FutexWaitWord`（同文件 `:275`）。**剩余动作**：把 `:70-72` 三个头收进
`platform/futex.hpp`（该头已 `#if defined(_WIN32)` 保护），删掉本文件的 Linux 头块。

### 2.4 S3 futex 封装与调用点（64, 532, 540, 544, 689：5 点）

**原代码**

```cpp
#if defined(_WIN32)
#include "go2cpp/platform/futex.hpp"     // :64
#endif
void AdvanceFutexSeqLocked() noexcept {
#if defined(__linux__)
    m_hot.futex_seq.fetch_add(1, std::memory_order_release);
    (void)WakeFutex(&m_hot.futex_seq, 1);        // :540
#elif defined(_WIN32)
    m_hot.futex_seq.fetch_add(1, std::memory_order_release);
    platform::FutexWakeOne(&m_hot.futex_seq);    // :544
#endif
}
...
(void)WaitFutex(&m_hot.futex_seq, expected);     // :689
```

**开源库等价实现**：`platform/futex.hpp`（本项目，2026-11-09 落地，`:275 FutexWaitWord`、
`:386 FutexWakeOne`）——其 Windows 路径即 **SDL2 2.32.4** `SDL_syssem.c:130-202` 的同构实现；
libuv 1.53.0 `src/win/thread.c:391 uv_mutex_lock`（`SRWLOCK`，**不适用**，见 `04 §1.4`）。

**等价性**：
- `:532`（`AdvanceFutexSeqLocked` 调用）→ `近似等价`：Linux 侧是「代际 +1 + `FUTEX_WAKE(1)`」，
  Windows 侧「代际 +1 + `WakeByAddressSingle`」，**逐句同构**；差异只有返回值（无）。
- `:540` → `近似等价`：同上。
- `:544` → `等价`：`FutexWakeOne` 内部就是 `WakeByAddressSingle`，且该函数**无返回值**，
  与调用方「丢弃返回值」一致。
- `:689` → `近似等价`：Windows 分支在 `:753` 直接调
  `platform::FutexWaitWord(&m_hot.futex_seq, expected, std::nullopt)`，**且丢弃返回的枚举**
  （本函数是无限等待，醒来后靠 `result()` + `futex_seq` 重判，不需要区分 `kWoken`/`kTimedOut`）。
  因此 `sync.cpp` **不需要** `channel.cpp` 那样的「枚举 → errno」适配层——这是两文件的关键差异，
  也解释了为什么 `sync.cpp` 的改动面比 `channel.cpp` 小。
- `:64` → `不需迁移`（已是条件化后的 Windows 头）。

**迁移方案**：**已全部落地**（`04-threading.md` §1.8 表第 2 行，验收 21/21）。
剩余风险：`m_wake_mutex` 的类型是 `core::FutexMutex`（`:865`），其 Windows 实现仍是
`std::mutex` 回退（`include/go2cpp/concurrency/core/futex_mutex.hpp:60` 起），
而 `FutexMutex` 的唤醒链依赖 `FUTEX_WAKE` 返回值——**这是本文件唯一未闭环的依赖**，
处置见 `04-threading.md` §1.8 最后一行（需单独重写，不在 `sync.cpp` 改）。

### 2.5 S4 其它（57, 118, 584：3 点）

#### 2.5.1 `src/concurrency/sync.cpp:57`（`<immintrin.h>` / PAUSE）

**原代码**

```cpp
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif
...
void RelaxCpu() noexcept { _mm_pause(); }     // 热自旋用
```

**开源库等价实现**：**libuv 1.53.0** `src/uv-common.c:905 uv__cpu_relax`
（`#if defined(_WIN32) YieldProcessor(); #elif x86 __asm__("rep; nop") ...`，注释原文 "a.k.a. PAUSE"）。

**等价性**：`近似等价`——`YieldProcessor()` 就是 `PAUSE` 指令的 MSVC intrinsic，
**指令级等价**；差异只在头文件（`<intrin.h>` vs `<immintrin.h>`）与 ARM 平台
（libuv 用 `isb`，本项目 `channel.cpp:165-166` 已用 `yield`，两处实现需统一）。

**迁移方案**：抽 `platform/cpu_relax.hpp`：
`#if _MSC_VER → #include <intrin.h>` + `_mm_pause()`；GCC/Clang 保留现状；
ARM64 保留 `asm volatile("yield")`。`sync.cpp` 与 `channel.cpp` 共用，删掉两份 `#if`。

#### 2.5.2 `src/concurrency/sync.cpp:118`（`__attribute__((noinline))`）

**原代码**

```cpp
#if defined(__GNUC__) || defined(__clang__)
#define GO2CPP_SYNC_COLD __attribute__((noinline))
#else
#define GO2CPP_SYNC_COLD
#endif
```

**开源库等价实现**：**CPython 3.8.2** `Include/pyport.h:546-558`
（`_Py_NO_INLINE`：MSVC 走 `__declspec(noinline)`，GCC 走 `__attribute__((noinline))`，其余为空）。

**等价性**：`等价`——同一个意图（禁止内联冷路径），MSVC 有 1:1 属性。

**迁移方案**：改成 `platform/compiler.hpp` 的 `GO2CPP_NOINLINE`：
`#if defined(_MSC_VER) → __declspec(noinline)`；否则 `__attribute__((noinline))`。
注意 `#else` 分支（未知编译器）保持空定义，语义与现状一致。

#### 2.5.3 `src/concurrency/sync.cpp:584`（`notify_one`，macOS/其它平台回退）

**原代码**

```cpp
{
    std::lock_guard<std::mutex> native_lock(m_native_mutex);
    m_native_condition.notify_one();
}
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syscond_cv.c:107 SDL_CondSignal_cv`
（`WakeConditionVariable(&cond->cond)`）；**libuv 1.53.0** `src/win/thread.c:518 uv_cond_signal`。

**等价性**：`近似等价`——`std::condition_variable::notify_one` 在 Windows 上就是
`CONDITION_VARIABLE` + `WakeConditionVariable`，但**必须**像本处一样持外部锁调用
（`:576-581` 注释已写明「notify 与谓词检查必须同一把锁串行化」，否则丢唤醒）；
`pthread_cond_signal` 允许锁外调用，Windows 的这个差异是**行为约束**而不是性能差异。

**迁移方案**：该分支在 Windows **不参与编译**（`:868` 的 `#if !linux && !win` 把成员也省了），
所以**不需要**迁移；保留它作为「既无 futex 也无 `WaitOnAddress`」的第三档兜底，
并在注释里补一句「Windows 有 `WaitOnAddress`，永远走不到这里」。

---

## 3. `src/concurrency/parking_condition.cpp`（26 点）

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **P1** 平台分支指令 | 61, 67, 407, 415, 425, 481, 606, 883, 889, 927, 1097 | 11 | 平台分支 | 不需迁移 ×11 |
| **P2** futex 头 | 72, 73, 74, 75 | 4 | futex/syscall | 近似等价 ×4 |
| **P3** 单字 futex 等待/唤醒 | 109, 116 | 2 | futex/syscall | 近似等价 ×2 |
| **P4** `futex_waitv` 探测与双字等待 | 136, 191 | 2 | futex/syscall | 不可能等价 ×2 |
| **P5** 广播唤醒（INT_MAX） | 1126 | 1 | futex/syscall | 近似等价 ×1 |
| **P6** 其它 | 79, 93, 160, 176, 193, 926 | 6 | 特性宏/时间/锁类型 | 近似 ×5、不可能 ×1 |
| **合计** | — | **26** | — | 0 / 12 / 3 / 11 |

### 3.2 P1 平台分支指令（11 点）

| 行 | 内容 | 作用 |
|---|---|---|
| 61 | `#if defined(_WIN32)` | `platform/futex.hpp` 门 |
| 67 | `#if defined(__linux__)` | futex 头 + 4 个函数块 |
| 407 | `#if defined(__linux__)`（`WaitNode::Wake`） | native 定向唤醒 |
| 415 | `#elif defined(_WIN32)` | 同构 `FutexWakeOne` |
| 425 | `#else` | macOS `notify_one` 回退 |
| 481 | `#if defined(__linux__)`（`WaitNative`） | 双字等待主循环 |
| 606 | `#elif defined(_WIN32)` | 单字 `WaitOnAddress` 循环 |
| 883 | `#if defined(__linux__)`（`WakeNativeLocked`） | 推进代际 + 单播 |
| 889 | `#elif defined(_WIN32)` | 同上 |
| 927 | `#if !defined(__linux__) && !defined(_WIN32)` | 第三档成员（`condition_variable_any`） |
| 1097 | `#if defined(__linux__)`（`NotifyAll`） | 只在有 `waitv` 时走广播 |

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syscond_cv.c`（同一文件内 `_cv` / `_kern` 双实现）；
**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`。

**等价性**：`不需迁移`（条件编译指令本身）。

**迁移方案**：保持。`:1097` 是**功能开关**而不是纯平台判断（Linux 上也可能因内核 <5.16 退化为 0），
建议注释明确「这是能力探测，不是平台判断」，避免被后续维护者误删。

### 3.3 P2 futex 头（72, 73, 74, 75：4 点）

**原代码**

```cpp
#include <linux/futex.h>          // :72
#include <linux/time_types.h>     // :73  __kernel_timespec（futex_waitv 用）
#include <sys/syscall.h>          // :74
#include <unistd.h>               // :75
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:30-80`
（Windows 侧只 `#include <windows.h>` 并 `GetProcAddress` 取 `WaitOnAddress`，无对应头；
`:74 #define pWaitOnAddress WaitOnAddress`、`:77 typedef pfnWaitOnAddress`）。

**等价性**：`近似等价`——Linux 侧 4 个头在 Windows 全部消失，由 `platform/futex.hpp` 的
`<synchapi.h>` + 动态解析替代（原因见该头注释：MinGW 静态链接可编译、运行时报
`STATUS_ENTRYPOINT_NOT_FOUND`）。`<linux/time_types.h>` 额外提供 `__kernel_timespec`（见 P6-160），
Windows 无对应类型。

**迁移方案**：4 个头全部收进 `platform/futex.hpp` 的 POSIX 分支；`parking_condition.cpp` 顶部只留
`#include "go2cpp/platform/futex.hpp"`。

### 3.4 P3 单字 futex 等待/唤醒（109, 116：2 点）

**原代码**

```cpp
int FutexWait(std::atomic<std::uint32_t> *word, std::uint32_t expected,
              const std::optional<std::chrono::steady_clock::time_point> &deadline) {
    timespec rel{};
    ...
    return static_cast<int>(::syscall(SYS_futex,
                                      reinterpret_cast<std::uint32_t *>(word),
                                      FUTEX_WAIT_PRIVATE, expected, ts, nullptr, 0));   // :109-111
}
int FutexWake(std::atomic<std::uint32_t> *word, int n) {
    return static_cast<int>(::syscall(SYS_futex,
                                      reinterpret_cast<std::uint32_t *>(word),
                                      FUTEX_WAKE_PRIVATE, n, nullptr, nullptr, 0));      // :116-118
}
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:154 SDL_SemWaitTimeout_atom`
（`:187 pWaitOnAddress(&sem->count, &count, sizeof(count), timeout_eff)`，
`timeout_eff` 每次重算——`:170-173` 注释即三条铁律）。

**等价性**：`近似等价`——① 超时从「相对 `timespec`（纳秒）」变「相对 `DWORD`（毫秒）」，
必须**向上取整**（1ns→0ms 会变成不等待，见 `04 §1.5` 第 4 条）；② 返回码三段
（`0` / `EAGAIN` / `ETIMEDOUT`）在 Windows 侧要由 `FutexWaitWord` 的枚举表达；
③ `FUTEX_WAKE(n)` 的返回值本文件只用于**判断有无等待者**（`:885` 是 `if (waiters != 0)` 守卫，
不是靠返回值），所以 Windows 侧不需要伪造计数。

**迁移方案**：已落地（Windows 分支 `:606-702`，其中 `platform::FutexWaitWord` 在 `:668`；
`:889-896` 用 `FutexWakeOne`）。`:109/:116` 两个 Linux 函数保留（Windows 不编译），无需改动。

### 3.5 P4 `futex_waitv`（136, 191：2 点）

**原代码**

```cpp
// :136 能力探测（val 不匹配 → EAGAIN 表示内核支持且接受 private flag）
entry.val = 1;
entry.uaddr = reinterpret_cast<std::uint64_t>(&word);
entry.flags = FUTEX_32 | FUTEX_PRIVATE_FLAG;
const long rc = ::syscall(SYS_futex_waitv, &entry, 1U, 0U, nullptr, 0);
return rc == -1 && errno == EAGAIN;
// :191 一次等两个地址（节点字 + 广播字）
return static_cast<int>(::syscall(SYS_futex_waitv, entries, 2U, 0U,
                                  const_cast<__kernel_timespec *>(ts), CLOCK_MONOTONIC));
```

**开源库等价实现**：**无同构 API**。最接近的是 **CPython 3.8.2** `Modules/_winapi.c:1738
WaitForMultipleObjects`（一次等多个**内核对象**，最多 `MAXIMUM_WAIT_OBJECTS`=64），
但它是「句柄数组」不是「内存地址 + 期望值」。

**等价性**：`不可能等价`（能力缺失）：
1. `futex_waitv` 的核心是**在同一原子步里比较 N 个用户态字并睡在「任意一个变化」上**；
   `WaitForMultipleObjects` 需要先把每个字变成内核对象（`CreateEvent`），而「字变化 → 事件置位」
   这一步仍需用户态代码，**中间窗口无法原子**（唤醒丢失），正是 `04 §1.4 #2` 说的「缺值守卫」；
2. 64 个对象上限 vs `FUTEX_WAITV_MAX`（128）；
3. 超时是相对毫秒 vs 「绝对时刻 + clockid」（`:193`）。

**补偿**：本项目已有**编译期降级**（`:195-198` `GO2CPP_PC_HAS_WAITV=0` 时 `FutexWaitvEnabled()` 返回 false，
等待侧退回单字 `FutexWait`，`NotifyAll` 退回逐节点 `Wake` + 广播）。Windows 走的就是降级路径，
代价是 `notify_all` 从 O(1) 变 O(N)（每个 native 等待者一次 `WakeByAddressSingle`）。

**迁移方案**：**不移植 `waitv`**；Windows 固定 `GO2CPP_PC_HAS_WAITV=0`。
需要做的只有两件事：
1. 在 Windows 侧把 `m_broadcast.waiters` 计数（`:1124`）保留——它是「广播时是否要
   `FutexWakeAll`」的唯一依据，没有 `waitv` 时该值仍正确；
2. 若将来 `notify_all` 的 O(N) 成为瓶颈，正确方向是「共享广播字 + 所有 native 等待者都等它」
   （`WaitOnAddress` 单字即可，但会惊群，每个节点醒来重判 `result`），而不是模拟 `waitv`。

### 3.6 P5 广播唤醒（1126：1 点）

**原代码**

```cpp
if (broadcast)
{
#if defined(__linux__)
    m_broadcast.seq.fetch_add(1, std::memory_order_release);
    if (m_broadcast.waiters.load(std::memory_order_acquire) != 0)
    {
        (void)FutexWake(&m_broadcast.seq, INT_MAX);    // :1126
    }
#endif
}
```

**开源库等价实现**：`include/go2cpp/platform/futex.hpp:402 FutexWakeAll`（内部 `WakeByAddressAll`），
同构于 **SDL2 2.32.4** `src/thread/windows/SDL_syscond_cv.c:119 SDL_CondBroadcast_cv`
（`WakeAllConditionVariable`）的「一次唤醒全部」语义。

**等价性**：`近似等价`——① `FUTEX_WAKE(INT_MAX)` 返回实际唤醒数，`WakeByAddressAll` 是 `VOID`，
所以**必须**像本处一样先用 `waiters` 计数守卫（`:1124`），否则「无等待者时也调用」在 Linux 上是
一次廉价系统调用、在 Windows 上是一次无意义的内核调用；② `WakeByAddressAll` 的唤醒顺序不保证，
`FUTEX_WAKE` 也不保证（两者都可能导致某个等待者重试），调用方 `:1114-1118` 已按 `result()` 重判。

**迁移方案**：Windows 分支加一行 `platform::FutexWakeAll(&m_broadcast.seq);`（与 `:889-896` 同位置），
守卫条件不变。**验收**：`notify_all` 后所有 native 等待者必须在 50ms 内返回（现有压力测试
`tests/concurrency/test_parking_condition_stress.cpp` 覆盖）。

### 3.7 P6 其它（79, 93, 160, 176, 193, 926：6 点）

#### 3.7.1 `src/concurrency/parking_condition.cpp:79`（`SYS_futex_waitv` 能力宏）

**原代码**

```cpp
#if defined(SYS_futex_waitv) && defined(FUTEX_32)
#define GO2CPP_PC_HAS_WAITV 1
#else
#define GO2CPP_PC_HAS_WAITV 0
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/internal.h:34-43`（`UV_THREAD_LOCAL` 的
「能力宏 + 平台宏」写法）；**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:30-80`
（按 `SDL_ATOMIC`/`SDL_HINT` 决定走 atom 还是 kern 实现）。

**等价性**：`不可能等价`——这是**编译期内核能力探测**（头文件是否声明 + 内核是否支持），
Windows 没有对应机制，只能恒为 0。

**迁移方案**：Windows 固定 0（现状已如此，因为 `<linux/futex.h>` 不包含）。
建议改成 `platform` 层的 `GO2CPP_HAS_FUTEX_WAITV`，由平台头统一给出，
避免业务文件出现「假的能力宏」。

#### 3.7.2 `src/concurrency/parking_condition.cpp:93`（相对 `timespec` 构造）

**原代码**

```cpp
timespec rel{};
const timespec *ts = nullptr;
if (deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (*deadline <= now) { errno = ETIMEDOUT; return -1; }
    const auto diff = std::chrono::duration_cast<std::chrono::nanoseconds>(*deadline - now);
    rel.tv_sec  = static_cast<time_t>(diff.count() / 1000000000LL);
    rel.tv_nsec = static_cast<long>(diff.count() % 1000000000LL);
    ts = &rel;
}
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:154-200 SDL_SemWaitTimeout_atom`
（`timeout_eff` 每次重算后传 `WaitOnAddress` 的 `DWORD`）。

**等价性**：`近似等价`——① 纳秒 → 毫秒**向上取整**；② **每次循环重算**（`deadline - now`），
不能只算一次（`04 §1.3` 铁律 2）；③ 已过期直接 `ETIMEDOUT`（避免 `0ms` 变成不等待）。

**迁移方案**：Windows 分支已用 `platform::FutexWaitWord` 内部换算（`platform/futex.hpp` 有
毫秒向上取整逻辑）；这段 `timespec` 代码只在 Linux 编译，无需改。

#### 3.7.3 `src/concurrency/parking_condition.cpp:160`（`__kernel_timespec`）

**原代码**

```cpp
__kernel_timespec absolute{};
const __kernel_timespec *ts = nullptr;
if (deadline) {
    ...
    absolute.tv_sec = seconds;
    absolute.tv_nsec = nanos;
    ts = &absolute;
}
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:458 uv_hrtime`（`QueryPerformanceCounter` 取单调纳秒，
但**不提供**「绝对时刻 + clockid」类型）；**CPython 3.8.2** `Python/pytime.c`（`_PyTime_t` 内部统一纳秒，
跨平台无 `__kernel_timespec`）。

**等价性**：`近似等价`——`__kernel_timespec` 只是 `{__s64 tv_sec; __s64 tv_nsec;}` 的 UAPI 类型，
可以自己定义同名结构；**真正无法对齐**的是「绝对时刻 + `CLOCK_MONOTONIC`」这个参数组合
（`WaitOnAddress` 只有相对毫秒）。

**迁移方案**：Windows 不引入该类型；`FutexWaitvTwo` 整段不编译（P4 已判不可能）。
若将来要做「多字等待」的 Windows 版，统一用「相对 `steady_clock` deadline → 每轮换算剩余毫秒」，
不要引入「绝对时刻 + clockid」。

#### 3.7.4 `src/concurrency/parking_condition.cpp:176`（`clock_gettime(CLOCK_MONOTONIC)`）

**原代码**

```cpp
timespec mono{};
(void)::clock_gettime(CLOCK_MONOTONIC, &mono);
long long seconds = static_cast<long long>(mono.tv_sec) +
                    remaining.count() / 1000000000LL;
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:458 uv_hrtime`（`QueryPerformanceCounter`）；
**CPython 3.8.2** `Python/pytime.c:_PyTime_GetMonotonicClock`（同一 `QueryPerformanceCounter`）。

**等价性**：`近似等价`——`CLOCK_MONOTONIC` 与 QPC 都是单调时钟，但**起点不同**
（QPC 从系统启动算，单位是「计数」需要 `QueryPerformanceFrequency` 换算）；
`uv_hrtime` 已统一成纳秒，可直接用。**不能用 `GetTickCount64`**（精度 10–16ms，且受
`timeBeginPeriod` 影响），这一点在 `04 §1.4 #5` 有说明。

**迁移方案**：用 `uv_hrtime()`（或自写 QPC 封装）替换 `clock_gettime(CLOCK_MONOTONIC)`；
仅在 `FutexWaitvTwo` 内使用，随 P4 一起不编译。

#### 3.7.5 `src/concurrency/parking_condition.cpp:193`（`CLOCK_MONOTONIC` 参数）

**原代码**

```cpp
return static_cast<int>(::syscall(SYS_futex_waitv, entries, 2U, 0U,
                                  const_cast<__kernel_timespec *>(ts),
                                  CLOCK_MONOTONIC));
```

**开源库等价实现**：**无**（`WaitOnAddress` 无 clockid 参数）；参考 **CPython 3.8.2**
`Python/pytime.c` 的做法：内部统一一种时钟（perf counter），对外 API 不暴露 clockid。

**等价性**：`不可能等价`（参数不存在）——但**可消除**：把「绝对时刻 + clockid」在调用层
换算成「相对毫秒」，clockid 参数自然消失。

**迁移方案**：同 P4/P6-160，Windows 不走这条路径；API 设计上不要暴露 clockid。

#### 3.7.6 `src/concurrency/parking_condition.cpp:926`（`FutexMutex m_wake_mutex`）

**原代码**

```cpp
FutexMutex m_wake_mutex;
#if !defined(__linux__) && !defined(_WIN32)
std::condition_variable_any m_native_cv;
#endif
```

**开源库等价实现**：本项目 `include/go2cpp/concurrency/core/futex_mutex.hpp`；
Windows 侧应有实现参考 **SDL2 2.32.4** `src/thread/windows/SDL_sysmutex.c:78 SDL_LockMutex_srw`
（`AcquireSRWLockExclusive`）——但 `FutexMutex` **不能**简单换 `SRWLOCK`（见等价性）。

**等价性**：`近似等价`（**当前未闭环**）。`FutexMutex` 的唤醒链依赖 `FUTEX_WAKE` 的**返回值**
（`futex_mutex.hpp:37-54` 注释：`FUTEX_WAKE` 返回 0 才说明队列真空、才能 `CAS(2→0)` 清等待者位），
而 `WakeByAddressSingle` 无返回值、`SRWLOCK` 无「等待者计数」——直接替换会**丢唤醒或死锁**。
现状：Windows 下 `FutexMutex` 退化为 `std::mutex`（`04-threading.md` §1.8 已标「待单独重写」）。

**迁移方案**：这是本模块**唯一需要新写代码**的同步原语。配方（与 `04 §2.2.3` 同源）：
1. 用 `std::atomic<std::uint32_t> state` 保存「锁 + 等待者位」，`InterlockedCompareExchange` 抢锁；
2. 等待者入队前 `InterlockedIncrement(&waiters)`，唤醒方 `WakeByAddressSingle` 后**读 `waiters`**
   判断是否还有人（替代 `FUTEX_WAKE` 的返回值）；
3. 解锁方在「清锁 + 递减 waiters」后用 `WakeByAddressSingle` 接力，保证唤醒链不断；
4. **验收**：`tests/concurrency/test_futex_mutex.cpp`（18 点）在 Windows 上必须全过，
   并且要有「单线程双 Fiber 争同一把 `FutexMutex`」的死锁门禁用例（`04 §1.7`）。

---

## 4. `src/concurrency/channel.cpp`（16 点）

### 4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **C1** 平台分支指令 | 53, 58, 172, 197, 304, 307 | 6 | 平台分支 | 不需迁移 ×6 |
| **C2** futex 头 | 55, 56, 57 | 3 | futex/syscall | 近似等价 ×3 |
| **C3** 等待（`FUTEX_WAIT_PRIVATE`） | 193, 194 | 2 | futex/syscall | 近似等价 ×2 |
| **C4** 唤醒（`FUTEX_WAKE_PRIVATE, 1`） | 305, 306 | 2 | futex/syscall | 近似等价 ×2 |
| **C5** 其它 | 54, 163, 178 | 3 | 标准头/CPU 松弛/时间 | 不需 ×1、等价 ×1、近似 ×1 |
| **合计** | — | **16** | — | 1 / 8 / 0 / 7 |

### 4.2 C1 平台分支指令（6 点）

| 行 | 内容 | 作用 |
|---|---|---|
| 53 | `#if defined(__linux__)` | `<ctime>/<linux/futex.h>/<sys/syscall.h>/<unistd.h>` |
| 58 | `#elif defined(_WIN32)` | `platform/futex.hpp` + 大段「为什么不用 std::mutex」注释 |
| 172 | `#if defined(__linux__)` | `FutexWaitRelative` Linux 实现 |
| 197 | `#elif defined(_WIN32)` | `WaitOnAddress` 版（返回码映射成 errno） |
| 304 | `#if defined(__linux__)`（`ChannelFutexWake`） | 单播唤醒 |
| 307 | `#elif defined(_WIN32)` | `platform::FutexWakeOne` |

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c`（同文件双实现）；
**libuv 1.53.0** `src/unix/thread.c` ↔ `src/win/thread.c`。

**等价性**：`不需迁移`。

**迁移方案**：保持。`:197-249` 的 Windows 版是**全模块写得最完整的一段**（把 `WaitOnAddress`
的 FALSE 二义性、EINTR 不存在、EAGAIN 同义都写进了注释），建议把它作为其它文件的模板。

### 4.3 C2 futex 头（55, 56, 57：3 点）

**原代码**

```cpp
#include <linux/futex.h>      // :55
#include <sys/syscall.h>      // :56
#include <unistd.h>           // :57
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:30-80`（Windows 侧无对应头，
改用 `GetProcAddress` 动态取 `WaitOnAddress`）。

**等价性**：`近似等价`——三个头在 Windows 消失，功能由 `platform/futex.hpp` 承担。

**迁移方案**：同 §3.3，收进 `platform/futex.hpp`。

### 4.4 C3 等待（193, 194：2 点）

**原代码**

```cpp
timespec rel{};
const timespec* timeout = nullptr;
if (deadline.has_value()) { ... }        // 相对超时换算（:178-191）
return static_cast<int>(
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(word),
              FUTEX_WAIT_PRIVATE, expected, timeout, nullptr, 0));   // :192-194
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:154 SDL_SemWaitTimeout_atom`；
**本项目已落地**：`platform/futex.hpp:275 FutexWaitWord`（`channel.cpp:230` 调用）。

**等价性**：`近似等价`——① 返回值被映射回 `errno`（`0`/`EAGAIN`/`ETIMEDOUT`/`EINVAL`/`ENOSYS`），
调用方 `ChannelWaitNative`（`:322-360`）按 `errno` 重检，**这个 errno 适配层必须保留**，
否则上层要把所有平台分支重写；② 相对超时纳秒 → 毫秒向上取整；③ `EINTR` 分支在 Windows 永不命中
（注释 `:209-210` 已写明），保留无害。

**迁移方案**：**已落地**（`:227-249` 把 `platform::FutexWaitOutcome` 映射成 errno）。
唯一遗留：`:193` 的 `FUTEX_WAIT_PRIVATE` 与 `platform/futex.hpp` 的 `kWoken` 语义一致性
由 21/21 测试覆盖（`04 §1.8`）。

### 4.5 C4 唤醒（305, 306：2 点）

**原代码**

```cpp
void ChannelFutexWake(std::atomic<std::uint32_t>* word) noexcept {
#if defined(__linux__)
    (void)::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(word),
                    FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);     // :305-306
#elif defined(_WIN32)
    platform::FutexWakeOne(word);                                    // :314
```

**开源库等价实现**：`platform/futex.hpp:386 FutexWakeOne`（`WakeByAddressSingle`）；
**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:142` 用 `InterlockedIncrement` + `WakeByAddressSingle`。

**等价性**：`近似等价`——① `FUTEX_WAKE` 返回值被丢弃（`:312-313` 注释明确「全仓无调用点依赖」），
所以不需要伪造；② `WakeByAddressSingle` 只唤醒**一个**等待者，与 `n=1` 同义；③ 每个 `WaitNode`
有自己的 `seq` 字（`:308-310`），因此不会惊动无关节点——这是**能在 Windows 上保持性能**的关键。

**迁移方案**：**已落地**（`:314`）。

### 4.6 C5 其它（54, 163, 178：3 点）

#### 4.6.1 `src/concurrency/channel.cpp:54`（`<ctime>`）

**原代码**

```cpp
#if defined(__linux__)
#include <ctime>
#include <linux/futex.h>
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c` 顶部（Windows 侧用 `<windows.h>` 的
`DWORD`/`GetTickCount64`，不包含 `<ctime>` 取 `timespec`）。

**等价性**：`不需迁移`——`<ctime>` 是**标准 C++ 头**，Windows 也有；它只是被放在 Linux 分支里
（因为只有 `FutexWaitRelative` 的 `timespec` 用得到）。**不需要**做任何替换。

**迁移方案**：无（若要洁癖，可把它移出 `#if`，但收益为零）。

#### 4.6.2 `src/concurrency/channel.cpp:163`（`CpuRelax` PAUSE/Yield）

**原代码**

```cpp
inline void CpuRelax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield" ::: "memory");
#else
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}
```

**开源库等价实现**：**libuv 1.53.0** `src/uv-common.c:905 uv__cpu_relax`
（`_WIN32 → YieldProcessor()`；x86 → `rep; nop`；ARM → `isb`）。

**等价性**：`等价`——`YieldProcessor()` 就是 PAUSE 的 MSVC intrinsic，指令级一致；
差异只在 MSVC 不认识 `__builtin_ia32_pause`，要换 `_mm_pause()`（`<intrin.h>`）。

**迁移方案**：抽 `platform/cpu_relax.hpp`（与 §2.5.1 共用一份），三档实现：
MSVC `_mm_pause()` / GCC-Clang `__builtin_ia32_pause()` / ARM64 `yield`；
`channel.cpp` 与 `sync.cpp` 各删一份重复。

#### 4.6.3 `src/concurrency/channel.cpp:178`（相对超时 `timespec` 构造）

**原代码**

```cpp
timespec rel{};
const timespec* timeout = nullptr;
if (deadline.has_value()) {
    const auto now = std::chrono::steady_clock::now();
    if (*deadline <= now) { errno = ETIMEDOUT; return -1; }
    const auto diff = std::chrono::duration_cast<std::chrono::nanoseconds>(*deadline - now);
    rel.tv_sec  = static_cast<time_t>(diff.count() / 1000000000LL);
    rel.tv_nsec = static_cast<long>(diff.count() % 1000000000LL);
    timeout = &rel;
}
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:154-200`
（`timeout_eff` 重算 + `WaitOnAddress` 毫秒）；本项目 `platform/futex.hpp` 的
`FutexWaitWord` 内部同样把 `deadline` 换算成剩余毫秒。

**等价性**：`近似等价`——纳秒精度 → 毫秒（向上取整）；已过期提前返回 `ETIMEDOUT`（避免 0ms 不等待）；
每轮重算（虚假唤醒消耗预算）。三点都是 `04 §1.3` 铁律的直接落地。

**迁移方案**：Linux 分支保留；Windows 分支已由 `FutexWaitWord` 接管（`:230`），
不需要在 `channel.cpp` 再写一遍换算。

---

## 5. `src/concurrency/scheduler.cpp`（12 点）

### 5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **SC1** 平台分支指令 | 60, 114, 5677 | 3 | 平台分支 | 不需迁移 ×3 |
| **SC2** Linux 头 | 61, 62, 63 | 3 | POSIX 头 | 近似 ×1、不需 ×2 |
| **SC3** 亲和 | 5684 | 1 | 线程 | 近似等价 ×1 |
| **SC4** epoll / eventfd 交互（注释级） | 2133, 2144, 3035, 5400, 6506 | 5 | epoll/io_uring | 近似等价 ×5 |
| **合计** | — | **12** | — | 0 / 7 / 0 / 5 |

> **说明**：本文件的 5 个 epoll 点是**注释级代码点**（`INVENTORY` 按词命中，实际实现位于
> `src/network/io_backend*`，不在本模块）。这里仍按四件给分析——因为它们是**注入式契约**：
> **`Scheduler` 只持有 `IoIdlePoller{ poll, wake }` 两个 `std::function`（`scheduler.cpp:2136-2139`），
> 由 `IOManager`（`io.cpp:2517`）注入实现 → 换 epoll/IOCP 后端时 `scheduler` 零改动**。
> （2026-11-09 用户质疑后核实并修正：此前误表述为「跨模块，需随 scheduler 一起改」。）
> 以下分析的是**被注入的那一侧**（`IOManager` 的 `poll`/`wake` 语义），不是 scheduler 自身的平台依赖：
> worker 睡在 `epoll_wait` 上、唤醒必须写 `eventfd`，这两件事在 Windows 上必须换成 IOCP 语义，
> 否则调度器会把 worker 睡死。
>
> **口径（层次）**：这 5 点按 **`IOManager` 接口层**（scheduler 只看到 `poll`/`wake` 两个 `std::function`）
> 判**近似**；**`epoll` 语义本身**（就绪模型/兴趣集/ET/ONESHOT）在 Windows **不可能等价**
> （`network.md` §4.1）。层次不同，两者不矛盾。

### 5.2 SC1 平台分支指令（60, 114, 5677：3 点）

**原代码**

```cpp
#if defined(__linux__)          // :60
#include <execinfo.h>
#include <pthread.h>
#include <sched.h>
#endif
#if defined(__linux__)          // :114
[[maybe_unused]] void DumpParkCallStack() noexcept { ... }
#else
void DumpParkCallStack() noexcept {}
#endif
#if defined(__linux__)          // :5677
    if (m_impl->config.pin_workers_to_cpu && ...) { /* 绑核 */ }
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:178 uv_thread_setaffinity`；
**boost 1.83** `libs/fiber/src/numa/windows/pin_thread.cpp:47`（`SetThreadGroupAffinity` 的 >64 核写法）。

**等价性**：`不需迁移`（指令本身）。

**迁移方案**：保持；`:114` 的 `#else` 空实现是**正确做法**（诊断能力缺失不应阻塞编译）。

### 5.3 SC2 Linux 头（61, 62, 63：3 点）

**原代码**

```cpp
#include <execinfo.h>   // :61
#include <pthread.h>    // :62
#include <sched.h>      // :63
```

**开源库等价实现**：
- `<execinfo.h>` → **SDL2 2.32.4** `src/test/SDL_test_memory.c:181`（`CaptureStackBackTrace`，
  在该文件 `SDL_TrackAllocation` 内）；
- `<pthread.h>` → **libuv 1.53.0** `src/win/thread.c` 整体（`uv_thread_self`:254 / `uv_mutex_lock`:391）；
- `<sched.h>` → **libuv 1.53.0** `src/win/thread.c:178 uv_thread_setaffinity`（`SetThreadAffinityMask`）。

**等价性**：
- `<execinfo.h>`：`近似等价`——`backtrace()` → `CaptureStackBackTrace(1, n, frames, NULL)`；
  但 `backtrace_symbols_fd()`（`:121`）**无对应**（Windows 要 `dbghelp.dll` 的 `SymFromAddr`），
  现状 Windows 分支直接不打印，**可接受**（诊断降级）。
- `<pthread.h>`：`不需迁移`——Windows 不需要该头；用到的 `pthread_self()` 只出现在 `:5684`
  的 `pthread_setaffinity_np` 参数里，Windows 换 `GetCurrentThread()`。
- `<sched.h>`：`不需迁移`——`cpu_set_t`/`CPU_SET`/`CPU_SETSIZE` 只在 `:5679-5682` 用，
  Windows 用 `DWORD_PTR` 位掩码。

**迁移方案**：`platform/thread.hpp` 提供 `NativeThreadHandle()`、`SetThreadAffinity(bit)`、
`CaptureStack(n, frames)` 三个函数；`scheduler.cpp` 删掉这 3 个头与 3 处平台调用。

### 5.4 SC3 亲和（5684：1 点）

**原代码**

```cpp
if (m_impl->config.pin_workers_to_cpu &&
    machine->processor < static_cast<PId>(CPU_SETSIZE)) {
    cpu_set_t cpu_set;
    CPU_ZERO(&cpu_set);
    CPU_SET(static_cast<int>(machine->processor), &cpu_set);
    (void)::pthread_setaffinity_np(pthread_self(), sizeof(cpu_set), &cpu_set);
}
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:178 uv_thread_setaffinity`
（`:209 oldthreadmask = SetThreadAffinityMask(*tid, threadmask);`，先 `GetProcessAffinityMask`
取进程可用掩码再求交）；**boost 1.83** `libs/fiber/src/numa/windows/pin_thread.cpp:47`
（`SetThreadGroupAffinity`，>64 逻辑核必须用 processor group）。

**等价性**：`近似等价`，四点：
1. **64 核上限**：`SetThreadAffinityMask` 的掩码是 `DWORD_PTR`（64 位），逻辑核 >64 必须用
   `SetThreadGroupAffinity` + `GROUP_AFFINITY`（boost 已示范）；本项目 `PId` 是 `std::size_t`，
   在 128 核机器上 `1 << processor` 会溢出——**必须在 Windows 分支加 `processor < 64` 判断**。
2. **容器/cpuset**：Linux 的 `pthread_setaffinity_np` 在 cpuset 限制下会 `EINVAL`（本项目 `(void)` 忽略）；
   Windows 的 `SetThreadAffinityMask` 传了进程掩码之外的位会失败——libuv 先求交再设，**更稳**。
3. **进程掩码**：`SetThreadAffinityMask` 的掩码必须是**进程允许掩码的子集**，否则返回 0 且
   `GetLastError()==ERROR_INVALID_PARAMETER`。
4. **成功语义**：Linux 返回 0/-1，Windows 返回**旧掩码**（0 = 失败），不能只判 `!= 0`。

**迁移方案**：新增 `platform/thread_affinity.hpp`：
```cpp
// 返回 false 表示「不支持/被拒绝」，调用方按优化提示忽略（与现状 (void) 一致）
bool PinCurrentThreadToCpu(std::size_t cpu_index) noexcept;
```
Windows 实现：`GetProcessAffinityMask` → 若 `cpu_index >= 64` 或该位不在进程掩码内 → 返回 false；
否则 `SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1 << cpu_index)` 并检查返回旧掩码非 0。
**文档要求**：`04-threading.md` §3 已把绑核标为「可选」，Windows 不绑也是合规的——但**必须显式记录**
（现状只有 Linux 分支，等于 Windows 静默不绑，需要在 `SchedulerConfig` 注释里写明）。

### 5.5 SC4 epoll / eventfd 交互（2133, 2144, 3035, 5400, 6506：5 点）

**原代码**（5 处均为契约性注释，逐处列出）

```cpp
// :2133  "poll 在 worker 线程里直接做 epoll_wait；wake 写 eventfd 把正睡在 epoll_wait 上的 worker 踢醒"
// :2144  "当有 worker 正睡在 IO 后端的 epoll_wait 上时，还必须写一次 eventfd，否则它会一直等到自己的超时"
// :3035  "当前正停在 IO 后端 epoll_wait 里的 worker 数。只有它非零时 notify 才需要写 eventfd"
// :5400  "以及睡在 IO 后端 epoll_wait 上的 worker（后者要写 eventfd）。只 notify 条件变量会漏掉后者"
// :6506  "计数并写 eventfd，不会落进「刚检查完队列、还没进 epoll_wait」"
```

**开源库等价实现**：
- `epoll_wait` → **libevent 2.1.8** `epoll.c:414 epoll_dispatch`（`:462 epoll_wait`）
  ↔ `event_iocp.c:66 loop`（`:77 GetQueuedCompletionStatus`，`:102 event_iocp_port_associate_`
  用 `CreateIoCompletionPort` 关联 fd/socket）；
  **libuv 1.53.0** `src/win/core.c:425 uv__poll`（`:464 GetQueuedCompletionStatusEx`）。
- `eventfd` 唤醒 → **libuv 1.53.0** `src/win/async.c:71 uv__async_notify`
  （`POST_COMPLETION_FOR_REQ` → `PostQueuedCompletionStatus`，往 IOCP 塞一个完成包把 `uv__poll` 踢醒）。
- `eventfd` 本身在 Linux 的语义可参 **libuv 1.53.0** `src/unix/async.c:163 uv__async_send`
  （其实 libuv 用 pipe/socketpair，而不是 eventfd——这也说明「唤醒 fd」是**可替换的实现细节**）。

**等价性**：`近似等价`，三处关键差异：
1. **模型不同**：`epoll` 是「就绪通知」（level/edge-triggered，可 watch 任意 fd），
   IOCP 是「完成通知」（只对 overlapped I/O 产生完成包）。所以 **`epoll_wait` 换成
   `GetQueuedCompletionStatusEx` 不是 API 替换，而是把「等可读」改成「等完成」**——
   本项目 IO 后端本来就是「提交读 → 等完成」，映射成立（`io_backend` 模块另有分析）。
2. **唤醒机制**：`eventfd` 的「写 8 字节计数」↔ `PostQueuedCompletionStatus` 的「排队一个完成包」。
   两者都不丢（计数/队列），但 IOCP 的完成包**没有「合并」语义**：连续 `PostQueuedCompletionStatus`
   会产生 N 个包，需要像 libuv 那样用 `pending` 标志合并（`src/win/async.c:103` 注释提到
   `InterlockedCompareExchange` 合并 pending）。
3. **计数守卫**：`:3035` 的 `io_waiting_workers` 是**性能守卫**（没人在 `epoll_wait` 就不写 eventfd）。
   Windows 侧语义不变，但计数器含义要改成「正阻塞在 `GetQueuedCompletionStatusEx` 的 worker 数」。

**迁移方案**：
1. 保留 `IoIdlePoller{poll, wake}` 抽象（`:2136-2139`），Windows 实现：
   `poll` = `GetQueuedCompletionStatusEx(loop->iocp, ..., timeout_ms)`，
   `wake` = `PostQueuedCompletionStatus(iocp, 0, kWakeKey, nullptr)`；
2. `IoIdlePoller::wake` 内部做**pending 合并**（`std::atomic<bool> pending` + CAS），
   避免高频 `notify_worker` 把 IOCP 队列打爆（libuv `src/win/async.c:103` 同款）；
3. `io_waiting_workers` / `sleeping_workers` 两个计数保留（`:3036`/`:3043`），
   它们与平台无关，是「不叫醒没在等的人」的唯一依据；
4. **死锁风险点**：`:6506` 说的窗口（「刚检查完队列、还没进 epoll_wait」）在 Windows 上依然存在，
   但 IOCP 的完成包会**排队**而不是丢失，所以窗口更安全——仍需在 `wake` 后复查队列
   （`04 §1.3` 铁律 1 的跨平台版）。

---

## 6. `src/concurrency/context_backend.cpp`（4 点）

### 6.1 CB1 平台分支指令（28, 37, 43, 54：4 点）

**原代码**

```cpp
#if defined(__linux__) && defined(__x86_64__)      // :28
extern "C" {
void* go2cpp_context_make(void* stack_bottom, std::size_t stack_size,
                          go2cpp::detail::Entry entry) noexcept;
go2cpp::detail::Transfer go2cpp_context_jump(void* context, const void* data) noexcept;
}
#endif
#if !defined(_WIN32)                                // :37
Context MakeContext(...) {
#if defined(__linux__) && defined(__x86_64__)       // :43
    return go2cpp_context_make(stack_bottom, stack_size, entry);
#else
    (void)stack_bottom; (void)stack_size; (void)entry;
    return nullptr;
#endif
}
Transfer JumpContext(Context target, const void* data) noexcept {
#if defined(__linux__) && defined(__x86_64__)       // :54
    return go2cpp_context_jump(target, data);
#else
    (void)target; (void)data; return {};
#endif
}
```

**开源库等价实现**：**boost 1.83** `libs/context/include/boost/context/{posix,windows}/` 两份后端
（`posix/` 走汇编 `jump_fcontext`，`windows/` 走 `fiber_winfib.hpp` 的原生 Fiber API）；
本项目 **`src/concurrency/context_backend_win32.cpp`**（`CreateFiber`/`SwitchToFiber`）就是这一层的 Windows 后端。

**等价性**：`不需迁移`——这 4 个点全是条件编译指令，且**非 Linux/x86-64 已经有正确回退**
（返回 `nullptr`/`{}`，让上层 Fiber 创建安全失败，而不是运行到未实现入口）。这是「失败要显式」的范例。

**迁移方案**：保持；Windows 的实现在 `context_backend_win32.cpp`（见 §7），
本文件在 Windows 下**整段不编译**（`:37 #if !defined(_WIN32)`）。唯一建议：
把 `#else return nullptr;` 的注释补成「Windows 由 win32 后端提供，其它平台显式不支持」，
避免读者误以为 Windows 也走这里。

---

## 7. `src/concurrency/context_backend_win32.cpp`（1 点）

### 7.1 CBW1 `#if defined(_WIN32)`（35：1 点）

**原代码**

```cpp
#if defined(_WIN32)                                  // :35
#include "go2cpp/concurrency/detail/context_backend.hpp"
#include <windows.h>
...
Context MakeContext(void* /*stack_bottom*/, std::size_t stack_size, Entry entry) noexcept {
  void* fiber = ::CreateFiber(size, &FiberTrampoline, ec);   // :106
  ...
}
Transfer JumpContext(Context target, const void* data) noexcept {
  g_payload.context = ::GetCurrentFiber();                   // :119
  ::SwitchToFiber(target);                                   // :121
```

**开源库等价实现**：**boost 1.83** `libs/context/include/boost/context/windows/fiber_winfib.hpp`
（`boost::context::fiber` 的 Windows 后端，同样基于 `CreateFiber`/`SwitchToFiber`）；
**CPython 3.8.2** 无对应（CPython 不用 Fiber API）。

**等价性**：`不需迁移`——这是**已实现的 Windows 后端**，不是待迁移代码。语义契约见该文件头注释表
（栈由 `CreateFiber` 自分配、`stack_bottom` 被忽略、guard 由系统 `PAGE_GUARD` 管、传 data 靠 TLS 中转）。
与 boost 的差异：boost 的 `fiber_winfib` 用 `ConvertThreadToFiber` + `SwitchToFiber` 且**要求调用方**
先转换线程；本项目在 `JumpContext` 里懒初始化（`EnsureThreadIsFiber`，`:77-91`），更宽容。

**迁移方案**：**不改**；但有两个**核实清单**必须在 Windows 实机上验证（见 §9.3）：
1. `CreateFiber(size, ...)` 的 `size` 是**保留**大小，`stack_bottom` 被忽略 → 与 `FiberStack`
   的 arena/growable 逻辑**不兼容**（Windows 上 `m_reserve` 恒 0，走固定栈，文件头注释已说明）；
2. `FiberTrampoline` 里 `entry` 返回后 `SwitchToFiber(g_payload.context)` 再 `ExitThread(0)`——
   若 `g_payload.context` 为空会**直接结束线程**，需要确认调度器不会命中这个分支。

---

## 8. `src/concurrency/timer.cpp`（1 点）

### 8.1 T1 `epoll` 注释引用（261：1 点）

**原代码**

```cpp
 * `Timer::wait_for`、`Context::WithTimeout`、
 * `TimerService::Default()` 最终都落到它上面。它是运行时里**唯一不经过 epoll 的
 * 唤醒路径**（另一条是 IOManager 的 deadline 队列）。
```

（同类表述在 `:283`：「与 epoll 同一次 `epoll_wait` 返回，延迟更低」。）

**开源库等价实现**：**libuv 1.53.0** `src/timer.c:uv__run_timers`（独立的最小堆 + `uv__next_timeout`）
↔ `src/win/core.c:425 uv__poll`（IOCP 的 `timeout` 参数同时承担「下次定时器到期」）。
即：libuv 在 Windows 上**不需要单独的 timer 线程**，把最近 deadline 作为 IOCP 的等待超时即可。

**等价性**：`不需迁移`——本文件的实现是 `std::thread` + `std::condition_variable` + `std::multimap`
（`:286-296`：`m_thread([this]{ Run(); })`），**完全平台中立**，没有一处 Linux API。
这 1 个代码点是**注释里提到 epoll**（`INVENTORY` 按词命中），不是代码依赖。

**迁移方案**：无代码改动。建议把注释改成「本服务不依赖 IO 多路复用」，
避免 `INVENTORY` 一类扫描器继续把它算成 epoll 代码点（这是**扫描口径**问题，不是迁移问题）。

---

## 9. 本模块总结

### 9.1 三档分布（合计 135）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **3** | 2.2% | `sysconf(_SC_PAGESIZE)`（fiber:416）、`__attribute__((noinline))`（sync:118）、`__builtin_ia32_pause`（channel:163） |
| **近似等价** | **67** | 49.6% | futex/futex_waitv 等待唤醒（sync/parking/channel 共 26）、mmap/mprotect/munmap（fiber 19）、epoll/eventfd 契约（scheduler 5）、信号/页大小/proc/ELF/时间（其余） |
| **不可能等价** | **5** | 3.7% | `sigaltstack`（fiber:537）、`Elf64_Phdr`（fiber:3214）、`futex_waitv` 探测与双字等待（parking:136/191）、`SYS_futex_waitv` 能力宏（parking:79） |
| **不需迁移** | **60** | 44.4% | 条件编译指令行（7 文件共 49 行）＋ Windows 垫片/已条件化头（fiber 5、sync 1）＋ 无需替换的标准头/指令（fiber:93、channel:54、scheduler:62/63 共 4）＋ 纯注释（timer:261） |
| **合计** | **135** | 100% | — |

**怎么读这张表**：
- 「不需迁移」60 点里，**绝大多数是 `#if/#elif/#else` 指令行**——它们存在的意义就是隔离差异，
  本身不含系统调用；把它们算成「已条件化」而不是「等价」，是为了不虚报覆盖率。
- 「近似等价」67 点是**真正需要写适配层的部分**，其中 **26 点（futex 家族）已经落地**
  （`platform/futex.hpp` + `04-threading.md` §1.8 的 21/21 验收），剩余部分里
  **真正要新写代码的只有 6 处**（见 §9.2）。
- 「不可能等价」5 点**全部有明确处置**（不移植 / 编译期禁用 / 降级路径已存在），没有一处是「假装能迁」。

### 9.2 仍需改写的点（按优先级）

| 优先级 | 点 | 现状 | 动作 | 验收 |
|---|---|---|---|---|
| **P0** | `parking_condition.cpp:926` `core::FutexMutex`（Windows 退化为 `std::mutex`） | `04-threading.md` §1.8 标「待单独重写」；唤醒链依赖 `FUTEX_WAKE` 返回值 | 按 §3.7.6 配方用 `InterlockedCompareExchange` + `WaitOnAddress` + `waiters` 计数重写 | `tests/concurrency/test_futex_mutex.cpp`（18 点）全过 + 单线程双 Fiber 死锁门禁 |
| **P1** | `fiber.cpp:3328` `/proc/self/maps` → `VirtualQuery` 只收 `MEM_COMMIT` | 已有 Windows 版，但**漏掉 `MEM_RESERVE`**（arena 的 `PROT_NONE` 预留会被判成野指针） | 过滤条件改 `State != MEM_FREE`，调用方区分「映射内 / 可写」 | 指针审计在 Windows 上对 arena 栈不误报 |
| **P1** | `scheduler.cpp:5684` 亲和 | Windows 无实现 | `platform/thread_affinity.hpp`（§5.4），>64 核返回 false | 绑核开关打开时不崩、`GetLastError` 为 0 |
| **P2** | `fiber.cpp:3187` `realpath` + `PATH_MAX` | Windows 无实现（`MigrationNormalizeModulePath` 会退化成原样返回） | `GetFullPathNameW` + `GetFinalPathNameByHandleW` + 去 `\\?\` | 长路径（>260）模块路径能正确归一 |
| **P2** | `fiber.cpp:3231` `dl_iterate_phdr` | Windows 无实现 | `CreateToolhelp32Snapshot` + PE section 解析（§1.8.8/§1.8.9） | 20 个随机地址的模块归属与 `VirtualQuery(MEM_IMAGE)` 一致 |
| **P3** | `sync.cpp:57` / `channel.cpp:163` CPU 松弛 | 两份重复实现 | 合并为 `platform/cpu_relax.hpp` | 编译零警告；x86/ARM64 各一条指令 |

### 9.3 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10）**：`context_backend_win32.cpp` 全文件「无法编译」 → 文件确实存在（`src/concurrency/context_backend_win32.cpp`，16,xxx 字节）；MinGW 13 交叉 `-std=c++20 -fsyntax-only -Iinclude -Iinclude/go2cpp -Isrc -D_WIN32_WINNT=0x0A00` **零错误通过**。准确表述应是「Linux 主机上不能编译（`windows.h`），MinGW 交叉可编译」；`test_fiber` 运行时仍需 Windows。
- ⚠️ **不可验证（无 Windows 运行时）**：`WaitOnAddress` 在 `sync.cpp` 无限等待路径（`nullptr` → `INFINITE`）→ 需 Windows 上跑 `stress_matrix`（32 点）+ `high_load_stress`；本环境只有 Linux 侧原语 probe。
- ⚠️ **不可验证（无 Windows 对照）**：`futex_waitv` 降级路径的 `notify_all` O(N) 复杂度 → 需 1000 native 等待者在 Windows 上测 p99，无对照无法证明实际开销。
- ✅ **已核实（2026-11-10）**：`fiber.cpp:1443` SIGSEGV handler 的 Windows 等价（VEH） → 全仓 `grep -rn AddVectoredExceptionHandler src/ include/` **0 命中**，VEH **确未实现**；且原文行号**写错**——`fiber.cpp` 里 SIGSEGV 的真实位置是 `:565/:568`（`sigaction(SIGSEGV,...)`）与 `:997`（handler 设计说明），`:1443` 处不是信号代码。
- ✅ **已核实（2026-11-10）**：`scheduler.cpp:2133/2144` 的 IOCP 映射 → 该处实为 `IoIdlePoller{ std::function<int(int)> poll; std::function<void()> wake; }`（约 `:2137-2141`），即「poll/wake 注入点」的契约级抽象，不是 IOCP 实现；实现确在 `src/network/io_backend*`（`IocpBackend` 全仓 0 命中，见 `network.md` §11.5）。原文「只给契约级映射」成立。
- ⚠️ **不可验证（无 Windows + 无断言兜底）**：`mmap` 语义收紧（`munmap` 子区间）→ `fiber.cpp:69` 的 `munmap` 是 Windows 空实现、`:525` 注释「线程退出时不主动 munmap」；「加 debug registry + 断言」是待办，本环境无法验证实际越界行为。

### 9.4 引用最多的开源库

| 排名 | 项目 | 被引用点（示意） |
|---|---|---|
| 1 | **SDL2 2.32.4** | 所有 futex 等待/唤醒（sync/parking/channel）、condvar、mutex、sem |
| 2 | **libuv 1.53.0** | `uv__cpu_relax`、`uv_exepath`、`uv_thread_setaffinity`、IOCP `uv__poll`、`uv__async_notify`、`uv_cond_*` |
| 3 | **boost 1.83** | `protected_fixedsize_stack`（posix/windows）、`stack_traits`、`pin_thread` |

（其后依次是 CPython 3.8.2、OpenSSL 4.0.3、libevent 2.1.8、curl 8.5.0、SQLite 3.8.2。）

### 9.5 与 `04-threading.md` 的分工（再次声明，避免重复）

| 问题 | 去哪看 |
|---|---|
| `WaitOnAddress` 的返回值为什么不能只判 `FALSE`？ | `04-threading.md` §1.2.1（真机实测表） |
| 为什么不能用 `std::mutex`/`SRWLOCK`/`CRITICAL_SECTION` 替 futex？ | `04-threading.md` §1.4（6 条，含 SDL2 源码行号） |
| 三条铁律（重读/重算超时/expected 取等待前的值） | `04-threading.md` §1.3 |
| 死锁门禁怎么设计、实测数据 | `04-threading.md` §1.7 / §1.7.1 |
| `pthread_cond` 绝对超时 vs `CONDITION_VARIABLE` 相对毫秒 | `04-threading.md` §2.2.2 |
| semaphore 两条路线（`WaitOnAddress` 用户态 / `CreateSemaphore`） | `04-threading.md` §2.2.3 |
| RWLock 写饥饿、TLS 析构 | `04-threading.md` §2.2.4 / §2.2.5 |
| 绑核 >64 核、栈大小「保留 vs 提交」 | `04-threading.md` §3 |
| **某个 `文件:行` 对应哪个开源库函数、怎么改** | **本文档** |
