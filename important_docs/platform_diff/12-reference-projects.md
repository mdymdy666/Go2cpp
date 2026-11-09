# 12 · 参考项目索引

> **定位**：本目录所有「Windows 等价怎么做」的**源码级证据库**——不是博客、不是官方文档，是可 `grep`、可 `read` 的真实代码。
> **用法**：§2 定位「我想知道 X」→ §4 看该项目的关键文件 → §5 决定先读哪个。
> **依据**：[`00-method.md`](00-method.md) §2 第 2 步要求「查三个以上参考项目的实现」。**状态**：9 个项目已落地在 WSL 的 `/tmp/refsrc/`，路径与版本经 `read`/`grep` 核验（见 §1 脚注）。

> **⚠️ 重要事实（2026-11-10 核实）**：`/tmp/refsrc/` 在真机上**已不存在**
> （`/tmp` 下只有 `go2cpp-*` 临时文件；`find / -name '*libuv*'` 0 命中）。
> `third_party/` 只有 `coost`/`go1.23.0`。**因此本文档所有「`文件:函数`」引用
> 都是从下载时的源码树读出来的，当前无法就地复现**——重新下载后行号可能随版本微调。
> 下载方式见本文 §下载方式（`archive.ubuntu.com` pool HTTP 直连）。


## 0. 选型原则

四条硬标准：**① 真的在 Windows 上跑**（有 `src/win/` 或成规模 `_WIN32` 分支，交叉编译不算）；**② 同仓库有两套实现**（能并排对照 `unix` ↔ `win`）；**③ 经生产验证、仍在维护**；**④ 合起来覆盖本项目全部难点**（IO / 文件持久化 / 线程原语 / 时间 / 进程 / 内存 / 诊断 / 构建）。

> **交叉验证法**（[`00-method.md`](00-method.md) §2）：三个项目用同一个 Windows API，那基本就是它；做法**相反**时（如「删除打开中的文件」：libuv 用 `FILE_SHARE_DELETE`，SQLite 用「删除重试」），说明存在真实**实现分歧**，必须写清选择理由，不能随手挑一个。

## 1. 元信息表

| 项目 | 版本 | 本地路径（WSL） | 许可证 | 为什么选它 | 最擅长回答什么问题 |
|---|---|---|---|---|---|
| **libuv** | 1.53.0 | `/tmp/refsrc/libuv-libuv-b2f1760/` | MIT | 唯一在 Windows 上**从零重建「就绪语义」**的工业级事件循环；`src/unix/` 与 `src/win/` 逐文件对应 | 在 IOCP/AFD 上模拟 epoll、跨线程唤醒、UDP 边界、文件 offset 原子性 |
| **SQLite** | 3.8.2 | `/tmp/refsrc/sqlite3-3.8.2/` | Public Domain | VFS 是**显式能力位接口**，`os_unix.c`/`os_win.c` 两套完整实现（13 个 xMethod） | 文件锁（advisory vs mandatory）、删除打开中的文件、目录 fsync 的**差异** |
| **SDL2** | 2.32.4 | `/tmp/refsrc/SDL2-2.32.4/` | zlib | 线程原语与定时器在 Win32 上的**逐函数**映射，且保留 Win7 降级路径 | futex 等价（`WaitOnAddress`）、condvar、semaphore、`timeBeginPeriod` 代价 |
| **curl** | 8.5.0 | `/tmp/refsrc/curl-8.5.0/` | curl（MIT/X 派生） | **全仓库 0 处 `WSAPoll`**，是「不用 WSAPoll 也能等 socket」的活样本 | `WSAEventSelect` 事件循环、`FD_WRITE` 假就绪复位、`socketpair` 替代 |
| **zlib** | 1.3.2 | `/tmp/refsrc/zlib-1.3.dfsg+really1.3.2/` | zlib | 平台分支**极端克制**：Windows 特化集中在 `gzguts.h` 与 `gzlib.c` 两处 | 平台差异怎么收口、二进制文件 IO（`O_BINARY`）、宽字符路径 |
| **libevent** | 2.1.8 | `/tmp/refsrc/libevent-2.1.8-stable/` | BSD-3-Clause | 同时有 epoll 后端与 IOCP 后端，**可并排对照**；Vista+ 原语动态解析 | 两套后端如何共存、旧系统降级、`WSASendMsg` 扩展指针获取 |
| **OpenSSL** | 4.0.3 | `/tmp/refsrc/openssl-4.0.3/` | Apache-2.0 | 大型 C 库在 Windows 上的**文件 IO / 熵源 / 导出**工程实践 | BIO 二进制模式（CRLF 陷阱）、熵源、DLL 符号导出 |
| **CPython** | 3.8.2 | `/tmp/refsrc/Python-3.8.2/` | PSF-2.0 | 钉低 `_WIN32_WINNT` + 手工声明新 API 的**教科书范例** | Win7 兼容策略、时间 API **选择**、WSA 错误码、`FD_SETSIZE` |
| **Boost.Asio** | 1.83（内置 Asio 1.28.2） | `/tmp/refsrc/boost/` | BSL-1.0 | 把 IOCP 当「一等公民」的 C++ 库，`win_iocp_*` 是 IOCP 语义的权威注脚 | IOCP 主循环、`ready_` 握手、PQS 限流、定时器、scatter-gather |

> **版本核验**：`zlib.h:44`（`ZLIB_VERSION "1.3.2"`）、`boost/libs/config/include/boost/version.hpp:22`（`BOOST_VERSION 108300`）、`boost/libs/asio/include/boost/asio/version.hpp:21`（`102802 // 1.28.2`）、`PC/pyconfig.h:139`（`Py_WINVER`）。libuv/SQLite/SDL2 路径沿用 [`README.md`](README.md) §5，且目录可 `read`。

## 2. 按问题找项目

> 逐行回答「我想知道 X 怎么做」。† = 本章直接核验（`read`/`grep` 命中），无 † = 沿用 01–07 章的既有索引。

| 我想知道…… | 查这个项目 | 具体位置（`文件:函数`） |
|---|---|---|
| **IOCP 主循环 / 发起-完成握手 / PQS 限流** | Boost.Asio | `detail/impl/win_iocp_io_context.ipp:437` —— `do_one()`（定义在 `:414`）内的 `::GetQueuedCompletionStatus`；`:353-367` `on_pending()` —— `ready_` 握手（`:355` CAS，完成包先到则补投递）；`:311` `post_deferred_completion()` —— PQS 把 `ready_=1` 的 op 回投；**`stop()` 的唤醒 + 级联限流在 `do_one()` `:507-523`**（`:514` CAS `stop_event_posted_`、`:516` PQS）；`.hpp:266-269` —— `stop_event_posted_` 注释：PQS 耗 non-paged pool，故限流 |
| IOCP 上的定时器 | Boost.Asio | 同上 `:63-80`（独立线程 + `CreateWaitableTimer` + PQS） |
| **在完成端口上模拟「fd 就绪」** | libuv | `src/win/poll.c:77` `uv__fast_poll_submit_poll_req`、`:139` `uv__fast_poll_process_poll_req` † |
| **跨线程唤醒（eventfd 等价）** | libuv / curl | libuv `src/win/async.c:uv__async_notify`（PQS 伪完成包）；curl `lib/multi.c:1239-1370`（`WSACreateEvent`+`WSASetEvent`） |
| **不用 `WSAPoll` 怎么等 socket（含 `FD_WRITE` 假就绪复位）** | curl | `lib/select.c:272` `Curl_poll` †、`lib/multi.c:1239-1370`（`WSAEventSelect`+`WSAEnumNetworkEvents`）、`:1118-1131`（`send(s, NULL, 0, 0)`） |
| **`WSASendMsg` 扩展指针怎么取** | libevent | `event_iocp.c:113` `get_extension_function`、`:148` `init_extension_functions` † |
| IOCP 端口怎么起、怎么停 | libevent | `event_iocp.c:176` `event_iocp_port_launch_`、`:250` `event_iocp_shutdown_` † |
| **futex 怎么映射 / Win7 没有 `WaitOnAddress` 怎么办** | SDL2 / CPython | `src/thread/windows/SDL_syssem.c:130` `SDL_SemWait_atom`、`:216` `SDL_SemPost_atom`、`:252` `SDL_CreateSemaphore_kern`（内核 semaphore 降级）†；CPython `Include/internal/pycore_condvar.h:45-53`（emulated CV） |
| **Win7 兼容怎么写（钉版本 + 运行时探测）** | CPython / libevent | CPython `PC/pyconfig.h:139`（`Py_WINVER 0x0600`）†、`Modules/posixmodule.c:12344-12346`（手工声明 `GetActiveProcessorCount`）；libevent `evthread_win32.c:98-103`（运行时解析函数指针）† |
| **文件打开：打开中也能删** | libuv / SQLite | libuv `src/win/fs.c:444` `fs__open`（`FILE_SHARE_DELETE`）†；SQLite `src/os_win.c:4430` `winOpen`（**不含** DELETE）† |
| **`pread` 怎么做到原子** | libuv / SQLite | libuv `src/win/fs.c:849` `fs__read`、`:1059` `fs__write` †；SQLite `src/os_win.c:2392` `winRead` † |
| 删除打开中的文件的两条路线 | libuv / SQLite | libuv `src/win/fs.c:1137` `fs__unlink_rmdir`（POSIX 语义删除 + 回退）†；SQLite `src/os_win.c:4721` `winDelete`（重试）† |
| **文件锁为什么变了语义、rename 为什么没有可抄实现** | SQLite | `src/os_win.c:2851` `winLock`（`LockFileEx`，mandatory）†；`sqlite.h.in:722-746`（**VFS 无 `xRename`**） |
| **进程创建 + 命令行转义 / 杀整棵进程树** | CPython / libuv | CPython `PC/launcher.c`（`quote()`）、`Modules/_winapi.c`；libuv `src/win/process.c:899` `uv_spawn`（Job Object）+ `:448` `quote_cmd_arg` + `:1241` `uv__kill` † |
| **高精度墙钟 / 单调时钟 / `timeBeginPeriod` 代价** | CPython / SDL2 | CPython `Python/pytime.c:661`（墙钟）、`:767-800`（`GetTickCount64`）、`:937-1006`（QPC）；SDL2 `src/timer/windows/SDL_systimer.c:41-58,84-85`（引用《Megawatts Wasted》） |
| **平台分支怎么收口（几乎零分支）** | zlib | `gzguts.h:20,45,49,54` †、`gzlib.c:87` `gz_open` † |
| 二进制文件 IO / CRLF 陷阱 | zlib / OpenSSL | zlib `gzlib.c:233-234`（`O_BINARY`）†；OpenSSL `crypto/bio/bss_file.c:57` `BIO_new_file`、`:279-296`（`_setmode(_O_BINARY)`）† |
| **UDP 截断（`WSAEMSGSIZE`）怎么归一 / 目录遍历** | libuv | `src/win/udp.c:uv__process_udp_recv_req`（→`partial=1`）、`include/uv.h:675-677`；`src/win/fs.c:1626` `fs__opendir` † |
| **`socketpair` / `FD_SETSIZE` / WSA 错误码** | curl / CPython | curl `lib/socketpair.c:64-191`（loopback TCP 对 + 随机校验）；CPython `Modules/selectmodule.c:29-37`（512）、`Objects/exceptions.c:839-842`（WSA 码不转 errno） |

## 3. 下载方法（`archive.ubuntu.com` pool 目录 + `curl`）

**为什么不用常规办法**：WSL 内 `getent hosts github.com` 返回 `::1`（回环）→ `git clone` 必然 `Failed to connect ... port 443`；Windows 侧直连 GitHub 常遇 TLS 中断（`schannel: failed to receive handshake`，失败可换 gitee 镜像）；`apt-get source` 因 **`deb-src` 未启用**（`/etc/apt/sources.list*` 只有 `deb` 行）不可用；`apt-get download` 只下二进制包、拿不到源码。可行路径是 **`curl` 抓 Ubuntu pool 里的 `.orig.tar.*`**——pool 同时放二进制 deb 与源码 tar。

### 3.1 三步法：先列目录 → 再取文件名 → 最后解包

```bash
# ① 列目录：拿到**确切文件名**，不要凭版本号拼 URL
curl -s http://archive.ubuntu.com/ubuntu/pool/main/libu/libuv/ | grep -o 'libuv1_[^"]*orig[^"]*'
# ② 下载（源码 tar 与 deb 同目录；文件名以 ① 的输出为准）
curl -O http://archive.ubuntu.com/ubuntu/pool/main/libu/libuv/libuv1_1.53.0.orig.tar.gz
# ③ 解包到统一目录（本章所有路径都以 /tmp/refsrc/ 为根）
mkdir -p /tmp/refsrc && tar -xzf libuv1_1.53.0.orig.tar.gz -C /tmp/refsrc
```

**pool 目录规则**：`pool/main/<源包首字母或 lib+首字母>/<源包名>/`（`libuv`→`libu/libuv/`、`curl`→`c/curl/`、`zlib`→`z/zlib/`）。**不要背规则**——先列目录、按输出取名，能避免 90% 的 404。

### 3.2 命名陷阱（实测，全部踩过）

`zlib-1.3.2` 实际解包成 **`zlib-1.3.dfsg+really1.3.2`**（Debian 的 `dfsg` 重打包把版本写进目录名且带 `+`）；`libevent-2.1.8` 实际是 **`libevent-2.1.8-stable`**；官方 tar 用大写 **`Python-3.8.2`**；Ubuntu 源包名带 `3` → **`sqlite3-3.8.2`**；Debian 的 `boost1.83` 解包后就是 **`boost/`**（无版本后缀）。

> **判断路径对不对**：不要猜，`read` 一个必然存在的文件（如 `zlib.h` / `zutil.c`），命中即目录正确，`not found` 就换名字。本章 9 条路径都这样确认。

### 3.3 版本自检（解包后立刻做）

```bash
grep -n 'ZLIB_VERSION' zlib-*/zlib.h                                   # 期望 "1.3.2"
grep -n 'BOOST_VERSION ' boost/libs/config/include/boost/version.hpp   # 期望 108300
grep -n 'BOOST_ASIO_VERSION' boost/libs/asio/include/boost/asio/version.hpp   # 期望 102802
grep -n 'Py_WINVER' Python-3.8.2/PC/pyconfig.h                         # 期望 0x0600
```

**为什么必须做**：`dfsg`/`-stable`/`really` 会让「目录名版本」与「代码里的版本宏」不一致；版本不对，后面所有行号引用都会错位。

## 4. 每个项目的关键文件清单

> 每条格式为 `路径:函数`（相对项目根）。† = 本章直接核验；无 † = 沿用 [`01-io-model.md`](01-io-model.md)–[`07-memory.md`](07-memory.md) 的既有索引（未重核）。

**4.1 libuv 1.53.0 —— 在完成模型上重建就绪语义**

- `src/win/poll.c:77` `uv__fast_poll_submit_poll_req` † — **AFD 双请求**：每个 `uv_poll_t` 常驻 2 个 in-flight `AFD_POLL_INFO`，这是「没有 epoll 也能就绪」的核心手法
- `src/win/poll.c:139` `uv__fast_poll_process_poll_req` † — 完成包回来后怎么翻译成 `revents`（就绪位）
- `src/win/fs.c:444` `fs__open` † — `dwShareMode` 含 `FILE_SHARE_DELETE`，为对齐「打开也能删」
- `src/win/fs.c:849` `fs__read` / `:1059` `fs__write` † — `ReadFile/WriteFile` + `OVERLAPPED.Offset`（**原子定位读**）
- `src/win/fs.c:1137` `fs__unlink_rmdir` † — `FileDispositionInformationEx(POSIX_SEMANTICS)`，失败回退 delete-on-close
- `src/win/async.c:uv__async_notify` — 跨线程唤醒 = 往 IOCP 投**伪完成包**（不是 fd）

**4.2 SQLite 3.8.2 —— 文件语义的差异样本**

- `src/os_win.c:4430` `winOpen` † — `dwShareMode` **不含** `FILE_SHARE_DELETE` → 打开中的文件删不掉
- `src/os_win.c:2392` `winRead` † — `ReadFile` + `OVERLAPPED.Offset`（与 Unix 侧 `lseek+read` 的**前提不同**）
- `src/os_win.c:2626` `winSync` † — `FlushFileBuffers`；目录同步处 `UNUSED_PARAMETER(syncDir)` 在 `:4732`（**静默丢弃**，本项目不学）
- `src/os_win.c:2851` `winLock` † — `LockFileEx` = **mandatory** 锁，锁住区间别人读不到
- `src/os_win.c:4721` `winDelete` † — 删除重试（10 次 / 25 ms 递增），注释自认 "a hack intended for Windows only"

**4.3 SDL2 2.32.4 —— 线程原语与定时器**

- `src/thread/windows/SDL_syssem.c:130` `SDL_SemWait_atom` † — **futex 的 Windows 等价实现**：`WaitOnAddress` + `InterlockedCompareExchange` + 三条铁律
- `src/thread/windows/SDL_syssem.c:216` `SDL_SemPost_atom` † — `WakeByAddressSingle/All`（**无返回值**，与 `FUTEX_WAKE` 不同）
- `src/thread/windows/SDL_syssem.c:252` `SDL_CreateSemaphore_kern` † — Win7 降级：拿不到 `WaitOnAddress` 时退回内核 semaphore
- `src/thread/windows/SDL_syscond_cv.c:150-174` — condvar 的原子释放/重获 + 相对超时；`SDL_sysmutex.c:83-85,124` 用 `GetCurrentThreadId()` 判 owner（**Fiber 下的反证**）
- `src/timer/windows/SDL_systimer.c:41-58` / `:84-85` — `timeBeginPeriod` 封装 + 自认「影响 Windows 上很多东西」

**4.4 curl 8.5.0 —— 不用 `WSAPoll` 的 socket 等待**

- `lib/select.c:272` `Curl_poll` † — `POLL*` → `fd_set` 的完整映射（含 `POLLIN/POLLOUT/POLLERR`）
- `lib/multi.c:1239-1370` — `WSAEventSelect` + `WSAWaitForMultipleEvents` + `WSAEnumNetworkEvents` 全流程
- `lib/multi.c:1118-1131` — `FD_WRITE` 假就绪的复位：`send(s, NULL, 0, 0)`
- `lib/socketpair.c:64-191` — 用 loopback TCP 对实现 `socketpair`（含随机校验）
- `lib/system_win32.c:49` `Curl_win32_init` † — Win32 全局初始化（`WSAStartup`、控制台、定时器精度的集中入口）

**4.5 zlib 1.3.2 —— 平台分支怎么收口**

- `gzguts.h:20,45,49,54` † — Windows 特化**全部集中在这个头**：CRT 警告抑制、宽字符开关
- `gzlib.c:87` `gz_open` † — 打开文件时按 `O_BINARY` 修正模式（避免 CRLF 吃掉字节）
- `gzlib.c:233-234` † — `#ifdef O_BINARY` → `O_BINARY |`（**条件编译而非 `#ifdef _WIN32`**）
- `gzlib.c:316` `gzopen_w` † — `wchar_t*` 路径入口（UTF-8 → UTF-16 的正确姿势）
- `zutil.c:130` `z_error` † — 错误路径不含平台分支：**核心算法层不该有 `#ifdef`**

**4.6 libevent 2.1.8 —— 两套后端并存**

- `epoll.c:96` `epoll_dispatch` † — Linux 侧后端骨架（与 `event_iocp.c` 对照看接口如何抽象）
- `event_iocp.c:176` `event_iocp_port_launch_` † — IOCP 端口创建 + 工作线程池；`:250` `event_iocp_shutdown_` 优雅停止
- `event_iocp.c:113` `get_extension_function` † / `:148` `init_extension_functions` † — `WSAIoctl` 取扩展指针 + 进程级只取一次
- `evthread_win32.c:98-103` † — Vista+ 原语**运行时解析**（示范降级路径）
- `evutil.c:197` `evutil_socketpair` † — 跨平台 `socketpair`（Windows 侧 loopback）

**4.7 OpenSSL 4.0.3 —— 二进制 IO 与熵源**

- `crypto/bio/bss_file.c:57` `BIO_new_file` † — 文件 BIO 入口（`fopen` 与 `_open` 两条路径）
- `crypto/bio/bss_file.c:274-296` † — Windows 下 `_setmode(fd, _O_BINARY)`（**文本模式 CRLF 的唯一正解**）
- `crypto/bio/bss_file.c:192-237` † — 其余 `OPENSSL_SYS_WINDOWS` 分支（路径/错误/共享）
- `providers/implementations/rands/seeding/rand_win.c:128` `ossl_pool_add_nonce_data` † — Windows 熵源接入
- `providers/implementations/rands/seeding/rand_win.c:151` `ossl_rand_pool_init` † — 熵池初始化/清理（DLL 生命周期）

**4.8 CPython 3.8.2 —— Win7 兼容的教科书**

- `PC/pyconfig.h:139` `Py_WINVER` † — 钉 `0x0600`（Vista）：**全局只允许一处定义版本基准**
- `Modules/posixmodule.c:12344-12346` — 手工声明 + 静态调用 Win7 的 `GetActiveProcessorCount`（"avoid pulling in all of the Win7 APIs"）
- `Include/internal/pycore_condvar.h:45-53` — `_PY_EMULATED_WIN_CV=1`：`CRITICAL_SECTION`+`Semaphore` 模拟 CV
- `Python/pytime.c:661` — 墙钟直接用 `GetSystemTimeAsFileTime`（**放弃** Precise → 15.6 ms 的**选择**）；`:767-800` `GetTickCount64` 服务 `monotonic`；`:937-1006` QPC 服务 `perf_counter`
- `Modules/selectmodule.c:29-37` / `Objects/exceptions.c:839-842` — `FD_SETSIZE` 抬到 512；WSA 码 `>=10000` **不转** errno

**4.9 Boost.Asio 1.83 —— IOCP 的权威注脚**

- `libs/asio/include/boost/asio/detail/impl/win_iocp_io_context.ipp:414` `do_one()` — 主循环；`:437` 是其内部的 `::GetQueuedCompletionStatus` †
- 同上 `:305` `post_deferred_completion()` — `:311` 的 `::PostQueuedCompletionStatus`（回投已 `ready_` 的 op）†；**`stop()` 的唤醒与级联限流在 `do_one()` `:507-523`**（`:514` CAS、`:516` PQS）†；`:353` `on_pending()` — `ready_` 握手（`:355` CAS）†
- 同上 `:63-80` — IOCP 定时器 = 独立线程 + `CreateWaitableTimer` + PQS
- `detail/impl/win_iocp_socket_service_base.ipp:400,454` — `WSASend/WSARecv` 投递
- `detail/win_iocp_io_context.hpp:266-269` — 注释：PQS 耗 non-paged pool，**必须限流**；`doc/overview/implementation.qbk:261-297` 官方承认的限制（额外线程数、scatter-gather ≤64、Windows Runtime 不支持 `cancel`）

## 5. 阅读顺序建议

> 排序依据：**本项目风险 × 代码量**——先用最短的代码解决最痛的坑，再读骨架，最后读工程实践。

| 序 | 读什么 | 为什么此时读 | 预计 |
|---|---|---|---|
| **1** | SDL2 `SDL_syssem.c:130-250` | **最痛的坑是 futex**（`std::mutex` 替 futex → Fiber 下死锁）；这 120 行是最完整的正确实现，含三条铁律与 Win7 降级 | 30 min |
| **2** | Asio `win_iocp_io_context.ipp:437` + `.hpp:266-269` + `:353-367` | 已拍板直上 IOCP，先看骨架（主循环/限流/握手），避免边写边返工 | 1 h |
| **3** | Asio `win_iocp_socket_service_base.ipp:400,454` | 投递路径：`OVERLAPPED` 生命周期、缓冲区别名 | 40 min |
| **4** | libuv `src/win/poll.c:77-196` | 若短期仍需「就绪」语义（`poll()` 探测、非 socket 句柄），AFD 是唯一工业级答案 | 1 h |
| **5** | libuv `src/win/fs.c:444,849,1137` | `pread` 原子化 + 打开中删除——两个 P0 级文件问题 | 40 min |
| **6** | curl `lib/multi.c:1239-1370` + `lib/select.c:272` | 若要走 `WSAEventSelect` 过渡或做兜底后端，这是可抄的完整流程 | 1 h |
| **7** | SQLite `os_win.c:4430,2392,2626,2851,4721,4732` | 六个 VFS 函数连起来看，理解「文件锁为什么变 mandatory」 | 40 min |
| **8** | CPython `pyconfig.h:139` + `pytime.c:661,767-800` | Win7 兼容与时间**选择**的**决策样本**（同为「支持旧系统」的项目） | 30 min |
| **9** | libevent `event_iocp.c:176-250` + `evthread_win32.c:98-103` | 对照「两套后端如何共存」「扩展函数指针怎么缓存」 | 40 min |
| **10** | zlib `gzguts.h:20-54` + `gzlib.c:87,233,316`；OpenSSL `bss_file.c:274-296`、`rand_win.c:128` | 平台分支**收口**与二进制 IO 的样板；写 `platform/` 层时照这个克制程度 | 30 min |

**不要做的事**：❌ 一上来读 Chromium/WebRTC（代码量大、抽象层与线程模型不同，容易照搬错）；❌ 只读一个项目就下结论（[`00-method.md`](00-method.md) §2 要求三个以上交叉验证）；❌ 把「它这么写」当成「语义等价」——参考项目也会有 bug，结论仍要按 [`13-equivalence-matrix.md`](13-equivalence-matrix.md) 判定 + [`14-verification-playbook.md`](14-verification-playbook.md) 验证。

**本章自检**：✅ 9 个项目都有版本/路径/许可证/选型理由/最擅长问题；✅ 每个项目 ≥5 条 `文件:函数` 且标了核验状态；✅ 下载方法可复现（列目录 → 下载 → 解包 → 版本自检）；✅ **行号复核（2026-11-09，`read` 逐行）**：Asio `win_iocp_io_context.ipp` 的 **437 = `do_one()` 里的 `::GetQueuedCompletionStatus`、311 = `post_deferred_completion()` 里的 `::PostQueuedCompletionStatus`**（与原文一致）；**更正一处语义**——`stop()` 的唤醒/级联限流实际在 `do_one()` `:507-523`（`:514` CAS `stop_event_posted_`、`:516` PQS），`:311` 只是「已就绪 op 回投」。libuv `src/win/process.c` 关键函数行号：`:448 quote_cmd_arg`、`:521 make_program_args`、`:648 make_program_env`、`:899 uv_spawn`、`:1241 uv__kill`、`:1445 uv_process_kill`、`:1463 uv_kill`（细节见 [06-process.md](06-process.md) §2.5）；stdio 在 `src/win/process-stdio.c:169 uv__stdio_create` / `:416 uv__stdio_handle`（**`uv__process_init_stdio` 在 libuv 里不存在**，早期索引笔误）。


---

## 附录 A · 如何**重新获取** `/tmp/refsrc/`（源码树已丢失后的复现步骤）

> **背景**：`/tmp/refsrc/` 在 2026-11-10 已不存在（见本文头部说明）。本文所有「`文件:函数`」引用
> 都是**下载时读出来的**。要精确复核行号，按下面步骤重取——**不写死 URL**，因为 Ubuntu pool 的
> 文件名/路径会随版本调整，写死容易过期。

### A.1 首选：用 `apt-get source`（最简单、版本可控）

```bash
# 若 deb-src 未启用，先加源（Ubuntu 22.04/24.04 通用）
sudo sed -i 's/^deb /deb-src /' /etc/apt/sources.list 2>/dev/null || true
ls /etc/apt/sources.list.d/*.sources 2>/dev/null && \
  sudo sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/*.sources

sudo apt-get update
cd /tmp && mkdir -p refsrc && cd refsrc

# 9 个项目的**源包名**（与本文 §0 的版本列对应）
sudo apt-get source libuv1        # 1.53.0  → libuv-libuv-<hash>/
sudo apt-get source sqlite3       # 3.8.2   → sqlite3-3.8.2/
sudo apt-get source libsdl2       # 2.32.4  → SDL2-2.32.4/
sudo apt-get source curl          # 8.5.0   → curl-8.5.0/
sudo apt-get source zlib          # 1.3.2   → zlib-1.3.dfsg+really1.3.2/
sudo apt-get source libevent      # 2.1.8   → libevent-2.1.8-stable/
sudo apt-get source openssl       # 4.0.3   → openssl-4.0.3/
sudo apt-get source python3.8     # 3.8.2   → Python-3.8.2/（若源里没有 3.8，用 A.2）
sudo apt-get source boost1.83     # 1.83    → boost/（若源里没有，用 A.2）
```

> **注意**：发行版源里的版本**可能高于**本文钉的版本（如 `sqlite3` 现在已是 3.4x）。
> 若版本不匹配，**要么接受「新版行号可能偏移」**，要么用 A.2 按精确版本下载。

### A.2 备选：`archive.ubuntu.com` pool 目录（按精确版本）

**不要猜 URL**——先**列目录**看真实文件名：

```bash
# 以 libuv 为例：先列 pool 目录（HTTPS 直连，不需要浏览器）
BASE=https://archive.ubuntu.com/ubuntu/pool/main
curl -s "$BASE/libu/libuv1/" | grep -oE 'libuv1_[^"]*\.orig\.tar\.[a-z]+' | sort -u
# 输出里找 `1.53.0` 那一行，再 curl -O 下它
```

**各项目的 pool 前缀**（**目录名**是确定的，**文件名**用上面的 `grep` 现取）：

| 项目 | pool 路径 |
|---|---|
| libuv | `main/libu/libuv1/` |
| SQLite | `main/s/sqlite3/` |
| SDL2 | `main/libs/libsdl2/` |
| curl | `main/c/curl/` |
| zlib | `main/z/zlib/` |
| libevent | `main/libe/libevent/` |
| OpenSSL | `main/o/openssl/` |
| CPython 3.8 | `main/p/python3.8/` |
| boost 1.83 | `main/b/boost1.83/` |

### A.3 旧版本找不到时

- **Ubuntu 只保留当前发行版的版本**——老版本（如 SQLite 3.8.2、CPython 3.8.2）可能已从 pool 移除；
- **替代源**：`old-releases.ubuntu.com`、项目的官方 release 页（`sqlite.org/download.html`、
  `python.org/ftp/python/3.8.2/`）、或 `gitee` 镜像；
- **若实在拿不到**：把对应引用标为「**版本不可复现**」，**不要**凭记忆改行号。

### A.4 重新获取后要做的事

1. **解压**：`tar -xf <file>`（`.tar.xz` 用 `tar -xJf`）；
2. **核对版本**（本文 §0 的「版本核验」列有**具体文件:行**）：
   - `zlib.h:44`（`ZLIB_VERSION`）
   - `boost/libs/config/include/boost/version.hpp:22`（`BOOST_VERSION`）
   - `boost/libs/asio/include/boost/asio/version.hpp:21`（`102802`）
   - `PC/pyconfig.h:139`（`Py_WINVER`）
3. **逐条复核**本文/`platform_diff_code`/`WindowsCantDo` 里的 `文件:函数` 引用——
   行号可能有 ±几行偏移（同一版本的不同打包可能不同）；
4. **把复核结果写回**对应文档（改行号或标「已复核」）。
