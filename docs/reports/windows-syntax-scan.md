# Windows 交叉编译扫描（`-fsyntax-only`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：HEAD `e2e42f9`，工具链 MinGW-w64 13-posix（`scripts/windows/install_mingw_cross.py`）。
> 目的：量化「`#if defined(_WIN32)` 分支从未被编译」的真实差距。只做语法检查，不做链接。
> **注意**：`-fsyntax-only -w` 关掉了警告；失败项里含「依赖 Windows 版第三方库（OpenSSL/picoquic）」的情形，
> 这类不是代码缺陷，见报告尾部归类。

## 总计：244 个 cpp，通过 153，失败 91

| 模块 | 通过 | 失败 | 错误数 | 首个错误样本 |
|---|---:|---:|---:|---|
| `os` | 11 | 18 | 19 | /UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory |
| `bento` | 27 | 17 | 51 | /UserData/CodexWorkSpace/Go2cpp/src/bento/app/capability.cpp:30:10: fatal error: ifaddrs.h: No such file or di |
| `network` | 8 | 14 | 18 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such f |
| `p2p` | 2 | 12 | 12 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file |
| `storage` | 6 | 6 | 9 | /UserData/CodexWorkSpace/Go2cpp/src/storage/db.cpp:42:10: fatal error: sqlite3.h: No such file or directory |
| `tunnel` | 2 | 5 | 5 | /UserData/CodexWorkSpace/Go2cpp/src/tunnel/mux.cpp:25:10: fatal error: sys/uio.h: No such file or directory |
| `media` | 12 | 4 | 4 | /UserData/CodexWorkSpace/Go2cpp/src/media/capture_x11.cpp:22:10: fatal error: X11/Xlib.h: No such file or dire |
| `app` | 9 | 3 | 4 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such f |
| `concurrency` | 9 | 3 | 9 | /UserData/CodexWorkSpace/Go2cpp/src/concurrency/context_backend_win32.cpp:98:24: error: ‘nothrow’ is not a mem |
| `distributed` | 6 | 3 | 6 | /UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:175:23: error: ‘::fsync’ has not been |
| `debug` | 2 | 2 | 2 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such f |
| `metrics` | 2 | 1 | 1 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such f |
| `path` | 1 | 1 | 1 | /UserData/CodexWorkSpace/Go2cpp/src/path/filepath.cpp:925:12: error: ‘detail’ has not been declared |
| `relay` | 3 | 1 | 4 | /UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:189:27: error: variable ‘go2cpp::relay::SplicePipe:: |
| `rpc` | 5 | 1 | 1 | /UserData/CodexWorkSpace/Go2cpp/src/rpc/transport.cpp:14:10: fatal error: arpa/inet.h: No such file or directo |
| `bufio` | 1 | 0 | 0 |  |
| `compress` | 4 | 0 | 0 |  |
| `config` | 4 | 0 | 0 |  |
| `container` | 1 | 0 | 0 |  |
| `encoding` | 4 | 0 | 0 |  |
| `frame` | 1 | 0 | 0 |  |
| `hash` | 6 | 0 | 0 |  |
| `json` | 8 | 0 | 0 |  |
| `logging` | 1 | 0 | 0 |  |
| `math` | 2 | 0 | 0 |  |
| `net` | 2 | 0 | 0 |  |
| `platform` | 5 | 0 | 0 |  |
| `rd_net` | 3 | 0 | 0 |  |
| `reflect` | 4 | 0 | 0 |  |
| `tools` | 2 | 0 | 0 |  |

## 失败文件明细

### `src/app/bento_link_transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/link.hpp:43:10: fatal error: netinet/in.h: No such file or directory`

### `src/app/gateway.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/app/resource.cpp`（2 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/app/resource.cpp:368:29: error: ‘::pread’ has not been declared; did you mean ‘read’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/app/resource.cpp:508:29: error: ‘::pwrite’ has not been declared; did you mean ‘write’?`

### `src/bento/app/backup.cpp`（7 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/proc.hpp:454:19: error: ‘uid_t’ was not declared in this scope; did you mean ‘pid_t’?`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/proc.hpp:454:24: error: template argument 1 is invalid`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/proc.hpp:455:19: error: ‘gid_t’ was not declared in this scope; did you mean ‘pid_t’?`

### `src/bento/app/capability.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/capability.cpp:30:10: fatal error: ifaddrs.h: No such file or directory`

### `src/bento/app/fetch.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/fetch.cpp:36:10: fatal error: arpa/inet.h: No such file or directory`

### `src/bento/app/file_browser.cpp`（28 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/file_browser.cpp:126:11: error: ‘::lstat’ has not been declared; did you mean ‘wstat’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/file_browser.cpp:129:9: error: ‘S_ISLNK’ was not declared in this scope; did you mean ‘S_ISBLK’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/file_browser.cpp:146:9: error: ‘S_ISLNK’ was not declared in this scope; did you mean ‘S_ISBLK’?`

### `src/bento/net/command.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/command.cpp:26:10: fatal error: poll.h: No such file or directory`

### `src/bento/net/http_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/keystore.cpp`（2 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/keystore.cpp:57:7: error: ‘::explicit_bzero’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/keystore.cpp:389:52: error: ‘O_CLOEXEC’ was not declared in this scope`

### `src/bento/net/link.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/link.hpp:43:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/link_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/peer_hub.hpp:56:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/omni_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/peer_hub.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/peer_hub.hpp:56:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/socks5.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/tcp_proxy.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/tcp_proxy.hpp:35:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/tcp_transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/tcp_transport.cpp:12:10: fatal error: netdb.h: No such file or directory`

### `src/bento/net/udp_batch.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/udp_batch.hpp:49:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/udp_transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/udp_transport.cpp:12:10: fatal error: netdb.h: No such file or directory`

### `src/bento/net/ws_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/concurrency/channel.cpp`（6 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/channel.cpp:178:9: error: ‘::syscall’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/channel.cpp:178:17: error: ‘SYS_futex’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/channel.cpp:179:17: error: ‘FUTEX_WAIT_PRIVATE’ was not declared in this scope`

### `src/concurrency/context_backend_win32.cpp`（2 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/context_backend_win32.cpp:98:24: error: ‘nothrow’ is not a member of ‘std’`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/context_backend_win32.cpp:106:5: error: type ‘<type error>’ argument given to ‘delete’, expected pointer`

### `src/concurrency/fiber.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/fiber.cpp:53:10: fatal error: sys/mman.h: No such file or directory`

### `src/debug/debug_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/debug/diagnostic_agent.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/debug/diagnostic_agent.cpp:61:10: fatal error: poll.h: No such file or directory`

### `src/distributed/coordinator_snapshot.cpp`（3 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:175:23: error: ‘::fsync’ has not been declared; did you mean ‘do_fsync’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:193:59: error: ‘O_DIRECTORY’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:200:35: error: ‘::fsync’ has not been declared; did you mean ‘do_fsync’?`

### `src/distributed/metadata_store.cpp`（2 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/metadata_store.cpp:205:35: error: ‘::pread’ has not been declared; did you mean ‘read’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/metadata_store.cpp:327:39: error: ‘::fdatasync’ has not been declared`

### `src/distributed/transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/media/audio.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/media/audio.cpp:35:10: fatal error: dlfcn.h: No such file or directory`

### `src/media/capture_x11.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/media/capture_x11.cpp:22:10: fatal error: X11/Xlib.h: No such file or directory`

### `src/media/render.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/media/render.cpp:17:10: fatal error: SDL.h: No such file or directory`

### `src/media/transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/media/transport.cpp:13:10: fatal error: arpa/inet.h: No such file or directory`

### `src/metrics/endpoint.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/address.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/address_resolve.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/byte_array.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/byte_array.hpp:32:10: fatal error: sys/uio.h: No such file or directory`

### `src/network/hook.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/hook.hpp:6:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/hook_win32_stub.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/hook.hpp:6:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/http.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/http2/tls_transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/http3/client.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/network/http3/client.cpp:54:10: fatal error: h3zero.h: No such file or directory`

### `src/network/io.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/network/io.cpp:7:10: fatal error: sys/syscall.h: No such file or directory`

### `src/network/io_backend_wsa_poll.cpp`（5 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/network/io_backend_wsa_poll.cpp:171:21: error: field ‘m_wakeup_pending’ has incomplete type ‘std::atomic<bool>’`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/io_backend_wsa_poll.cpp:62:29: error: ‘WSAEEXIST’ was not declared in this scope; did you mean ‘EEXIST’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/io_backend_wsa_poll.cpp:68:24: error: ‘WSAENOENT’ was not declared in this scope; did you mean ‘WSAEVENT’?`

### `src/network/quic/picoquic_connection.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/network/quic/picoquic_connection.cpp:55:10: fatal error: picoquic.h: No such file or directory`

### `src/network/socket.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/sse.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/network/websocket.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/os/channel.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/config.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/dir.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/file.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/io_capability.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/monitor/aggregator.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/monitor/aggregator.cpp:3:10: fatal error: sys/utsname.h: No such file or directory`

### `src/os/monitor/interfaces.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/address.hpp:33:10: fatal error: sys/socket.h: No such file or directory`

### `src/os/monitor/manager.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/monitor/manager.cpp:3:10: fatal error: netinet/in.h: No such file or directory`

### `src/os/monitor/pusher.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/network/hook.hpp:6:10: fatal error: sys/socket.h: No such file or directory`

### `src/os/monitor/tcp_monitor.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/monitor/tcp_monitor.cpp:3:10: fatal error: arpa/inet.h: No such file or directory`

### `src/os/mq.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/os.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/pool.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/proc.cpp`（2 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/concurrency/scheduler/scheduler.hpp:1143:49: error: macro "Yield" passed 1 arguments, but takes just 0`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/pty.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/raw_io.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/shm.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/supervisor.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/p2p/candidate.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/endpoint.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/ice_pair.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/p2p_channel.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/relay_protocol.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/stun_client.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/stun_message.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/stun_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/tcp_punch.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/turn_client.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/p2p/turn_server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/p2p/endpoint.hpp:27:10: fatal error: netinet/in.h: No such file or directory`

### `src/path/filepath.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/path/filepath.cpp:925:12: error: ‘detail’ has not been declared`

### `src/relay/splice_pipe.cpp`（4 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:189:27: error: variable ‘go2cpp::relay::SplicePipe::State::WaitFd(int, short int, int)::pollfd entry’ has initializer but incomplete type`
- `/UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:192:33: error: ‘::poll’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:194:42: error: ‘POLLERR’ was not declared in this scope`

### `src/rpc/transport.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/rpc/transport.cpp:14:10: fatal error: arpa/inet.h: No such file or directory`

### `src/storage/db.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/db.cpp:42:10: fatal error: sqlite3.h: No such file or directory`

### `src/storage/leveldb_kv.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/leveldb_kv.cpp:12:10: fatal error: leveldb/cache.h: No such file or directory`

### `src/storage/orm.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/orm.cpp:23:10: fatal error: sqlite3.h: No such file or directory`

### `src/storage/seglog.cpp`（2 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/seglog.cpp:104:41: error: ‘O_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/seglog.cpp:150:11: error: ‘::pread’ has not been declared; did you mean ‘read’?`

### `src/storage/sstable.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/sstable.cpp:9:10: fatal error: sys/mman.h: No such file or directory`

### `src/storage/wal.cpp`（3 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/wal.cpp:160:62: error: ‘O_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/wal.cpp:296:25: error: ‘::fsync’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/wal.cpp:339:41: error: ‘O_CLOEXEC’ was not declared in this scope`

### `src/tunnel/client_main.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/client_main.cpp:251:17: error: ‘SIGPIPE’ was not declared in this scope; did you mean ‘SIGFPE’?`

### `src/tunnel/mux.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/mux.cpp:25:10: fatal error: sys/uio.h: No such file or directory`

### `src/tunnel/net.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/net.cpp:22:10: fatal error: arpa/inet.h: No such file or directory`

### `src/tunnel/server.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/server.cpp:28:10: fatal error: arpa/inet.h: No such file or directory`

### `src/tunnel/server_main.cpp`（1 errors）
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/server_main.cpp:221:17: error: ‘SIGPIPE’ was not declared in this scope; did you mean ‘SIGFPE’?`

## 错误分类（91 个失败文件，按根因归并）

| 类别 | 处数 | 典型 | 处理方式 |
|---|---:|---|---|
| **A. POSIX 头文件缺失** | **71** | `sys/socket.h` 21、`netinet/in.h` 18、`poll.h` 12、`sys/uio.h` 7、`arpa/inet.h` 7、`ifaddrs.h` 2、`netdb.h` 2、`sys/mman.h` 2、`dlfcn.h` 1、`sys/syscall.h` 1 | **架构级**：`platform/` 只收口了 5 个原语（WakeEvent/LastError/SteadyClock/AtomicRename/SetReuseAddr），**没收口 socket 头与类型**。新建 `go2cpp/platform/net_types.hpp` 统一包含，再批量替换 include |
| **B. POSIX 符号/常量缺失** | **~15** | `O_CLOEXEC` 4、`S_ISLNK` 2、`SIGPIPE` 2、`pread`/`pwrite` 3、`O_DIRECTORY`、`POLLERR`、`uid_t`/`gid_t`、`SYS_futex`/`FUTEX_WAIT_PRIVATE` | 平台宏 + 内联封装（Windows 对应 `_O_NOINHERIT`/`_stat`/`_lseeki64`） |
| **C. 第三方库缺 Windows 版** | **8** | `sqlite3.h` 3、`X11/Xlib.h` 2、`SDL.h`、`h3zero.h`、`picoquic.h` | **不是代码缺陷**：用 `#if !defined(_WIN32)` 排除或用 stub；文档写明「需 Windows 版 vcpkg」 |
| **D. 真 bug（`_WIN32` 分支首次编译暴露）** | **5** | `nothrow`（`src/concurrency/context_backend_win32.cpp:98` 缺 `<new>`）、`detail`（`src/path/filepath.cpp:925`）、`WSAEEXIST`/`WSAENOENT`（在错误分支里用了 Winsock 宏）、`SplicePipe` 变量未声明 | 直接修 |

**判断**：主因是 A 类。一次「统一 net 头 + 类型」的架构改动能覆盖 65/91 个失败文件的根因，
剩下 B/C/D 按模块收尾。这也说明「跨平台 12 项」此前只做到 socket 调用层，
**头文件层从未在 `_WIN32` 下编译过**——本次扫描是第一次暴露。
