# Windows 交叉编译扫描（复查 v2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线 v1（`8b1e081`）：244 cpp / **153 通过 / 91 失败**。
> 本次（`09b5eab` 之后）：**176 通过 / 68 失败**。
> 工具链：MinGW-w64 13-posix（`scripts/windows/install_mingw_cross.py`），`-fsyntax-only -w`。
> 说明：剩余失败含「设计性不支持」（epoll/hook/sendfile/64 位 SOCKET/缺第三方库），见下表与 v1 报告的未支持清单。

## 总计：244 个 cpp，通过 **176**（v1 153，Δ+23），失败 **68**（v1 91，Δ-23）

| 模块 | 通过 | 失败 | 首个错误 |
|---|---:|---:|---|
| `bento` | 27 | 17 | /UserData/CodexWorkSpace/Go2cpp/src/bento/app/capability.cpp:30:10: fatal error: ifaddrs.h: No such  |
| `os` | 13 | 16 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such f |
| `network` | 16 | 6 | /UserData/CodexWorkSpace/Go2cpp/src/network/hook.cpp:64:2: error: #error "go2cpp hook interposition  |
| `storage` | 6 | 6 | /UserData/CodexWorkSpace/Go2cpp/src/storage/db.cpp:42:10: fatal error: sqlite3.h: No such file or di |
| `media` | 12 | 4 | /UserData/CodexWorkSpace/Go2cpp/src/media/audio.cpp:35:10: fatal error: dlfcn.h: No such file or dir |
| `p2p` | 10 | 4 | /UserData/CodexWorkSpace/Go2cpp/src/p2p/stun_server.cpp:48:66: error: ‘SOCK_CLOEXEC’ was not declare |
| `app` | 9 | 3 | /UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/link.hpp:43:10: fatal error: netinet/in.h:  |
| `concurrency` | 9 | 3 | /UserData/CodexWorkSpace/Go2cpp/src/concurrency/context_backend_win32.cpp:98:24: error: ‘nothrow’ is |
| `distributed` | 6 | 3 | /UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:175:23: error: ‘::fsync’ ha |
| `debug` | 2 | 2 | /UserData/CodexWorkSpace/Go2cpp/src/debug/diagnostic_agent.cpp:61:10: fatal error: poll.h: No such f |
| `path` | 1 | 1 | /UserData/CodexWorkSpace/Go2cpp/src/path/filepath.cpp:925:12: error: ‘detail’ has not been declared |
| `relay` | 3 | 1 | /UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:189:27: error: variable ‘go2cpp::relay::Sp |
| `rpc` | 5 | 1 | /UserData/CodexWorkSpace/Go2cpp/src/rpc/transport.cpp:32:25: error: ‘::fcntl’ has not been declared |
| `tunnel` | 6 | 1 | /UserData/CodexWorkSpace/Go2cpp/src/tunnel/net.cpp:107:25: error: ‘::fcntl’ has not been declared |
| `bufio` | 1 | 0 |  |
| `compress` | 4 | 0 |  |
| `config` | 4 | 0 |  |
| `container` | 1 | 0 |  |
| `encoding` | 4 | 0 |  |
| `frame` | 1 | 0 |  |
| `hash` | 6 | 0 |  |
| `json` | 8 | 0 |  |
| `logging` | 1 | 0 |  |
| `math` | 2 | 0 |  |
| `metrics` | 3 | 0 |  |
| `net` | 2 | 0 |  |
| `platform` | 5 | 0 |  |
| `rd_net` | 3 | 0 |  |
| `reflect` | 4 | 0 |  |
| `tools` | 2 | 0 |  |

## 失败明细

### `src/app/bento_link_transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/link.hpp:43:10: fatal error: netinet/in.h: No such file or directory`

### `src/app/gateway.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/app/gateway.cpp:275:42: error: ‘MSG_NOSIGNAL’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/app/gateway.cpp:1426:40: error: ‘SHUT_RDWR’ was not declared in this scope`

### `src/app/resource.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/app/resource.cpp:368:29: error: ‘::pread’ has not been declared; did you mean ‘read’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/app/resource.cpp:508:29: error: ‘::pwrite’ has not been declared; did you mean ‘write’?`

### `src/bento/app/backup.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/proc.hpp:454:19: error: ‘uid_t’ was not declared in this scope; did you mean ‘pid_t’?`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/proc.hpp:454:24: error: template argument 1 is invalid`

### `src/bento/app/capability.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/capability.cpp:30:10: fatal error: ifaddrs.h: No such file or directory`

### `src/bento/app/fetch.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/fetch.cpp:36:10: fatal error: arpa/inet.h: No such file or directory`

### `src/bento/app/file_browser.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/file_browser.cpp:126:11: error: ‘::lstat’ has not been declared; did you mean ‘wstat’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/app/file_browser.cpp:129:9: error: ‘S_ISLNK’ was not declared in this scope; did you mean ‘S_ISBLK’?`

### `src/bento/net/command.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/command.cpp:26:10: fatal error: poll.h: No such file or directory`

### `src/bento/net/http_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/http_server.cpp:14:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/keystore.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/keystore.cpp:57:7: error: ‘::explicit_bzero’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/keystore.cpp:389:52: error: ‘O_CLOEXEC’ was not declared in this scope`

### `src/bento/net/link.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/link.hpp:43:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/link_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/peer_hub.hpp:56:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/omni_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/peer_hub.hpp:56:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/peer_hub.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/peer_hub.hpp:56:10: fatal error: netinet/in.h: No such file or directory`

### `src/bento/net/socks5.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/socks5.cpp:39:10: fatal error: arpa/inet.h: No such file or directory`

### `src/bento/net/tcp_proxy.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/tcp_proxy.hpp:35:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/tcp_transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/tcp_transport.cpp:12:10: fatal error: netdb.h: No such file or directory`

### `src/bento/net/udp_batch.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/bento/net/udp_batch.hpp:49:10: fatal error: sys/socket.h: No such file or directory`

### `src/bento/net/udp_transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/udp_transport.cpp:12:10: fatal error: netdb.h: No such file or directory`

### `src/bento/net/ws_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/bento/net/ws_server.cpp:13:10: fatal error: sys/socket.h: No such file or directory`

### `src/concurrency/channel.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/channel.cpp:178:9: error: ‘::syscall’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/channel.cpp:178:17: error: ‘SYS_futex’ was not declared in this scope`

### `src/concurrency/context_backend_win32.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/context_backend_win32.cpp:98:24: error: ‘nothrow’ is not a member of ‘std’`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/context_backend_win32.cpp:106:5: error: type ‘<type error>’ argument given to ‘delete’, expected pointer`

### `src/concurrency/fiber.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/concurrency/fiber.cpp:53:10: fatal error: sys/mman.h: No such file or directory`

### `src/debug/debug_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/debug/debug_server.cpp:24:10: fatal error: netinet/in.h: No such file or directory`

### `src/debug/diagnostic_agent.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/debug/diagnostic_agent.cpp:61:10: fatal error: poll.h: No such file or directory`

### `src/distributed/coordinator_snapshot.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:175:23: error: ‘::fsync’ has not been declared; did you mean ‘do_fsync’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/coordinator_snapshot.cpp:193:59: error: ‘O_DIRECTORY’ was not declared in this scope`

### `src/distributed/metadata_store.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/metadata_store.cpp:205:35: error: ‘::pread’ has not been declared; did you mean ‘read’?`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/metadata_store.cpp:327:39: error: ‘::fdatasync’ has not been declared`

### `src/distributed/transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/distributed/transport.cpp:38:10: fatal error: netinet/tcp.h: No such file or directory`

### `src/media/audio.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/media/audio.cpp:35:10: fatal error: dlfcn.h: No such file or directory`

### `src/media/capture_x11.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/media/capture_x11.cpp:22:10: fatal error: X11/Xlib.h: No such file or directory`

### `src/media/render.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/media/render.cpp:17:10: fatal error: SDL.h: No such file or directory`

### `src/media/transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/media/transport.cpp:13:10: fatal error: arpa/inet.h: No such file or directory`

### `src/network/hook.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/hook.cpp:64:2: error: #error "go2cpp hook interposition currently requires Linux"`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/hook.cpp:69:10: fatal error: arpa/inet.h: No such file or directory`

### `src/network/http2/tls_transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/http2/tls_transport.cpp:11:10: fatal error: openssl/err.h: No such file or directory`

### `src/network/http3/client.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/http3/client.cpp:54:10: fatal error: h3zero.h: No such file or directory`

### `src/network/io.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/io.cpp:7:10: fatal error: sys/syscall.h: No such file or directory`

### `src/network/quic/picoquic_connection.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/quic/picoquic_connection.cpp:55:10: fatal error: picoquic.h: No such file or directory`

### `src/network/socket.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/network/socket.cpp:20:10: fatal error: sys/sendfile.h: No such file or directory`

### `src/os/channel.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/config.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/dir.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/file.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/io_capability.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/monitor/aggregator.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/monitor/aggregator.cpp:3:10: fatal error: sys/utsname.h: No such file or directory`

### `src/os/monitor/manager.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/monitor/manager.cpp:3:10: fatal error: netinet/in.h: No such file or directory`

### `src/os/monitor/tcp_monitor.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/monitor/tcp_monitor.cpp:3:10: fatal error: arpa/inet.h: No such file or directory`

### `src/os/mq.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/os.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/os/file.hpp:139:10: fatal error: sys/uio.h: No such file or directory`

### `src/os/pool.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/proc.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/include/go2cpp/concurrency/scheduler/scheduler.hpp:1143:49: error: macro "Yield" passed 1 arguments, but takes just 0`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/pty.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/raw_io.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/shm.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/os/supervisor.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/os/raw_io.hpp:24:10: fatal error: poll.h: No such file or directory`

### `src/p2p/stun_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/stun_server.cpp:48:66: error: ‘SOCK_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/stun_server.cpp:58:55: error: cannot convert ‘const int*’ to ‘const char*’`

### `src/p2p/tcp_punch.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/tcp_punch.cpp:42:25: error: ‘::fcntl’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/tcp_punch.cpp:42:35: error: ‘F_GETFL’ was not declared in this scope`

### `src/p2p/transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/transport.cpp:78:50: error: ‘SOCK_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/transport.cpp:87:58: error: cannot convert ‘const int*’ to ‘const char*’`

### `src/p2p/turn_server.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/turn_server.cpp:44:68: error: ‘SOCK_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/p2p/turn_server.cpp:54:62: error: cannot convert ‘const int*’ to ‘const char*’`

### `src/path/filepath.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/path/filepath.cpp:925:12: error: ‘detail’ has not been declared`

### `src/relay/splice_pipe.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:189:27: error: variable ‘go2cpp::relay::SplicePipe::State::WaitFd(int, short int, int)::pollfd entry’ has initializer but incomplete type`
- `/UserData/CodexWorkSpace/Go2cpp/src/relay/splice_pipe.cpp:192:33: error: ‘::poll’ has not been declared`

### `src/rpc/transport.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/rpc/transport.cpp:32:25: error: ‘::fcntl’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/rpc/transport.cpp:32:35: error: ‘F_GETFD’ was not declared in this scope`

### `src/storage/db.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/db.cpp:42:10: fatal error: sqlite3.h: No such file or directory`

### `src/storage/leveldb_kv.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/leveldb_kv.cpp:12:10: fatal error: leveldb/cache.h: No such file or directory`

### `src/storage/orm.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/orm.cpp:23:10: fatal error: sqlite3.h: No such file or directory`

### `src/storage/seglog.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/seglog.cpp:104:41: error: ‘O_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/seglog.cpp:150:11: error: ‘::pread’ has not been declared; did you mean ‘read’?`

### `src/storage/sstable.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/sstable.cpp:9:10: fatal error: sys/mman.h: No such file or directory`

### `src/storage/wal.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/wal.cpp:160:62: error: ‘O_CLOEXEC’ was not declared in this scope`
- `/UserData/CodexWorkSpace/Go2cpp/src/storage/wal.cpp:296:25: error: ‘::fsync’ has not been declared`

### `src/tunnel/net.cpp`
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/net.cpp:107:25: error: ‘::fcntl’ has not been declared`
- `/UserData/CodexWorkSpace/Go2cpp/src/tunnel/net.cpp:107:35: error: ‘F_GETFL’ was not declared in this scope`
