# Windows 无法复现的 Linux 能力（P0 问题清单）

> **用途**：记录**参考了 10 个工业实现仍找不到等价方案**的 Linux 能力。
> 这些不是「近似等价」（那类留在 `platform_diff/` 与 `platform_diff_code/` 里，带补偿方案），
> 而是**必须做产品级取舍**的问题——每条都需要**明确决策**，不能靠工程手段绕过。
> **触发条件（必须同时满足）**：
> 1. Linux 侧的语义已精确定义；
> 2. Windows **没有**对应 API（不是「有但语义不同」）；
> 3. **查过的工业实现全部无解**（每份记录必须列出查了哪些项目、它们怎么处理、为什么仍不行）；
> 4. **有明确的产品影响**（不是「理论上不完美」，而是「这个功能在 Windows 上必须降级/去掉」）。

---

## 0. 为什么单列这个目录

`platform_diff/` 的三档判定里，「不可能等价」这一档**混了两种东西**：
- **有替代方案**（如 `fork`→`CreateProcess`、`epoll`→IOCP、`splice`→用户态拷贝）——工程上能落地，只是语义不同；
- **没有替代方案**（如 `LD_PRELOAD`、`sigaltstack`、`getloadavg`）——**必须做产品决策**。

后者如果散在 19 份模块文档里，会被当成「又一条不可能等价」而被忽略。所以单列。

---

## 1. 每条记录的格式（**必须齐全**）

```markdown
## Qxx · <能力名>

### Linux 语义（精确定义）
<返回值/时序/边界/副作用，具体到可以写测试>

### Windows 为什么没有（API 层证据）
<不是「Windows 不行」，而是「查过 X/Y/Z，都不提供这个语义」>

### 查过的工业实现（≥3 个，带版本与 文件:函数）
| 项目 | 版本 | 它怎么做 | 为什么不能用于本项目 |
|---|---|---|---|

### 尝试过的替代方案（以及为什么不够）
| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|

### 产品影响
<哪个功能会受影响；Windows 用户会看到什么>

### 需要决策的点（**给选项，不要只问「怎么办」**）
| 选项 | 代价 | 影响面 |
|---|---|---|

### 推荐
<选哪个 + 理由>
```

---

## 2. 索引（9 项）

| # | 能力 | Linux 用处 | 为什么无解（一句话） | 状态 |
|---|---|---|---|---|
| [Q01](Q01-ld-preload.md) | `LD_PRELOAD` 透明 IO 拦截 | 把阻塞调用变 fiber park，业务零改动 | Windows 无进程级符号拦截；IAT/inline hook 覆盖不了 `GetProcAddress` 动态解析 | 已决策（见 `WindowsCantDo/`） |
| [Q02](Q02-sigaltstack.md) | `sigaltstack` + `SA_ONSTACK` | 栈溢出时在备用栈上处理 `SIGSEGV`，实现 growable stack | Windows 的 VEH 在**已耗尽的原栈**上运行，无备用栈机制 | 已决策（见 `WindowsCantDo/`） |
| [Q03](Q03-loadavg.md) | `getloadavg` | 负载均衡、自适应参数 | Windows 无 load average 概念（无「可运行队列长度」的公开指标） | 已决策（见 `WindowsCantDo/`） |
| [Q04](Q04-proc-fd.md) | `/proc/<pid>/fd` 明细 | 句柄审计、泄漏排查 | **自身**可解（`GetFinalPathNameByHandleW`+进程内注册表）；**跨进程**确无公开 API（`NtQuerySystemInformation` 未文档化） | 已决策（无解子项见 [`WindowsCantDo/08`](../platform_diff/WindowsCantDo/08-proc-fd.md)） |
| [Q05](Q05-proc-maps.md) | `/proc/self/maps` 匿名映射用途 + build-id | 内存审计、符号化崩溃栈 | **模块与文件映射可解**（`EnumProcessModulesEx` Vista+ / `GetMappedFileNameW` XP+）；真正无解仅 **`MEM_PRIVATE` 的用途** + **PE 无 build-id**（改用 PDB GUID+Age） | 已决策（无解子项见 [`WindowsCantDo/09`](../platform_diff/WindowsCantDo/09-proc-maps.md)） |
| [Q06](Q06-proc-sys.md) | `/proc/sys/*` | 内核参数调优（somaxconn、rmem 等） | Windows 无对应文件系统；注册表只有部分、且不可移植 | 已决策（见 `WindowsCantDo/`） |
| [Q07](Q07-dir-fsync.md) | 目录 `fsync` | 保证 `rename` 的目录项落盘（崩溃后不丢名字） | `FlushFileBuffers` 对目录句柄失败；**无任何 API** 能刷目录项 | 已决策（见 `WindowsCantDo/`） |
| [Q08](Q08-file-lock-advisory.md) | 文件锁 **advisory** 语义 | 跨进程协作锁（不加锁的进程仍可读写） | `LockFileEx` 是 **mandatory**（锁住的字节别人读写直接失败） | 已决策（见 `WindowsCantDo/`） |
| [Q09](Q09-ebpf.md) | eBPF / kprobe | 内核态观测 syscall/sched/net/futex 延迟 | Windows 无「加载内核探针程序」能力；ETW 是事件日志，不能挂 eBPF 程序。**项目侧新事实**：`bpf/` 已有 **7 个探针 / 49 处 `SEC()`**，Windows 侧**两种降级混用**（`tcp_monitor.cpp:17` 空 TU + `net_ebpf_monitor.cpp:440` 错误串） | 已决策（见 `WindowsCantDo/`） |

> **未列入本目录的「不可能等价」**（有工程解，留在模块文档）：`fork`（有 `CreateProcess`）、`epoll`（有 IOCP）、`splice`（有用户态拷贝）、
> `/proc` 的 CPU/内存类（有 `GetProcessTimes`/`GetProcessMemoryInfo`）、`SO_REUSEPORT`（有用户态分发）、
> `mmap` 后立即 `unlink`（有延迟删除）——这些**有工程解**，留在模块文档里，不进本清单。

---

## 3. 决策后怎么落地

1. 每条决策后，在对应模块文档（`platform_diff/` 与 `platform_diff_code/by-module/`）里把
   「不可能等价」改成「**已决策：<方案>**」，并链回本目录；
2. 若选「显式拒绝」：代码里必须有 `ENOTSUP`/`kPlatformUnsupported` + 能力位（`supports_xxx()`），**不允许静默降级**；
3. 若选「替代方案」：替代方案的差异必须写进 API 文档 + 有对照测试。

---

## 4. 维护约定

- **每条记录必须有「查过的工业实现」表**——这是「10 个实现都没有方案」的唯一证据；
- **不允许只写「Windows 不支持」**——必须给出 API 层证据；
- **决策前不许删条目**；决策后改为「已决策」并保留原文（供回溯）。
