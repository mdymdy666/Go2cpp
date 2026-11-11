# Windows / Linux 语义对齐权威文档（platform_diff）

> **定位**：这份文档回答一个问题——**Linux 上有的能力，在 Windows 上到底有没有等价语义？如果没有，最接近的是什么、差在哪、怎么验证？**
> **服务对象**：Go2Cpp 的跨平台开发。但内容不限于本项目：凡「Linux 原生 → Windows」的移植都能查。
> **硬标准**：`docs/correctness-standards.md` §六「跨平台语义等价（最高标准，强制）」——**语义完全一致，不允许跨平台语义差距**。
> **核心命题（用户定调）**：**Linux 有的，Windows 绝对存在等价语义实现**。本目录的职责就是**穷尽证明它**；
> 凡最终判定「无法完全等价」的，必须给出严格论证（含最接近替代与差异清单），不许一句「不支持」了事。

---

## 0. 为什么需要这份文档（本项目踩过的三个真实坑）

| 坑 | 错误做法 | 后果 | 本目录对应章节 |
|---|---|---|---|
| **futex** | Windows 分支用 `std::mutex + condition_variable` | Fiber 持锁 park 后，同线程另一 Fiber 抢锁 → **阻塞整条 OS 线程** → 死锁 | [`04-threading.md`](04-threading.md) |
| **UDP 多缓冲收发** | `sendmsg`/`recvmsg` 直接返回 `ENOSYS` | Windows 上 **TCP 与 UDP 收发全部不可用**（`Socket::send/recv` 都走这条） | [`02-socket.md`](02-socket.md) |
| **pread/pwrite** | `_lseeki64 + _read` 模拟 | 非原子：两线程并发会互相挪动文件指针 → **读串位** | [`03-file-system.md`](03-file-system.md) |

共同点：**把「能编译」当成「语义对了」**。这份文档就是为了不再重复这个错误。

---

## 1. 三条铁律

1. **语义完全一致**：同一输入/操作序列，在任意平台产生**可观察结果完全一致**（返回值、时序、消息边界、生命周期、并发语义）。
   「性能不同」允许（须文档化）；「可观察行为不同」**不允许**。
2. **穷尽等价**：任何 Linux 能力，先穷尽找 Windows 等价（官方 API → 参考项目源码 → SDK 头文件 → demo 验证），
   **找不到才能判「不可能」**，且必须给严格论证。
3. **显式拒绝**：确实做不到的，必须**返回明确错误/提供能力位**，**绝不静默降级**——静默降级是本项目历史上最贵的 bug 类型。

---

## 2. 文档地图

| 章 | 主题 | 覆盖的 Linux 能力 | 状态 |
|---|---|---|---|
| [`00-method.md`](00-method.md) | 方法论：如何判定「等价」、如何穷尽 | —（元方法） | ✅ 初稿 |
| [`01-io-model.md`](01-io-model.md) | IO 事件模型 | epoll / poll / select / eventfd / timerfd | ✅ 完整 |
| [`02-socket.md`](02-socket.md) | Socket 全生命周期 | socket/connect/accept/send/recv/**sendmsg 族**/shutdown/SO_* /MSG_* | ✅ 完整 |
| [`03-file-system.md`](03-file-system.md) | 文件与持久化 | open/read/write/**pread**/rename/unlink/fsync/目录 fsync/文件锁/stat | ✅ 完整 |
| [`04-threading.md`](04-threading.md) | 线程与同步原语 | **futex**/mutex/condvar/sem/RWLock/TLS/affinity | ✅ 完整 |
| [`05-time.md`](05-time.md) | 时间与定时 | clock_gettime/**nanosleep**/timerfd/单调时钟 | ✅ 完整 |
| [`06-process.md`](06-process.md) | 进程模型 | fork/execve/waitpid/kill/setsid/uid/gid | ✅ 完整 |
| [`07-memory.md`](07-memory.md) | 内存 | mmap/mprotect/munmap/shm/madvise/大页 | ✅ 完整 |
| [`08-signals.md`](08-signals.md) | 信号 | SIGSEGV/SIGPIPE/SIGCHLD/sigaltstack/sigaction | ✅ 完整 |
| [`09-diagnostics.md`](09-diagnostics.md) | 诊断与观测 | `/proc`/sysfs/eBPF/perf → ETW/PDH/WMI | ✅ 完整 |
| [`10-build-and-linking.md`](10-build-and-linking.md) | 构建与链接 | 共享库/LD_PRELOAD/符号可见性/CRT 差异/编码 | ✅ 完整 |
| [`11-paths-and-encoding.md`](11-paths-and-encoding.md) | 路径与编码 | UTF-8/UTF-16/分隔符/大小写/长路径/UNC | ✅ 完整 |
| [`12-reference-projects.md`](12-reference-projects.md) | 参考项目索引 | libuv / SQLite / SDL2 / …（源码级） | ✅ 完整 |
| [`13-equivalence-matrix.md`](13-equivalence-matrix.md) | **总矩阵** | 全部 Linux API → Windows 等价 → 差异 → 验证 | ✅ 完整 |
| [`14-verification-playbook.md`](14-verification-playbook.md) | 验证手册 | 对照测试模板 / 断言 / demo 规范 | ✅ 完整 |
| [`15-win7-compat.md`](15-win7-compat.md) | Win7 支持 | 版本策略（钉 0x0601）/ 缺失 API 降级矩阵 / `dumpbin /imports` 检查 | ✅ 完整 |
| [`WindowsCantDo/`](WindowsCantDo/README.md) | **Windows 上确实没有的能力**（定案清单） | 目录 fsync / eBPF / `/proc/sys` / `getloadavg` / advisory 锁 / `sigaltstack` / `LD_PRELOAD` / 跨进程 fd / `MEM_PRIVATE` 用途 / 自研栈切换（**10 项**，2026-11-11 核对） | ✅ 已决策 |
| [`AUDIT-LOG.md`](AUDIT-LOG.md) | 审查台账 | 五维打分 / 轮次记录 / 每轮检查清单 / 不可测项 | ✅ 维护中 |
| [`CROSS-CHECK-R2.5.md`](CROSS-CHECK-R2.5.md) | R2.5 交叉审查报告 | 判定矛盾 / 事实错误 / 过时数据 / 覆盖缺口 / 修复计划 | ✅ 已归档（R2.6 修复依据） |

---

## 3. 怎么读

| 你是 | 建议顺序 |
|---|---|
| **第一次接触跨平台移植** | 本文 §0 → `00-method.md` → `13-equivalence-matrix.md`（查表）→ 对应章节 |
| **要改某个具体 API** | 直接查 `13-equivalence-matrix.md` → 跳对应章节 → 按 `14-verification-playbook.md` 验证 |
| **要审别人的跨平台改动** | `00-method.md` 的判定标准 + `14-verification-playbook.md` 的审查清单 |
| **要评估「Windows 到底能不能做 X」** | 先看 `13-equivalence-matrix.md` 里该项的判定；判「不可能」的看其论证是否成立 |

---

## 4. 判定只有三档（**没有「降级可接受」这一档**）

| 判定 | 含义 | 要求 |
|---|---|---|
| **等价** | 可观察结果完全一致 | 给出 Windows 真实 API + 差异为零的理由 + 验证方法 |
| **近似等价（须论证）** | 语义接近但有可量化差异 | 给出：差异的**精确定义**、**影响范围**、**调用方如何感知**、**补偿手段**（如重试/能力位/额外同步） |
| **不可能等价（须严格论证）** | 物理上无法等价 | 必须给：Linux 语义的精确定义、Windows 为什么没有、**最接近的替代**、差异清单、调用方必须做的适配 |

> 「近似等价」不等于「降级可接受」：前者要求**把差异算清楚并补偿**，后者是「先这样吧」。

---

## 5. 参考项目（源码级，不是博客）

| 项目 | 版本 | 为什么选 | 本地源码 |
|---|---|---|---|
| **libuv** | 1.53.0 | 在 IOCP（完成）上重建 epoll（就绪）抽象；跨线程唤醒；UDP 边界 | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **SQLite** | 3.8.2 | VFS 两套完整实现：文件/锁/删除/同步 + 能力位模式 | `/tmp/refsrc/sqlite3-3.8.2/` |
| **SDL2** | 2.32.4 | 线程原语与高精度时间的 Win32 映射 | `/tmp/refsrc/SDL2-2.32.4/` |
| （候选）WebRTC / Boost.Asio / Chromium base | — | 待补：网络栈/异步模型/工程实践 | 待下载 |

> 下载方式：Ubuntu pool 目录 HTTP 直连（`apt-get download` 不需要 root；源码 tar 在 pool 的同名目录）。
> **2026-11-11 核对注记**：本机 `/tmp/refsrc/` **当前不存在**，故各章「参考项目 `文件:行`」本轮**无法复核**（详见核对报告「无法验证」清单）；项目内代码引用已逐条对照真树。
> 详见 `12-reference-projects.md`。

---

## 6. 维护约定

1. **每章一个主题**，互相用相对链接引用，不重复内容；
2. **每条结论必须带出处**：Windows 官方 API 名 + 参考项目 `文件:函数` + （能跑的话）demo 证据；
3. **判定变更要留记录**：在 `13-equivalence-matrix.md` 的「变更记录」里写「谁、何时、为什么改判」；
4. **状态标记**：`待写` / `草稿` / `完整` / `已验证`（已验证 = 有 demo 或对照测试输出）；
5. **不写「应该可以」**：没验证的写「未验证」，并说明卡在哪。

---

## 7. 与项目其它文档的关系

| 文档 | 关系 |
|---|---|
| `docs/correctness-standards.md` §六 | **规范**（做什么是对的）；本目录是**实现指南**（具体怎么做） |
| `docs/plans/cross-platform-plan.md` §1.3 | 项目内的 48 类调查表（面向本项目的现状）；本目录是**通用 API 级**穷尽 |
| `docs/reports/windows-semantics-audit.md` | 本项目当前实现的判定表（符合/违反/未实现） |
| `docs/reports/cross-platform-semantics-alignment.md` | 早期汇总骨架（本目录成熟后，该项目文档应指向本目录，避免两份真相） |
