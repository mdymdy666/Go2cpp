# tests-bento · 测试代码级迁移分析（47 文件 / 297 点）

> **本文档层级**：`tests/bento/*.cpp|hpp` 的**测试代码点** → 开源库 `文件:函数` → 四档判定 → 迁移 / 替代测试方案。
> **被测对象**的迁移分析在 [`bento.md`](bento.md)（`src/bento` 13 文件 / 119 点），本文**不重复**语义论证，只引用其小节。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；本项目真树：`/UserData/CodexWorkSpace/Go2cpp`
> （`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`tests/bento`（47 文件 / 297 点），逐文件对账见 §0.1 与 §5.1。

---

## 0. 口径与覆盖对账

### 0.1 297 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价/近似/SKIP/不需） |
|---|---:|---|---|
| `tcp_probe.cpp` | 10 | §1.1 | 0 / 10 / 0 / 0 |
| `udp_probe.cpp` | 5 | §1.2 | 0 / 5 / 0 / 0 |
| `test_tcp_proxy.cpp` | 10 | §1.3 | 0 / 10 / 0 / 0 |
| `test_socks5.cpp` | 7 | §1.4 | 0 / 7 / 0 / 0 |
| `test_relay.cpp` | 9 | §1.5 | 0 / 9 / 0 / 0 |
| `test_transport.cpp` | 9 | §1.6 | 0 / 6 / 0 / 3 |
| `test_udp_transport.cpp` | 4 | §1.7 | 0 / 4 / 0 / 0 |
| `netem_probe.cpp` | 4 | §1.8 | 0 / 0 / 4 / 0 |
| `test_udp_batch.cpp` | 1 | §1.9 | 0 / 0 / 1 / 0 |
| `bench_batch3_link_socket.cpp` | 8 | §1.10 | 0 / 8 / 0 / 0 |
| `bench_weaknet.cpp` | 1 | §1.11 | 0 / 0 / 1 / 0 |
| `loss_proxy.hpp` | 5 | §1.12 | 0 / 5 / 0 / 0 |
| `audit_capability_stress.cpp` | 35 | §2.1 | 0 / 0 / 35 / 0 |
| `audit_fetch_support.hpp` | 24 | §2.2 | 0 / 24 / 0 / 0 |
| `audit_command_stress.cpp` | 13 | §2.3 | 0 / 13 / 0 / 0 |
| `audit_udp_transport_stress.cpp` | 13 | §2.4 | 0 / 13 / 0 / 0 |
| `audit_peer_hub_stress.cpp` | 9 | §2.5 | 0 / 9 / 0 / 0 |
| `audit_transport_stress.cpp` | 9 | §2.6 | 0 / 9 / 0 / 0 |
| `audit_file_browser_stress.cpp` | 9 | §2.7 | 0 / 9 / 0 / 0 |
| `audit_zip_support.hpp` | 8 | §2.8 | 0 / 8 / 0 / 0 |
| `audit_relay_stress.cpp` | 8 | §2.9 | 0 / 8 / 0 / 0 |
| `audit_session_stress.cpp` | 5 | §2.10 | 0 / 5 / 0 / 0 |
| `audit_pairing_stress.cpp` | 5 | §2.11 | 0 / 5 / 0 / 0 |
| `audit_keystore_stress.cpp` | 4 | §2.12 | 0 / 4 / 0 / 0 |
| `audit_crypto_stress.cpp` | 4 | §2.13 | 0 / 4 / 0 / 0 |
| `audit_fetch_stress.cpp` | 3 | §2.14 | 0 / 3 / 0 / 0 |
| `audit_backup_upload_stress.cpp` | 3 | §2.15 | 0 / 3 / 0 / 0 |
| `audit_session_table_stress.cpp` | 2 | §2.16 | 0 / 2 / 0 / 0 |
| `audit_session_control_stress.cpp` | 2 | §2.17 | 0 / 1 / 0 / 1 |
| `audit_error_reflect.cpp` | 1 | §2.18 | 0 / 0 / 0 / 1 |
| `test_command.cpp` | 11 | §3.1 | 0 / 11 / 0 / 0 |
| `test_fetch.cpp` | 10 | §3.2 | 0 / 10 / 0 / 0 |
| `test_upload.cpp` | 5 | §3.3 | 0 / 5 / 0 / 0 |
| `test_file_browser.cpp` | 4 | §3.4 | 0 / 4 / 0 / 0 |
| `test_peer_hub_secure.cpp` | 4 | §3.5 | 0 / 4 / 0 / 0 |
| `test_default_encryption.cpp` | 4 | §3.6 | 0 / 4 / 0 / 0 |
| `test_peer_hub.cpp` | 4 | §3.7 | 0 / 4 / 0 / 0 |
| `test_capability.cpp` | 3 | §3.8 | 0 / 0 / 3 / 0 |
| `test_keystore.cpp` | 3 | §3.9 | 0 / 3 / 0 / 0 |
| `test_file_transfer.cpp` | 2 | §3.10 | 0 / 2 / 0 / 0 |
| `test_backup_support.hpp` | 1 | §3.11 | 0 / 1 / 0 / 0 |
| `test_zip.cpp` | 1 | §3.12 | 0 / 1 / 0 / 0 |
| `capability_fixture.hpp` | 5 | §3.13 | 0 / 0 / 5 / 0 |
| `test_secure_random.cpp` | 1 | §3.14 | 0 / 1 / 0 / 0 |
| `bench_protocols.cpp` | 7 | §4.1 | 0 / 7 / 0 / 0 |
| `bench_heartbeat_backoff.cpp` | 1 | §4.2 | 0 / 1 / 0 / 0 |
| `bench_frame_stress.cpp` | 1 | §4.3 | 0 / 1 / 0 / 0 |
| **合计** | **297** | 4 节 | **0 / 243 / 49 / 5** |

> 每节正文都带「行号清单」，**行号个数 = 该段点数**；逐文件「合计」行可与上表对账。不存在「抽样代表」。

### 0.2 四档判定（**测试代码专用**，与产品代码口径不同）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 测试**跨平台、无需改一行**：只 include `go2cpp/*` + C++ 标准库，且它测的 API 已有 Windows 等价落地 | 本模块 **0 个**（见 §0.5 的解释） |
| **近似等价** | 测试要**小改**：换头、`::socket`→winsock、`/proc`→`GetProcessMemoryInfo`/`GetProcessHandleCount`、`clock_gettime`→`QueryPerformanceCounter`、时序断言放宽 | 全部 `test_*`/`audit_*` 的回环打桩 |
| **测试不迁移（SKIP）** | 测试**测的是 Linux 专属能力**（`CAP_NET_ADMIN`/tc netem、`recvmmsg/sendmmsg`+`SO_REUSEPORT`、`/proc`+cgroup 能力探测） | 本模块 6 个文件、49 点 |
| **不需迁移** | 该行是**条件编译指令/注释引用**，本身不含待迁移逻辑 | `test_transport.cpp:38/673/1054`、`audit_session_control_stress.cpp:99`、`audit_error_reflect.cpp:58` |

> **红线**：凡「测 Linux 专属能力」的，一律进 `SKIP` 并给四要素（能力 / 为什么 Windows 没有 / SKIP 条件 / 替代测试），**不得写「不需迁移」掩盖**（`README.md` §7）。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根 | 本文引用的关键位置 |
|---|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` | `src/win/tcp.c:769 uv__tcp_read_start`/`:1007 uv__tcp_try_write`/`:1595 uv__tcp_bind`/`:1627 uv_socketpair`；`src/win/udp.c:310 uv__udp_recv_start`/`:1088 uv__udp_send`/`:183 uv_udp_using_recvmmsg`；`src/win/fs.c:1283 fs__unlink`/`:1288 fs__mkdir`/`:1773 fs__stat_path`/`:186 fs__readlink_handle`；`src/win/util.c:486 uv_resident_set_memory`/`:866 uv_getrusage`/`:926 uv_getrusage_thread`；`src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）；`src/win/thread.c:178 uv_thread_setaffinity`（`:209/240 SetThreadAffinityMask`） |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` | `Modules/posixmodule.c:6855 os_getpid_impl`/`:4495 os_unlink_impl`/`:2612 os_stat_impl`/`:4076 os_mkdir_impl`/`:7904 os_readlink_impl`/`:8099 os_symlink_impl`/`:4842 os_utime_impl`/`:9919 os_truncate_impl`/`:12174 os_urandom_impl` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` | `lib/multi.c:1136 multi_wait`/`:1424 curl_multi_wait`/`:1434 curl_multi_poll`/`:1296 Curl_poll`；`lib/select.c:272 Curl_poll`（Windows 走 `WSAPoll`） |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` | `src/os_win.c:681 GetSystemInfo`（`dwPageSize`/`dwAllocationGranularity`） |

> 上述 `文件:行` 均已在源码树里 `grep`/`read` 复核；行号为该版本真实行号。

### 0.4 行号口径（怎么复核）

1. **点数严格取 `INVENTORY.md` 的分类计数**（按文件 297 对账）；每段「行号清单」是**该文件内真实存在**的平台相关行，
   行号个数 = 该段点数，可逐行 `sed -n '<行号>p' <文件>` 核对。
2. 扫描器口径**含文档注释里的 API 引用**：如 `test_udp_batch.cpp:3` 的 `recvmmsg/sendmmsg` 出现在文件头 Doxygen 里；
   这类行标为 `SKIP`（注释描述的就是 Linux 专属能力，测试主体同样依赖它）。
3. **平台分支按「块起点」计**：`#if ...` 起点算 1 点，其 `#else/#endif` 不单独计。
4. 一个测试文件里**同族多行合并成一段四件**，但**行号一个不少**列在段首。

### 0.5 为什么本模块「等价」= 0（**如实说明，不凑数**）

`INVENTORY` 只收录**命中平台 API 的 47 个文件**（纯逻辑测试如 `test_fec_codec.cpp`、`test_crypto.cpp` 命中 0 点，不在本文范围）。
这 47 个文件**每一个**都至少有一行 `#include <unistd.h>/<sys/socket.h>` 或 `::socket`/`/proc` 调用——测试要用
**真实 socket / 真实进程 / 真实文件系统**打桩，才能覆盖 bento 的传输层。

因此：
- **能力层面**：bento 的 UDP/TCP/FEC/channel 是**纯用户态**，Windows 上 libuv 1.53.0 有等价实现（`src/win/udp.c`/`src/win/tcp.c`），
  **测试断言（字节、包数、p95、FEC 恢复率）可以逐字保留**——这正是「多数应等价（纯用户态）」的准确含义；
- **代码层面**：测试桩的 `#include` 与 `::socket/::sendto` 必须换成 winsock，`/proc` 必须换成 Win32 指标——
  按四档定义（「等价 = 不用改一行」）只能判 `近似等价`。

本文按**代码层面**判定，并在每段写明「断言不变、只换桩」，避免把「能力等价」误读成「代码零改动」。

---

## 1. 回环传输 / 探针族（73 点）

> 本族的共同形态：**测试自己在进程内起一个 POSIX socket 服务端**，让 bento 客户端连上来，再断言字节/时序。
> 迁移动作统一为「winsock 换桩 + 保留断言」，因此绝大多数是 `近似等价`；只有依赖 `CAP_NET_ADMIN`/批量 UDP 的 3 个文件是 `SKIP`。

### 1.1 `tcp_probe.cpp`（10 点 = 近似 10）

**行号清单（10）**：`19,20,21,22,23,24,25,26`（POSIX 头 8：`arpa/inet.h`、`fcntl.h`、`netinet/in.h`、`netinet/tcp.h`、`poll.h`、`sys/socket.h`、`sys/types.h`、`unistd.h`）；
`145,152`（socket 2：监听/连接套接字创建）。

**测试什么**：TCP 对照探针——单进程起 `accept` 线程作服务端，主线程连 `127.0.0.1:<port>`，
固定 200 条 × 256B，记录逐条发送/接收时间戳与 p95，输出与 `udp_probe`/`netem_probe` 同表。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1595 uv__tcp_bind`、`:769 uv__tcp_read_start`（`WSARecv`）、
`:1007 uv__tcp_try_write`（`WSASend`）。
**判定**：`近似等价`（10/10）。**改法**：
1. 7 个 POSIX 头换成 `<winsock2.h>` + `<ws2tcpip.h>`（`afunix.h` 不需要）；`<netinet/tcp.h>` 的 `TCP_NODELAY` 在 winsock 同名；
2. `::socket/::bind/::listen/::accept/::connect/::close` → `WSASocketW/bind/listen/accept/connect/closesocket`；
3. `poll` → `WSAPoll`（同名参数，`pollfd` 兼容）；`SOCK_CLOEXEC` 删除（Windows 无）；
4. `main` 开头 `WSAStartup(MAKEWORD(2,2), &wsa)`、结尾 `WSACleanup()`；
5. **断言（p95、送达率、字节数）一行不改**。

**合计**：10 点 = 等价 0 / 近似 **10** / SKIP 0 / 不需 0。

### 1.2 `udp_probe.cpp`（5 点 = 近似 5）

**行号清单（5）**：`19,20,21,22,23`（POSIX 头 5：`arpa/inet.h`、`netinet/in.h`、`poll.h`、`sys/socket.h`、`unistd.h`）。

**测试什么**：UDP 对照探针——`recvfrom` 线程作服务端、主线程 `sendto` 200×256B，量送达率与 p95；
UDP 无重传/无拥塞控制，数值直接反映链路丢包/排队。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`（`WSASendTo`）、`:310 uv__udp_recv_start`（`WSARecvFrom`）。
**判定**：`近似等价`（5/5）。**改法**：换 winsock 头；`sendto/recvfrom` 同名可用（参数类型一致）；
`poll`→`WSAPoll`；`close`→`closesocket`。断言（送达率、p95、丢包数）不变。

**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

### 1.3 `test_tcp_proxy.cpp`（10 点 = 近似 10）

**行号清单（10）**：`16,17,18,19`（POSIX 头 4：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）；
`56,60,61,62,63,64`（socket 6：`ConnectLocal`/`SendAll`/`RecvAtMost` 的 socket 调用族）。

**测试什么**：回环 TCP 代理的真实场景——100KB 回显、半关闭（请求-响应）、并发隔离、dial 失败、空闲超时、
连接上限；断言「字节原样、全双工、统计准确」。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769 uv__tcp_read_start`/`:1007 uv__tcp_try_write`；
半关闭用 `shutdown(SD_SEND)`（winsock 同名）。
**判定**：`近似等价`（10/10）。**改法**：换 winsock 头 + `::socket`→`WSASocketW` + `close`→`closesocket`；
`shutdown(fd, SHUT_WR)`→`shutdown(fd, SD_SEND)`（常量名不同，语义同）；断言不变。

**合计**：10 点 = 等价 0 / 近似 **10** / SKIP 0 / 不需 0。

### 1.4 `test_socks5.cpp`（7 点 = 近似 7）

**行号清单（7）**：`19,20,21,22,23`（POSIX 头 5：`arpa/inet.h`、`netinet/in.h`、`poll.h`、`sys/socket.h`、`unistd.h`）；
`67,68`（socket 2：`SetSocketTimeout` 的 `setsockopt(SO_RCVTIMEO/SO_SNDTIMEO)`）。

**测试什么**：`bento::socks5` 骨架——协议编解码 + 真实回环握手/CONNECT/中继/超时、IPv6 回环可用性探测。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1595 uv__tcp_bind`/`:769 uv__tcp_read_start`。
**判定**：`近似等价`（7/7）。**改法**：winsock 头 + `WSAPoll`；`setsockopt(SO_RCVTIMEO)` 在 winsock **接受 `DWORD` 毫秒**
（Linux 是 `timeval`）——这是本文件唯一需要改的**类型**，改后断言语义不变；`inet_pton` 在 `<ws2tcpip.h>` 同名。

**合计**：7 点 = 等价 0 / 近似 **7** / SKIP 0 / 不需 0。

### 1.5 `test_relay.cpp`（9 点 = 近似 9）

**行号清单（9）**：`23,24,25,26,27`（POSIX 头 5：`dirent.h`、`netinet/in.h`、`sys/resource.h`、`sys/socket.h`、`unistd.h`）；
`110,126`（`/proc` 2：`/proc/self/fd` 计数）；`312,316`（socket 2：`MakeTcpPair` 的回环连接）。

**测试什么**：Relay 真实场景——100KB 双向 + 吞吐、请求-响应半关闭、慢客户端、有界缓冲背压、空闲/连接超时、
随机分块、写错误与小缓冲边界。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`（收发）、`src/win/util.c:486`（`GetProcessMemoryInfo`）；

> **已决策（见 `Q04`）**：`CountFds` 在 Windows 上就是 `GetProcessHandleCount`（口径 = 全部句柄），断言从「fd 数」改成「句柄数增量 ≤ 8」。
`/proc/self/fd` 计数的等价物是 `GetProcessHandleCount`（`kernel32`）。
**判定**：`近似等价`（9/9）。**改法**：
1. `:110/126` 的 `opendir("/proc/self/fd")+readdir` → `GetProcessHandleCount(GetCurrentProcess(), &count)`；
2. 其余换 winsock 头；断言（吞吐、背压水位、fd 数不增长）不变。

**合计**：9 点 = 等价 0 / 近似 **9** / SKIP 0 / 不需 0。

> **已决策（见 `Q04`）**：这两点按计数口径迁移即可；**跨进程序举**不测（能力不存在，测出来只会是假通过）。

### 1.6 `test_transport.cpp`（9 点 = 近似 6 / 不需 3）

**行号清单（9）**：`38,673,1054`（平台分支 3：`#if defined(__linux__)` 包住 socket 头与 `TestTcpRst()`）；
`39,40,41,42`（POSIX 头 4：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）；
`104,535`（`/proc` 2：`CountFds` 的 `/proc/self/fd`）。

**测试什么**：`ITransport`/`TcpTransport`/`MemoryTransport`/`Frame` 端到端——Memory 双向 100K、半关闭、超时、关闭幂等、
部分读、TCP 双向 100K、accept 超时、读超时、RST、多连接、fd 泄漏。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；`src/win/util.c:486`。
**判定**：`:38/673/1054` `不需迁移`（3 点，条件编译指令本身，且 Windows 分支保留 MemoryTransport 用例）；
`39,40,41,42,104,535` `近似等价`（6 点）。**改法**：Linux 分支换 winsock（同 §1.1）；
`:104/535` 的 fd 计数 → `GetProcessHandleCount`；`TestTcpRst()` 在 Windows 无 RST 语义（`WSAECONNRESET` 可测，
但 `SO_LINGER{0,0}` 行为不同）→ 保留在 `#if defined(__linux__)` 内，Windows 不跑。

**合计**：9 点 = 等价 0 / 近似 **6** / SKIP 0 / 不需 **3**。

### 1.7 `test_udp_transport.cpp`（4 点 = 近似 4）

**行号清单（4）**：`:33`（POSIX 头 1：`dirent.h`）；`:630`（`/proc` 1：`opendir("/proc/self/fd")`）；
`:635,640`（目录/文件系统 2：`readdir`/`closedir`）。

**测试什么**：`UdpTransport` 回环 100 包、超时、大包/截断、连接模式、IPv6、零长度数据报。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088/310`；`GetProcessHandleCount`。
**判定**：`近似等价`（4/4）。**改法**：`:630-640` 整段换成 `GetProcessHandleCount`；`dirent.h` 删除；
其余 socket 调用换 winsock；断言（包数、截断标志、超时上界）不变。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 1.8 `netem_probe.cpp`（4 点 = SKIP 4）

**行号清单（4）**：`40,41`（POSIX 头 2：`pthread.h`、`sched.h`）；`:223`（线程 1：`pthread_setaffinity_np` 绑核）；
`:401`（socket 1：`sockaddr_in` 回环地址）。

**测试什么**：弱网探针——在 **`tc netem`**（需 `CAP_NET_ADMIN`/root）或用户态代理（`loss_proxy`/`fault_proxy`）下，
跑可靠流（Link）+ 不可靠流（UDP），量 FEC/重传/延迟分位。

**开源库等价实现**：**无**。libuv 1.53.0 不与 tc/netlink 交互；`src/win/` 全文无 qdisc/netem 等价物。
Windows 的 QoS（`New-NetQosPolicy`/`tc` 的替代）是**策略级限速**，不能按包做「丢包/延迟/重复」模型，
**不是同一件事**。

**判定**：`测试不迁移（SKIP）`（4 点）。

**四要素**：
1. **测什么能力**：`tc qdisc add dev lo root netem loss/delay` 的内核级弱网注入（需 `CAP_NET_ADMIN`），
   以及绑核（`pthread_setaffinity_np`）降低调度噪声。
2. **为什么 Windows 没有**：Windows 没有 `tc`/netem 的等价包级损伤 API；`New-NetQosPolicy` 只做 DSCP/限速，
   不能注入丢包/延迟/乱序；且 `pthread_setaffinity_np` 的等价物 `SetThreadAffinityMask` 只能绑 CPU，不能模拟 netem。
3. **SKIP 条件**：**运行期探测**（与平台无关）——`geteuid() != 0`、或 `tc qdisc add ... netem` 返回非 0 时，
   打印 `[SKIP] netem_probe: 无 CAP_NET_ADMIN 或无 tc netem` 并以 0 退出；**Windows 恒 SKIP**（即使管理员也无 netem）。
   即：`#if defined(__linux__)` 只决定「是否尝试 tc」，真正的 SKIP 由运行期探测决定——这正是用户要求的「与平台无关」。
4. **替代测试建议**：文件本身已有 `--drive` 用户态代理路径（`loss_proxy.hpp`/`fault_proxy.hpp`，**纯用户态、跨平台**）——
   Windows 用该路径复刻「丢包/延迟矩阵」，断言（FEC 恢复率、重传数、p95）不变；**不测内核 qdisc**。
   若必须测内核级损伤，只能在 Linux CI 用 root 跑（现状），Windows CI 跳过。

**合计**：4 点 = 等价 0 / 近似 0 / SKIP **4** / 不需 0。

### 1.9 `test_udp_batch.cpp`（1 点 = SKIP 1）

**行号清单（1）**：`:3`（socket 1：文件头 Doxygen 的 `recvmmsg/sendmmsg` + `SO_REUSEPORT` 引用）。

**测试什么**：批量/多队列 UDP——`recvmmsg`/`sendmmsg` 批量收发、`SO_REUSEPORT` 多队列、
批量上限、截断与超时语义、零长度数据报。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:183 uv_udp_using_recvmmsg` 在 Windows **恒返回 0**
（源码注释明确「not supported on Windows」）；`src/win/udp.c` 只有单条 `WSASendTo`/`WSARecvFrom`。

**判定**：`测试不迁移（SKIP）`（1 点）。

**四要素**：
1. **测什么能力**：`recvmmsg(2)`/`sendmmsg(2)` 的**一次系统调用收发 N 个数据报**，以及 `SO_REUSEPORT`
   让多个 socket 绑同一端口并由内核做负载均衡（多队列）。
2. **为什么 Windows 没有**：Windows 没有 `recvmmsg/sendmmsg`（`WSARecvMsg` 一次一条，`WSASendMsg` 一次一条）；
   没有 `SO_REUSEPORT`（只有 `SO_REUSEADDR`，语义是「允许 TIME_WAIT 重用」，**不做多队列分发**）；
   `UdpBatchSocket` 在非 Linux 是整函数 `#if` 掉的空实现（见 `bento.md` §2.3、`README.md` 待重构 #12）。
3. **SKIP 条件**：`#if defined(__linux__)`（`UdpBatchSocket` 的 Linux 实现）+ 运行期探测
   `UdpBatchSocket::Open(...)` 返回 false 即打印 `[SKIP] recvmmsg/sendmmsg/SO_REUSEPORT 仅 Linux` 并以 0 退出。
4. **替代测试建议**：Windows 建 `test_udp_batch_win.cpp`——用 `WSASendTo`/`WSARecvFrom` **循环**收发同样包数，
   断言「包数/顺序/截断」；多队列改为「每队列一个 socket + `SO_REUSEADDR`」，**只测单队列语义**，
   不测内核负载均衡（`SO_REUSEPORT` 无等价）。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

### 1.10 `bench_batch3_link_socket.cpp`（8 点 = 近似 8）

**行号清单（8）**：`24,25,27`（POSIX 头 3：`sys/resource.h`、`sys/socket.h`、`unistd.h`）；
`397,401,402,423,424`（socket 5：`socketpair(AF_UNIX)` + `send/recv` 回环对）。

**测试什么**：批 3 结构性优化（Link 收发分离 / Socket 去锁）的前后对比基准——Unix pair RTT、UDP RTT、TCP RTT、
共享 socket 多线程计时。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`——用
`WSASocketW(AF_INET)` + `bind(127.0.0.1:0)` + `listen(1)` + `connect` + `AcceptEx` 造一对**已连接的回环 TCP**，
语义等价 `socketpair(AF_UNIX)`；`src/win/util.c:866 uv_getrusage`（`GetProcessTimes`）替代 `getrusage`。
**判定**：`近似等价`（8/8）。**改法**：`socketpair(AF_UNIX, SOCK_STREAM, ...)` → 回环 TCP 对（或直接调 `uv_socketpair`）；
`getrusage(RUSAGE_SELF)` → `GetProcessTimes`；断言（RTT 中位数、吞吐）不变，指标名可保留 `unix_pair_rtt` 但需注明「Windows 是回环 TCP」。

**合计**：8 点 = 等价 0 / 近似 **8** / SKIP 0 / 不需 0。

### 1.11 `bench_weaknet.cpp`（1 点 = SKIP 1）

**行号清单（1）**：`:192`（socket 1：`sockaddr_in` 回环地址，位于批量吞吐场景的 `UdpProxy` 初始化）。

**测试什么**：UDP 弱网重做验收压测——
1. **批量 socket 回环 1e7 帧吞吐（`recvmmsg 32` / `sendmmsg 16`）**；
2. 真实 UDP + 弱网代理的 5 万帧矩阵（丢包/延迟/FEC/BBR 对照）。

**判定**：`测试不迁移（SKIP）`（1 点——该行所在场景 1 依赖 `recvmmsg/sendmmsg`，Windows 无批量 UDP）。

**四要素**：
1. **测什么能力**：`recvmmsg(32)`/`sendmmsg(16)` 的批量吞吐（1e7 帧）。
2. **为什么 Windows 没有**：同 §1.9——无批量 UDP 系统调用；`WSASendTo` 每条一次。
3. **SKIP 条件**：运行期探测 `UdpBatchSocket::Open` 失败（非 Linux 恒失败）→ 打印
   `[SKIP] bench_weaknet: 批量 UDP 仅 Linux` 并跳过场景 1；场景 2（弱网代理矩阵）可保留。
4. **替代测试建议**：场景 1 改为「`WSASendTo` 逐包循环」的吞吐基准，指标改 `udp.tx.pps_single`，
   **不与 Linux 批量数值横比**；场景 2 原样保留（`loss_proxy.hpp` 是纯用户态）。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

### 1.12 `loss_proxy.hpp`（5 点 = 近似 5）

**行号清单（5）**：`24,25,26,27`（POSIX 头 4：`arpa/inet.h`、`poll.h`、`sys/socket.h`、`unistd.h`）；
`:45`（socket 1：双向 UDP 代理 socket 创建）。

**测试什么**：单进程双向 UDP 丢包代理——按固定概率丢两个方向的包（可复现 xorshift 序列），
供 FEC/重传测试验证弱网行为；与 `fault_proxy.hpp`（定向篡改/重放）互补。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:310/1088`（收发）；`lib/select.c:272 Curl_poll`（`WSAPoll`）。
**判定**：`近似等价`（5/5）。**改法**：winsock 头 + `WSAPoll` + `closesocket`；断言（丢包率、双向独立）不变。

**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

---

## 2. 审计程序 `audit_*`（157 点）

> 审计程序的固定骨架：**压测 + 随机 + 5 场景 + 并发 + 泄漏**，资源观测靠 `/proc`（RSS/fd/僵尸），
> 打桩靠 POSIX socket。迁移动作是「winsock + Win32 指标」，全部为 `近似等价`；
> 唯一 `SKIP` 的是 `audit_capability_stress`（它测的就是 Linux 环境探测矩阵）。
> **本族 18 个文件中有 17 个不注册 CTest**（独立编译运行），迁移优先级低于 §3 的单测。

### 2.1 `audit_capability_stress.cpp`（35 点 = SKIP 35）

**行号清单（35）**：
`40,41,42,43,44,45,46,47,48,49,50,51`（POSIX 头 12：`dirent.h`、`fcntl.h`、`ifaddrs.h`、`sys/epoll.h`、`sys/resource.h`、
`sys/stat.h`、`sys/types.h`、`sys/utsname.h`、`sys/wait.h`、`unistd.h` 等）；
`245,769,814,816,818,820,822,824,826,829,838,841`（`/proc` 12：`/proc/self/status`、`/proc/self/fd`、`/proc/cpuinfo` 等）；
`375,380,385,503,514,796,798,800,802`（目录/文件系统 9：`opendir/readdir/closedir`、`stat`、`readlink`）；
`790,791`（epoll 2：`epoll_create1`/`epoll_ctl`）。

**测试什么**：MOD-37 能力探测的**压测 / 随机环境变体 / 复杂场景**——`/proc` 与 cgroup v1/v2 的注入式伪文件树、
rlimit 阈值、epoll/ifaddrs/statfs 探测、容器限制、畸形输入、探测开关、随机环境组合。

**开源库等价实现**：**无同构实现**。libuv 1.53.0 `src/win/util.c:486`（`GetProcessMemoryInfo`）只覆盖 RSS；

> **已决策（见 `Q04`）**：审计里的 `/proc/self/fd` 维度改「句柄计数」；`/proc/sys` 维度整段删（见 `Q06`：无文件系统，不做运行期调参）。
`/proc`、cgroup、`epoll`、`getifaddrs`、`statfs` 在 `src/win/` 全部没有对应物。

**判定**：`测试不迁移（SKIP）`（35 点）。

**四要素**：
1. **测什么能力**：Linux **环境能力探测矩阵**——`/proc/self/status`（内存/cap）、`/proc/self/fd`（fd 上限）、
   `/proc/cpuinfo`、cgroup v1/v2（`memory.max`/`cpu.max`）、`rlimit`、`epoll`、`getifaddrs`、`statfs`；
   以及用**伪造的伪文件树**注入各种环境变体。
2. **为什么 Windows 没有**：Windows 没有 `/proc`、没有 cgroup、没有 `epoll`/`getifaddrs`/`statfs`；
   等价能力探测是 `GetSystemInfo`/`GlobalMemoryStatusEx`/`GetProcessMemoryInfo`/`GetAdaptersAddresses`/
   `GetDiskFreeSpaceEx`/`GetProcessHandleCount`——**探测项集合都不同**，无法复用同一套伪文件注入。
3. **SKIP 条件**：`#if defined(__linux__)`（文件顶部 12 个 POSIX 头已是硬门）；Windows 下打印
   `[SKIP] audit_capability_stress: /proc/cgroup/epoll 能力探测仅 Linux` 并以 0 退出。
4. **替代测试建议**：Windows 建 `audit_capability_stress_win.cpp`，用 **`ProbeSource` 接口注入**（函数指针表）
   替代「伪 /proc 文件树」，探测项换成 Win32 六件套，断言「Status/Reason 矩阵 + 阈值边界」不变；
   随机环境变体改为「随机让某个 ProbeSource 返回失败」，覆盖同一降级分支。

**合计**：35 点 = 等价 0 / 近似 0 / SKIP **35** / 不需 0。

### 2.2 `audit_fetch_support.hpp`（24 点 = 近似 24）

**行号清单（24）**：`20,21,22,23,24,25,26,27,28,29`（POSIX 头 10：`arpa/inet.h`、`netinet/in.h`、`poll.h`、`pthread.h`、
`sys/socket.h`、`sys/stat.h`、`sys/types.h`、`sys/wait.h`、`unistd.h` 等）；
`352,380`（`/proc` 2：RSS/fd 观测）；`488,493,494,495,498,499,505,510,524,554,564`（socket 11：可脚本化 HTTP 服务器）；
`:500`（POSIX IO 1：`::write` 回响应）。

**测试什么**：fetch 审计（压测/随机/场景）的**测试支撑**——断言宏、可脚本化 HTTP 服务器（自定义状态码/头/chunked/延迟）、
可随机访问的确定性数据流、资源观测（RSS/fd/子进程）、目录残留检查。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`（HTTP 服务器收发）、`src/win/util.c:486`（RSS）、
`src/win/fs.c:1283 fs__unlink`（残留清理）；`pthread` → C++ `std::thread`（标准库）。
**判定**：`近似等价`（24/24）。**改法**：
1. socket 头换 winsock，`::socket/::bind/::listen/::accept` → `WSASocketW/bind/listen/accept`；
2. `pthread_create/join` → `std::thread`（本支撑已用 C++17，可平替）；
3. `:352/380` 的 `/proc/self/status` RSS → `GetProcessMemoryInfo`；fd 计数 → `GetProcessHandleCount`；
4. `sys/wait.h` 的子进程等待 → `WaitForSingleObject`（若 HTTP 服务器不起子进程则直接删除）；
5. 断言（HTTP 状态码/头/字节数）不变。

**合计**：24 点 = 等价 0 / 近似 **24** / SKIP 0 / 不需 0。

### 2.3 `audit_command_stress.cpp`（13 点 = 近似 13）

**行号清单（13）**：`36,37,38,39`（POSIX 头 4：`dirent.h`、`signal.h`、`sys/types.h`、`unistd.h`）；
`101,118,143,166`（`/proc` 4：`ReadSelfStatusKb`、`CountFds`、`CountZombieChildren`）；
`123,126,132,138,160`（目录/文件系统 5：`opendir/readdir/closedir`、`RemoveTree`）。

**测试什么**：MOD-26 command 模块的压测/随机/场景/并发/泄漏——编码/解码基准、执行吞吐、并发池、
fd 泄漏、僵尸子进程计数、进程树回收。

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）替代 `fork/exec`；
`src/win/util.c:486`（`GetProcessMemoryInfo`）；fd 计数 → `GetProcessHandleCount`。
**判定**：`近似等价`（13/13）。**改法**：
1. `fork+exec`/`waitpid` → `CreateProcessW` + `WaitForSingleObject` + `GetExitCodeProcess`；
2. 僵尸计数：Windows 无僵尸（`WaitForSingleObject` 后句柄关闭即回收）→ 改为「句柄数不增长」断言；
3. `/proc/self/status` RSS → `GetProcessMemoryInfo`；`/proc/self/fd` → `GetProcessHandleCount`；
4. 目录遍历 → `FindFirstFileW`/`FindNextFileW` 或 `std::filesystem`。

**合计**：13 点 = 等价 0 / 近似 **13** / SKIP 0 / 不需 0。

### 2.4 `audit_udp_transport_stress.cpp`（13 点 = 近似 13）

**行号清单（13）**：`33,34,35,36,37,38,39,40,41`（POSIX 头 9：`arpa/inet.h`、`dirent.h`、`fcntl.h`、`netdb.h`、
`netinet/in.h`、`poll.h`、`sys/socket.h`、`sys/types.h`、`unistd.h`）；
`103,119,168`（`/proc` 3：fd/RSS 观测）；`:550`（socket 1：回环 `sendto`）。

**测试什么**：`UdpTransport` 独立审计——吞吐压测、随机载荷、5 类场景（丢包/乱序/截断/超时/大包）、并发、fd/CPU 开销。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088/310`；`GetProcessHandleCount`/`GetProcessMemoryInfo`。
**判定**：`近似等价`（13/13）。**改法**：winsock 头 + `WSAPoll` + `closesocket`；
`:103/119/168` 换 Win32 指标；`netdb.h` 的 `getaddrinfo` 在 `<ws2tcpip.h>` 同名；断言不变。

**合计**：13 点 = 等价 0 / 近似 **13** / SKIP 0 / 不需 0。

### 2.5 `audit_peer_hub_stress.cpp`（9 点 = 近似 9）

**行号清单（9）**：`32,33,34,35,36`（POSIX 头 5：`arpa/inet.h`、`dirent.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）；
`96,121`（`/proc` 2：`StatusKb`/`FdCount`）；`126,129`（目录 2：`opendir/readdir`）。

**测试什么**：peer_hub（多 peer UDP 链路）压测/随机/场景——3 peer 并发、消息隔离、RSS/fd 峰值。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088/310`；`GetProcessMemoryInfo`/`GetProcessHandleCount`。
**判定**：`近似等价`（9/9）。**改法**：winsock + Win32 指标；断言（peer 隔离、fd 不增长）不变。

**合计**：9 点 = 等价 0 / 近似 **9** / SKIP 0 / 不需 0。

### 2.6 `audit_transport_stress.cpp`（9 点 = 近似 9）

**行号清单（9）**：`46,47,48,49,50`（POSIX 头 5：`arpa/inet.h`、`netinet/in.h`、`sys/resource.h`、`sys/socket.h`、`unistd.h`）；
`121,129,156`（`/proc` 3：fd/峰值 RSS）；`:707`（socket 1：`MakeTcpPair` 回环连接）。

**测试什么**：transport 模块压测/随机/场景——TCP 吞吐、MemoryTransport 对照、fd/CPU/峰值 RSS。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；`GetProcessHandleCount`/`GetProcessMemoryInfo`。
**判定**：`近似等价`（9/9）。**改法**：winsock + `GetProcessMemoryInfo`（`PeakWorkingSetSize` 直接对应 VmHWM）；
断言（吞吐、峰值 RSS 上界）不变。

**合计**：9 点 = 等价 0 / 近似 **9** / SKIP 0 / 不需 0。

### 2.7 `audit_file_browser_stress.cpp`（9 点 = 近似 9）

**行号清单（9）**：`24,25,26,27,28,29`（POSIX 头 6：`fcntl.h`、`grp.h`、`sys/stat.h`、`sys/types.h`、`sys/wait.h`、`unistd.h`）；
`120,141`（`/proc` 2：`ProcStatusKb`/`CountFds`）；`:640`（目录 1：`RemoveTree` 的 `readdir`）。

**测试什么**：MOD-30 `FileBrowser` 独立审计——压测、随机路径、5 类复杂场景（权限、逃逸、符号链接、超长名、并发）。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1773 fs__stat_path`/`:186 fs__readlink_handle`；
**CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`/`:7904 os_readlink_impl`。
**判定**：`近似等价`（9/9）。**改法**：
1. `lstat` → `GetFileAttributesExW` + `FILE_FLAG_OPEN_REPARSE_POINT`（区分链接）；
2. `grp.h` 的组断言 → Windows 用 SID/ACL（`GetFileSecurity`），无组名等价 → **该子断言删除**（不影响主体）；
3. `/proc` 两项换 Win32 指标；`readdir` → `FindFirstFileW`；
4. 断言（路径逃逸拒绝、权限位、条目数）不变。

**合计**：9 点 = 等价 0 / 近似 **9** / SKIP 0 / 不需 0。

### 2.8 `audit_zip_support.hpp`（8 点 = 近似 8）

**行号清单（8）**：`18,20,21,22,23`（POSIX 头 5：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`sys/types.h`、`unistd.h`）；
`55,69`（`/proc` 2：RSS/fd 观测）；`:328`（socket 1：多线程 HTTP 测试服务器的 `accept`）。

**测试什么**：zip/backup 审计共用支撑——进程级资源观测（RSS/fd/子进程/磁盘占用）、随机变异、
多线程 HTTP 测试服务器（给 backup 上传用）。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；`GetProcessMemoryInfo`/`GetProcessHandleCount`。
**判定**：`近似等价`（8/8）。**改法**：winsock + Win32 指标；`pthread` 已在别处用 `std::thread`；断言不变。

**合计**：8 点 = 等价 0 / 近似 **8** / SKIP 0 / 不需 0。

### 2.9 `audit_relay_stress.cpp`（8 点 = 近似 8）

**行号清单（8）**：`26,113,133`（`/proc` 3：`/proc/self/fd`、`VmRSS`/`VmHWM`）；`30,31,32`（POSIX 头 3：`dirent.h`、`sys/resource.h`、`unistd.h`）；
`138,141`（目录 2：`readdir`/`closedir`）。

**测试什么**：`Relay` 深度压测——双向吞吐、背压、并发 Memory relay、并发 TCP relay、fd/RSS 复核。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；`GetProcessHandleCount`/`GetProcessMemoryInfo`。
**判定**：`近似等价`（8/8）。**改法**：`:26/113/133` 与 `:138/141` 换 Win32 指标；winsock 头；断言不变。

**合计**：8 点 = 等价 0 / 近似 **8** / SKIP 0 / 不需 0。

### 2.10 `audit_session_stress.cpp`（5 点 = 近似 5）

**行号清单（5）**：`:40`（POSIX 头 1：`dirent.h`）；`108,119`（`/proc` 2：`RssKb`/`FdCount`）；`124,127`（目录 2：`readdir`/`closedir`）。

**测试什么**：app::Session（MOD-39）压测/随机/场景——千会话、状态转移、拒绝连接、配对超时、关闭中收包。

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:486`；`GetProcessHandleCount`。
**判定**：`近似等价`（5/5）。**改法**：`:108/119/124/127` 换 Win32 指标，`dirent.h` 删除；断言不变。

**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

### 2.11 `audit_pairing_stress.cpp`（5 点 = 近似 5）

**行号清单（5）**：`:29`（POSIX 头 1：`dirent.h`）；`104,123`（`/proc` 2：`/proc/self/status`、`/proc/self/fd`）；`128,131`（目录 2：`readdir`/`closedir`）。

**测试什么**：pairing 模块压测/随机/场景——编解码基准、配对状态机、并发配对、fd 泄漏。

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:486`；`GetProcessHandleCount`。
**判定**：`近似等价`（5/5）。**改法**：同 §2.10；断言（配对成功率、fd 不增长）不变。

**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

### 2.12 `audit_keystore_stress.cpp`（4 点 = 近似 4）

**行号清单（4）**：`32,33`（POSIX 头 2：`sys/stat.h`、`unistd.h`）；`:146`（`/proc` 1：`/proc/self/statm` 的 RSS）；
`:469`（目录/文件系统 1：`::unlink(m_path)`）。

**测试什么**：keystore 模块压测/随机/场景/并发/泄漏——hex/base64 编解码、常量时间比较、轮换窗口、权限告警。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink`；`src/win/util.c:486`；
**CPython 3.8.2** `Modules/posixmodule.c:4495 os_unlink_impl`/`:2612 os_stat_impl`。
**判定**：`近似等价`（4/4）。**改法**：`unlink` → `DeleteFileW`/`std::filesystem::remove`；
`stat`/`chmod` → `GetFileAttributesExW`/`SetFileSecurityW`；`/proc/self/statm` → `GetProcessMemoryInfo`；
**权限断言（0600）在 Windows 改用 ACL**（若过重，可降级为「文件存在且非共享」断言）。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 2.13 `audit_crypto_stress.cpp`（4 点 = 近似 4）

**行号清单（4）**：`30,32`（POSIX 头 2：`sys/resource.h`、`unistd.h`）；`:108`（`/proc` 1：`/proc/self/statm`）；
`:804`（socket 1：`sockaddr_storage` 地址结构）。

**测试什么**：crypto/x25519 压测/随机/场景——AEAD、ChaCha20、KDF、X25519、重放窗口。

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:486`（`GetProcessMemoryInfo` 替代 statm）；
`sockaddr_storage` 在 `<winsock2.h>` 同名（本项只需换头，不需要改语义）。
**判定**：`近似等价`（4/4）。**改法**：`:30/32` 换 `<windows.h>`/`<process.h>`；
`:108` → `GetProcessMemoryInfo`；`:804` 的 `sockaddr_storage` 来自 winsock；断言（加解密往返、KDF 向量）不变。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 2.14 `audit_fetch_stress.cpp`（3 点 = 近似 3）

**行号清单（3）**：`:20`（POSIX 头 1：`sys/resource.h`）；`512,516`（socket 2：`::socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC)` + `sockaddr_in`）。

**测试什么**：fetch 压测与复杂场景——100MiB 下载（Content-Length/chunked）、1000 并发、重定向链、超时重试、磁盘写失败、流式上限。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；`:486`（RSS）。
**判定**：`近似等价`（3/3）。**改法**：winsock（`SOCK_CLOEXEC` 删除）+ `GetProcessMemoryInfo`；断言（字节数、重试次数、上限拒绝）不变。

**合计**：3 点 = 等价 0 / 近似 **3** / SKIP 0 / 不需 0。

### 2.15 `audit_backup_upload_stress.cpp`（3 点 = 近似 3）

**行号清单（3）**：`32,33`（POSIX 头 2：`sys/socket.h`、`unistd.h`）；`:136`（socket 1：`::socket(AF_INET, SOCK_STREAM)`）。

**测试什么**：backup/upload 压测与复杂场景——1/10/100/500/1000 并发上传、重试后成功、超时、abort、验证后清理。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`。
**判定**：`近似等价`（3/3）。**改法**：winsock + `closesocket`；断言（并发成功率、清理后无残留）不变。

**合计**：3 点 = 等价 0 / 近似 **3** / SKIP 0 / 不需 0。

### 2.16 `audit_session_table_stress.cpp`（2 点 = 近似 2）

**行号清单（2）**：`100,115`（`/proc` 2：`/proc/self/status` 的 `VmRSS`/`VmHWM`）。

**测试什么**：session_table 压测——Add/Find/List/Touch/Tick/Mixed 基准 + RSS 观测。

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:486 uv_resident_set_memory`（`WorkingSetSize`）；
峰值用 `PROCESS_MEMORY_COUNTERS_EX.PeakWorkingSetSize`。
**判定**：`近似等价`（2/2）。**改法**：两处 `ifstream("/proc/self/status")` → `GetProcessMemoryInfo`；
断言（RSS 不随条目数线性增长）不变。

**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

### 2.17 `audit_session_control_stress.cpp`（2 点 = 近似 1 / 不需 1）

**行号清单（2）**：`:99`（平台分支 1：`#if defined(__linux__)` 包住 RSS 读取）；`:100`（`/proc` 1：`ifstream("/proc/self/status")`）。

**测试什么**：session_control 压测——grant/revoke/rotation、idle tick、reads、snapshot、audit 成本。

**判定**：`:99` `不需迁移`（1 点，条件编译指令本身）；`:100` `近似等价`（1 点）。
**改法**：`:100` → `GetProcessMemoryInfo`；`:99` 的 `#if defined(__linux__)` 改为
`#if defined(__linux__) || defined(_WIN32)`（两平台都有 RSS 读取，只是 API 不同），或直接删掉条件编译。

**合计**：2 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 **1**。

### 2.18 `audit_error_reflect.cpp`（1 点 = 不需迁移 1）

**行号清单（1）**：`:58`（平台分支 1：`#if defined(__GNUC__) && !defined(__clang__)`，用于 `__builtin_expect`/`noinline` 包装）。

**测试什么**：`bento::error` / `bento::reflect` 深度审计——Wrap/Join/As/Has/WalkErrors、Registry/Caster/Bind、
错误图随机、深链/宽 join、并发基准。

**判定**：`不需迁移`（1/1）——该行是**编译器分支**（GCC 专属内建），不是平台 API；MSVC 走同一函数（`#else` 分支），
测试主体只用标准库 + `go2cpp/bento/error.hpp`/`reflect.hpp`。**改法**：把 `__GNUC__` 改为
`defined(__GNUC__) || defined(__clang__)` 并补 `__declspec(noinline)` 分支即可（纯编译器适配，不是平台迁移）。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP 0 / 不需 **1**。

---

## 3. 应用模块单测（58 点）

> 本族是**注册进 CTest 的单测**，迁移优先级最高：断言必须逐字保留，只换打桩与路径。
> 例外是 `test_capability.cpp` / `capability_fixture.hpp`——它们测的就是 Linux 探测矩阵（SKIP）。

### 3.1 `test_command.cpp`（11 点 = 近似 11）

**行号清单（11）**：`27,28,29`（POSIX 头 3：`dirent.h`、`sys/types.h`、`unistd.h`）；
`111,136,158`（`/proc` 3：`/proc/<pid>` 子进程状态、僵尸计数、fd 计数）；
`125,131,152,163,166`（目录/文件系统 5：`kill`/`waitpid`/`RemoveTree` 的 `opendir/readdir`）。

**测试什么**：MOD-26 命令协议与执行器 16 场景——帧边界（含 >64KiB 拒绝）、白名单、真实执行、`cwd` 沙箱、
超时杀**进程树**、输出截断、「不经过 shell」的注入面验证。

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）替代 `fork/exec`；
`src/win/process.c:74` 的 Job Object 注释即「杀进程树」的正确做法。
**判定**：`近似等价`（11/11）。**改法**：
1. `fork`+`exec` → `CreateProcessW`（`CREATE_SUSPENDED` → 加入 `CreateJobObject` → `ResumeThread`）；
2. 超时杀进程树 → `TerminateJobObject(hJob, 1)`（**这是关键**：`TerminateProcess` 只杀一个进程）；
3. `waitpid(WNOHANG)` → `WaitForSingleObject(handle, 0)` + `GetExitCodeProcess`；
4. `/proc/<pid>` 的僵尸/fd 计数 → `GetProcessHandleCount` + `GetExitCodeProcess`；
5. 目录清理 → `std::filesystem::remove_all`；断言（退出码、输出截断、注入面拒绝）不变。

**合计**：11 点 = 等价 0 / 近似 **11** / SKIP 0 / 不需 0。

### 3.2 `test_fetch.cpp`（10 点 = 近似 10）

**行号清单（10）**：`29,30,31,32,33,34,35`（POSIX 头 7：`arpa/inet.h`、`netinet/in.h`、`signal.h`、`sys/socket.h`、
`sys/stat.h`、`sys/types.h`、`unistd.h`）；`166,171,172`（socket 3：测试内本地 HTTP server 的 `socket/bind/listen`）。

**测试什么**：MOD-27 下载模块 16 场景——1MB 下载 + SHA-256、404、读超时、重试、大小上限、路径逃逸、重定向、
chunked、截断、https/curl 分支；服务端是**测试内 socket 实现**（不依赖外部进程）。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；**curl 8.5.0** `lib/multi.c:1424 curl_multi_wait`。
**判定**：`近似等价`（10/10）。**改法**：测试内 HTTP server 换 winsock（`WSASocketW/bind/listen/accept`）；
`signal(SIGPIPE)` 删除（Windows 无 SIGPIPE，send 失败返回 `WSAECONNRESET`）；`poll`→`WSAPoll`；
断言（SHA-256、字节数、重试次数、上限拒绝）不变。

**合计**：10 点 = 等价 0 / 近似 **10** / SKIP 0 / 不需 0。

### 3.3 `test_upload.cpp`（5 点 = 近似 5）

**行号清单（5）**：`10,11,12,13`（POSIX 头 4：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）；
`:159`（socket 1：进程内 HTTP test server 的 socket 创建）。

**测试什么**：MOD-31 Upload——PUT/POST、token/header、重试后成功、重试耗尽保留本地包、连接失败、参数校验。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`。
**判定**：`近似等价`（5/5）。**改法**：winsock + `WSAPoll`；断言（状态码、重试次数、本地包保留）不变。

**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

### 3.4 `test_file_browser.cpp`（4 点 = 近似 4）

**行号清单（4）**：`32,33,34,35`（POSIX 头 4：`fcntl.h`、`sys/stat.h`、`sys/types.h`、`unistd.h`）。

**测试什么**：MOD-30 文件浏览 19 场景——列目录（排序/类型/隐藏项）、`Stat`、`Get/Put`、1MB 往返、
路径与符号链接逃逸、不存在、权限、大小上限、条目上限、参数校验。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1773 fs__stat_path`/`:186 fs__readlink_handle`；
**CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`/`:7904 os_readlink_impl`。
**判定**：`近似等价`（4/4）。**改法**：`lstat` → `GetFileAttributesExW` + `FILE_FLAG_OPEN_REPARSE_POINT`；
`unistd.h` → `<io.h>`；权限位（0644）→ 用 ACL 或降级为「可写」断言；断言（逃逸拒绝、条目数、1MB 内容）不变。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 3.5 `test_peer_hub_secure.cpp`（4 点 = 近似 4）

**行号清单（4）**：`20,21,22,23`（POSIX 头 4：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）。

**测试什么**：多 peer PSK 加密——3 peer 双向收发、错误 PSK 拒绝、明文拒绝、per-peer 密钥、安全重传恢复。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088/310`。
**判定**：`近似等价`（4/4）。**改法**：winsock + `closesocket`；断言（AEAD 拒绝、peer 隔离）不变。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 3.6 `test_default_encryption.cpp`（4 点 = 近似 4）

**行号清单（4）**：`18,19,20,21`（POSIX 头 4：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）。

**测试什么**：默认加密策略——`require_encryption=true`、无 PSK 拒绝、显式明文允许、旧端降级拒绝、
`Link`/`PeerHub` 两条链路一致。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088/310`。
**判定**：`近似等价`（4/4）。**改法**：winsock；断言（默认值、错误串、拒绝路径）不变。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 3.7 `test_peer_hub.cpp`（4 点 = 近似 4）

**行号清单（4）**：`19,20,21,22`（POSIX 头 4：`arpa/inet.h`、`netinet/in.h`、`sys/socket.h`、`unistd.h`）。

**测试什么**：1 个 socket 对 3 个 peer，可靠/不可靠混跑且按 peer 隔离；未知 conn_id 拒绝、peer 超时隔离、
`AddPeer` 校验、吞吐、回调移除。

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088/310`。
**判定**：`近似等价`（4/4）。**改法**：winsock；断言（peer 隔离、无串流）不变。

**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

### 3.8 `test_capability.cpp`（3 点 = SKIP 3）

**行号清单（3）**：`19,20,21`（POSIX 头 3：`fcntl.h`、`sys/resource.h`、`unistd.h`）。

**测试什么**：MOD-37 环境能力探测——正常环境、矩阵 API、`/proc` 缺失/不可读、rlimit 阈值、
cgroup v1/v2/混合、容器限制、畸形输入、探测开关、随机环境变体；
夹具 `capability_fixture.hpp` 在临时目录**伪造 `/proc` 与 cgroup 文件树**。

**判定**：`测试不迁移（SKIP）`（3 点）。

**四要素**：
1. **测什么能力**：Linux 环境探测矩阵——`/proc` 伪文件、cgroup v1/v2、`rlimit`、`epoll`、`getifaddrs`、`statfs`，
   以及「伪文件树注入」的故障分支。
2. **为什么 Windows 没有**：无 `/proc`/cgroup；探测项与 Win32 API 不是一一对应（见 §2.1）；伪造文件树的手法无法复用。
3. **SKIP 条件**：`#if defined(__linux__)`（`capability_fixture.hpp` 只提供 POSIX 伪文件树）；Windows 下打印
   `[SKIP] test_capability: /proc/cgroup 探测仅 Linux`。
4. **替代测试建议**：与 §2.1 共用 Windows 版 `ProbeSource` 注入测试（同一套 Status/Reason 矩阵断言），
   本文件的 9 个场景（正常/缺失/不可读/阈值/容器/畸形/开关/随机）按 Win32 探测源重写。

**合计**：3 点 = 等价 0 / 近似 0 / SKIP **3** / 不需 0。

### 3.9 `test_keystore.cpp`（3 点 = 近似 3）

**行号清单（3）**：`25,26`（POSIX 头 2：`sys/stat.h`、`unistd.h`）；`:131`（目录/文件系统 1：`::unlink(m_path)`）。

**测试什么**：MOD-05 密钥管理——hex/base64 加载、脱敏、常量时间比较、轮换窗口、权限告警（0600）、
日志不泄漏、`PeerHub`/`Link` 的 PSK 集成。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink`/`:1773 fs__stat_path`；
**CPython 3.8.2** `Modules/posixmodule.c:4495 os_unlink_impl`/`:2612 os_stat_impl`。
**判定**：`近似等价`（3/3）。**改法**：`unlink` → `DeleteFileW`；`stat`/`chmod` → `GetFileAttributesExW`/`SetFileSecurityW`；
**权限告警子断言**：Windows 用 ACL（「只有当前用户可读」），若过重可降级为「文件非共享」；
其余断言（编码、脱敏、常量时间）不变。

**合计**：3 点 = 等价 0 / 近似 **3** / SKIP 0 / 不需 0。

### 3.10 `test_file_transfer.cpp`（2 点 = 近似 2）

**行号清单（2）**：`25,26`（POSIX 头 2：`sys/types.h`、`unistd.h`）。

**测试什么**：MOD-28 文件传输 14 场景——SHA-256 向量、帧边界、1MB 传输、断点续传、校验失败重试、
路径逃逸拒绝、空文件、大小上限、原子落盘。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink`（原子替换用 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`）。
**判定**：`近似等价`（2/2）。**改法**：`<sys/types.h>` → `<BaseTsd.h>`（`ssize_t`→`SSIZE_T`）；
`unistd.h` → `<io.h>`；原子 rename → `MoveFileExW`；断言（SHA-256、断点偏移、逃逸拒绝）不变。

**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

### 3.11 `test_backup_support.hpp`（1 点 = 近似 1）

**行号清单（1）**：`:11`（POSIX 头 1：`unistd.h`）。

**测试什么**：MOD-31 测试共用辅助——临时目录、随机数据、目录树比较、命令执行。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1283/1288`；`src/win/process.c:899 uv_spawn`。
**判定**：`近似等价`（1/1）。**改法**：`unistd.h` → `<io.h>` + `<direct.h>`（`_mkdir`/`_rmdir`）；
命令执行 → `CreateProcessW`（或 `std::system`）；断言不变。

**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

### 3.12 `test_zip.cpp`（1 点 = 近似 1）

**行号清单（1）**：`:14`（POSIX 头 1：`sys/stat.h`）。

**测试什么**：MOD-31 store-only ZIP——CRC 向量、单文件/目录往返、1MB、上限、非法名、损坏归档、随机树、
系统 `unzip` 交叉验证。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1773 fs__stat_path`；**CPython 3.8.2** `:2612 os_stat_impl`。
**判定**：`近似等价`（1/1）。**改法**：`stat` → `GetFileAttributesExW`；`system("unzip")` 交叉验证改为
「PowerShell `Expand-Archive` 或 7z 可选」——**不存在则跳过该子断言**（CI 不装 7z 也能跑）；断言（CRC、往返内容）不变。

**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

### 3.13 `capability_fixture.hpp`（5 点 = SKIP 5）

**行号清单（5）**：`22,23,24,25`（POSIX 头 4：`fcntl.h`、`sys/stat.h`、`sys/types.h`、`unistd.h`）；
`:56`（POSIX IO 1：`::open` 创建伪 `/proc` 文件）。

**测试什么**：MOD-37 能力探测测试夹具——在临时目录里搭出**可注入的 `/proc` 与 cgroup v1/v2 视图**
（`TempTree` 析构递归删除），供 `test_capability` 与 `audit_capability_stress` 共用。

**判定**：`测试不迁移（SKIP）`（5 点）。

**四要素**：
1. **测什么能力**：伪造 Linux 伪文件树（`/proc/self/status`、`/proc/self/fd`、`cgroup/memory.max` 等）
   并注入读取，制造「缺失/不可读/畸形/阈值」四类环境变体。
2. **为什么 Windows 没有**：Windows 探测代码不读 `/proc`/cgroup（读的是 Win32 API），
   伪造这些文件**不会被任何探测逻辑消费**；且 Windows 无 cgroup 概念。
3. **SKIP 条件**：`#if defined(__linux__)`（夹具的 API 就是「伪造 /proc 路径」）；Windows 下打印
   `[SKIP] capability_fixture: 伪 /proc/cgroup 夹具仅 Linux`。
4. **替代测试建议**：Windows 版夹具改为**注入 `ProbeSource` 函数表**（内存中的假探测源），
   `MakeFailingSource()`/`MakeThresholdSource()` 等辅助替代 `PopulateProc`/`PopulateCgroupV1/V2`；
   同一套 `ProbeOptions` 注入点，断言矩阵不变。

**合计**：5 点 = 等价 0 / 近似 0 / SKIP **5** / 不需 0。

### 3.14 `test_secure_random.cpp`（1 点 = 近似 1）

**行号清单（1）**：`:24`（POSIX 头 1：`sys/random.h`，`getrandom(2)`）。

**测试什么**：安全随机统一后的验证——bento/p2p 两套 `SecureRandomBytes` 的 1e6 字节 χ²、16 字节块唯一性、
「新旧实现不同但都合格」的对比。

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c:12174 os_urandom_impl`（Windows 走 `CryptGenRandom`）；
**libuv 1.53.0** `src/random.c:94 uv_random`（Windows 走 `BCryptGenRandom`）。
**判定**：`近似等价`（1/1）。**改法**：`getrandom(buf, len, 0)` → `BCryptGenRandom(NULL, buf, len, BCRYPT_USE_SYSTEM_PREFERRED_RNG)`；
断言（χ² 落在区间、无重复块）不变；`<sys/random.h>` 删除，加 `<bcrypt.h>` + `#pragma comment(lib, "bcrypt.lib")`。

**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

---

## 4. 基准 / 压测（9 点）

### 4.1 `bench_protocols.cpp`（7 点 = 近似 7）

**行号清单（7）**：`:59`（`sched.h`，affinity）；`61,62,63,64`（`arpa/inet.h`、`netinet/in.h`、`netinet/tcp.h`、`sys/socket.h`）；
`:222`（`/proc/loadavg`）；`:375`（socket 1：`SetNoDelay` 的 `setsockopt(TCP_NODELAY)`）。

**测试什么**：六协议（HTTP/SSE、LinkServer、WS、MQTT、CoAP、SOCKS5）与 OmniNetServer M1 的统一正确性与性能基准；
`loadavg` 打印 + 绑核描述。

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:769/1007`；`src/win/thread.c:178 uv_thread_setaffinity`（`:209/240 SetThreadAffinityMask`）。
**判定**：`近似等价`（7/7）。**改法**：`:59` `<sched.h>`+`cpu_set_t` → `<windows.h>`+`SetThreadAffinityMask`；
`:61-64` 换 winsock；`:222` `/proc/loadavg` → `GetSystemTimes` 自算 CPU 利用率（**阈值重新标定**）；
`:375` `TCP_NODELAY` 在 winsock 同名；断言（吞吐/延迟分位）不变，数值不与 Linux 横比。

**合计**：7 点 = 等价 0 / 近似 **7** / SKIP 0 / 不需 0。

### 4.2 `bench_heartbeat_backoff.cpp`（1 点 = 近似 1）

**行号清单（1）**：`:76`（`/proc` 1：`/proc/self/statm` 的 RSS）。

**测试什么**：MOD-11/12 心跳与退避——吞吐压测、随机不变量、多场景、长稳；RSS 观测。

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:486`（`GetProcessMemoryInfo`）。
**判定**：`近似等价`（1/1）。**改法**：`fopen("/proc/self/statm")` → `GetProcessMemoryInfo`；断言（心跳速率、退避上界）不变。

**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

### 4.3 `bench_frame_stress.cpp`（1 点 = 近似 1）

**行号清单（1）**：`:271`（`/proc` 1：`/proc/self/statm` 的 RSS）。

**测试什么**：MOD-10 帧编解码压测/随机/场景/长稳——编码吞吐、CRC 校验、RSS。

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:486`。
**判定**：`近似等价`（1/1）。**改法**：同 §4.2；断言（吞吐、CRC 一致）不变。

**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

---

## 5. 模块总表

### 5.1 逐文件对账（点数 + 四档分解）

| 文件 | 点数 | 等价 | 近似 | SKIP | 不需 | 章节 |
|---|---:|---:|---:|---:|---:|---|
| `tcp_probe.cpp` | 10 | 0 | 10 | 0 | 0 | §1.1 |
| `udp_probe.cpp` | 5 | 0 | 5 | 0 | 0 | §1.2 |
| `test_tcp_proxy.cpp` | 10 | 0 | 10 | 0 | 0 | §1.3 |
| `test_socks5.cpp` | 7 | 0 | 7 | 0 | 0 | §1.4 |
| `test_relay.cpp` | 9 | 0 | 9 | 0 | 0 | §1.5 |
| `test_transport.cpp` | 9 | 0 | 6 | 0 | 3 | §1.6 |
| `test_udp_transport.cpp` | 4 | 0 | 4 | 0 | 0 | §1.7 |
| `netem_probe.cpp` | 4 | 0 | 0 | 4 | 0 | §1.8 |
| `test_udp_batch.cpp` | 1 | 0 | 0 | 1 | 0 | §1.9 |
| `bench_batch3_link_socket.cpp` | 8 | 0 | 8 | 0 | 0 | §1.10 |
| `bench_weaknet.cpp` | 1 | 0 | 0 | 1 | 0 | §1.11 |
| `loss_proxy.hpp` | 5 | 0 | 5 | 0 | 0 | §1.12 |
| `audit_capability_stress.cpp` | 35 | 0 | 0 | 35 | 0 | §2.1 |
| `audit_fetch_support.hpp` | 24 | 0 | 24 | 0 | 0 | §2.2 |
| `audit_command_stress.cpp` | 13 | 0 | 13 | 0 | 0 | §2.3 |
| `audit_udp_transport_stress.cpp` | 13 | 0 | 13 | 0 | 0 | §2.4 |
| `audit_peer_hub_stress.cpp` | 9 | 0 | 9 | 0 | 0 | §2.5 |
| `audit_transport_stress.cpp` | 9 | 0 | 9 | 0 | 0 | §2.6 |
| `audit_file_browser_stress.cpp` | 9 | 0 | 9 | 0 | 0 | §2.7 |
| `audit_zip_support.hpp` | 8 | 0 | 8 | 0 | 0 | §2.8 |
| `audit_relay_stress.cpp` | 8 | 0 | 8 | 0 | 0 | §2.9 |
| `audit_session_stress.cpp` | 5 | 0 | 5 | 0 | 0 | §2.10 |
| `audit_pairing_stress.cpp` | 5 | 0 | 5 | 0 | 0 | §2.11 |
| `audit_keystore_stress.cpp` | 4 | 0 | 4 | 0 | 0 | §2.12 |
| `audit_crypto_stress.cpp` | 4 | 0 | 4 | 0 | 0 | §2.13 |
| `audit_fetch_stress.cpp` | 3 | 0 | 3 | 0 | 0 | §2.14 |
| `audit_backup_upload_stress.cpp` | 3 | 0 | 3 | 0 | 0 | §2.15 |
| `audit_session_table_stress.cpp` | 2 | 0 | 2 | 0 | 0 | §2.16 |
| `audit_session_control_stress.cpp` | 2 | 0 | 1 | 0 | 1 | §2.17 |
| `audit_error_reflect.cpp` | 1 | 0 | 0 | 0 | 1 | §2.18 |
| `test_command.cpp` | 11 | 0 | 11 | 0 | 0 | §3.1 |
| `test_fetch.cpp` | 10 | 0 | 10 | 0 | 0 | §3.2 |
| `test_upload.cpp` | 5 | 0 | 5 | 0 | 0 | §3.3 |
| `test_file_browser.cpp` | 4 | 0 | 4 | 0 | 0 | §3.4 |
| `test_peer_hub_secure.cpp` | 4 | 0 | 4 | 0 | 0 | §3.5 |
| `test_default_encryption.cpp` | 4 | 0 | 4 | 0 | 0 | §3.6 |
| `test_peer_hub.cpp` | 4 | 0 | 4 | 0 | 0 | §3.7 |
| `test_capability.cpp` | 3 | 0 | 0 | 3 | 0 | §3.8 |
| `test_keystore.cpp` | 3 | 0 | 3 | 0 | 0 | §3.9 |
| `test_file_transfer.cpp` | 2 | 0 | 2 | 0 | 0 | §3.10 |
| `test_backup_support.hpp` | 1 | 0 | 1 | 0 | 0 | §3.11 |
| `test_zip.cpp` | 1 | 0 | 1 | 0 | 0 | §3.12 |
| `capability_fixture.hpp` | 5 | 0 | 0 | 5 | 0 | §3.13 |
| `test_secure_random.cpp` | 1 | 0 | 1 | 0 | 0 | §3.14 |
| `bench_protocols.cpp` | 7 | 0 | 7 | 0 | 0 | §4.1 |
| `bench_heartbeat_backoff.cpp` | 1 | 0 | 1 | 0 | 0 | §4.2 |
| `bench_frame_stress.cpp` | 1 | 0 | 1 | 0 | 0 | §4.3 |
| **合计** | **297** | **0** | **243** | **49** | **5** | 4 节 |

**对账**：0 + 243 + 49 + 5 = **297**；47 个文件逐行相加 = 297（与 `INVENTORY.md` §`tests/bento` 一致）。

### 5.2 四档分布

| 判定 | 点数 | 占比 | 说明 |
|---|---:|---:|---|
| `等价` | 0 | 0% | 本模块 47 个文件全部命中 POSIX 头/socket 调用（见 §0.5）；「能力等价」体现在 243 点的**断言不变** |
| `近似等价` | 243 | 81.8% | 统一改法：`<sys/socket.h>`→`<winsock2.h>`、`::socket`→`WSASocketW`、`/proc`→`GetProcessMemoryInfo`/`GetProcessHandleCount`、`getrusage`→`GetProcessTimes`、`pthread_*`→`std::thread`/`SetThreadAffinityMask`、`unlink`→`DeleteFileW` |
| `测试不迁移（SKIP）` | 49 | 16.5% | 3 类能力：**tc netem / CAP_NET_ADMIN**（4）、**recvmmsg/sendmmsg + SO_REUSEPORT**（2）、**`/proc`+cgroup 能力探测**（43 = 35+3+5） |
| `不需迁移` | 5 | 1.7% | 条件编译指令行：`test_transport.cpp:38/673/1054`、`audit_session_control_stress.cpp:99`、`audit_error_reflect.cpp:58` |

### 5.3 SKIP 清单（每项四要素已给，索引到节）

| # | 测试文件 | SKIP 点 | 能力 | 为什么 Windows 没有 | SKIP 条件 | 替代测试 | 节 |
|---|---|---:|---|---|---|---|---|
| 1 | `netem_probe.cpp` | 4 | `tc netem` 内核级丢包/延迟（需 CAP_NET_ADMIN） | 无 tc/netem；QoS 策略不能注入包级损伤 | **运行期探测**（非 root / `tc` 失败；Windows 恒 SKIP） | 用户态 `loss_proxy.hpp`/`fault_proxy.hpp` 复刻丢包/延迟矩阵 | §1.8 |
| 2 | `test_udp_batch.cpp` | 1 | `recvmmsg/sendmmsg` + `SO_REUSEPORT` | 无批量 UDP API；无 SO_REUSEPORT | `#if defined(__linux__)` + `Open()` 失败即 SKIP | `WSASendTo`/`WSARecvFrom` 循环 + 单队列 `SO_REUSEADDR` | §1.9 |
| 3 | `bench_weaknet.cpp` | 1 | `recvmmsg 32/sendmmsg 16` 批量吞吐 | 同上 | 运行期 `UdpBatchSocket` 不可用 | 逐包 `WSASendTo` 吞吐基准（不与 Linux 横比） | §1.11 |
| 4 | `audit_capability_stress.cpp` | 35 | `/proc`+cgroup+epoll+ifaddrs 能力探测矩阵 | 无 `/proc`/cgroup/epoll/ifaddrs/statfs | `#if defined(__linux__)` | `ProbeSource` 函数表注入 + Win32 六件套 | §2.1 |
| 5 | `test_capability.cpp` | 3 | 同上（单测版） | 同上 | `#if defined(__linux__)` | 同 #4（共用 Windows `ProbeSource`） | §3.8 |
| 6 | `capability_fixture.hpp` | 5 | 伪造 `/proc`/cgroup 伪文件树 | 探测代码不读 `/proc`；无 cgroup | `#if defined(__linux__)` | 内存 `ProbeSource` 假探测源（`MakeFailingSource` 等） | §3.13 |

> **合计 SKIP**：4+1+1+35+3+5 = **49** ✓

### 5.4 替代测试建议汇总（Windows 侧该建什么）

| 替代物 | 覆盖的 SKIP 点 | 开源库依据 |
|---|---:|---|
| 用户态 `loss_proxy.hpp`/`fault_proxy.hpp` 弱网矩阵 | 4（netem 族） | 本仓库纯用户态实现（无开源库依赖） |
| `WSASendTo`/`WSARecvFrom` 循环 + 单队列 | 2（批量 UDP 族） | libuv `src/win/udp.c:1088/310`（单条收发） |
| `ProbeSource` 函数表 + Win32 六件套 | 43（能力探测族） | libuv `src/win/util.c:486`（RSS）；SQLite `src/os_win.c:681`（页大小/粒度） |
| `uv_socketpair` 同款回环 TCP | 8（`socketpair` 族，非 SKIP） | libuv `src/win/tcp.c:1627 uv_socketpair` |
| `CreateProcessW` + Job Object | 11（command 族，非 SKIP） | libuv `src/win/process.c:899/1132` |
| `GetProcessMemoryInfo`/`GetProcessHandleCount` | 全部 `/proc` 观测点（约 60 点） | libuv `src/win/util.c:486`；`GetProcessHandleCount`（kernel32） |

**替代测试数量**：6 条（对应 3 个 SKIP 能力族）；其中 3 条是「新建 Windows 文件」，3 条是「在现有文件加 `_WIN32` 分支」。
**共同原则**（`14-verification-playbook.md` §3）：比**契约**（包数/字节/上限/矩阵 Status），不比内核 qdisc 参数、不与 Linux 数值横比。

### 5.5 未核实项（**如实列出，不假装已验证**）

1. **`netem_probe.cpp` 的用户态 `--drive` 路径是否覆盖 tc netem 的全部场景**：文件确有 `loss_proxy`/`fault_proxy` 驱动，
   但 `tc netem` 还能注入**乱序/重复/包损坏**；用户态代理目前只做丢包/延迟。→ §1.8 的替代建议**只能覆盖丢包/延迟**，
   乱序/重复需在 `loss_proxy.hpp` 里新增（未实现）。
2. **`test_socks5.cpp` 的 `setsockopt(SO_RCVTIMEO)` 在 winsock 接受 `DWORD` 毫秒**：已按此写改法，
   但 **未在 MSVC 14.44 上实测**；若走 `SO_RCVTIMEO` 与 `select` 混用，行为可能不同。
3. **`test_command.cpp` 的「杀进程树」在 Windows 用 Job Object**：`CreateJobObject` + `TerminateJobObject` 的语义
   与 Linux `kill(-pgid, SIGKILL)` 接近，但 **`CREATE_BREAKAWAY_FROM_JOB` 的子进程会逃逸**；测试的「进程树回收」断言
   需在 Windows 实测后确认。
4. **`audit_*` 的 `/proc` 观测点数量**：本文按选中行统计为「约 60 点」（§5.4 表），**未逐行精确复核每个 `/proc` 行的归属**；
   §2/§3 每段的点数已逐文件对账，但「约 60」这个汇总量是估算。
5. **`test_udp_batch.cpp` 只有 1 点**：扫描器只命中文件头注释 `:3`（`recvmmsg/sendmmsg` 字样），
   测试主体（`TestSingleQueueBatch` 等）没有直接出现 `::recvmmsg`（走 `UdpBatchSocket` 封装）；
   本文按「该点所在能力族」判 SKIP，**不是**「该行是测试主体」。
6. **`bench_protocols.cpp` 的 `/proc/loadavg` 替代**：`GetSystemTimes` 只能算 CPU 利用率，
   取不到「1 分钟负载」派生量，**阈值需重新标定**（§4.1 已注明）。

---

## 6. 验收自检

| 项 | 结果 |
|---|---|
| 297 点全部出现 | ✅ 47 文件 × 逐段行号，行号个数 = 段点数；§5.1 逐文件对账 0+243+49+5 = 297 |
| 每个 SKIP 四要素齐全 | ✅ §5.3 共 6 条，每条含「能力 / 为什么 Windows 没有 / SKIP 条件 / 替代测试」，正文对应节有展开 |
| 没有把 Linux 专属写成「不需迁移」 | ✅ tc netem、`recvmmsg/sendmmsg`+`SO_REUSEPORT`、`/proc`+cgroup 能力探测全部进 SKIP；`不需迁移` 只用于 5 个条件编译指令行 |
| 开源库带版本 | ✅ libuv **1.53.0** / CPython **3.8.2** / curl **8.5.0** / SQLite **3.8.2** |
| 未核实项如实列出 | ✅ §5.5 共 6 条 |
