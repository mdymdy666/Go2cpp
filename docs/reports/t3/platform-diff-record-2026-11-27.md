# 批次 2（A 阶段）跨平台差异记录 —— 抽样 24 处

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **仓库/HEAD**：`/UserData/CodexWorkSpace/Go2cpp` @ `d26f29c`（feat/isolated；本轮只读，未编译/未跑测试）
- **抽样**：platform 15 + p2p 3 + bento 3 + tunnel 3 = 24 处（按 D4 影响面抽样，非全量 67 条）
- **方法**：`grep -rn '_WIN32' src/ include/ cmake/` 定位，逐处 `sed` 读实现；按“Go 1.4 → ≥2 工业库 → 结论”顺序判定
- **参照版本**：Go 1.4（`github.com/golang/go/tree/go1.4/src`）；libuv 1.48（docs.libuv.org/en/v1.x）；Boost.Asio 1.83；libcurl 8.x；.NET 8（仅作第二工业参照）
- **结论统计**：①已对齐 **18** / ②有意差异 **5** / ③待修 **1**（#15/#16 于 2026-11-27 修复，见台账 C46/C47）
- **标注约定**：“据 Go 1.4 源码/文档”= 依据标准库该版本源码或公开文档；无法逐行核对的写“未核实”

## 1. platform（15 处）

| # | 差异点（file:line） | Go 1.4 做法 | 工业库 1 | 工业库 2 | 结论 |
|---|---|---|---|---|---|
| 1 | `include/go2cpp/platform/net_types.hpp:355` `writev` 固定返回 -1/ENOSYS | Go 1.4 的 net 包**没有公开 Writev**（`net.Buffers` 是 Go 1.8 引入）；Windows 无 writev 系统调用，多缓冲只能由 WSASend 承担（据 net 包 API 文档） | libuv 1.48 `uv_write` 接受 `uv_buf_t[]`，Windows 走 `WSASend` | Boost.Asio 1.83 `write(socket, buffers)` 在 Windows 底层走 `WSASend` | ②有意差异：POSIX writev 的“部分写前缀原子”在 Windows 无法保持；显式失败优于静默拆成多次 send 造成半帧。各上层已各自回退（见 #17/#18/#24） |
| 2 | `src/network/socket.cpp:211-237` iovec→WSABUF 逐项转换；WSASendMsg 取不到时降级 WSASend/WSASendTo | Go 1.4 Windows netpoll 基于 IOCP + 重叠 WSARecv/WSASend（据 `runtime/netpoll_windows.c`） | libuv `uv_write`→`WSASend` | Asio `win_iocp_socket_send_op`→`WSASend` 多缓冲 | ①已对齐：一次调用提交全部 WSABUF；禁止 `reinterpret_cast`（字段顺序相反）并有 static_assert 防护；单段 >4GiB-1 拒绝 |
| 3 | `include/go2cpp/platform/file_io.hpp:272` `WaitFd` 在 Windows 恒返回 -1 + ENOTSUP | Go 1.4 普通文件在 Windows 走同步 ReadFile，不能进 netpoll；`File.SetDeadline` 仅对支持 deadline 的对象有效（据 os 包文档） | libuv `uv_poll` 文档明确：Windows 只支持 socket | Asio `basic_stream_descriptor` 仅 POSIX；Windows 无文件 poll | ①已对齐：能力缺口显式返回，调用方必须转 `PlatformAbilityError`，不得当超时 |
| 4 | `src/platform/wake_event.cpp:47,69` Windows `CreateEventW(FALSE)`（合并）vs Linux `eventfd`（累积） | Go 1.4 无 eventfd；runtime 用 IOCP 完成端口（据 `runtime/netpoll_windows.c`），应用层用 channel 唤醒 | libuv `uv_async`（Windows 内部事件对象/self-pipe） | Asio `post` + IOCP 唤醒 | ①已对齐：契约写明“Notify 只是提示、多次通知可合并”，Drain 清空；句柄生命周期用 m_users 防悬空 |
| 5 | `src/platform/atomic_file.cpp:60` `MoveFileExW(REPLACE_EXISTING\|WRITE_THROUGH)` + 10×100ms 重试 | Go 1.4 `os.Rename`→`MoveFileEx(MOVEFILE_REPLACE_EXISTING)`（据 `os/file_windows.go`） | libuv `uv_fs_rename`→`MoveFileExW`（src/win/fs.c） | libcurl `lib/rename.c` 用 1s 重试窗口处理“目标被占用” | ①已对齐且更严：只读目标/目录目标快速失败，避免 1s 白等；错误码对齐 EISDIR |
| 6 | `net_types.hpp:479` `fsync/fdatasync`→CRT `_commit` | Go 1.4 `File.Sync`→`FlushFileBuffers`（`syscall.Fsync`，据 `os/file_windows.go`/`syscall_windows.go`） | libuv `uv_fs_fsync`→`FlushFileBuffers` | .NET `FileStream.Flush(true)`→`FlushFileBuffers` | ①已对齐（文件 fd）；目录 fsync 在 Windows 无等价物，Go 同样没有，调用点须 `#if !defined(_WIN32)` 跳过 |
| 7 | `net_types.hpp:552` `O_DIRECTORY/O_NOFOLLOW/O_SYNC` 定义为 0，`O_CLOEXEC`→`O_NOINHERIT` | Go 1.4 `os.OpenFile` 在 Windows 只映射部分标志，O_DIRECTORY 不生效（据 os 包文档） | libuv `uv_fs_open` 忽略 Windows 不支持的 open 标志 | Asio 无跨平台 open 标志抽象 | ②有意差异：为“可编译”定义无害常量，语义差已逐条写入矩阵；风险是未加 `#if` 的调用点静默降级（待审计，见待修 6） |
| 8 | `src/platform/steady_clock.cpp:28,240` QPC + `SetWaitableTimer`（每调用独立句柄） | Go 1.4 runtime nanotime→QPC、usleep→Sleep（据 `runtime/os_windows.c`） | libuv `uv_hrtime`→QPC、`uv_sleep` | Asio `steady_timer`→QPC | ①已对齐；提前唤醒用“循环+重算剩余”处理，不比 nanosleep 弱 |
| 9 | `src/platform/last_error.cpp:31` `WSAGetLastError` vs `errno` | Go 1.4 syscall 同时暴露 errno 与 WSA 错误域，`GetLastError` 单独（据 `syscall_windows.go`） | libuv `uv_translate_sys_error` | Asio `error_code` 分类 | ①已对齐：CreateSocket 失败把 WSA 码归一后同时写 errno，两域可读（P2-13） |
| 10 | `last_error.cpp:39` `FormatMessageW` + UTF-8 + 裁尾部 CR/LF | Go 1.4 `syscall.Errno.Error()` 在 Windows 用 FormatMessage（据 `syscall_windows.go`） | libuv `src/win/error.c` 同样裁 CR/LF | .NET `Win32Exception` | ①已对齐：错误文本可诊断，未知码不伪装成普通 errno |
| 11 | `src/platform/socket_option.cpp:19` Windows 用 `SO_EXCLUSIVEADDRUSE`（而非 SO_REUSEADDR） | Go 1.4 Windows listener 设 `SO_EXCLUSIVEADDRUSE`（据 `net/sockopt_windows.go`） | libuv `uv_tcp_bind` 在 Windows 走 `SO_REUSEADDR`（uv 文档） | .NET `Socket.ExclusiveAddressUse` | ①已对齐（与 Go 同策略）；不设 SO_LINGER 的实测理由已注释 |
| 12 | `include/go2cpp/platform/socket_compat.hpp:147` `CreateSocket`：WSAStartup + 失败写 errno | Go 1.4 runtime 启动时自动 WSAStartup（syscall 初始化） | libuv `uv_loop_init` 内 WSAStartup | Asio `detail/winsock_init` | ①已对齐：`EnsureWinsockOnce` 进程级一次 |
| 13 | `socket_compat.hpp:191` `ioctlsocket(FIONBIO)` vs `fcntl(O_NONBLOCK)` | Go 1.4 `syscall.SetNonblock`→`ioctlsocket(FIONBIO)`（据 `syscall_windows.go`） | libuv `uv__nonblock`→`ioctlsocket` | Asio `socket_option::non_blocking` | ①已对齐 |
| 14 | `socket_compat.hpp:258` `SetHandleInformation` vs `FD_CLOEXEC` | Go 1.4 `syscall.CloseOnExec` 在 Windows 为空操作（句柄默认不可继承） | libuv `uv__cloexec`→`SetHandleInformation` | Asio native handle 默认不可继承（文档） | ①已对齐；对无效句柄返回 false，文档已按实现更正 |
| 15 | `net_types.hpp:360-452` MinGW（`GO2CPP_HAS_POLL=0`）无 poll.h → **select 回退**；`socket_compat.hpp:483` `WaitSocket` 走 `::poll` | Go 1.4 用 IOCP，无 FD_SETSIZE 64 限制（据 `runtime/netpoll_windows.c`） | libuv 用 IOCP，无 64 限制 | Asio select 后端同样受 FD_SETSIZE 限制 | ①**已修（2026-11-27，C46）**：删除 select 回退，MinGW/MSVC 统一 `WSAPoll`（MinGW-w64 13 `winsock2.h:1245` 无条件声明，实测）；`PollSocketOnce`/`PollSocketsOnce` 同步；`WaitSocket` 改非限定 `poll()`。回归 `test_platform_cross.cpp::TestPollBeyondFdSetSize`（80 socket）。 |

## 2. p2p（3 处）

| # | 差异点（file:line） | Go 1.4 做法 | 工业库 1 | 工业库 2 | 结论 |
|---|---|---|---|---|---|
| 16 | `src/p2p/transport.cpp:89` `CreateSocket`→`static_cast<int>`；`m_fd` 仍是 int；`turn_server.cpp:212` 同样 | Go 1.4 用 `uintptr`/`syscall.Handle` 保存 SOCKET，不用 int（据 syscall 类型） | libuv `uv_os_fd_t`（Windows 是 HANDLE） | Asio `native_handle_type`=SOCKET | ①**已修（2026-11-27，C47）**：p2p 全部 fd 存储改 `SocketHandle`（Win `uintptr_t`/POSIX `int`），`UdpTransport::handle()` 返回完整句柄（旧 `fd()` 保留 int 兼容），有效性改 `IsValidSocket()`，系统调用经 `ToNative()`。回归 `test_public_api_surface.cpp::TestUdpTransportHandleWidth` + `static_assert`。 |
| 17 | `src/p2p/turn_server.cpp:44` 局部 `PollSockets` 在 Windows 直接用 `WSAPoll` | Go 1.4 IOCP 无 64 fd 上限 | libuv IOCP | Asio IOCP | ①已对齐（局部规避 #15 的 select 64 上限）；代价是 platform 抽象不统一 |
| 18 | `turn_server.cpp:522` Windows 无 sendmsg → 把 header/peer/payload 拼成一个 buffer 再单次 `SendTo` | Go 1.4 UDP 用 WSASendTo 单缓冲；多段需用户态拼（据 net 包） | libuv `uv_udp_send` 只接受单个 uv_buf_t | Asio `send_to` 单缓冲 | ①已对齐：单次 sendto 保持一个数据报边界，代价一次拷贝（约 header+payload 字节数） |

## 3. bento（3 处）

| # | 差异点（file:line） | Go 1.4 做法 | 工业库 1 | 工业库 2 | 结论 |
|---|---|---|---|---|---|
| 19 | `src/bento/net/link.cpp:23` `recvmmsg`→逐包 recvfrom；`peer_hub.cpp:634` `sendmmsg`→逐帧 SendTo | Go 1.4 无 recvmmsg/sendmmsg，标准库循环 recvfrom/WSARecvFrom（据 net 包） | libuv `uv_udp_recv` 逐包 | Asio `receive_from` 逐包 | ①已对齐：数据报边界语义一致；放弃单次批量 syscall 的吞吐收益 |
| 20 | `link.cpp:1135` Windows 无 eventfd → `rx_threads` 强制置 0 + 告警一次，退回单线程轮询 | Go 1.4 无 eventfd；用 channel/select 唤醒 | libuv `uv_async`（Windows 内部事件对象） | Asio `post` + IOCP | ②有意差异：不伪造并发能力，显式降级并告警；Windows 收包并发度下降 |
| 21 | `link.cpp:66` + `src/platform/steady_clock.cpp:157` `timeBeginPeriod(1)` | Go 1.4 `runtime/os_windows.c:135` 调用 `timeBeginPeriod(1)`（项目注释引用） | libuv Windows 初始化同样 `timeBeginPeriod(1)`（src/win/core.c） | Asio 不自动调整 | ①已对齐：避免 15.6ms 定时器粒度把 1ms 等待放大 |

## 4. tunnel（3 处）

| # | 差异点（file:line） | Go 1.4 做法 | 工业库 1 | 工业库 2 | 结论 |
|---|---|---|---|---|---|
| 22 | `src/tunnel/tls_schannel.hpp:5-30` Windows TLS 用 Schannel；`net.cpp:1424` `PollFd` 无 fiber 时走 `WaitSocket` | Go 1.4 crypto/tls 是**纯 Go 实现**，Windows 也用 Go 自己的 TLS，不用 Schannel（据 crypto/tls 文档） | libcurl `lib/vtls/schannel.c`（同一取舍） | .NET `SslStream`（Schannel 后端） | ②有意差异：Windows 不引入 OpenSSL，用系统 Schannel；代价是握手状态机/证书导入自实现。等待路径 Windows 无协程 fiber，退回线程阻塞（单 fd，不受 select 64 上限） |
| 23 | `tls_schannel.hpp:348-455` 私钥导入只认 RSA（PKCS#8/PKCS#1 RSA），CAPI `PROV_RSA_AES` | Go 1.4 crypto/tls 支持 RSA 与 ECDSA 证书（据 crypto/tls 文档） | POSIX/OpenSSL 后端支持 ECDSA | libcurl schannel 同样受 CAPI 私钥限制 | ③待修：ECDSA 证书在 Windows 无法启动 TLS；影响面=使用 ECDSA 证书的部署；预估 1-2 人日（CNG key 导入，或启动时明确报错+文档） |
| 24 | `net.cpp:1815` `TcpConn::WriteV` 在 Windows 逐段 `platform::Send`（无 writev） | Go 1.4 `TCPConn` 只有 Write（单缓冲），无 Writev；批量需调用方拼 | libuv `uv_write`→WSASend 多缓冲 | Asio `write` 多缓冲 | ②有意差异：TCP 字节流语义等价（分段只影响 TCP 段边界）；mux 每批 frames*2 次 syscall，吞吐待优化（未测） |

## 5. 待修清单（按影响面/优先级）

| 优先级 | 项 | 差距与影响 | 建议 |
|---|---|---|---|
| P2 ✅ 已修（2026-11-27） | #15 platform::poll 的 MinGW select 回退 | 多 fd poll 超过 64 个时 FD_SET 静默丢弃，数据面静默断流；p2p 已局部规避，其它多 fd 调用点未核实 | platform 层统一 WSAPoll（MinGW 也声明），或加 fd_count 断言+文档；grep 所有 `platform::poll` 调用点 |
| P2 ✅ 已修（2026-11-27） | #16 p2p 的 int fd 截断 | SOCKET 高 32 位可能丢失，Windows 上 p2p 全部 UDP 句柄受影响；实测句柄值通常较小 | `m_fd`/内部接口改 `SocketHandle`（预估 2-3 人日，波及 p2p 内部签名） |
| P2 | #23 Schannel 私钥仅 RSA | ECDSA 证书部署直接失败；错误信息可能只报 SEC_E_NO_CREDENTIALS | CNG key 导入（1-2 人日）或启动时检测证书类型并明确报错+文档 |
| P2 | #24 tunnel WriteV 逐段 send | 正确性可接受，但每批多 frames*2 次 syscall；高吞吐场景 CPU/延迟上升（未测） | platform 暴露 `SendV(WSASend)`，tunnel 按批提交；先做基准再决定 |
| P2 | #7 O_DIRECTORY/O_NOFOLLOW 静默降级 | 未加 `#if` 的调用点会以为目录/符号链接语义已生效 | 审计 `storage`/`path`/`os` 调用点，逐个显式判断或返回 ENOTSUP |
| P2（待核实升级） | #3 WaitFd ENOTSUP 的调用点 | 若调用方把 -1 当“超时”而非能力缺失，会静默丢事件（本轮未逐个调用点核实） | grep `WaitFd(`，确认都转 `PlatformAbilityError`；发现误用升 P1 |

## 6. 未核实 / 方法与限制

- **未核实**：Go 1.4 `os.File.SetDeadline` 对普通文件的逐行实现（只按 os 包文档表述）；Go 1.4 net 包内部是否在个别路径使用 WSASend 多缓冲（公开 API 无 Writev 是确定的，内部路径未逐行核对）。
- **未核实**：libuv/libcurl 具体小版本以文档为准（本项目未链接这些库，仅作设计参照）；Boost.Asio 版本按 1.83 文档。
- **未验证编译/运行**：本轮只读源码 + 写文档，HEAD `d26f29c` 的 Windows 构建/ctest 由父 agent 的全量 ctest 覆盖；结论中的“已对齐”指**实现语义与参照一致**，不等于已实测。
- **抽查证据**（3 处）：#1 `sed -n '340,365p' net_types.hpp` 确认 `return -1; errno=ENOSYS`；#5 `sed -n '40,115p' atomic_file.cpp` 确认 `kMoveFlags`、10×100ms 重试、只读/目录快速失败；#22 `sed -n '1,55p' tls_schannel.hpp` 确认 Schannel/SSPI 后端与 libcurl schannel 的同源取舍。
- **文件所有权**：本轮只新增本文件，未改代码/测试/其它文档，未提交。
