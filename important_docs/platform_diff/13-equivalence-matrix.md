# 13 · 等价矩阵（总表）

> **定位**：把 [`01-io-model.md`](01-io-model.md) ~ [`07-memory.md`](07-memory.md)、[`15-win7-compat.md`](15-win7-compat.md) 与
> `docs/plans/cross-platform-plan.md` §1.3 的 **48 类调查表**合并去重后的**唯一一张总表**——查表定位，细节回原章。
> **判定标准**：[`00-method.md`](00-method.md) §3。**只有三档**：`等价` / `近似等价（须论证）` / `不可能等价（须论证）`。
> **本项目现状列**：引用 `docs/reports/windows-semantics-audit.md` 的编号（违规 #N = 其 §2、未实现 #N = 其 §3、P0-N = 其 §1）。
> **日期基准**：2026-11-09，审计 HEAD `892950c`。本章**不改代码**，只给判定与去处。

## 0. 一页统计

| 判定 | 行数 | 含义 | 代码层该做什么 |
|---|---:|---|---|
| **等价** | **9** | 五维可观察结果全一致 | 直接映射，仍要一条对照测试 |
| **近似等价（须论证）** | **43** | 有可量化差异，必须补偿 | 差异定义 + 补偿手段 + 调用方感知方式，写进 API 文档 |
| **不可能等价（须论证）** | **19** | 物理上做不到 | **显式拒绝**（`ENOTSUP`）+ 能力位 + 文档，**绝不静默降级** |
| 合计 | **71** | 48 类调查表净落点 54 行 + audit 遗漏新增 3 行 + 表外补充 3 行 = 60 行；R2.6 再补 7 行（6 个新能力 + `munmap` 拆行）；R4 再拆 2 行（#54 → #54/#54a、#60 → #60/#60a）；R5 再拆 1 行（#48 → #48/#48a，`getloadavg` 与 `/proc/stat` 判定不同）并补 1 行（#48b `/proc/sys/*`）——**拆/补的都是判定不同的能力** | — |

> **三档合计：9 + 43 + 19 = 71（共 71 行）**；19 项「不可能」不是「偷懒清单」——每一项在 §2 都给了核心论据、最接近替代与论证位置；
> 论证不在本表的，必须回对应章节看完整模板（[`00-method.md`](00-method.md) §3.3 的六段式）。

### 0.1 怎么读一行

| 列 | 读法 | 反例（不合格） |
|---|---|---|
| **Linux 语义** | 只写**可观察**契约：返回值/错误码/时序/边界 | 「epoll 是事件通知」——没说是就绪还是完成 |
| **Windows 语义** | 必须有**真实 API 名**，不是「Windows 上也有类似的」 | 「用事件对象实现」——哪个 API？ |
| **差异** | 必须能回答「调用方会看到什么不同」 | 「略有差异」 |
| **等价方案** | 落到具体 API + 参数，禁止「封装一下」 | 「写个适配层」 |
| **参考依据** | `项目 文件:函数`，能 `read` 到 | 「网上说」 |
| **本项目现状** | 引用 audit 编号 + 行号；没有就写「未实现 #N」 | 「应该没问题」 |
| **判定** | 三档之一，**不许第四档** | 「差异可以接受，不用补偿」 |

### 0.2 三档判定在代码里的落地形式

| 判定 | 落地形式 | 验收 |
|---|---|---|
| 等价 | 直接调 Windows API，接口签名不变 | 同一用例两平台跑出**逐字节相同**结果 |
| 近似等价 | 差异写进 API 文档 + 补偿（重试/能力位/换算/额外同步） | 差异有**量化指标**（如超时误差 ≤1 ms），并有对照测试 |
| 不可能等价 | 返回 `ENOTSUP`/`false` + `Error*`，**调用方必须能感知** | 有测试断言「Windows 上确实报错」；Linux 上仍成功 |

---

## 1. 主表（共 71 行）

> 逐行可查。**能力**列按「Linux 调用名」排序，同一族合并不超过 3 个 API（合多了会丢差异）。

### A. IO 事件模型（3 行｜详见 [`01-io-model.md`](01-io-model.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 1 | `epoll_create1/ctl/wait` | 注册 fd + 兴趣位，`wait` 返回**就绪**列表；水平/边缘触发；`EPOLLONESHOT` | `CreateIoCompletionPort` + `GetQueuedCompletionStatus(Ex)`：**完成**模型，只有「投递的 op 完成了」，无兴趣位、无 oneshot | 就绪 vs 完成；无兴趣集；取消会丢已取走的数据；`poll()` 探测不可实现 | IOCP 三件套（`CreateIoCompletionPort`/`GetQueuedCompletionStatus`/`PostQueuedCompletionStatus`）；就绪语义用 AFD（`\\.\AFD`）或 `WSAEventSelect` | Asio `detail/impl/win_iocp_io_context.ipp:437`；libuv `src/win/poll.c:77` | 违规 #1（`io_backend_wsa_poll.cpp:88-129` 只轮询前 N 个）；已决策直上 IOCP（01 §6）；**IOCP 是替代不是等价** | 不可能等价（须论证），替代 IOCP |
| 2 | `poll/ppoll` + `select` | 就绪列表；可等**任意** fd（管道/eventfd/tty）；`FD_SETSIZE=1024` | `WSAPoll`（仅 socket，Win7 有 bug）；`select`（`fd_set` 是 SOCKET 数组，默认 64） | 只支持 socket；`WSAPoll` 连接失败不报 `POLLOUT`、被删 socket 不通知；`select` 有 64 上限 | `WSAPoll` + `getsockopt(SO_ERROR)` 兜底；或 `WSAEventSelect` + `WSAWaitForMultipleEvents` + `WSAEnumNetworkEvents`（无上限） | curl `lib/select.c:272`、`lib/multi.c:1239-1370`；CPython `Modules/selectmodule.c:29-37` | 违规 #1（WSAPoll 后端）；`tunnel/net.cpp:158,182`、`http2/tls_transport.cpp:407` 在用 poll | 近似等价（须论证） |
| 3 | `eventfd` | 8 字节内核计数器：`write` 累加、`read` 清零；**可被 poll/epoll 等待**；`EFD_NONBLOCK` 满则 `EAGAIN` | 无；`CreateEvent` 的 HANDLE **不能**被 `WSAPoll` 等；`WSACreateEvent`+`WSASetEvent` 可被 `WSAWaitForMultipleEvents` 等 | 不是 fd；不能与普通 fd 同集等待；语义是「计数器」而非「事件」 | reactor：`WSACreateEvent`/`WSASetEvent`/`WSAResetEvent`；IOCP：`PostQueuedCompletionStatus` 伪完成包 | curl `lib/multi.c:1239-1370`；libuv `src/win/async.c:uv__async_notify` | 违规 #2（`wake_event.cpp:44-51` 用 `CreateEventW`） | 近似等价（须论证） |

### B. Socket 全生命周期（10 行｜详见 [`02-socket.md`](02-socket.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 4 | `socket/accept/close` 句柄 | `int fd`，与文件同一空间；`-1`；`close()` 通用；`accept4` 原子设 `NONBLOCK+CLOEXEC` | `SOCKET`=`UINT_PTR`（64 位），与 `HANDLE` 不同空间；`INVALID_SOCKET`；**必须** `closesocket`；`accept` 无 flags | 宽度（`static_cast<int>` 截断）、无效值、关闭函数、accept 不原子 | 句柄用 `SOCKET`/`std::intptr_t` + `closesocket`；accept 后立刻 `ioctlsocket(FIONBIO)` | libuv `src/win/poll.c:406 uv_poll_init`；CPython `Modules/socketmodule.c` | 违规 #3（`p2p/transport.cpp:78,106`、`udp_batch.cpp:179,209` 仍 `int fd`+`::close`）、#4（`socket.cpp:2172` 截断） | 近似等价（须论证） |
| 5 | `connect` 完成判定 | 非阻塞 connect → `EINPROGRESS` → `poll(POLLOUT)` + `getsockopt(SO_ERROR)` | 同左，但 `WSAPoll` 可能**不报** `POLLOUT`/`POLLERR`（Win7 尤其） | 不能只看 `POLLOUT`，必须查 `SO_ERROR` | `WSAPoll`/`select` + `getsockopt(SOL_SOCKET, SO_ERROR)` | curl `lib/select.c:272`；02 §4.3 | `socket.cpp:1239`、`tunnel/net.cpp:235` 已补 | 等价 |
| 6 | `sendmsg` | 一次提交 iovec 数组；UDP 拼成**一个数据报**；返回字节数；段数受 `UIO_MAXIOV` | `WSASendMsg`（`WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` 取指针）→ 降级 `WSASend`（多 WSABUF）/`WSASendTo`（单段） | `dwBufferCount` 是 `DWORD`；单段 `ULONG` ≤4GiB−1；`WSASendTo` 只 1 段；`iovec` 与 `WSABUF` **字段顺序相反** | `WSASendMsg`（进程级缓存指针）+ 降级路径；`iovec`→`WSABUF` 逐项搬运 | libevent `event_iocp.c:113,148`；libuv `src/win/udp.c` | 违规 #17/P0-1：`socket.cpp:960-997` 曾 `ENOSYS`，现 `:1461` 已实现（Windows 运行时未测）；`WSASendMsg` 需运行期取指针、失败要降级 | 近似等价（须论证） |
| 7 | `recvmsg` 截断语义 | 一次一个数据报；缓冲不足返回**已复制字节数** + `msg_flags` 置 `MSG_TRUNC`（不是错误） | `WSARecvMsg` 缓冲不足返回 **`WSAEMSGSIZE` 错误码** | 截断是「成功+标志」还是「错误」；`MSG_TRUNC` 数值不同（Linux `0x20` / Winsock `0x0100`） | `WSARecvMsg` + 把 `WSAEMSGSIZE` 归一成「成功 + MSG_TRUNC + 已复制字节数」 | libuv `src/win/udp.c:uv__process_udp_recv_req`、`include/uv.h:675-677` | `socket.cpp:1521`（1524-1552）已归一 | 等价 |
| 8 | `sendmmsg/recvmmsg` | 一次 N 个；返回**已发送/已收条数**（部分成功）；首包 `EAGAIN` 才等待 | 无 → 循环 `WSASendMsg`/`WSARecvMsg` | N 次系统调用 vs 1 次（性能）；部分成功语义**可保持** | 循环调用 + **一包一消息**（绝不合并/拆分） | libuv `src/win/udp.c`；02 §2.4 | `send_batch_impl`/`recv_batch_impl` 已循环实现（`socket.cpp:1904`/`:1777`） | 近似等价（须论证） |
| 9 | `shutdown` | `SHUT_RD=0/SHUT_WR=1/SHUT_RDWR=2` | `SD_RECEIVE/SD_SEND/SD_BOTH`，**值相同、名字不同**；SDK 无 `SHUT_*` 宏 | 仅宏名不同 | `constexpr SHUT_RD=SD_RECEIVE` 等（放 `net_types.hpp`） | 02 §3 | 违规 #6（`socket.cpp:806-810` 直接转发 `how`） | 等价 |
| 10 | `SO_REUSEADDR` | **只**允许复用 `TIME_WAIT`；与已 LISTEN 的同一 `addr:port` **不能**共存 | **允许绑定到已被使用的地址**——可静默抢占正在监听的端口 | 语义**相反**（Linux 报 `EADDRINUSE`，Windows 成功） | 监听 socket 额外设 `SO_EXCLUSIVEADDRUSE`；`Listen` 前显式探测端口占用 | 02 §4.1；`docs/reports/cross-platform-syscall-audit.md` TOP9 | 违规 #4（21 处引用，`socket.cpp:1352` 等） | 近似等价（须论证） |
| 11 | `SO_REUSEPORT` | 多 socket 绑同一端口，**内核按流哈希分发** | **无此选项**（`setsockopt` 返回 `WSAENOPROTOOPT`） | 无内核分发；只能用户态派发 | 退化 `SO_REUSEADDR` + 用户态 flow hash 单接收线程派发；或直接 `ENOTSUP` | libuv `src/win/udp.c:uv__udp_maybe_bind`（`UV_ENOTSUP`）；02 §4.2 | 违规 #5（`udp_batch.cpp:201` 无平台分支，Windows 编译失败） | 不可能等价（须论证） |
| 12 | `MSG_*` + `errno` 域 | 单一 `errno`；`EINTR` 普遍；`MSG_NOSIGNAL` 抑制 SIGPIPE；`MSG_DONTWAIT` 单次非阻塞；`MSG_TRUNC=0x20` | **两套**错误域（`WSAGetLastError` 的 WSA* + `GetLastError`）；无 `EINTR`；无 `MSG_NOSIGNAL`；无 `MSG_DONTWAIT`；`MSG_TRUNC=0x0100` | 错误域、标志缺失、常量值 | `platform::LastSocketErrorCode()` + WSA→errno 表；`kNoSignalFlag=0`；单次非阻塞用 `FIONBIO` 临时切换 | CPython `Objects/exceptions.c:839-842`；02 §5/§6 | 违规 #9（`socket.cpp:652/978/1010/1189` 仍读 errno；807 行涉及 errno） | 近似等价（须论证） |
| 13 | `sendfile/splice` | 零拷贝 文件→socket；`splice` 走管道、可 socket↔socket | `TransmitFile`（文件→socket，支持重叠 IO）；**无** socket↔socket 零拷贝；无管道模型 | 只覆盖一半；无管道 | 文件→socket 用 `TransmitFile`；relay 退**用户态拷贝**并重测吞吐 | 15-win7 §2.3（`TransmitFile` WinNT 3.51+）；plan §1.3.1 | 违规 #8（`socket.cpp:2018-2025` ENOSYS（`:2025`）；`relay/splice_pipe.cpp` 无 Windows 分支） | 近似等价（须论证） |

### C. 线程与同步（8 行｜详见 [`04-threading.md`](04-threading.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 14 | `futex` | 原子比较 `*word==expected` 后睡；不等立即 `EAGAIN`；相对纳秒超时；`WAKE` 返回唤醒数；**无所有权**；`PRIVATE` | `WaitOnAddress` / `WakeByAddressSingle/All`（Win8+）：DWORD 毫秒、**无返回值**、无 `PRIVATE`/`REQUEUE` | 超时精度；返回值语义（快速路径实测返回 TRUE + errno 0，与 MSDN 不符）；无唤醒计数 | `WaitOnAddress` + **用户态先比较值** + 每次重算超时 + 毫秒向上取整 | SDL2 `src/thread/windows/SDL_syssem.c:130`；04 §1.2.1 | 违规 #10 部分：`channel.cpp:194-290`、`sync.cpp:697-762`、`parking_condition.cpp:606-703` 已换；`futex_mutex.hpp:117-161` 仍 `std::mutex` | 近似等价（须论证） |
| 15 | `pthread_mutex` | 默认**非递归**；无 owner | `SRWLOCK`（非递归、最快）/ `CRITICAL_SECTION`（**天然可递归** + 有 owner） | 递归性；所有权 | `SRWLOCK`（`AcquireSRWLockExclusive`/`ReleaseSRWLockExclusive`） | SDL2 `SDL_sysmutex_c.h:64-70`；libuv `src/win/thread.c:uv_mutex_init` | 未使用（M 层内部锁待平台层） | 等价 |
| 16 | `pthread_cond` | 超时是**绝对** `CLOCK_REALTIME`；虚假唤醒不保证 | `CONDITION_VARIABLE` + `SleepConditionVariableSRW`：超时**相对毫秒** | 超时基准（绝对↔相对）；精度毫秒 | 绝对 deadline → 相对毫秒（向上取整）；循环重检条件 | SDL2 `SDL_syscond_cv.c:150-174`；CPython `Include/internal/pycore_condvar.h:45-53` | `parking_condition.cpp` 已改；Win7 降级待补 | 近似等价（须论证） |
| 17 | `sem_t` | 可跨进程；无计数上限 | `CreateSemaphore`（内核对象，上限 32K）/ `WaitOnAddress` 用户态版 | 重量级；计数上限 | 进程内 `WaitOnAddress` 版；跨进程 `CreateSemaphore` | SDL2 `SDL_syssem.c:89`（`_atom`）/ `:252`（`_kern`） | 未使用 | 等价 |
| 18 | `pthread_rwlock` | 读写锁；实现相关，一般不保证写优先 | `SRWLOCK`（`AcquireSRWLockShared/Exclusive`） | Windows **无写优先**保证 → 写饥饿 | `SRWLOCK` + 文档标注写饥饿风险 | 04 §2.1 | 未使用 | 近似等价（须论证） |
| 19 | `pthread_key`（TLS） | `pthread_key_create` 带**析构回调** | `TlsAlloc/TlsSetValue` **无析构回调**；`FlsAlloc/FlsSetValue` 有回调 | 默认无析构；槽位上限 | `FlsAlloc`/`FlsSetValue`（有 destructor） | 04 §2.1；15-win7 §2.1 | 未使用（Fiber 本地存储由调度器管） | 近似等价（须论证） |
| 20 | `pthread_setaffinity_np` | `cpu_set_t`，任意核 | `SetThreadAffinityMask`（≤64 核）/ `SetThreadGroupAffinity`（>64 核需 processor group） | 掩码 64 位；跨 group 需重分配 | `SetThreadGroupAffinity`；失败按「继续运行」 | 04 §3；15-win7 §2.1 | 违规 #20（`scheduler.cpp:5677-5687` 仅 `__linux__`） | 近似等价（须论证） |
| 21 | 线程创建 / 栈大小 / 优先级 | `pthread_attr_setstacksize`（已**提交**）；`pthread_setschedparam`（**绝对**优先级） | `CreateThread` + `STACK_SIZE_PARAM_IS_A_RESERVATION`（**保留**大小）；`SetThreadPriority`（相对进程优先级类） | 栈参数语义（保留 vs 提交）；优先级绝对 vs 相对 | `std::thread`；栈大小按「保留」说明；绝对优先级不映射并文档标注 | 04 §3；libuv `src/win/thread.c` | `scheduler.cpp:2313,3343` 用 `std::thread` ✅ | 近似等价（须论证） |

### D. 时间与定时（6 行｜详见 [`05-time.md`](05-time.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 22 | `clock_gettime(CLOCK_REALTIME)` | 纳秒墙钟；受 NTP 调整、可回退 | `GetSystemTimePreciseAsFileTime`（Win8+，<1 µs）/ `GetSystemTimeAsFileTime`（**15.6 ms**） | Win7 精度降到 15.6 ms | 运行时探测 `GetProcAddress(KernelBase!GetSystemTimePreciseAsFileTime)`，失败降级并文档化精度 | CPython `Python/pytime.c:661`；05 §2 | `steady_clock.cpp` 已探测 ✅ | 近似等价（须论证） |
| 23 | `clock_gettime(CLOCK_MONOTONIC)` / QPC | ns 单调；vDSO 免陷入 | `GetTickCount64`（ms、单调、无 49.7 天回绕）/ QPC（100 ns 级，但**跨核/NUMA 可能倒流**） | QPC 非严格单调；频率非固定（10 MHz 或 3.579545 MHz） | `GetTickCount64` 兜底 + QPC 高精度 + **单调性检查**（新值 < 旧值则回退） | CPython `pytime.c:767-800,937-1006`；05 §4 | `steady_clock.cpp:81-100` ✅ | 近似等价（须论证） |
| 24 | `CLOCK_MONOTONIC_RAW` / `CLOCK_BOOTTIME` | RAW 不受 NTP 频率调整；BOOTTIME **含休眠** | 无 RAW 等价；`GetTickCount64` 是 uptime（含休眠）= BOOTTIME | RAW 语义无对应（QPC 不是「raw」） | BOOTTIME → `GetTickCount64`（等价）；RAW → 无替代，声明不支持 | 05 §6 | 未使用 | 不可能等价（须论证） |
| 25 | `nanosleep` | 纳秒精度；`EINTR` 回写剩余时间 | `Sleep`（15.6 ms）/ `CreateWaitableTimerEx(HIGH_RESOLUTION)`（**Win10 1607+**，~0.5 ms） | 精度；无剩余时间回写 | **每次调用一个 timer**（禁止单例）+ 相对时间用负 `QuadPart` + 毫秒向上取整；Win7 退 `timeBeginPeriod(1)` | SDL2 `SDL_systimer.c:41-58`；05 §3 | 违规 #11（`steady_clock.cpp:102-141` timer 是**静态单例** → 并发互相取消、`INFINITE` 可永久挂住） | 近似等价（须论证） |
| 26 | `timeBeginPeriod` 的全局副作用 | 无对应（hrtimer 已是 ns 级） | `timeBeginPeriod(1)` **抬高全系统**定时器频率（功耗↑），必须成对 `timeEndPeriod`；Win10 2004 起 per-process | 全局副作用；不是「本进程精度开关」 | **不默认启用**；优先 `CreateWaitableTimerEx(HIGH_RESOLUTION)`（无副作用） | SDL2 `SDL_systimer.c:84-85`、`include/SDL_hints.h:2146-2151` | **已在 `futex.hpp` 内移除**（`include/go2cpp/platform/futex.hpp:209` 注释明写「这里**不**提升进程定时器分辨率」，原引用 `:211-217` 现为返回语句；其他调用点本轮未逐条核）→ 原「已使用 / bug 待修」判定**过时** | 近似等价（须论证） |
| 27 | `timerfd` | `timerfd_create` → fd，**可进 epoll** | **无**：IOCP/`WSAPoll` 都不能等 timer | 没有 fd 形态；需要辅助线程 | 独立线程 + `CreateWaitableTimer` + `PostQueuedCompletionStatus`；或用 `wait()` 超时参数做粗粒度 | Asio `win_iocp_io_context.ipp:63-80`；05 §5 | 未使用（0 处调用）✅ | 不可能等价（须论证） |

### E. 进程模型（7 行｜详见 [`06-process.md`](06-process.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 28 | `fork` | COW **复制地址空间**；共享 fd 表；子进程从 `fork` 返回处**继续执行下一行** | `CreateProcess` 必须指定**可执行映像**、从入口点开始；**无任何公开 API 能复制调用者地址空间** | 六条差异（[`06-process.md`](06-process.md) §1.4）：地址空间、入口点、句柄继承、线程、锁、缓冲区 | `CreateProcess(自身 exe)` + **显式状态序列化**（env/cmdline/临时文件）+ `STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` | libuv `src/win/process.c`（`uv_spawn`）；06 §3 完整模板 | **已移出**（`proc_win.cpp` 394 行、11 处 `CreateProcessW`，已编入 CMake）；**剩接线**：`DefaultProcessBackend` 未实现（2026-11-11 核实） | 不可能等价（须论证） |
| 29 | `execve/execvp` | `argv` **数组**原样、不经 shell；exec 失败经 CLOEXEC 管道回传 errno | `CreateProcessW(app, cmdline)` 只收**单个命令行字符串**；失败靠 `GetLastError` | 参数模型；引号/反斜杠转义规则；无 CLOEXEC 回传 | 命令行转义（按 `CommandLineToArgvW` 逆规则）+ 句柄继承表；用往返测试验证 | CPython `PC/launcher.c`（`quote()`）、`Modules/_winapi.c` | **已移出**（`proc_win.cpp`）；命令行转义 `QuoteArg` 已有但**未按 MSDN 重写**，往返测试未做（2026-11-11 核实） | 近似等价（须论证） |
| 30 | `waitpid/wait4` | `status` 编码（`WIFEXITED`/`WEXITSTATUS`/`WIFSIGNALED`）；`WNOHANG` 可等任意子进程 | `WaitForSingleObject` + `GetExitCodeProcess`：退出码是**一个 DWORD**，无「被信号杀死」概念 | 状态编码；不能等任意子进程（只能按 `HANDLE`） | `HANDLE` + `WaitForSingleObject`；「被信号杀死」用 `128+signum` 约定并文档化 | 06 §2.2；libuv `src/win/process.c` | **已移出**（`proc_win.cpp`）；**剩接线**（`Wait`/`Query` 未实现）（2026-11-11 核实） | 近似等价（须论证） |
| 31 | `kill(SIGTERM/SIGKILL)` | `SIGTERM` 可捕获/可忽略（优雅关闭）；`SIGKILL` 不可捕获 | 无信号：`GenerateConsoleCtrlEvent(CTRL_BREAK)`（**要求目标有控制台**）；`TerminateProcess`（不可捕获） | 没有通用的「优雅终止」手段 | 命名事件或 IPC 发退出请求 + 超时 `TerminateProcess` | 06 §2.3 | 未实现 #1（`proc.cpp:1335`；`pool.cpp:419`、`audio.cpp:512`） | 近似等价（须论证） |
| 32 | 进程组 / `setsid` / Job | `setpgid`/`setsid`/`kill(-pgid)`；无会话自动清理 | `CreateJobObject` + `AssignProcessToJobObject` + `TerminateJobObject`；`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` 自动清光后代 | 无会话概念；Job 在「杀全组 + 资源限制 + 防僵尸」上**更强** | Job Object（Vista+ 全可用）+ `DETACHED_PROCESS`/`CREATE_NEW_PROCESS_GROUP` | 06 §2.4、§4 | 未实现 #1 | 近似等价（须论证） |
| 33 | `setuid/setgid/setrlimit` | uid/gid 降权；`RLIMIT_NOFILE/AS/CPU` 按进程限制 | 无 uid/gid（ACL + Token）；Job Object 有部分限制（内存/CPU/进程数） | 权限模型完全不同；rlimit 只能部分覆盖 | **显式拒绝**（返回不支持 + 日志）；确需资源限制另走 Job Object | 06 §0；plan §1.3.3 | 未实现 #1（`proc.cpp:729` 的 `ChildRun` 设置段在 Windows 全无效（`_SC_OPEN_MAX` 在 `:1321`）） | 不可能等价（须论证） |
| 34 | `getpid` / `pidfd_open` | `getpid`；`pidfd` 可 epoll 等进程退出 | `GetCurrentProcessId`；进程 `HANDLE` 可 `WaitForSingleObject`（能力等价） | pid 复用时机不同；无 pidfd 形态 | `GetCurrentProcessId` + `HANDLE` 等待；pidfd 代码整体 `#ifdef` 掉 | 06 §0；plan §1.3.3 | `getpid` 多处仅作唯一后缀 ✅ | 等价 |

### F. 内存映射（7 行｜详见 [`07-memory.md`](07-memory.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 35 | `mmap` | 一次调用 = 地址空间 + 物理页（按需缺页） | `VirtualAlloc` **两段式**（`MEM_RESERVE`→`MEM_COMMIT`）；提交粒度 64KB | 一步 vs 两步；`MEM_RESERVE` 后不可访问，必须按需 `MEM_COMMIT` | `VirtualAlloc(MEM_RESERVE)` + 按需 `MEM_COMMIT` | 07 §1；libuv `src/win/fs.c`（文件映射读） | `fiber.cpp:31-90` shim 正确 ✅ | 近似等价（须论证） |
| 35b | `munmap` | `munmap(addr,len)` 可**部分**解除映射 | `VirtualFree(addr, 0, MEM_RELEASE)` 必须整段（`dwSize=0`）；部分释放只能用 `MEM_DECOMMIT`（地址仍保留） | 部分释放的粒度与语义不同（**整段释放时等价，硬约束是 `dwSize=0`**） | `VirtualFree(addr, 0, MEM_RELEASE)`（`dwSize=0`）；部分释放用 `VirtualFree(addr, len, MEM_DECOMMIT)` | 07 §3 | `fiber.cpp:31-90` shim 正确 ✅ | 等价 |
| 36 | `mprotect` | 改页表权限（物理页已存在） | `VirtualProtect` **只能改已提交内存**；对 `MEM_RESERVE` 返回 `ERROR_INVALID_ADDRESS` | 必须先 `MEM_COMMIT` | 先 `VirtualAlloc(MEM_COMMIT)`（容忍 `ERROR_ALREADY_COMMITTED`）再 `VirtualProtect` | 07 §2；本项目 `fiber.cpp:54-66` 已是正解 | ✅ 已处理（growable stack 曾踩过） | 近似等价（须论证） |
| 37 | `madvise` / `mlock` | `MADV_DONTNEED` 只是提示（内容可丢、文件映射下次重读）；`MADV_WILLNEED` 预读；`mlock` 锁定 | `VirtualFree(MEM_DECOMMIT)` **立即释放**（内容丢）；`PrefetchVirtualMemory`（Win8+）；`VirtualLock`（**工作集配额**） | DONTNEED 语义相反（提示 vs 立即）；WILLNEED 在 Win7 无；VirtualLock 有配额 | 不用 DONTNEED 做清缓存；`VirtualLock` 按配额使用并处理失败 | 07 §5；15-win7 §2.4 | 未使用 ✅ | 不可能等价（须论证） |
| 38 | `shm_open` / `MAP_SHARED` | `shm_open("/name")` + mmap；命名空间 `/dev/shm`；手动 `shm_unlink` | `CreateFileMapping(INVALID_HANDLE_VALUE, ..., L"name")` + `MapViewOfFile`；`Local\`（会话内）/`Global\`（全系统）；最后句柄关闭自动销毁 | 命名空间；权限（安全描述符）；生命周期 | `CreateFileMapping`/`MapViewOfFile`；跨会话用 `Global\` 并申请权限 | 07 §4；SQLite `src/os_win.c`（WAL shm） | 未实现 #5（`os/shm.cpp` 空 TU） | 近似等价（须论证） |
| 39 | 大页（`MADV_HUGEPAGE`） | 透明大页，内核**自动**、建议式 | `MEM_LARGE_PAGES`，需 **`SeLockMemoryPrivilege`**（默认仅管理员）；`GetLargePageMinimum()` 取大小 | 建议 vs 强制 + 特权 | 探测 `GetLargePageMinimum()`，失败退普通页，**不要求特权** | 07 §6 | 未使用 ✅ | 近似等价（须论证） |
| 40 | 栈保护 / NX / guard / `sigaltstack` | NX 默认；guard page 由内核维护；栈溢出 `SIGSEGV` + `sigaltstack` 可**扩栈续跑** | NX 默认；`PAGE_GUARD`；`EXCEPTION_STACK_OVERFLOW` 需 `AddVectoredExceptionHandler`；**无 sigaltstack**（异常时栈已耗尽） | 异常分发模型；无备用栈 | VEH 处理 `EXCEPTION_STACK_OVERFLOW`（风险高）或**关闭 growable stack** 并文档化 | 07 §7；plan §1.3.2 | `fiber.cpp:35,1177` 已明确关闭 ✅（诚实） | 不可能等价（须论证） |

### G. 文件与持久化（7 行｜详见 [`03-file-system.md`](03-file-system.md)）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 41 | `open/openat` + `O_*` + `mode` | `O_CLOEXEC/O_NOFOLLOW/O_DIRECTORY/O_APPEND/O_SYNC` 语义齐全；`mode` 是真权限 | `CreateFileW`；`O_NOFOLLOW`→`FILE_FLAG_OPEN_REPARSE_POINT`；`O_DIRECTORY`→`FILE_FLAG_BACKUP_SEMANTICS`；`O_APPEND`→`FILE_APPEND_DATA`（原子）；`mode`→ACL（忽略） | 标志映射；权限模型；CRT 文本模式会做 CRLF 转换 | `OpenMode` → `CreateFileW` 映射；禁止 CRT 文本模式；`mode` 忽略但**必须文档化** | zlib `gzlib.c:87,233-234`；OpenSSL `crypto/bio/bss_file.c:279-296` | 违规 #12（`net_types.hpp:303-334` 把 `O_NONBLOCK/O_DIRECTORY/O_NOFOLLOW/O_SYNC` 全定义 0） | 近似等价（须论证） |
| 42 | `pread/pwrite` | offset 是**参数**、不改文件指针 → **原子** | `ReadFile/WriteFile` + `OVERLAPPED.Offset`（64 位拆两半）→ 原子；**即使句柄非 OVERLAPPED 打开也生效** | 无（`_lseeki64+_read` 才是错的） | `OVERLAPPED.Offset`/`OffsetHigh` + `ReadFile`；EOF 用 `ERROR_HANDLE_EOF` 归一 | libuv `src/win/fs.c:849,1059`；SQLite `src/os_win.c:2392` | 违规 #16（`net_types.hpp:464-486` 用 `_lseeki64+_read` 非原子；原引用 `347-389` 已漂移）；正解样例 `app/resource.cpp:56-103` | 等价 |
| 43 | `rename`（原子覆盖） | **原子替换**；跨目录同 FS 也原子 | `MoveFile` 目标存在即失败；`MoveFileEx(REPLACE_EXISTING + WRITE_THROUGH)` 同卷原子性接近；**跨卷是复制** | 跨卷非原子；不写 `WRITE_THROUGH` 可能丢 | `MoveFileEx` + 同卷校验 + 跨卷**显式报错**（不静默退回拷贝） | SQLite `sqlite.h.in:722-746`（**VFS 无 xRename**，不能抄） | 违规 #13（`atomic_file.cpp:43` 缺 `WRITE_THROUGH`、无同卷校验） | 近似等价（须论证） |
| 44 | `unlink`（打开中的文件） | **立即**从命名空间移除；打开者 fd 继续有效 | 默认共享模式不允许删；需 `FILE_SHARE_DELETE`；删除只是标记、最后句柄关闭才真删；Win10 1709+ `FileDispositionInformationEx(POSIX_SEMANTICS)` 可立即移除 | 时机不同；Win7 无 POSIX 语义 | 分层：POSIX 删除（Win10+）→ `DeleteFile`（配 `FILE_SHARE_DELETE`）→ 关闭后删 + 重试（Win7，SQLite 做法） | libuv `src/win/fs.c:1137`；SQLite `src/os_win.c:4721` | 未实现 #2（`os/file.cpp` 空 TU） | 近似等价（须论证） |
| 45 | `fsync` + **目录 fsync** | 文件 `fsync` = 数据+元数据；**目录 fsync 保证 rename 的目录项落盘** | `FlushFileBuffers` 对文件等价；**对目录句柄失败**（无 API） | 目录级持久性**没有等价物** | 文件用 `FlushFileBuffers`；目录 fsync **显式拒绝 + 文档化**（不学 SQLite 的静默丢弃） | SQLite `src/os_win.c:4732`（目录 `UNUSED_PARAMETER(syncDir)` 静默丢弃） | 未实现 #11 追踪中（`src/distributed/coordinator_snapshot.cpp:225` 的 `#if !defined(_WIN32)` 跳过、`:234` 才是 `fsync(dir_fd)`；原引用 `:204` 已漂移；仍是跳过而非显式拒绝，见 `WindowsCantDo/01-dir-fsync.md`） | 不可能等价（须论证） |
| 46 | 文件锁 `fcntl` / `LockFileEx` | `fcntl(F_SETLK)` 是 **advisory**——不加锁的进程照样读写 | `LockFileEx` 是 **mandatory**——别人读被锁区间直接 `ERROR_LOCK_VIOLATION` | 强制 vs 建议；**锁住的字节不能存数据也不能被读** | 两边都用；文档写明「Windows 上未加锁的第三方工具读不到被锁区间」 | SQLite `src/os_win.c:2851`、`src/os.h:203-216` | 未使用（跨进程互斥方案待定） | 不可能等价（须论证） |
| 47 | `opendir/readdir` + `stat/lstat/symlink/chmod` | 返回 `.`/`..`；`lstat` 不跟随；`S_ISLNK`；`chmod` 设权限 | `FindFirstFile/FindNextFile` **不返回** `.`/`..`；`FILE_FLAG_OPEN_REPARSE_POINT` + `FILE_ATTRIBUTE_REPARSE_POINT`；`chmod` 只有只读位 | `.`/`..` 要自己补；重解析点不止符号链接（还有 junction）；`st_ino` 需 `FILE_ID_INFO` | `FindFirstFile` 封装 + 自补 `.`/`..`；重解析点按 tag 区分；`chmod` 文档化降级 | libuv `src/win/fs.c:1626 fs__opendir`；03 §7 | 未实现 #3（`os/dir.cpp` 空 TU；`tests/os/test_os_dir.cpp` 打印 SKIP） | 近似等价（须论证） |

### H. 诊断与系统信息（8 行）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 48 | `/proc/stat` + `getrusage` | 文本伪文件（jiffies）；`getrusage` 微秒 | `GetSystemTimes`（100 ns）、`GetProcessTimes`、`GetProcessMemoryInfo` | 无统一文本接口；单位不同（jiffies vs 100 ns，µs vs 100 ns） | `GetSystemTimes` + `GetProcessTimes` + `GetProcessMemoryInfo`，字段逐个换算 | plan §1.3.5；`docs/reports/cross-platform-syscall-audit.md` TOP5 | 未实现 #6（`os/monitor/cpu_monitor.cpp:12`、`os/proc.cpp:345,385` 死代码） | 近似等价（须论证） |
| 48a | `getloadavg` | 1/5/15 分钟**可运行队列**长度的指数衰减均值；D 状态任务计入 | **无 load average 概念**（最接近 PDH `\System\Processor Queue Length`，但那是瞬时值） | 指标本身不存在；`uv_loadavg` 恒 0；CPU 使用率衡量「忙」不衡量「排队」，是**另一维度** | **不作为等价项**：`getloadavg()` 返回 `nullopt` + `supports_loadavg()==false`；自适应输入改用 CPU 使用率（**替代方案**，非近似） | 09 §10；libuv 1.53.0 `src/win/util.c:273`（`uv_loadavg` 恒 0）；`WindowsCantDo/04-getloadavg.md` | 未实现 #6（`os/monitor/cpu_monitor.cpp:12`）；已决策见 Q03（`os.md:462`） | 不可能等价（须论证） |
| 48b | `/proc/sys/*` | 内核参数伪文件（`somaxconn`/`rmem_*`/`tcp_*`），**读写即调参** | **无对应文件系统**；注册表只有部分键，多数**需重启**、键名跨版本迁移、无统一命名 | 参数集合不一致；无「读-改-写」原子语义；权限模型不同（管理员 vs root） | 显式 `kPlatformUnsupported` + log；仅部署文档给注册表/`netsh` 手工步骤，**不做运行期调参** | 09 §8；`WindowsCantDo/03-proc-sys.md`；Q06 | 未实现 #6（`os/proc.cpp:159` 探测）；已决策见 Q06（`os.md:1751`） | 不可能等价（须论证） |
| 49 | `/proc/self/maps` | 枚举全部映射（匿名/权限/offset） | `VirtualQuery`（只能枚举**已提交**区间）+ `EnumProcessModules`；匿名映射来源不可得 | 匿名映射无法归属 | `VirtualQuery` 遍历 + 文档明确「匿名映射无法归属」 | plan §1.3.5 | 未实现 #7（`fiber.cpp:3229-3233` 仍 `dl_iterate_phdr`） | 近似等价（须论证：模块/文件映射可解，匿名区用途不可解） |
| 50 | `/proc/<pid>/fd` | 目录符号链接，可枚举**别人**的 fd 及其目标 | **无等价**：`GetFinalPathNameByHandle` 需要先有句柄；`NtQuerySystemInformation` 未文档化 | 无法枚举他人 fd | 未文档化 API（`SystemExtendedHandleInformation`）**不算等价**；或声明不支持 | plan §1.3.5；audit TOP5 | 未实现 #6（`debug/debug_server.cpp:1422,1442`） | 不可能等价（须论证） |
| 51 | `statvfs` / `uname` / `sysconf` | `statvfs` 块信息；`uname` 内核版本；`sysconf(_SC_NPROCESSORS_ONLN/_SC_PAGESIZE/_SC_OPEN_MAX)` | `GetDiskFreeSpaceEx`；`GetVersionEx`（**受兼容性清单影响，会撒谎**）/`RtlGetVersion`；`GetSystemInfo`/`GetActiveProcessorCount`；无 OPEN_MAX 概念 | 版本 API 不可信；无 fd 上限；页大小不保证 4096 | `GetDiskFreeSpaceEx`/`GetNativeSystemInfo`；版本用 `RtlGetVersion`；`OPEN_MAX` 用保守固定值 | 15-win7 §3（禁止用 `GetVersionEx` 判版本）；plan §1.3.2 | `fiber.cpp:356,3315`（页大小）；`proc.cpp:1321`（`_SC_OPEN_MAX`；`ChildRun` 在 `:729`） | 近似等价（须论证） |
| 52 | `inotify` | `inotify_init1` + `inotify_add_watch`，事件 `IN_MODIFY/IN_MOVED_TO` 等 | `ReadDirectoryChangesW`：**只能监控目录**，重命名/覆盖的事件序列不同 | 事件模型；粒度 | `ReadDirectoryChangesW`；或轮询回退（已有） | plan §1.3.6 | 已条件化（`include/go2cpp/config/watch.hpp:134-142`：`:134` 的 `#if defined(__linux__)` 覆盖 `:136` 的 include）—— 原「违规 #15」不成立（R2.6 核实） | 近似等价（须论证） |
| 53 | eBPF | 内核态追踪 syscall/sched/net/futex 延迟 | **无对应**（ETW 只能事件日志，不能挂内核探针程序） | 能力级缺失 | **不构建**该模块（`cmake/Go2CppMonitor.cmake` 已有「仅 /proc 采集」降级路径） | plan §1.3.5 | 未实现 #12（不构建 ✅） | 不可能等价（须论证） |

### I. 构建 / 链接 / 编码 / 路径（6 行）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 54 | `dlopen/dlsym` + **函数**符号默认导出 | `.so`；`RTLD_NOW/LOCAL`；**函数默认进 `.dynsym`**；`dlerror` | `LoadLibraryW`/`GetProcAddress`；`.dll`；函数**默认不导出**，可由 `WINDOWS_EXPORT_ALL_SYMBOLS` 扫目标文件生成 `.def`（**仅函数**）或 `__declspec(dllexport)` 补上；`GetLastError` | 扩展名/搜索路径；导出从「默认全导」变成「白名单」 | `DynamicLibrary` 封装（`LoadLibraryW`+`GetProcAddress`+`GetLastError`）；DLL 侧对函数加导出宏 | plan §1.3.6；OpenSSL（DLL 导出实践）；[`10-build-and-linking.md`](10-build-and-linking.md) §0/§3 | 违规 #14（`media/audio.cpp:602,610` 直调 `::dlopen/::dlsym`） | 近似等价（须论证） |
| 54a | **数据**符号导出（`extern const` 表） | 数据符号与函数一样默认进 `.dynsym`，`dlsym` 可直接取地址 | `WINDOWS_EXPORT_ALL_SYMBOLS` **不导出数据符号**（CMake 文档：Global data symbols must be explicitly exported）；必须 `__declspec(dllexport)` 或 `.def` 的 `EXPORTS name DATA` | 「自动导出」这条路在 PE 上没有等价物；漏声明即 `LNK2001`（本项目 `IEEETable` 三张表实证） | 四条出路：C++17 `inline` 变量（最优）/ 静态库（本项目选择）/ `.def` 手写 `DATA` / `GO2CPP_API` 宏体系 | [`10-build-and-linking.md`](10-build-and-linking.md) §0/§3；`hash/crc32.hpp:184`、`src/hash/crc32.cpp:45-47`；`windows-autopilot.md:25` | `CMakeLists.txt:36` 已开 `WINDOWS_EXPORT_ALL_SYMBOLS`，三张表仍缺导出（`LNK2001`）；本项目选静态库规避 | 不可能等价（须论证） |
| 55 | `LD_PRELOAD` 透明 IO 拦截 | 进程级符号拦截，接管 `read/write/recv/send/poll/nanosleep` → 「阻塞调用变 fiber park」 | **无进程级符号拦截**；只能 IAT/inline hook（可被安全软件拦、对 `GetProcAddress` 动态解析无效） | 架构级：协程化的前提消失 | 放弃透明拦截，业务统一走 `go2cpp::network` 显式 park；IAT hook 只作可选兼容层 | plan §1.3.1；`cross-platform-syscall-audit.md` TOP1 | 未实现 #8（`hook.cpp:64` `#error`；`hook_win32_stub.cpp` enabled 恒 false，方向对但白名单未落地） | 不可能等价（须论证） |
| 56 | UTF-8 / 宽字符 / CRT 文本模式 | UTF-8 字节流；文件名即字节；无 CRLF 转换 | 双 API（`*A` 受代码页影响 / `*W` UTF-16）；CRT 文本模式自动 CRLF↔LF | 编码边界；`*A` 不可靠 | 一律走 `*W` + UTF-8↔UTF-16 显式转换；`_setmode(_fd, _O_BINARY)` | zlib `gzlib.c:316 gzopen_w`；OpenSSL `bss_file.c:279-296` | `path/filepath.cpp` 有 `_WIN32` 词法实现；**未真机验证** | 近似等价（须论证） |
| 57 | 路径分隔符 / 长路径 / UNC | `/`；长度基本无限制 | `\`（多数 API 也收 `/`）；`MAX_PATH=260`，需 `\\?\` 前缀或 longPathAware manifest；UNC `\\server\share` | 分隔符；260 限制；UNC 前缀 | 内部统一 `/`、边界转 `\`；超长路径加 `\\?\`；UNC 单独解析 | plan §1.3.4；`src/path/filepath.cpp:57,204,622,690` | 已有 Windows 分支，**未测 260 边界与大小写冲突** | 近似等价（须论证） |
| 58 | 大小写（敏感 vs 不敏感） | 大小写**敏感**：`a.txt` ≠ `A.txt` | 不敏感（NTFS 默认）：两者**同名** | 可观察行为不同（同名文件被覆盖/读错） | 打开前扫描目录检测大小写冲突并报错（接近等价）；或文档声明不支持同名不同大小写 | plan §1.3.4 | 未处理 | 不可能等价（须论证） |

### J. 信号（3 行）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 59 | `SIGPIPE` | 写已关闭 socket **默认杀进程**；必须 `signal(SIGPIPE, SIG_IGN)` | **无 SIGPIPE**：写已关闭 socket 返回 `WSAECONNRESET`，进程不受影响 | 信号不存在；错误码不同 | `#ifndef _WIN32` 忽略 SIGPIPE；Windows 按 `WSAECONNRESET` 走错误分支 | plan §1.3.2 | 违规 #19（`media/audio.cpp:332` 无守卫） | 近似等价（须论证） |
| 60 | `SIGSEGV` 的**捕获**（AV 可被告知） | `sigaction(SIGSEGV)` 捕获访问违例；处理器可记录/终止进程（`SA_ONSTACK` 与续跑见 #60a） | SEH `EXCEPTION_ACCESS_VIOLATION`(0xC0000005) + `AddVectoredExceptionHandler` 能捕获**同一个事件** | 形态不同：不是信号，是进程内异常分发（可重入、可嵌套）；`siginfo.si_addr` 对应 `ExceptionInformation[1]`；「能捕获」这件事成立 | VEH 捕获 + 转成项目内事件/日志；只做**记录 + 终止**，不做续跑 | [`08-signals.md`](08-signals.md) §2.3、§9.5（※）；MSDN · VectoredExceptionHandler | growable stack 已关闭 ✅（未实现 #15） | 近似等价（须论证） |
| 60a | `SIGSEGV` 的**恢复/续跑** + `SIGCHLD` 异步通知 | `sigaltstack` + `siglongjmp` 在备用栈上从处理器续跑；`SIGCHLD` 异步通知子进程退出 | **无 `sigaltstack`**（异常分发时原栈已耗尽，VEH 跑在耗尽栈上）；**无 `SIGCHLD`**（只有可等待的 `HANDLE` / Job 完成端口） | 恢复路径缺物理基础（没有备用栈可切）；子进程退出是**同步对象**，没有异步信号队列 | 关闭 growable stack（本项目已做）；子进程退出用 `WaitForSingleObject`/Job 通知 | [`08-signals.md`](08-signals.md) §2.5、§3、§9.5；[`07-memory.md`](07-memory.md) §7 | growable stack 已关闭 ✅（未实现 #15） | 不可能等价（须论证） |

### K. 覆盖缺口补充（6 行｜R2.6）

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 61 | PTY / `posix_openpt` 族 | 主/从伪终端对；从端是 tty（termios、窗口大小、`SIGWINCH`） | **ConPTY**（`CreatePseudoConsole`，Win10 1809+）：输入/输出各一个管道，VT 序列流；Win7/Win8.1 **无** | API 形态（句柄+管道 vs fd 对）；无 termios/行规程；无 `TIOCSWINSZ`（用 `ResizePseudoConsole`） | `CreatePseudoConsole` + 2 管道 + `ResizePseudoConsole`；Win7 只能用命名管道模拟（无 VT 解析） | plan §1.3.5；`os/pty.cpp:12-24`（Windows 空分支） | Windows 分支为空 TU（`os/pty.cpp:12-24`）；Linux 实现在 `#else` → **未实现** | 近似等价（须论证） |
| 62 | `mq_open/mq_send/mq_receive` | POSIX 消息队列：命名、按**优先级**出队、`mq_notify` 异步通知、`mq_timedsend/recv` | **无** POSIX mq；最接近「共享内存（`CreateFileMapping`）+ 命名事件/信号量 + 用户态协议」 | 无内核消息队列；优先级/通知要用户态实现；持久化语义不同 | `CreateFileMapping` + `CreateEvent`/`CreateSemaphore` + 环形缓冲协议（或命名管道，单读者） | plan §1.3.5；`os/mq.cpp:12-24`（Windows 空分支） | Linux 已实现（`os/mq.cpp`，`::mq_open` 在 `:185`）；Windows 分支空 TU（`:12-24`）→ **未实现** | 近似等价（须论证） |
| 63 | `AF_UNIX` | 流/数据报 Unix socket；路径名或**抽象命名空间**；`SO_PEERCRED` | Win10 1803+ 支持 `AF_UNIX`（`SOCK_STREAM`，路径名）；Win7/Win8.1 **无**；无抽象命名空间；无 `SO_PEERCRED` | 版本门槛；无抽象命名空间；凭据获取不同 | Win10 1803+ 直接用 `AF_UNIX`；旧版本退 loopback TCP + 令牌握手，或命名管道 | 15-win7 §2.3；02 §7 | 已 `#if` 条件化（15 §5） | 近似等价（须论证） |
| 64 | `SIGINT` | 终端 `Ctrl-C` → `SIGINT`（可捕获） | `CTRL_C_EVENT` → CRT 投递 `SIGINT` | 无（投递线程不同：CRT 在新建线程上跑处理器） | `SetConsoleCtrlHandler` + CRT `signal(SIGINT)` | 08 §2.1 | `client_main.cpp:249`、`server_main.cpp:219` 已注册（08 §7） | 等价 |
| 65 | `SIGALRM` | `alarm()`/`setitimer()` 到期投递信号；打断系统调用（`EINTR`） | **无**进程级单次闹钟；`SetWaitableTimer`/`CreateTimerQueueTimer` 是**对象** | 无 `EINTR`；超时只能用返回值/事件表达 | `CreateWaitableTimer` + 等待/回调；调用方改成检查超时返回值 | 08 §2.6 | 未使用 | 不可能等价（须论证） |
| 66 | `SIGHUP` | 终端挂断 → `SIGHUP` | `CTRL_CLOSE_EVENT`（只在控制台程序、关窗口/注销时；约 5 秒窗口） | 触发条件窄；处理器返回即终止；服务收不到 | `SetConsoleCtrlHandler` 处理 `CTRL_CLOSE`；服务用 `SERVICE_CONTROL_STOP` | 08 §2.7 | 未使用 | 近似等价（须论证） |


---

## 2. 「不可能等价」清单（19 项）

> 每项给**一句话核心论据**；「论证位置」是可点开的完整模板（[`00-method.md`](00-method.md) §3.3 六段式）。
> 判定「不可能」的前提是**四步法走完**（官方 API → 三个参考项目 → SDK 头文件 → demo），不是「没找到」。

| # | 能力 | 为什么不可能（核心论据） | 最接近的替代 | 严格论证位置 |
|---|---|---|---|---|
| 1 | `epoll` | 「注册兴趣位 + 一次 `wait` 返回**就绪**列表」是内核就绪模型；IOCP 只有「投递的 op 完成了」，兴趣集/水平边缘触发/`ONESHOT`/`poll()` 探测都不存在；AFD 与 `WSAEventSelect` 只覆盖 socket 子集 | IOCP 三件套（`CreateIoCompletionPort`/`GetQueuedCompletionStatus`/`PostQueuedCompletionStatus`）**替换**就绪模型；`WSAPoll` 仅作退化 | [`01-io-model.md`](01-io-model.md) §1/§6.6 |
| 11 | `SO_REUSEPORT` | 「内核按流哈希分发到多个监听 socket」是内核行为，用户态分发无法复制其**同一时刻的公平性与无锁性** | `SO_REUSEADDR` + 用户态 flow hash 单接收线程派发；或 `ENOTSUP` | [`02-socket.md`](02-socket.md) §4.2 |
| 24 | `CLOCK_MONOTONIC_RAW` | 「不受 NTP 频率调整的原始计数器」不存在对应物：`GetTickCount64` 是 uptime，QPC 会被校准 | BOOTTIME 部分用 `GetTickCount64`；RAW 声明不支持 | [`05-time.md`](05-time.md) §6 |
| 27 | `timerfd` | Windows 没有「可被 IO 多路复用等待的定时器 fd」——IOCP 与 `WSAPoll` 都不接受 timer 句柄 | 独立线程 + `CreateWaitableTimer` + PQS；或用 `wait()` 超时 | [`05-time.md`](05-time.md) §5 |
| 28 | `fork` | Windows 进程创建**必须指定映像并从入口执行**，无任何公开 API 能复制调用者地址空间；COW 语义不可模拟 | `CreateProcess(自身)` + 状态序列化 + 显式句柄继承 | [`06-process.md`](06-process.md) §3（六段式全文） |
| 33 | `setuid/setgid/setrlimit` | 权限模型是 ACL+Token，不是 uid/gid；rlimit 的「按进程」语义只能由 Job 部分覆盖 | 显式拒绝；资源限制另走 Job Object | [`06-process.md`](06-process.md) §0/§4 |
| 37 | `madvise(MADV_DONTNEED/SEQUENTIAL)` | Linux 是「**提示**内核可丢弃、内容仍可从文件重读」；Windows 只有「立即 decommit（内容丢）」 | `FlushViewOfFile` + `UnmapViewOfFile` + 重新映射（代价大）；建议不用它清缓存 | [`07-memory.md`](07-memory.md) §5 |
| 40 | `SIGSEGV` + `sigaltstack`（growable stack） | Windows 异常分发时**运行时栈已耗尽**，没有备用栈（sigaltstack）机制；VEH 扩栈做不到可靠 | 关闭 growable stack（本项目已做）；VEH 兜底（风险高） | [`07-memory.md`](07-memory.md) §7；[`08-signals.md`](08-signals.md) §3 |
| 45 | 目录 `fsync` | Windows **没有**对目录句柄的持久化 API（`FlushFileBuffers` 对目录失败），`rename` 的目录项落盘无法保证 | `MoveFileEx(WRITE_THROUGH)` 缩小窗口 + **显式拒绝** `SyncDirectory` | [`03-file-system.md`](03-file-system.md) §5.2 |
| 46 | 文件锁 advisory 语义 | `LockFileEx` 是 **mandatory**——没有「加了锁但别人仍能读写」的模式；且锁住的字节不可读写 | 两边都用同一套锁协议；文档写明第三方工具会失败 | [`03-file-system.md`](03-file-system.md) §6 |
| 48a | `getloadavg` | Windows **没有 load average 概念**：没有「可运行队列长度的 1/5/15 分钟指数衰减均值」，也没有 D 状态；`uv_loadavg` 恒 0（libuv 1.53.0 `src/win/util.c:273`）；PDH `\System\Processor Queue Length` 是**瞬时**队列且要两次采样 | `getloadavg()` 返回 `nullopt` + `supports_loadavg()==false`；自适应输入改用 **CPU 使用率**（`GetSystemTimes` 差分）——那是**替代方案**，不是近似 | [`09-diagnostics.md`](09-diagnostics.md) §10；`WindowsCantDo/04-getloadavg.md` |
| 48b | `/proc/sys/*` | Windows 没有内核参数伪文件系统；注册表只有部分键、多数需**重启**生效、键名跨版本迁移，且没有「读-改-写」的统一命名与原子语义 | 显式 `kPlatformUnsupported` + log；注册表/`netsh` 调参只进部署文档，不做运行期调参 | [`09-diagnostics.md`](09-diagnostics.md) §8；`WindowsCantDo/03-proc-sys.md` |
| 50 | `/proc/<pid>/fd` | 无法枚举**其他进程**的句柄表：公开 API 没有；`NtQuerySystemInformation` 未文档化（随版本变、可能被拦） | 只能枚举自身（`GetFinalPathNameByHandle`）；或声明不支持 | plan §1.3.5（「需适配」→ 本章收敛为不可能） |
| 53 | eBPF | Windows 没有「加载内核探针程序」的能力；ETW 是事件日志，不能挂 eBPF 程序 | 不构建该模块，能力关闭并文档标注 | plan §1.3.5（「无需适配：不构建」） |
| 54a | 数据符号导出（自动） | `WINDOWS_EXPORT_ALL_SYMBOLS` 只扫函数、**不导出数据符号**；PE 没有「数据符号默认自动导出」的等价机制，必须逐符号 `dllexport` 或 `.def DATA` | C++17 `inline` 变量 / 静态库 / `.def` 手写 `DATA` / `GO2CPP_API` 宏体系 | [`10-build-and-linking.md`](10-build-and-linking.md) §0/§3 |
| 55 | `LD_PRELOAD` 透明拦截 | Windows 无「进程级符号拦截」机制；IAT hook 覆盖不了 `GetProcAddress` 动态解析，且可被安全软件拦截 | 业务走 `go2cpp::network` 显式 park；IAT hook 仅可选层 | [`10-build-and-linking.md`](10-build-and-linking.md) §2（LD_PRELOAD 架构级不可能）；plan §1.3.1 |
| 58 | 大小写敏感 | 大小写不敏感是 **NTFS 的存储语义**，不是某个 API 的参数；无法让 Windows 变敏感 | 打开前扫目录检测冲突并报错；或文档声明限制 | plan §1.3.4（原判「无需适配」，本章改判） |
| 60a | `SIGSEGV` 的恢复/续跑 + `SIGCHLD` 事件模型 | 无进程信号：SEH/VEH 是异常、`HANDLE` 是同步对象；没有「异步信号 + 信号队列」这一层；且**没有备用栈**（`sigaltstack` 无对应），异常时无法续跑 | VEH + `WaitForSingleObject`/Job 通知；关闭 growable stack | [`08-signals.md`](08-signals.md) §2.5（SIGCHLD 无信号）+ §3（sigaltstack 无等价）+ §9.5；plan §1.3.2 |
| 65 | `SIGALRM` | `alarm()/setitimer()` 是「到期向进程投递信号、可打断系统调用（`EINTR`）」；Windows 定时器是**对象**，没有进程级单次闹钟，也没有可打断的 `EINTR` | `CreateWaitableTimer` + 等待/回调；调用方改成检查超时返回值 | [`08-signals.md`](08-signals.md) §2.6 |

> **两项论证已在本目录落笔**（2026-11-09 补齐）：`LD_PRELOAD` 见 [`10-build-and-linking.md`](10-build-and-linking.md) §2；
> `SIGSEGV`/`SIGCHLD`/`sigaltstack` 见 [`08-signals.md`](08-signals.md) §2.5 与 §3。
> 早期版本曾标注「论证在 plan」，是因为这两章当时尚未写完——现已在章节内给出完整论证（六段式模板）。

---

## 3. 「本项目必须重做」清单（20 项，含 1 项已条件化）

> 来源：`docs/reports/windows-semantics-audit.md` §2 的 **20 项违反**（审计 HEAD `892950c`）。「主表 #」列指向第 1 节的对应行。

| # | 违反项 | 文件:行（audit 原文） | 违反点 | 主表 # | 重做动作 |
|---|---|---|---|---|---|
| 1 | epoll | `io_backend_wsa_poll.cpp:88-129` | 只轮询前 N 个 fd；10 ms 空转 | 1 | 游标轮转窗口 + loopback socket 自唤醒（或直接上 IOCP） |
| 2 | eventfd | `wake_event.cpp:44-51` | 用 `CreateEventW`，`WSAPoll` 等不了 `HANDLE` | 3 | reactor 用 `WSACreateEvent`+`WSASetEvent`；completion 用 PQS |
| 3 | socket/close | `p2p/transport.cpp:78,106`、`udp_batch.cpp:179,209` | 仍 `int fd` + `::close` | 4 | 改 `SocketHandle`(`intptr_t`) + `closesocket` |
| 4 | SO_REUSEADDR | `socket.cpp:2172` 等 8 处直调 | `static_cast<int>(fd)` 截断 64 位 SOCKET | 4/10 | `SetReuseAddr` 签名改 `intptr_t`；8 处全部走封装 |
| 5 | SO_REUSEPORT | `udp_batch.cpp:201` | 无平台分支 → Windows 编译失败 | 11 | 加平台分支，或直接 `ENOTSUP` |
| 6 | shutdown | `socket.cpp:806-810` | 直接转发 `how`；`SHUT_*` 在 SDK 无定义 | 9 | `net_types.hpp` 补 `SHUT_*` = `SD_*` |
| 7 | accept4 | `socket.cpp:614-623` | 按 `errno==EAGAIN/EINTR` 判定 | 4 | 改 `platform::LastSocketErrorCode()` |
| 8 | sendfile/splice | `socket.cpp:2018-2025`；`relay/splice_pipe.cpp` | ENOSYS；relay 无 Windows 分支 | 13 | `TransmitFile`；relay 用户态拷贝并重测吞吐 |
| 9 | errno | `socket.cpp:652/978/1010/1189` | 仍读 `errno`（WSA 错误域读不到） | 12 | 全改 `platform::LastSocketErrorCode()`；WSA→errno 表上移公共头 |
| 10 | futex | `channel.cpp:196-229`、`futex_mutex.hpp:117-161` | `std::mutex+CV`（审计时全仓无 `WaitOnAddress`） | 14 | 剩余 `futex_mutex.hpp:117-161` 单独重写（它依赖 `FUTEX_WAKE` 返回值） |
| 11 | nanosleep | `steady_clock.cpp:102-141` | timer 是**静态单例** → 并发互相取消、可能永久挂住 | 25 | 每调用/每线程建 timer，或 `Sleep` + `timeBeginPeriod(1)` |
| 12 | open 标志 | `net_types.hpp:303-334` | `O_NONBLOCK/O_DIRECTORY/O_NOFOLLOW/O_SYNC` 全定义 0 | 41 | `CreateFileW` + 对应 `FILE_FLAG_*`，不得归零 |
| 13 | rename 原子替换 | `atomic_file.cpp:43` | 缺 `MOVEFILE_WRITE_THROUGH`、无同卷校验 | 43 | 补 `WRITE_THROUGH`；跨卷报错 |
| 14 | dlopen/dlsym | `media/audio.cpp:602,610` | 直调 `::dlopen/::dlsym` | 54 | `LoadLibraryW`+`GetProcAddress`，扩展名按平台 |
| 15 | inotify | `config/watch.hpp:134-142` | **已条件化**：`:134` 的 `#if defined(__linux__)` 覆盖 `:136` 的 include；原「无条件」不成立（R2.6 核实） | 52 | **无需重做** |
| 16 | pread/pwrite | `net_types.hpp:347-389` | `_lseeki64+_read` **非原子** | 42 | `ReadFile/WriteFile` + `OVERLAPPED.Offset`（样例 `app/resource.cpp:56-103`） |
| 17 | sendmsg 族（新增遗漏） | `socket.cpp:960-997/1225-1229/1300-1304` | 返回 `ENOSYS` → **P0-1** | 6/7/8 | `WSASendMsg`/`WSARecvMsg`；批量循环 + 部分成功语义 |
| 18 | mprotect | `fiber.cpp:31-90` | 审计核对项：`:54-66` 已补 `MEM_COMMIT` | 36 | **无需重做**（此处仅留档） |
| 19 | SIGPIPE | `media/audio.cpp:332` | 无 `#if !defined(_WIN32)` 守卫 | 59 | 补守卫 |
| 20 | 绑核 | `scheduler.cpp:5677-5687` | 仅 `__linux__` | 20 | 文档标可选；如需用 `SetThreadGroupAffinity` |

### 3.1 重做顺序（照 audit §5 的 P0 → P1）

| 序 | 项 | 对应 |
|---|---|---|
| 1 | `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` | P0-1（主表 #6/#7/#8） |
| 2 | `os` 进程层死代码移出 + file/dir 最小实现 | P0-2（#28~#34、#44、#47） |
| 3 | `io_backend_wsa_poll` 轮转窗口 + loopback 自唤醒（或上 IOCP） | P0-3（#1/#2） |
| 4 | `futex_mutex.hpp` 的 `WaitOnAddress` 重写 | 违规 #10（#14） |
| 5 | `pread` 原子化 + `O_*` 不归零 + `SHUT_*` + errno 域 | 违规 #16/#12/#6/#9 |
| 6 | `SetReuseAddr` 签名 + 8 处直调收口 | 违规 #4（#4/#10） |
| 7 | `atomic_file` 补 `MOVEFILE_WRITE_THROUGH` | 违规 #13（#43） |
| 8 | dlopen 条件化（inotify 已条件化，无需重做） | 违规 #14（#15 已核实） |
| 9 | `steady_clock` timer 单例 → 每调用 | 违规 #11（#25） |

---

### 3.2 常见 API 覆盖缺口（R2.6 自查，补 9 项）

> `CROSS-CHECK-R2.5.md` §5 的自查清单 11 项里只有 2 项（`sendfile`/`splice`）落在主表 #13。
> 其余 9 项按「是否值得单列」处理：**不进主表**（它们是同一族能力的细分或本项目未使用），但必须给判定，不能留白。

| API | 做什么 | Windows 现状 | 判定 | 去处 / 备注 |
|---|---|---|---|---|
| `io_uring` | 共享 SQ/CQ 环的异步 IO 框架（Linux 5.1+） | **无对应**：IOCP 是完成模型但无共享环、无提交队列；API 形态与语义都不同 | **不可能等价**（架构级） | 09 章旁及；本项目不构建（未使用） |
| `epoll_pwait` | `epoll_wait` + **原子**切换信号掩码 | `GetQueuedCompletionStatus(Ex)` 无信号掩码参数（Windows 无信号） | **近似等价** | 掩码参数忽略并文档化；语义等价点在「等待 + 超时」 |
| `vmsplice` | 把用户页**零拷贝**送入管道 | 管道写入一律拷贝（`WriteFile`），无零拷贝路径 | **不可能等价**（性能路径） | 替代：普通 `WriteFile` 拷贝；吞吐需重测 |
| `O_TMPFILE` | 创建**从未命名**的临时文件（`/proc` 可见） | 无等价：`FILE_FLAG_DELETE_ON_CLOSE` 是「关闭即删」，名字在关闭前仍可见 | **近似等价** | 用 `FILE_FLAG_DELETE_ON_CLOSE`；差异写进 API 文档 |
| `RENAME_EXCHANGE` | **原子交换**两个路径 | `MoveFileEx` 只能覆盖/移动，无交换；`ReplaceFile` 也不是交换 | **不可能等价** | 替代：两次 rename + 外部锁（非原子，须显式告知） |
| `fallocate` | 预分配物理块 / 打洞（`PUNCH_HOLE`） | 预分配可用 `SetFileValidData`（需特权）或 `SetEndOfFile`（不保证物理块）；**打洞无等价** | **近似等价**（打洞部分不可能） | 预分配按需使用；打洞显式拒绝 |
| `fadvise` | 访问模式提示（`DONTNEED`/`WILLNEED`/`SEQUENTIAL`） | 无对应；`PrefetchVirtualMemory` 只对**映射**生效 | **不可能等价**（提示语义无对应） | 不实现；调用方不得依赖提示生效 |
| `mbind` / `set_mempolicy` | NUMA 内存节点绑定策略 | 只能选 processor group（`SetThreadGroupAffinity`），**不能绑内存节点** | **不可能等价** | 不实现；多路机器上内存局部性不可控 |
| `rt_sigqueueinfo` | 带 `siginfo_t` 的**排队**信号投递 | 无信号、无信号队列 | **不可能等价** | 用 IPC 消息替代；信号语义不模拟 |

> **口径**：以上 9 项与主表 71 行不重复计数；它们回答的是「为什么主表没有这一行」，避免「没见过 = 已覆盖」的误判。

## 4. 变更记录

> 规则：[`README.md`](README.md) §6 第 3 条——判定变更必须写「谁、何时、为什么改判」。

| 时间 | 项 | 原判定（出处） | 新判定 | 理由 | 依据 |
|---|---|---|---|---|---|
| 2026-11-09 | 本章初版（60 行） | — | — | 合并 10 章 + 48 类调查表 + audit 4 项遗漏，去重后成表 | 本文件 §1 |
| 2026-11-09 | `SO_REUSEPORT` | 「需适配：退化 SO_REUSEADDR + 用户态分发」（plan §1.3.1） | **不可能等价** | 用户态分发复制不了「内核按流哈希分发」的公平性与原子性；退化方案可观察行为不同 | [`02-socket.md`](02-socket.md) §4.2 |
| 2026-11-09 | 目录 `fsync` | 「no-op + 注释说明」（plan §1.3.4） | **不可能等价** | 持久性契约的实质弱化，不能静默 no-op；必须显式拒绝 + 文档化 | [`03-file-system.md`](03-file-system.md) §5.2 |
| 2026-11-09 | 文件锁 | 三档外措辞（03 §6 原稿） | **不可能等价** | 三档里没有这一档（第四档非法）；mandatory 无法退化为 advisory | [`03-file-system.md`](03-file-system.md) §6 |
| 2026-11-09 | `madvise(MADV_DONTNEED)` | 三档外措辞（07 §5 原稿） | **不可能等价** | 「提示可丢、内容仍在」与「立即释放、内容丢」是语义相反，不是精度差异 | [`07-memory.md`](07-memory.md) §5 |
| 2026-11-09 | `/proc/<pid>/fd` | 「需适配：重写采集层」（plan §1.3.5） | **不可能等价** | 唯一可行路径是未文档化 API，按 [`00-method.md`](00-method.md) 不能算等价 | plan §1.3.5 |
| 2026-11-09 | 大小写敏感 | 「无需适配（代码已存在）」（plan §1.3.4） | **不可能等价** | 原判只看了「路径词法已适配」，漏了 NTFS 存储语义；同名冲突是真差异 | plan §1.3.4 |
| 2026-11-09 | `sendmmsg/recvmmsg` | 「无等价物」（audit 列入新增遗漏） | **近似等价** | 循环调用能保持「一包一消息 + 部分成功」语义，只是性能不同 | [`02-socket.md`](02-socket.md) §2.1 |
| 2026-11-09 | §6 的 6 项原存疑结论 | 6 项原标「待核」 | **5 项已确认、1 项实测受限**；主表判定不变（2026-11-10 复核：结论仍然成立） | 逐项复核实现代码、SDK 头、MinGW 头、参考源码；大小写扫描做了一万文件实测 | 本文件 §6 |
| 2026-11-09 | **R2.6 全表对齐** | 三档外措辞（第四档与非三档简写，完整清单见 `CROSS-CHECK-R2.5.md` §6） | 统一为 `等价` / `近似等价（须论证）` / `不可能等价（须论证）` | 三档是唯一合法判定；第四档会让「补偿手段」消失 | `CROSS-CHECK-R2.5.md` §1/§6；各章 §0 |
| 2026-11-09 | `munmap` | 与 `mmap` 合并判「近似等价」 | **等价**（`dwSize=0` 前提；`mmap` 单列仍近似等价） | 整段释放的可观察语义一致，`dwSize=0` 是硬约束而非语义差异 | 07 §3；本表 #35/#35b |
| 2026-11-09 | 主表补 6 行 + 拆 1 行 | 60 行未覆盖 PTY/`mq_open`/`AF_UNIX`/`SIGINT`/`SIGALRM`/`SIGHUP` | **67 行** | 覆盖缺口必须补；判定按 08/15 章结论 | 13 §5；08 §2；15 §2.3 |
| 2026-11-09 | `timeBeginPeriod` | 「未使用 ✅」 | **已使用且未配对 `timeEndPeriod`（代码 bug 待修）** | `futex.hpp:211-217` 动态解析 winmm 后调用 `(1)`；全局副作用持续到进程退出 | `futex.hpp:84/211-217`；05 §7 |
| 2026-11-09 | `inotify` 违规 #15 | 「无条件 include」 | **已条件化，不构成违规** | `watch.hpp:134` 的 `#if defined(__linux__)` 覆盖 `:136` | `include/go2cpp/config/watch.hpp:134-142` |
| 2026-11-09 | 8 处失效行号 | `socket.cpp:1365-1369`/`:1516`、`proc.cpp:1090`、SQLite `os_win.c:2626`、`10 §2.4` | `:2018-2025`/`:2172`、`:1321`（`ChildRun` `:729`）、`:4732`、`10 §2` | 逐处 `read` 核实；03 §10 的 4732 原文已正确 | 本表 §3 / §2 对应行 |
| 2026-11-09 | **R4 拆 2 处合并行** | `#54` 合并判「近似等价」、`#60` 合并判「不可能等价」（67 行口径） | **`#54`/`#54a`、`#60`/`#60a` 各拆两行；总数 69 行（10/43/16）** | 合并行里混了两个判定不同的能力，与 08/10 章原始判定冲突：`SIGSEGV` 捕获 vs 续跑、函数导出 vs 数据符号导出 | [`08-signals.md`](08-signals.md) §9.5；[`10-build-and-linking.md`](10-build-and-linking.md) §0/§3 |
| 2026-11-09 | **R5 判定收敛（8 处对齐）** | `epoll` 近似 / `sendmsg` 等价 / `getloadavg` 近似 / `/proc/sys` 无行 / `splice`（`include` 判不可能）/ `inotify`（`include` 判不可能）/ `/proc/self/maps` 无括注 / 文件锁（`storage` 无判定档） | `epoll` **不可能等价**（替代 IOCP）、`sendmsg` **近似等价**、`getloadavg` **不可能等价**（拆 #48a）、`/proc/sys` 补行 **#48b 不可能等价**、`splice` 统一 **近似等价**、`inotify` 统一 **近似等价**、`/proc/self/maps` 加括注（模块/文件映射可解，匿名区用途不可解）、`storage` 补 **不可能等价** | 三档是唯一合法判定：就绪 vs 完成不是精度差；`WSASendMsg` 要运行期取指针且失败要降级；Windows 无 load average（CPU 使用率是**替代方案**不是近似）；`/proc/sys` 无文件系统；`splice` 的用户态拷贝保住数据语义、丢的是零拷贝（性能）；`ReadDirectoryChangesW` 只到目录级；`LockFileEx` 是 mandatory | `01 §1/§6.6`、`02 §2.1`、`09 §8/§10`、`include` §3.5/§7.1、`storage` §5.4 |
| 2026-11-09 | `getloadavg` 拆行 | #48 合并行判「近似等价」（笼统） | **#48（`/proc/stat`+`getrusage`）近似等价 / #48a（`getloadavg`）不可能等价** | 合并行里两个判定不同；「CPU 使用率替代」是替代方案，不构成近似 | 本表 §0/§1-H/§2；`09-diagnostics.md` §10；[`Q03`](../platform_diff_P0_questions/Q03-loadavg.md) |

---

## 5. 与 48 类调查表的覆盖对照

> 不是一一对应：**网络/杂项有合并，内存/时钟/信号有拆分**。下表给落点，不强行凑数。

| 来源 | 条数 | 在本表的落点 | 合并 / 拆分说明（行数） |
|---|---|---|---|
| plan §1.3 网络 | 14 | #1~#13 | 13 行（`TCP_NODELAY` 并入 #4） |
| plan §1.3 线程/内存/时间 | 9 | #14~#27、#35~#40 | 20 行（线程 8 + 时间 6 + 内存拆 6） |
| plan §1.3 进程 | 7 | #28~#34 | 7 行（`pidfd` 并入 #34） |
| plan §1.3 文件 | 7 | #41~#47、#56~#58 | 10 行（路径/长路径/大小写拆 3 行） |
| plan §1.3 诊断/系统信息 | 6 | #48~#53 | 6 行（`/proc/self/exe` 并入 #51；PTY 原表未列，R2.6 补 #61） |
| plan §1.3 杂项 | 5 | #54、#54a（其余并入 #22/#27/#41/#52） | 2 行（`dlopen` 与数据符号拆两行） |
| **48 类小计** | **48** | **#1~#54、#56~#58** | **57 行**；扣除 audit 遗漏的 3 行后，48 类净落点 **54 行** |
| audit §0 新增遗漏 | 4 族 | #6~#8 | 3 行（`sendmsg`/`recvmsg` 各 1；`sendmmsg`+`recvmmsg` 合并 1） |
| 本表补充（48 类未列） | — | #55、#59~#60a | 4 行（`LD_PRELOAD`、`SIGPIPE`、`SIGSEGV` 捕获、`SIGSEGV` 续跑/`SIGCHLD`） |
| **R2.6 覆盖缺口补充** | — | #61~#66 + #35b | 7 行（PTY/`mq_open`/`AF_UNIX`/`SIGINT`/`SIGALRM`/`SIGHUP` + `munmap` 拆行） |
| **合计** | — | **71 行** | **54 + 3 + 3 + 7 = 67**，R4 拆 2 行（#54/#60）→ **69**；R5 拆 1 行（#48→#48/#48a）+ 补 1 行（#48b）→ **71**（R2.5 口径为 60 行） |

> 去重原则：同一 Windows API 服务多个 Linux 调用时**可以合行**（如 `SRWLOCK` 同时服务 mutex 与 rwlock），
> 但**差异不同就必须分行**（mutex 是递归性、rwlock 是写饥饿）；**判定不同绝不合并**（`SO_REUSEADDR` 近似等价 / `SO_REUSEPORT` 不可能等价）。

---

## 6. 核实结果（原存疑清单逐项复核，2026-11-09）

> 原 6 项全部复核完毕：**5 项已确认**（#1/#2/#3/#4/#6）、**1 项已实测但方法受限**（#5）。
> 每项都给可 `read` 到的依据；只剩「Windows 真机运行时」未闭环（#1 的批量收发、#3 的返回值跨版本）。

| # | 项 | 结论 |
|---|---|---|
| 1 | `sendmsg` 族在 Windows 的实现 | ✅ **已确认：已实现**（原 `ENOSYS` 已消除） |
| 1′ | 上述路径的**运行时**行为 | ❓ **仍未知**：仓库无 Windows demo/CI 记录 |
| 2 | `WSASendMsg` 在 Win7 的可用性 | ✅ **已确认**：编译期与 MSDN 均 Vista+，且降级兜底 |
| 3 | `WaitOnAddress` 跨版本 | ✅ **已确认**：动态解析 + Win7 有界退避，差异已被「先比较」吸收 |
| 4 | MinGW-13 的 `winsock2.h` 是否暴露 `SHUT_*` | ✅ **已确认：不暴露**，宏映射层必须保留 |
| 5 | 大小写不敏感扫描的代价 | 🟡 **已实测（Python 层）**：万文件 5.89 ms → 结论是别扫目录 |
| 6 | libuv / Asio 行号 | ✅ **已确认**，另有两处措辞/入口标注需修正 |

**逐项依据**

1. **`sendmsg` 族（已实现）**——`send_impl` 走 `WSASendMsg`，指针经 `WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` 进程级缓存；provider 回 `WSAEOPNOTSUPP` 时退 `WSASendTo`（多段先合并成**一个**数据报，保消息边界）/`WSASend`；`recv_impl` 把 `WSAEMSGSIZE` 归一成「成功 + `MSG_TRUNC` + 已复制字节数」。依据 `src/network/socket.cpp:1461-1495`（`send_impl`）、`:410-492`（`SendMsgOnce`）、`:310-346`（指针解析）、`:1521-1552`（`recv_impl`）。主表 #6 旧的 `:1458` 已漂移到 `:1461`（R2.6 已同步；只影响行号，判定不变）。
   **仍未知**：运行时批量收发与截断——仓库无 Windows demo/CI 记录；待 [`14-verification-playbook.md`](14-verification-playbook.md) 的对照测试。
2. **Win7 的 `WSASendMsg`**——SDK 头把 `LPFN_WSASENDMSG`/`WSAID_WSASENDMSG` 放在 `#if(_WIN32_WINNT >= 0x0600)` 内；[MSDN · WSASendMsg](https://learn.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-wsasendmsg) 最低客户端 Vista（桌面）/8.1（UWP）；Win7 = 0x0601。即便 provider 不给指针，代码走降级、**不返回 `ENOSYS`**——可用性不再是正确性风险。依据 `D:\Windows Kits\10\Include\10.0.19041.0\um\mswsock.h:438`（守卫）、`:510`（`LPFN_WSASENDMSG`）、`:519`（`WSAID_WSASENDMSG`）。
3. **`WaitOnAddress` 跨版本**——`KernelBase.dll → kernel32.dll` + `GetProcAddress` 惰性解析，三入口缺一即整体不可用；Win7 无导出 → `wait_on_address == nullptr` → `FutexSpinWait`（64×`YieldProcessor` + 256×`Sleep(0)` + `Sleep(1)`），**不退回 `std::mutex`**；「比较失败却返回 TRUE」的实测差异被「用户态先比较」吸收，返回 FALSE 时仍按 `GetLastError` 区分 `ERROR_NOT_FOUND`/`ERROR_TIMEOUT`。依据 `include/go2cpp/platform/futex.hpp:185-222`（解析）、`:302-304`（降级）、`:306-317`（先比较）、`:330-337`（错误码区分）、`:350-372`（`FutexSpinWait`）。跨版本只剩**唤醒延迟**不同（性能，不是正确性）。
4. **MinGW 的 `SHUT_*`**——`winsock2.h` 全文 0 次 `SHUT_RD`，`ws2tcpip.h` 也没有；只有 `SD_RECEIVE/SD_SEND/SD_BOTH`（0/1/2）。工具链 GCC 13（`usr/bin/x86_64-w64-mingw32-gcc-13-*`）+ mingw-w64 运行时 v11（`_mingw_mac.h:14`）。依据 `~/mingw-root/usr/x86_64-w64-mingw32/include/winsock2.h:403-405`（WSL 内读；`\\wsl$` 访问不到 `/home`）、「`grep -c SHUT_RD` = 0」。→ 主表 #9「等价」成立，但 audit 违规 #6 的 `SHUT_* = SD_*` 宏层**不能删**。
5. **大小写扫描代价**——D: NTFS、10000 文件、`os.scandir`（底层 `FindFirstFileW`，含 Python 对象构造）、5 轮中位：纯遍历 **4.95 ms**（0.495 µs/文件）；遍历 + `casefold` + dict 冲突统计 **5.89 ms**（+0.94 ms，约 +19%）；冷首扫 6.53 ms。→ 「每次 open 前扫全目录」= 给单次 open 加 O(N)（万文件约 5 ms），不可接受；应改为「打开后 `GetFinalPathNameByHandleW` 回读真实名、只比最后一段」O(1)。全目录扫描只留给批量一致性检查。**方法局限**：Python 层数据，未做 C++ 端到端；主表 #58 判定不变，方案按此细化。
6. **参考行号**——Asio `:437` = `GetQueuedCompletionStatus`；`:311` = `post_deferred_completion` 里的 `PostQueuedCompletionStatus`（[`12-reference-projects.md`](12-reference-projects.md) 写「PQS 唤醒」，准确说是「deferred completion 入队」）；`:353-367` = `on_pending` 的 `ready_` 握手（`InterlockedCompareExchange(&op->ready_, 1, 0)`）。libuv `process.c:899` = `uv_spawn` 入口、`:1132` = `CreateProcessW`；[`08-signals.md`](08-signals.md) 引的 `:1194` 是 `uv_spawn` 内的 `RegisterWaitForSingleObject`（内容对、入口应标 `:899`）。依据 Asio `win_iocp_io_context.ipp:311/353-367/437`、libuv `src/win/process.c:899/1132/1194`。

> **对主表的影响**：60 行判定**一条都不改**。#6~#8 的「等价/近似等价」实现已存在；#9 的 `SHUT_*` 宏层仍需保留；#58 判「不可能等价」不变，只是 §1 的「打开前扫描目录」按第 5 项换成「打开后回读真实名」——方案细化，不是改判。
> 本章任何「等价」在补完对照测试前仍只是**静态判定**（流程见 [`14-verification-playbook.md`](14-verification-playbook.md)）。
