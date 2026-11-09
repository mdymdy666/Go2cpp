# 全量代码点清单（INVENTORY）

> 扫描口径：`src/` + `include/` + `tests/` + 工具，共 **1582** 个 C/C++ 文件，
> 命中 **3302** 个 Linux 相关代码点，涉及 **452** 个文件。
> 状态：`TODO`（未分析）/ `DOING` / `DONE`（四件齐）/ `N/A`（不可迁移，已标注理由）。
> **这是覆盖度的唯一依据**——不允许用「抽样代表」冒充已覆盖。

## 0. 按类别统计

| 类别 | 代码点 |
|---|---:|
| POSIX 头 | 977 |
| futex/syscall | 434 |
| socket 相关 | 379 |
| 平台分支 | 352 |
| epoll/io_uring | 247 |
| 进程/信号 | 212 |
| proc/sysfs | 154 |
| 文件/POSIX IO | 111 |
| 线程 | 106 |
| 时间 | 106 |
| 目录/文件系统 | 95 |
| 动态库 | 67 |
| 内存映射 | 62 |

## 1. 按模块统计

| 模块 | 文件数 | 代码点 | 状态 |
|---|---:|---:|---|
| `include/go2cpp` | 64 | 365 | DONE |
| `tests/bento` | 47 | 297 | DONE |
| `src/os` | 22 | 269 | DONE |
| `benchmarks` | 14 | 222 | DONE（L3 分类） |
| `tests/network` | 20 | 204 | DONE |
| `src/network` | 10 | 199 | DONE |
| `tools` | 27 | 198 | DONE（L3 分类） |
| `tests/concurrency` | 29 | 187 | DONE |
| `tests/os` | 13 | 185 | DONE |
| `src/concurrency` | 8 | 135 | DONE |
| `user` | 24 | 122 | DONE（L3 分类） |
| `src/bento` | 15 | 119 | DONE |
| `mcp` | 23 | 78 | DONE（L3 分类） |
| `tests/storage` | 10 | 58 | DONE（tests-misc.md） |
| `src/debug` | 4 | 50 | DONE |
| `tests/rd_net` | 3 | 48 | DONE（tests-misc.md） |
| `app` | 8 | 44 | DONE（L3 分类） |
| `tests/bench` | 7 | 37 | DONE（tests-misc.md） |
| `src/path` | 1 | 34 | DONE |
| `tests/relay` | 3 | 31 | DONE（tests-misc.md） |
| `src/platform` | 5 | 31 | DONE |
| `src/storage` | 4 | 29 | DONE |
| `src/rd_net` | 2 | 27 | DONE |
| `src/media` | 3 | 27 | DONE |
| `tests/bufio` | 4 | 26 | DONE（tests-misc.md） |
| `tests/debug` | 8 | 23 | DONE（tests-misc.md） |
| `tests/distributed` | 4 | 21 | DONE（tests-misc.md） |
| `bpf` | 7 | 19 | DONE（不可能等价×19） |
| `tests/replay` | 7 | 19 | DONE（tests-misc.md） |
| `examples` | 4 | 18 | DONE |
| `tests/p2p` | 2 | 17 | DONE（tests-misc.md） |
| `tests/config` | 4 | 16 | DONE（tests-misc.md） |
| `src/p2p` | 2 | 12 | DONE |
| `tests/app` | 3 | 11 | DONE（tests-misc.md） |
| `src/relay` | 1 | 11 | DONE |
| `src/app` | 2 | 11 | DONE |
| `src/tunnel` | 4 | 9 | DONE |
| `tests/compress` | 1 | 8 | DONE（tests-misc.md） |
| `tests/go_api` | 1 | 8 | DONE（tests-misc.md） |
| `src/distributed` | 2 | 8 | DONE |
| `tests/error` | 3 | 7 | DONE（tests-misc.md） |
| `tests/json` | 1 | 7 | DONE（tests-misc.md） |
| `tests/container` | 2 | 6 | DONE（tests-misc.md） |
| `tests/rpc` | 2 | 6 | DONE（tests-misc.md） |
| `collab` | 1 | 5 | DONE |
| `tests/logging` | 2 | 4 | DONE（tests-misc.md） |
| `tests/path` | 1 | 4 | DONE（tests-misc.md） |
| `tests/scenarios` | 4 | 4 | DONE（tests-misc.md） |
| `src/rpc` | 1 | 4 | DONE |
| `src/logging` | 1 | 3 | DONE |
| `src/config` | 2 | 3 | DONE |
| `tests/encoding` | 1 | 2 | DONE（tests-misc.md） |
| `tests/windows` | 1 | 2 | DONE（tests-misc.md） |
| `tests/frame` | 1 | 2 | DONE（tests-misc.md） |
| `tests/math` | 1 | 2 | DONE（tests-misc.md） |
| `tests/hash` | 1 | 2 | DONE（tests-misc.md） |
| `tests/media` | 2 | 2 | DONE（tests-misc.md） |
| `src/encoding` | 1 | 2 | DONE |
| `src/compress` | 1 | 1 | DONE |
| `src/hash` | 1 | 1 | DONE |

## 2. 逐文件清单

### `include/go2cpp`（64 文件 / 365 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `include/go2cpp/p2p/detail/socket_compat.hpp` | 26 | 平台分支×17、socket 相关×6 | DONE |
| `include/go2cpp/platform/net_types.hpp` | 24 | POSIX 头×11、socket 相关×4 | DONE |
| `include/go2cpp/config/watch.hpp` | 22 | epoll/io_uring×12、平台分支×5 | DONE |
| `include/go2cpp/network/socket.hpp` | 21 | socket 相关×17、文件/POSIX IO×3 | DONE |
| `include/go2cpp/platform/futex.hpp` | 20 | futex/syscall×19、平台分支×1 | DONE |
| `include/go2cpp/go/os_signal.hpp` | 18 | 进程/信号×7、epoll/io_uring×4 | DONE |
| `include/go2cpp/os/file.hpp` | 16 | epoll/io_uring×7、futex/syscall×5 | DONE |
| `include/go2cpp/bento/net/udp_batch.hpp` | 16 | socket 相关×15、POSIX 头×1 | DONE |
| `include/go2cpp/os/proc.hpp` | 14 | 进程/信号×10、proc/sysfs×2 | DONE |
| `include/go2cpp/concurrency/core/futex_mutex.hpp` | 14 | futex/syscall×6、平台分支×5 | DONE |
| `include/go2cpp/network/hook.hpp` | 9 | epoll/io_uring×4、socket 相关×2 | DONE |
| `include/go2cpp/config/so_manifest.hpp` | 9 | 动态库×9 | DONE |
| `include/go2cpp/go/crypto_rand.hpp` | 8 | 平台分支×4、POSIX 头×4 | DONE |
| `include/go2cpp/network/bufio_socket.hpp` | 8 | 文件/POSIX IO×4、socket 相关×4 | DONE |
| `include/go2cpp/os/channel.hpp` | 8 | socket 相关×8 | DONE |
| `include/go2cpp/tools/time.hpp` | 8 | 时间×5、epoll/io_uring×2 | DONE |
| `include/go2cpp/debug/debug_signal_dump.hpp` | 7 | 平台分支×6、POSIX 头×1 | DONE |
| `include/go2cpp/bento/app/capability.hpp` | 7 | proc/sysfs×3、epoll/io_uring×3 | DONE |
| `include/go2cpp/logging/rotate.hpp` | 5 | 平台分支×4、POSIX 头×1 | DONE |
| `include/go2cpp/network/http.hpp` | 5 | 文件/POSIX IO×5 | DONE |
| `include/go2cpp/os/dir.hpp` | 5 | futex/syscall×4、POSIX 头×1 | DONE |
| `include/go2cpp/container/list.hpp` | 4 | 文件/POSIX IO×4 | DONE |
| `include/go2cpp/rd_net/socket.hpp` | 4 | 平台分支×4 | DONE |
| `include/go2cpp/config/so_reloader.hpp` | 4 | 动态库×4 | DONE |
| `include/go2cpp/os/supervisor.hpp` | 4 | epoll/io_uring×4 | DONE |
| `include/go2cpp/os/io_capability.hpp` | 4 | epoll/io_uring×3、socket 相关×1 | DONE |
| `include/go2cpp/os/mq.hpp` | 4 | 时间×1、epoll/io_uring×1 | DONE |
| `include/go2cpp/concurrency/fast_channel.hpp` | 3 | futex/syscall×3 | DONE |
| `include/go2cpp/network/io.hpp` | 3 | epoll/io_uring×2、futex/syscall×1 | DONE |
| `include/go2cpp/bufio/writer.hpp` | 3 | socket 相关×3 | DONE |
| `include/go2cpp/debug/debug_cli.hpp` | 3 | 平台分支×2、POSIX 头×1 | DONE |
| `include/go2cpp/media/avi.hpp` | 3 | POSIX 头×2、文件/POSIX IO×1 | DONE |
| `include/go2cpp/media/audio.hpp` | 3 | 动态库×3 | DONE |
| `include/go2cpp/platform/wake_event.hpp` | 3 | epoll/io_uring×3 | DONE |
| `include/go2cpp/concurrency/core/parking_condition.hpp` | 3 | futex/syscall×3 | DONE |
| `include/go2cpp/concurrency/scheduler/scheduler.hpp` | 3 | epoll/io_uring×2、futex/syscall×1 | DONE |
| `include/go2cpp/bento/net/command.hpp` | 3 | 进程/信号×2、POSIX 头×1 | DONE |
| `include/go2cpp/os/monitor/monitor.hpp` | 3 | futex/syscall×2、proc/sysfs×1 | DONE |
| `include/go2cpp/go/net.go.hpp` | 2 | socket 相关×2 | DONE |
| `include/go2cpp/relay/splice_pipe.hpp` | 2 | 文件/POSIX IO×1、socket 相关×1 | DONE |
| `include/go2cpp/relay/lease.hpp` | 2 | 时间×2 | DONE |
| `include/go2cpp/path/filepath.hpp` | 2 | 平台分支×2 | DONE |
| `include/go2cpp/platform/steady_clock.hpp` | 2 | 时间×2 | DONE |
| `include/go2cpp/os/shm.hpp` | 2 | POSIX 头×1、时间×1 | DONE |
| `include/go2cpp/os/pool.hpp` | 2 | 进程/信号×2 | DONE |
| `include/go2cpp/bento/net/udp_transport.hpp` | 2 | socket 相关×2 | DONE |
| `include/go2cpp/os/monitor/cpu_monitor.hpp` | 2 | proc/sysfs×2 | DONE |
| `include/go2cpp/os/monitor/manager.hpp` | 2 | futex/syscall×2 | DONE |
| `include/go2cpp/os/monitor/futex_monitor.hpp` | 2 | futex/syscall×2 | DONE |
| `include/go2cpp/os/monitor/disk_monitor.hpp` | 2 | proc/sysfs×2 | DONE |
| `include/go2cpp/tunnel/mux.hpp` | 1 | futex/syscall×1 | DONE |
| `include/go2cpp/tunnel/net.hpp` | 1 | 文件/POSIX IO×1 | DONE |
| `include/go2cpp/distributed/types.hpp` | 1 | 时间×1 | DONE |
| `include/go2cpp/concurrency/rwmutex.hpp` | 1 | futex/syscall×1 | DONE |
| `include/go2cpp/concurrency/channel.hpp` | 1 | futex/syscall×1 | DONE |
| `include/go2cpp/concurrency/locks.hpp` | 1 | futex/syscall×1 | DONE |
| `include/go2cpp/concurrency/spin_mutex.hpp` | 1 | futex/syscall×1 | DONE |
| `include/go2cpp/bufio/batch.hpp` | 1 | socket 相关×1 | DONE |
| `include/go2cpp/bento/net/tcp_transport.hpp` | 1 | socket 相关×1 | DONE |
| `include/go2cpp/bento/net/tcp_proxy.hpp` | 1 | socket 相关×1 | DONE |
| `include/go2cpp/bento/net/http_server.hpp` | 1 | 文件/POSIX IO×1 | DONE |
| `include/go2cpp/os/monitor/aggregator.hpp` | 1 | futex/syscall×1 | DONE |
| `include/go2cpp/os/monitor/net_monitor.hpp` | 1 | proc/sysfs×1 | DONE |
| `include/go2cpp/os/monitor/mem_monitor.hpp` | 1 | proc/sysfs×1 | DONE |

### `tests/bento`（47 文件 / 297 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/bento/audit_capability_stress.cpp` | 35 | POSIX 头×12、目录/文件系统×9 | DONE |
| `tests/bento/audit_fetch_support.hpp` | 24 | POSIX 头×10、线程×9 | DONE |
| `tests/bento/audit_command_stress.cpp` | 13 | 目录/文件系统×6、POSIX 头×4 | DONE |
| `tests/bento/audit_udp_transport_stress.cpp` | 13 | POSIX 头×8、目录/文件系统×3 | DONE |
| `tests/bento/test_command.cpp` | 11 | 目录/文件系统×6、POSIX 头×3 | DONE |
| `tests/bento/test_fetch.cpp` | 10 | POSIX 头×7、socket 相关×3 | DONE |
| `tests/bento/tcp_probe.cpp` | 10 | POSIX 头×8、socket 相关×2 | DONE |
| `tests/bento/test_tcp_proxy.cpp` | 10 | socket 相关×6、POSIX 头×4 | DONE |
| `tests/bento/audit_peer_hub_stress.cpp` | 9 | POSIX 头×5、目录/文件系统×3 | DONE |
| `tests/bento/test_transport.cpp` | 9 | POSIX 头×4、平台分支×3 | DONE |
| `tests/bento/audit_transport_stress.cpp` | 9 | POSIX 头×5、proc/sysfs×4 | DONE |
| `tests/bento/audit_file_browser_stress.cpp` | 9 | POSIX 头×5、proc/sysfs×2 | DONE |
| `tests/bento/test_relay.cpp` | 9 | POSIX 头×5、目录/文件系统×3 | DONE |
| `tests/bento/audit_zip_support.hpp` | 8 | POSIX 头×5、proc/sysfs×2 | DONE |
| `tests/bento/bench_batch3_link_socket.cpp` | 8 | socket 相关×3、POSIX 头×3 | DONE |
| `tests/bento/audit_relay_stress.cpp` | 8 | POSIX 头×3、目录/文件系统×3 | DONE |
| `tests/bento/test_socks5.cpp` | 7 | POSIX 头×5、socket 相关×2 | DONE |
| `tests/bento/bench_protocols.cpp` | 7 | POSIX 头×5、proc/sysfs×1 | DONE |
| `tests/bento/loss_proxy.hpp` | 5 | POSIX 头×4、socket 相关×1 | DONE |
| `tests/bento/audit_session_stress.cpp` | 5 | 目录/文件系统×3、POSIX 头×1 | DONE |
| `tests/bento/audit_pairing_stress.cpp` | 5 | 目录/文件系统×3、POSIX 头×1 | DONE |
| `tests/bento/test_upload.cpp` | 5 | POSIX 头×4、socket 相关×1 | DONE |
| `tests/bento/udp_probe.cpp` | 5 | POSIX 头×5 | DONE |
| `tests/bento/capability_fixture.hpp` | 5 | POSIX 头×4、文件/POSIX IO×1 | DONE |
| `tests/bento/test_udp_transport.cpp` | 4 | 目录/文件系统×3、POSIX 头×1 | DONE |
| `tests/bento/netem_probe.cpp` | 4 | POSIX 头×2、线程×2 | DONE |
| `tests/bento/test_file_browser.cpp` | 4 | POSIX 头×4 | DONE |
| `tests/bento/audit_keystore_stress.cpp` | 4 | POSIX 头×2、proc/sysfs×1 | DONE |
| `tests/bento/test_peer_hub_secure.cpp` | 4 | POSIX 头×4 | DONE |
| `tests/bento/audit_crypto_stress.cpp` | 4 | POSIX 头×2、时间×1 | DONE |
| `tests/bento/test_default_encryption.cpp` | 4 | POSIX 头×4 | DONE |
| `tests/bento/test_peer_hub.cpp` | 4 | POSIX 头×4 | DONE |
| `tests/bento/audit_fetch_stress.cpp` | 3 | socket 相关×2、POSIX 头×1 | DONE |
| `tests/bento/audit_backup_upload_stress.cpp` | 3 | POSIX 头×2、socket 相关×1 | DONE |
| `tests/bento/test_capability.cpp` | 3 | POSIX 头×3 | DONE |
| `tests/bento/test_keystore.cpp` | 3 | POSIX 头×2、文件/POSIX IO×1 | DONE |
| `tests/bento/test_file_transfer.cpp` | 2 | POSIX 头×2 | DONE |
| `tests/bento/audit_session_table_stress.cpp` | 2 | proc/sysfs×2 | DONE |
| `tests/bento/audit_session_control_stress.cpp` | 2 | 平台分支×1、proc/sysfs×1 | DONE |
| `tests/bento/test_backup_support.hpp` | 1 | POSIX 头×1 | DONE |
| `tests/bento/test_zip.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/bento/bench_heartbeat_backoff.cpp` | 1 | proc/sysfs×1 | DONE |
| `tests/bento/audit_error_reflect.cpp` | 1 | proc/sysfs×1 | DONE |
| `tests/bento/test_udp_batch.cpp` | 1 | socket 相关×1 | DONE |
| `tests/bento/bench_weaknet.cpp` | 1 | socket 相关×1 | DONE |
| `tests/bento/test_secure_random.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/bento/bench_frame_stress.cpp` | 1 | proc/sysfs×1 | DONE |

### `src/os`（22 文件 / 269 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/os/proc.cpp` | 87 | futex/syscall×39、进程/信号×23 | DONE |
| `src/os/file.cpp` | 30 | futex/syscall×22、POSIX 头×5 | DONE |
| `src/os/raw_io.cpp` | 22 | futex/syscall×16、POSIX 头×4 | DONE |
| `src/os/dir.cpp` | 17 | 目录/文件系统×6、POSIX 头×4 | DONE |
| `src/os/shm.cpp` | 14 | 内存映射×9、POSIX 头×4 | DONE |
| `src/os/monitor/manager.cpp` | 13 | futex/syscall×10、POSIX 头×2 | DONE |
| `src/os/monitor/aggregator.cpp` | 12 | futex/syscall×9、POSIX 头×2 | DONE |
| `src/os/mq.cpp` | 9 | 内存映射×4、POSIX 头×2 | DONE |
| `src/os/channel.cpp` | 9 | socket 相关×5、POSIX 头×3 | DONE |
| `src/os/io_capability.cpp` | 9 | POSIX 头×4、futex/syscall×3 | DONE |
| `src/os/supervisor.cpp` | 7 | POSIX 头×5、平台分支×1 | DONE |
| `src/os/monitor/net_ebpf_monitor.cpp` | 7 | POSIX 头×4、目录/文件系统×3 | DONE |
| `src/os/pty.cpp` | 6 | POSIX 头×5、平台分支×1 | DONE |
| `src/os/monitor/fileio_monitor.cpp` | 5 | proc/sysfs×2、epoll/io_uring×2 | DONE |
| `src/os/raw_syscall.hpp` | 4 | futex/syscall×2、POSIX 头×2 | DONE |
| `src/os/raw_io.hpp` | 4 | POSIX 头×2、futex/syscall×1 | DONE |
| `src/os/pool.cpp` | 3 | 平台分支×1、POSIX 头×1 | DONE |
| `src/os/monitor/futex_monitor.cpp` | 3 | futex/syscall×3 | DONE |
| `src/os/monitor/monitor.cpp` | 3 | futex/syscall×3 | DONE |
| `src/os/monitor/tcp_monitor.cpp` | 3 | POSIX 头×2、平台分支×1 | DONE |
| `src/os/monitor/kernel_ebpf.cpp` | 1 | POSIX 头×1 | DONE |
| `src/os/monitor/disk_monitor.cpp` | 1 | POSIX 头×1 | DONE |

### `benchmarks`（14 文件 / 222 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `benchmarks/gmp_vs_thread_epoll_benchmark.cpp` | 69 | epoll/io_uring×23、进程/信号×14 | DONE（L3） |
| `benchmarks/gmp_vs_epoll_fair_benchmark.cpp` | 42 | epoll/io_uring×28、POSIX 头×8 | DONE（L3） |
| `benchmarks/io_epoll_fair_benchmark.cpp` | 22 | epoll/io_uring×11、POSIX 头×6 | DONE（L3） |
| `benchmarks/audit_concurrency_benchmark.cpp` | 20 | epoll/io_uring×12、POSIX 头×4 | DONE（L3） |
| `benchmarks/io_coost_fair_benchmark.cpp` | 18 | epoll/io_uring×12、POSIX 头×4 | DONE（L3） |
| `benchmarks/futex_mutex_fiber_benchmark.cpp` | 17 | 进程/信号×7、POSIX 头×4 | DONE（L3） |
| `benchmarks/fiber_stack_probe.cpp` | 16 | 线程×8、进程/信号×5 | DONE（L3） |
| `benchmarks/coost_echo_server.cpp` | 5 | POSIX 头×4、socket 相关×1 | DONE（L3） |
| `benchmarks/lock_overhead_matrix_benchmark.cpp` | 4 | 线程×1、futex/syscall×1 | DONE（L3） |
| `benchmarks/futex_mutex_contention_benchmark.cpp` | 3 | futex/syscall×1、POSIX 头×1 | DONE（L3） |
| `benchmarks/parking_condition_benchmark.cpp` | 2 | futex/syscall×2 | DONE（L3） |
| `benchmarks/spin_mutex_benchmark.cpp` | 2 | proc/sysfs×2 | DONE（L3） |
| `benchmarks/channel_vs_queue_benchmark.cpp` | 1 | proc/sysfs×1 | DONE（L3） |
| `benchmarks/sync_mutex_contention_benchmark.cpp` | 1 | proc/sysfs×1 | DONE（L3） |

### `tests/network`（20 文件 / 204 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/network/test_hook_sleep.cpp` | 34 | 时间×33、POSIX 头×1 | DONE |
| `tests/network/test_io.cpp` | 26 | futex/syscall×21、POSIX 头×3 | DONE |
| `tests/network/test_network.cpp` | 22 | socket 相关×19、POSIX 头×3 | DONE |
| `tests/network/test_hook_p0.cpp` | 16 | POSIX 头×8、socket 相关×6 | DONE |
| `tests/network/test_hook.cpp` | 16 | POSIX 头×9、socket 相关×2 | DONE |
| `tests/network/test_hook_correctness.cpp` | 13 | socket 相关×9、POSIX 头×3 | DONE |
| `tests/network/bench_tls.cpp` | 11 | POSIX 头×8、socket 相关×2 | DONE |
| `tests/network/test_net_batch.cpp` | 11 | POSIX 头×7、目录/文件系统×3 | DONE |
| `tests/network/test_http2_boundary.cpp` | 9 | 进程/信号×7、POSIX 头×2 | DONE |
| `tests/network/test_io_audit.cpp` | 7 | POSIX 头×3、socket 相关×2 | DONE |
| `tests/network/test_hook_raw.cpp` | 7 | socket 相关×4、POSIX 头×3 | DONE |
| `tests/network/test_sse.cpp` | 6 | socket 相关×4、POSIX 头×2 | DONE |
| `tests/network/test_fiber_transport.cpp` | 6 | socket 相关×4、POSIX 头×2 | DONE |
| `tests/network/test_http2_state_matrix.cpp` | 5 | socket 相关×4、POSIX 头×1 | DONE |
| `tests/network/bench_net_batch.cpp` | 5 | POSIX 头×4、socket 相关×1 | DONE |
| `tests/network/test_http2_stress.cpp` | 3 | proc/sysfs×3 | DONE |
| `tests/network/test_hook_fifo.cpp` | 2 | POSIX 头×2 | DONE |
| `tests/network/test_hook_behavior.cpp` | 2 | 时间×1、POSIX 头×1 | DONE |
| `tests/network/net_perf_server.cpp` | 2 | socket 相关×1、POSIX 头×1 | DONE |
| `tests/network/test_http_e2e.cpp` | 1 | POSIX 头×1 | DONE |

### `src/network`（10 文件 / 199 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/network/hook.cpp` | 77 | epoll/io_uring×20、时间×18 | DONE |
| `src/network/socket.cpp` | 46 | 平台分支×18、socket 相关×13 | DONE |
| `src/network/io.cpp` | 26 | epoll/io_uring×16、futex/syscall×4 | DONE |
| `src/network/io_backend.cpp` | 24 | epoll/io_uring×11、平台分支×5 | DONE |
| `src/network/http.cpp` | 10 | 平台分支×5、POSIX 头×3 | DONE |
| `src/network/http2/tls_transport.cpp` | 9 | POSIX 头×4、进程/信号×2 | DONE |
| `src/network/address.cpp` | 2 | 平台分支×2 | DONE |
| `src/network/hook_win32_stub.cpp` | 2 | 动态库×1、平台分支×1 | DONE |
| `src/network/io_backend_wsa_poll.cpp` | 2 | epoll/io_uring×1、平台分支×1 | DONE |
| `src/network/quic/picoquic_connection.cpp` | 1 | POSIX 头×1 | DONE |

### `tools`（27 文件 / 198 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tools/startup_cost/park_wake.cpp` | 56 | 线程×27、futex/syscall×17 | DONE（L3） |
| `tools/cli/commands.cpp` | 23 | 进程/信号×17、POSIX 头×4 | DONE（L3） |
| `tools/startup_cost/main.cpp` | 12 | POSIX 头×5、进程/信号×3 | DONE（L3） |
| `tools/cli/transport.cpp` | 10 | POSIX 头×5、socket 相关×3 | DONE（L3） |
| `tools/migration/src/runtime.cpp` | 10 | 动态库×4、POSIX 头×3 | DONE（L3） |
| `tools/startup_cost/measure.hpp` | 9 | 时间×5、proc/sysfs×4 | DONE（L3） |
| `tools/persistence/tests/platform_probe.cpp` | 9 | POSIX 头×4、平台分支×2 | DONE（L3） |
| `tools/cli/graph.cpp` | 7 | POSIX 头×5、socket 相关×2 | DONE（L3） |
| `tools/cli/doctor.cpp` | 7 | POSIX 头×5、socket 相关×2 | DONE（L3） |
| `tools/persistence/src/reader.cpp` | 7 | POSIX 头×4、内存映射×2 | DONE（L3） |
| `tools/migration/adopt_demo.cpp` | 6 | 进程/信号×3、POSIX 头×2 | DONE（L3） |
| `tools/persistence/src/writer.cpp` | 6 | POSIX 头×4、时间×1 | DONE（L3） |
| `tools/migration/src/safepoints.cpp` | 5 | POSIX 头×3、proc/sysfs×2 | DONE（L3） |
| `tools/migration/src/symbol_table.cpp` | 5 | POSIX 头×4、动态库×1 | DONE（L3） |
| `tools/migration/src/format.cpp` | 4 | POSIX 头×3、proc/sysfs×1 | DONE（L3） |
| `tools/persistence/tests/persistence_tests.cpp` | 4 | POSIX 头×3、文件/POSIX IO×1 | DONE（L3） |
| `tools/cli/formats.cpp` | 3 | POSIX 头×3 | DONE（L3） |
| `tools/persistence/bench/persist_bench.cpp` | 3 | proc/sysfs×2、时间×1 | DONE（L3） |
| `tools/startup_cost/report.cpp` | 2 | futex/syscall×1、进程/信号×1 | DONE（L3） |
| `tools/startup_cost/pools.cpp` | 2 | 时间×1、进程/信号×1 | DONE（L3） |
| `tools/migration/include/migration/safepoints.hpp` | 2 | 动态库×2 | DONE（L3） |
| `tools/replay/replay.cpp` | 1 | POSIX 头×1 | DONE（L3） |
| `tools/cli/tests/debug_longrun_demo.cpp` | 1 | POSIX 头×1 | DONE（L3） |
| `tools/migration/demo_lib/demo_body_v1.cpp` | 1 | 动态库×1 | DONE（L3） |
| `tools/migration/include/migration/format.hpp` | 1 | proc/sysfs×1 | DONE（L3） |
| `tools/migration/include/migration/symbol_table.hpp` | 1 | 动态库×1 | DONE（L3） |
| `tools/migration/include/migration/runtime.hpp` | 1 | 动态库×1 | DONE（L3） |

### `tests/concurrency`（29 文件 / 187 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/concurrency/stress_matrix.cpp` | 32 | socket 相关×18、POSIX 头×6 | DONE |
| `tests/concurrency/test_futex_mutex.cpp` | 18 | futex/syscall×11、平台分支×3 | DONE |
| `tests/concurrency/bench_asm_rest.cpp` | 16 | futex/syscall×10、平台分支×3 | DONE |
| `tests/concurrency/stress_final.cpp` | 14 | socket 相关×6、POSIX 头×3 | DONE |
| `tests/concurrency/test_spin_mutex.cpp` | 12 | 进程/信号×7、POSIX 头×3 | DONE |
| `tests/concurrency/high_load_stress.cpp` | 10 | futex/syscall×6、POSIX 头×4 | DONE |
| `tests/concurrency/test_deadlock_detection.cpp` | 10 | 进程/信号×7、POSIX 头×3 | DONE |
| `tests/concurrency/test_random_5rounds.cpp` | 9 | 线程×5、POSIX 头×2 | DONE |
| `tests/concurrency/test_futex_deadlock_gate.cpp` | 9 | futex/syscall×9 | DONE |
| `tests/concurrency/test_fiber.cpp` | 6 | POSIX 头×2、futex/syscall×2 | DONE |
| `tests/concurrency/bench_rwmutex_opt.cpp` | 5 | 线程×3、POSIX 头×2 | DONE |
| `tests/concurrency/test_concurrency_fuzz.cpp` | 4 | futex/syscall×4 | DONE |
| `tests/concurrency/test_fiber_switch_opt.cpp` | 4 | POSIX 头×2、futex/syscall×2 | DONE |
| `tests/concurrency/stress_mixed_billion.cpp` | 4 | proc/sysfs×2、POSIX 头×1 | DONE |
| `tests/concurrency/bench_handoff_floor.cpp` | 4 | POSIX 头×2、线程×2 | DONE |
| `tests/concurrency/test_bounded_queue.cpp` | 4 | 平台分支×2、POSIX 头×1 | DONE |
| `tests/concurrency/test_parking_condition_stress.cpp` | 3 | futex/syscall×3 | DONE |
| `tests/concurrency/test_channel_thread_stress.cpp` | 3 | POSIX 头×3 | DONE |
| `tests/concurrency/test_fiber_growable_stack.cpp` | 3 | 进程/信号×1、POSIX 头×1 | DONE |
| `tests/concurrency/bench_park_wake_opt.cpp` | 3 | 平台分支×2、POSIX 头×1 | DONE |
| `tests/concurrency/fiber_switch_stress.cpp` | 3 | proc/sysfs×2、POSIX 头×1 | DONE |
| `tests/concurrency/bench_fiber_stack_opt.cpp` | 2 | 时间×1、proc/sysfs×1 | DONE |
| `tests/concurrency/bench_scheduler_submit.cpp` | 2 | futex/syscall×1、proc/sysfs×1 | DONE |
| `tests/concurrency/bench_scheduler_task_opt.cpp` | 2 | 时间×1、proc/sysfs×1 | DONE |
| `tests/concurrency/test_worker_lifecycle.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/concurrency/stress_top_opt.cpp` | 1 | proc/sysfs×1 | DONE |
| `tests/concurrency/fiber_opt_scenarios.cpp` | 1 | proc/sysfs×1 | DONE |
| `tests/concurrency/test_locks.cpp` | 1 | proc/sysfs×1 | DONE |
| `tests/concurrency/fiber_arena_stress.cpp` | 1 | proc/sysfs×1 | DONE |

### `tests/os`（13 文件 / 185 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/os/monitor/test_kernel_monitor.cpp` | 64 | futex/syscall×58、POSIX 头×6 | DONE |
| `tests/os/monitor/test_tcp_io_monitor.cpp` | 48 | POSIX 头×14、epoll/io_uring×12 | DONE |
| `tests/os/test_os_hook_conflict.cpp` | 19 | POSIX 头×9、epoll/io_uring×8 | DONE |
| `tests/os/test_os_file.cpp` | 17 | POSIX 头×6、进程/信号×6 | DONE |
| `tests/os/monitor/test_monitor_ebpf.cpp` | 10 | POSIX 头×7、目录/文件系统×3 | DONE |
| `tests/os/monitor/test_monitor_ebpf_nonroot.cpp` | 9 | futex/syscall×8、POSIX 头×1 | DONE |
| `tests/os/monitor/test_monitor_e2e.cpp` | 7 | futex/syscall×7 | DONE |
| `tests/os/test_os_dir.cpp` | 4 | POSIX 头×2、平台分支×1 | DONE |
| `tests/os/monitor/test_monitor_interfaces.cpp` | 2 | POSIX 头×1、文件/POSIX IO×1 | DONE |
| `tests/os/monitor/test_monitor_collectors.cpp` | 2 | POSIX 头×2 | DONE |
| `tests/os/bench_vectored.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/os/monitor/test_monitor_stress.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/os/monitor/test_monitor_overhead.cpp` | 1 | POSIX 头×1 | DONE |

### `src/concurrency`（8 文件 / 135 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/concurrency/fiber.cpp` | 46 | 内存映射×24、平台分支×10 | DONE |
| `src/concurrency/sync.cpp` | 29 | futex/syscall×13、平台分支×13 | DONE |
| `src/concurrency/parking_condition.cpp` | 26 | 平台分支×11、futex/syscall×9 | DONE |
| `src/concurrency/channel.cpp` | 16 | futex/syscall×7、平台分支×6 | DONE |
| `src/concurrency/scheduler.cpp` | 12 | epoll/io_uring×5、平台分支×3 | DONE |
| `src/concurrency/context_backend.cpp` | 4 | 平台分支×4 | DONE |
| `src/concurrency/context_backend_win32.cpp` | 1 | 平台分支×1 | DONE |
| `src/concurrency/timer.cpp` | 1 | epoll/io_uring×1 | DONE |

### `user`（24 文件 / 122 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `user/modules/concurrency/fiber_stack_limit_full.cpp` | 21 | 进程/信号×8、线程×8 | DONE（L3） |
| `user/modules/http/03-partial-body.cpp` | 11 | socket 相关×8、POSIX 头×3 | DONE（L3） |
| `user/modules/network/io_wait_many_demo.cpp` | 7 | socket 相关×5、POSIX 头×2 | DONE（L3） |
| `user/modules/http/02-server-slowloris.cpp` | 7 | POSIX 头×5、socket 相关×2 | DONE（L3） |
| `user/modules/network/02-connection-reset.cpp` | 6 | POSIX 头×5、socket 相关×1 | DONE（L3） |
| `user/modules/network/01-timeout.cpp` | 6 | POSIX 头×5、socket 相关×1 | DONE（L3） |
| `user/modules/network/03-partial-write.cpp` | 6 | POSIX 头×5、socket 相关×1 | DONE（L3） |
| `user/modules/network/picoquic_hq_client.cpp` | 6 | POSIX 头×6 | DONE（L3） |
| `user/modules/network/websocket_full.cpp` | 5 | socket 相关×3、POSIX 头×2 | DONE（L3） |
| `user/modules/network/sse_demo.cpp` | 5 | socket 相关×4、POSIX 头×1 | DONE（L3） |
| `user/modules/http/01-client-timeout.cpp` | 5 | POSIX 头×4、socket 相关×1 | DONE（L3） |
| `user/modules/network/io_hook_full.cpp` | 4 | POSIX 头×2、socket 相关×2 | DONE（L3） |
| `user/modules/network/io_hook_demo.cpp` | 4 | POSIX 头×2、socket 相关×2 | DONE（L3） |
| `user/modules/app/p2p_demo/main.cpp` | 4 | POSIX 头×2、线程×2 | DONE（L3） |
| `user/modules/storage/02-read-miss.cpp` | 3 | POSIX 头×2、文件/POSIX IO×1 | DONE（L3） |
| `user/modules/storage/01-write-failure.cpp` | 3 | POSIX 头×2、文件/POSIX IO×1 | DONE（L3） |
| `user/modules/app/web_server_simple/main.cpp` | 3 | 线程×2、POSIX 头×1 | DONE（L3） |
| `user/modules/app/chat_server_simple/main.cpp` | 3 | 线程×2、POSIX 头×1 | DONE（L3） |
| `user/modules/app/chat_server_full/main.cpp` | 3 | 线程×2、POSIX 头×1 | DONE（L3） |
| `user/modules/app/web_server_full/main.cpp` | 3 | 线程×2、POSIX 头×1 | DONE（L3） |
| `user/modules/concurrency/02-blocking-in-thread.cpp` | 2 | futex/syscall×2 | DONE（L3） |
| `user/modules/concurrency/fiber_stack_limit_demo.cpp` | 2 | 进程/信号×2 | DONE（L3） |
| `user/modules/network/websocket_demo.cpp` | 2 | socket 相关×2 | DONE（L3） |
| `user/modules/concurrency/futex_mutex_demo.cpp` | 1 | futex/syscall×1 | DONE（L3） |

### `src/bento`（15 文件 / 119 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/bento/app/file_browser.cpp` | 21 | 文件/POSIX IO×11、POSIX 头×6 | DONE |
| `src/bento/app/capability.cpp` | 20 | POSIX 头×12、目录/文件系统×5 | DONE |
| `src/bento/net/link.cpp` | 16 | socket 相关×8、epoll/io_uring×4 | DONE |
| `src/bento/net/udp_batch.cpp` | 15 | socket 相关×7、平台分支×7 | DONE |
| `src/bento/app/fetch.cpp` | 10 | POSIX 头×5、平台分支×2 | DONE |
| `src/bento/net/keystore.cpp` | 6 | POSIX 头×3、平台分支×3 | DONE |
| `src/bento/net/socks5.cpp` | 6 | socket 相关×4、POSIX 头×2 | DONE |
| `src/bento/net/tcp_proxy.cpp` | 5 | socket 相关×3、POSIX 头×2 | DONE |
| `src/bento/net/udp_transport.cpp` | 5 | socket 相关×3、POSIX 头×2 | DONE |
| `src/bento/net/tcp_transport.cpp` | 4 | POSIX 头×2、socket 相关×2 | DONE |
| `src/bento/net/peer_hub.cpp` | 3 | socket 相关×2、POSIX 头×1 | DONE |
| `src/bento/net/command.cpp` | 3 | POSIX 头×2、进程/信号×1 | DONE |
| `src/bento/net/http_server.cpp` | 3 | POSIX 头×2、文件/POSIX IO×1 | DONE |
| `src/bento/net/coap.cpp` | 1 | POSIX 头×1 | DONE |
| `src/bento/app/backup.cpp` | 1 | POSIX 头×1 | DONE |

### `mcp`（23 文件 / 78 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `mcp/src/tools/socket_registry.cpp` | 17 | POSIX 头×9、proc/sysfs×3 | DONE（L3） |
| `mcp/src/plugin/plugin_loader.cpp` | 13 | 动态库×12、POSIX 头×1 | DONE（L3） |
| `mcp/tests/test_monitor_boundaries.cpp` | 7 | POSIX 头×5、socket 相关×2 | DONE（L3） |
| `mcp/tests/socket_test_util.hpp` | 5 | POSIX 头×4、socket 相关×1 | DONE（L3） |
| `mcp/tests/test_socket_tools.cpp` | 4 | POSIX 头×3、socket 相关×1 | DONE（L3） |
| `mcp/include/mcp/tools/socket_registry.hpp` | 4 | proc/sysfs×4 | DONE（L3） |
| `mcp/src/tools/robot_control.cpp` | 4 | POSIX 头×4 | DONE（L3） |
| `mcp/tests/test_socket_whitelist.cpp` | 3 | POSIX 头×3 | DONE（L3） |
| `mcp/src/tools/monitor_tools.cpp` | 3 | futex/syscall×3 | DONE（L3） |
| `mcp/include/mcp/plugin/plugin_api.h` | 2 | 动态库×1、平台分支×1 | DONE（L3） |
| `mcp/include/mcp/tools/socket_autoregister.hpp` | 2 | socket 相关×1、proc/sysfs×1 | DONE（L3） |
| `mcp/src/plugin/plugin_loader.hpp` | 2 | 动态库×2 | DONE（L3） |
| `mcp/src/vector/embedding.cpp` | 2 | 文件/POSIX IO×2 | DONE（L3） |
| `mcp/tests/test_monitor_tools.cpp` | 1 | futex/syscall×1 | DONE（L3） |
| `mcp/tests/test_plugin_notify.cpp` | 1 | 动态库×1 | DONE（L3） |
| `mcp/tests/test_robot_control.cpp` | 1 | POSIX 头×1 | DONE（L3） |
| `mcp/tests/test_monitor_concurrent_tools.cpp` | 1 | futex/syscall×1 | DONE（L3） |
| `mcp/tests/test_monitor_client.cpp` | 1 | futex/syscall×1 | DONE（L3） |
| `mcp/include/mcp/tools/monitor_tools.hpp` | 1 | futex/syscall×1 | DONE（L3） |
| `mcp/include/mcp/server/registry.hpp` | 1 | 动态库×1 | DONE（L3） |
| `mcp/src/transport/http_transport.cpp` | 1 | POSIX 头×1 | DONE（L3） |
| `mcp/src/tools/socket_tools.cpp` | 1 | proc/sysfs×1 | DONE（L3） |
| `mcp/src/tools/monitor_client.cpp` | 1 | futex/syscall×1 | DONE（L3） |

### `tests/storage`（10 文件 / 58 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/storage/kv_recovery_test.cpp` | 15 | 进程/信号×8、POSIX 头×4 | DONE |
| `tests/storage/storage_audit_test.cpp` | 15 | 进程/信号×10、POSIX 头×4 | DONE |
| `tests/storage/test_leveldb_kv.cpp` | 10 | 进程/信号×5、POSIX 头×3 | DONE |
| `tests/storage/queue_test.cpp` | 5 | POSIX 头×2、进程/信号×2 | DONE |
| `tests/storage/kv_bench.cpp` | 4 | POSIX 头×3、文件/POSIX IO×1 | DONE |
| `tests/storage/features_bench.cpp` | 3 | POSIX 头×2、文件/POSIX IO×1 | DONE |
| `tests/storage/kv_concurrent_test.cpp` | 2 | POSIX 头×1、文件/POSIX IO×1 | DONE |
| `tests/storage/kv_test.cpp` | 2 | POSIX 头×1、文件/POSIX IO×1 | DONE |
| `tests/storage/watch_test.cpp` | 1 | 文件/POSIX IO×1 | DONE |
| `tests/storage/memcache_test.cpp` | 1 | 文件/POSIX IO×1 | DONE |

### `src/debug`（4 文件 / 50 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/debug/debug_server.cpp` | 22 | POSIX 头×10、socket 相关×7 | DONE |
| `src/debug/diagnostic_agent.cpp` | 16 | POSIX 头×7、socket 相关×4 | DONE |
| `src/debug/debug_event_ring.cpp` | 6 | 平台分支×5、POSIX 头×1 | DONE |
| `src/debug/debug_dump.cpp` | 6 | epoll/io_uring×3、平台分支×2 | DONE |

### `tests/rd_net`（3 文件 / 48 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/rd_net/test_socket.cpp` | 34 | 平台分支×19、POSIX 头×7 | DONE |
| `tests/rd_net/test_event_loop.cpp` | 13 | 平台分支×8、目录/文件系统×3 | DONE |
| `tests/rd_net/test_reliability.cpp` | 1 | proc/sysfs×1 | DONE |

### `app`（8 文件 / 44 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `app/ws_bench/load.cpp` | 22 | epoll/io_uring×9、POSIX 头×8 | DONE（L3） |
| `app/douyin/tests/test_upload_timeout.cpp` | 8 | POSIX 头×5、socket 相关×3 | DONE（L3） |
| `app/douyin/scripts/loadgen.cpp` | 4 | POSIX 头×4 | DONE（L3） |
| `app/douyin/include/douyin_shutdown.hpp` | 3 | 进程/信号×3 | DONE（L3） |
| `app/bilibili/include/bili_http.hpp` | 2 | POSIX 头×1、socket 相关×1 | DONE（L3） |
| `app/bilibili/src/danmaku_service.cpp` | 2 | POSIX 头×1、socket 相关×1 | DONE（L3） |
| `app/douyin/include/douyin_http.hpp` | 2 | POSIX 头×1、socket 相关×1 | DONE（L3） |
| `app/ws_bench/server.cpp` | 1 | POSIX 头×1 | DONE（L3） |

### `tests/bench`（7 文件 / 37 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/bench/fiber_vs_thread_memory.cpp` | 18 | 线程×9、POSIX 头×4 | DONE |
| `tests/bench/persistence_bench.cpp` | 8 | POSIX 头×4、时间×2 | DONE |
| `tests/bench/perf_uncovered/bench_hook.cpp` | 4 | POSIX 头×3、socket 相关×1 | DONE |
| `tests/bench/debug_overhead.cpp` | 3 | proc/sysfs×3 | DONE |
| `tests/bench/channel_thread_mixed_retry.cpp` | 2 | POSIX 头×2 | DONE |
| `tests/bench/ops_bench.cpp` | 1 | 文件/POSIX IO×1 | DONE |
| `tests/bench/concurrency_baseline.cpp` | 1 | proc/sysfs×1 | DONE |

### `src/path`（1 文件 / 34 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/path/filepath.cpp` | 34 | 平台分支×23、文件/POSIX IO×5 | DONE |

### `tests/relay`（3 文件 / 31 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/relay/fake_clock_jump.cpp` | 15 | 时间×8、POSIX 头×3 | DONE |
| `tests/relay/test_relay_review.cpp` | 11 | socket 相关×5、POSIX 头×3 | DONE |
| `tests/relay/test_lease_clockjump.cpp` | 5 | 动态库×4、POSIX 头×1 | DONE |

### `src/platform`（5 文件 / 31 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/platform/wake_event.cpp` | 11 | 平台分支×5、epoll/io_uring×4 | DONE |
| `src/platform/steady_clock.cpp` | 7 | 平台分支×5、时间×2 | DONE |
| `src/platform/last_error.cpp` | 6 | 平台分支×6 | DONE |
| `src/platform/atomic_file.cpp` | 4 | 平台分支×4 | DONE |
| `src/platform/socket_option.cpp` | 3 | 平台分支×2、POSIX 头×1 | DONE |

### `src/storage`（4 文件 / 29 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/storage/kv.cpp` | 10 | 目录/文件系统×6、POSIX 头×4 | DONE |
| `src/storage/seglog.cpp` | 8 | POSIX 头×4、目录/文件系统×3 | DONE |
| `src/storage/sstable.cpp` | 8 | POSIX 头×4、内存映射×2 | DONE |
| `src/storage/wal.cpp` | 3 | POSIX 头×2、平台分支×1 | DONE |

### `src/rd_net`（2 文件 / 27 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/rd_net/socket.cpp` | 21 | socket 相关×10、POSIX 头×8 | DONE |
| `src/rd_net/event_loop.cpp` | 6 | POSIX 头×3、平台分支×2 | DONE |

### `src/media`（3 文件 / 27 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/media/audio.cpp` | 19 | POSIX 头×9、动态库×7 | DONE |
| `src/media/transport.cpp` | 5 | POSIX 头×5 | DONE |
| `src/media/capture_x11.cpp` | 3 | POSIX 头×2、内存映射×1 | DONE |

### `tests/bufio`（4 文件 / 26 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/bufio/bench_bufio_batch.cpp` | 10 | POSIX 头×5、socket 相关×3 | DONE |
| `tests/bufio/test_bufio_batch.cpp` | 10 | POSIX 头×5、socket 相关×3 | DONE |
| `tests/bufio/test_bufio_stress.cpp` | 3 | POSIX 头×2、平台分支×1 | DONE |
| `tests/bufio/test_bufio.cpp` | 3 | POSIX 头×2、平台分支×1 | DONE |

### `tests/debug`（8 文件 / 23 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/debug/test_debug_dump.cpp` | 11 | 平台分支×4、POSIX 头×4 | DONE |
| `tests/debug/test_diagnostic.cpp` | 4 | POSIX 头×3、socket 相关×1 | DONE |
| `tests/debug/test_resource_history_stress.cpp` | 2 | futex/syscall×2 | DONE |
| `tests/debug/test_debug_signal_dump.cpp` | 2 | 平台分支×2 | DONE |
| `tests/debug/resource_history_demo.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/debug/debug_subscribe_demo.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/debug/test_debug_cli.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/debug/diagnostic_deadlock_demo.cpp` | 1 | POSIX 头×1 | DONE |

### `tests/distributed`（4 文件 / 21 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/distributed/test_multiprocess.cpp` | 18 | 进程/信号×7、POSIX 头×5 | DONE |
| `tests/distributed/test_metadata_store.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/distributed/test_transport.cpp` | 1 | 进程/信号×1 | DONE |
| `tests/distributed/test_coordinator_snapshot.cpp` | 1 | POSIX 头×1 | DONE |

### `bpf`（7 文件 / 19 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `bpf/futex_latency.bpf.c` | 6 | futex/syscall×3、POSIX 头×2 | DONE |
| `bpf/fileio_monitor.bpf.c` | 4 | POSIX 头×2、proc/sysfs×2 | DONE |
| `bpf/tcp_monitor.bpf.c` | 2 | POSIX 头×2 | DONE |
| `bpf/sched_latency.bpf.c` | 2 | POSIX 头×2 | DONE |
| `bpf/monitor_hist.h` | 2 | POSIX 头×1、futex/syscall×1 | DONE |
| `bpf/syscall_latency.bpf.c` | 2 | POSIX 头×2 | DONE |
| `bpf/net_stats.bpf.c` | 1 | POSIX 头×1 | DONE |

### `tests/replay`（7 文件 / 19 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/replay/test_io_replay.cpp` | 5 | futex/syscall×3、POSIX 头×2 | DONE |
| `tests/replay/resource_v5_demo.cpp` | 4 | POSIX 头×2、futex/syscall×2 | DONE |
| `tests/replay/test_resources_v5.cpp` | 4 | POSIX 头×2、futex/syscall×2 | DONE |
| `tests/replay/replay_v5_test_support.hpp` | 3 | proc/sysfs×2、POSIX 头×1 | DONE |
| `tests/replay/test_timer_replay.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/replay/resource_replay_demo.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/replay/test_resource_replay.cpp` | 1 | POSIX 头×1 | DONE |

### `examples`（4 文件 / 18 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `examples/file_transfer/file_transfer_demo.cpp` | 11 | POSIX 头×7、socket 相关×2 | DONE |
| `examples/bounded_queue/bounded_queue_demo.cpp` | 4 | 平台分支×2、POSIX 头×1 | DONE |
| `examples/sdl_render/media_capture_render_bench.cpp` | 2 | POSIX 头×1、proc/sysfs×1 | DONE |
| `examples/audio_e2e/audio_e2e_demo.cpp` | 1 | 动态库×1 | DONE |

### `tests/p2p`（2 文件 / 17 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/p2p/test_p2p_interprocess.cpp` | 11 | 进程/信号×8、POSIX 头×2 | DONE |
| `tests/p2p/mock_nat.hpp` | 6 | POSIX 头×4、socket 相关×2 | DONE |

### `tests/config`（4 文件 / 16 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/config/test_config_registry_macro.cpp` | 5 | 平台分支×4、POSIX 头×1 | DONE |
| `tests/config/test_so_manifest.cpp` | 4 | 平台分支×2、动态库×1 | DONE |
| `tests/config/test_config_watch.cpp` | 4 | 平台分支×3、文件/POSIX IO×1 | DONE |
| `tests/config/test_config_reflect.cpp` | 3 | 平台分支×2、POSIX 头×1 | DONE |

### `src/p2p`（2 文件 / 12 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/p2p/transport.cpp` | 8 | POSIX 头×4、平台分支×3 | DONE |
| `src/p2p/turn_server.cpp` | 4 | socket 相关×3、POSIX 头×1 | DONE |

### `tests/app`（3 文件 / 11 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/app/test_gateway.cpp` | 8 | POSIX 头×6、socket 相关×2 | DONE |
| `tests/app/bench_app_ready.cpp` | 2 | 时间×1、proc/sysfs×1 | DONE |
| `tests/app/app_test_resource.cpp` | 1 | POSIX 头×1 | DONE |

### `src/relay`（1 文件 / 11 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/relay/splice_pipe.cpp` | 11 | 平台分支×6、socket 相关×2 | DONE |

### `src/app`（2 文件 / 11 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/app/resource.cpp` | 8 | POSIX 头×3、平台分支×3 | DONE |
| `src/app/gateway.cpp` | 3 | 平台分支×2、socket 相关×1 | DONE |

### `src/tunnel`（4 文件 / 9 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/tunnel/net.cpp` | 6 | socket 相关×3、POSIX 头×2 | DONE |
| `src/tunnel/client_main.cpp` | 1 | 平台分支×1 | DONE |
| `src/tunnel/server.cpp` | 1 | POSIX 头×1 | DONE |
| `src/tunnel/server_main.cpp` | 1 | 平台分支×1 | DONE |

### `tests/compress`（1 文件 / 8 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/compress/compress_test_support.cpp` | 8 | 平台分支×5、POSIX 头×1 | DONE |

### `tests/go_api`（1 文件 / 8 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/go_api/test_go_signal.cpp` | 8 | 进程/信号×5、POSIX 头×3 | DONE |

### `src/distributed`（2 文件 / 8 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/distributed/metadata_store.cpp` | 4 | POSIX 头×3、文件/POSIX IO×1 | DONE |
| `src/distributed/coordinator_snapshot.cpp` | 4 | POSIX 头×3、平台分支×1 | DONE |

### `tests/error`（3 文件 / 7 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/error/test_error_fiber.cpp` | 3 | POSIX 头×2、futex/syscall×1 | DONE |
| `tests/error/test_control_flow_fiber.cpp` | 3 | POSIX 头×2、futex/syscall×1 | DONE |
| `tests/error/test_error_scope.cpp` | 1 | POSIX 头×1 | DONE |

### `tests/json`（1 文件 / 7 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/json/test_stream.cpp` | 7 | 平台分支×4、POSIX 头×2 | DONE |

### `tests/container`（2 文件 / 6 点）

> 分类修正（#26）：该模块测的是**纯内存容器原语**（`go2cpp::container::Heap` /
> `List` / `Ring`），六个代码点均为算法/迭代器/并发语义验证，**没有任何文件或
> POSIX IO 调用**（`grep -rn 'fopen\|fstream\|unistd\|sys/' tests/container/` 为空）。
> 原先的「文件/POSIX IO」是扫描器按文件名关键词误判。

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/container/test_random.cpp` | 4 | 容器原语（heap/list/ring 随机对拍） | DONE |
| `tests/container/test_scenarios.cpp` | 2 | 容器原语（优先队列/LRU/环形调度场景） | DONE |

### `tests/rpc`（2 文件 / 6 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/rpc/test_rpc_websocket.cpp` | 5 | socket 相关×4、POSIX 头×1 | DONE |
| `tests/rpc/bench_rpc.cpp` | 1 | POSIX 头×1 | DONE |

### `collab`（1 文件 / 5 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `collab/examples/relay_pipe/main.cpp` | 5 | socket 相关×3、POSIX 头×2 | DONE |

### `tests/logging`（2 文件 / 4 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/logging/test_log_rotate.cpp` | 3 | 平台分支×2、文件/POSIX IO×1 | DONE |
| `tests/logging/test_log_config.cpp` | 1 | POSIX 头×1 | DONE |

### `tests/path`（1 文件 / 4 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/path/test_path_filepath.cpp` | 4 | POSIX 头×2、平台分支×2 | DONE |

### `tests/scenarios`（4 文件 / 4 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/scenarios/full_trace/full_trace_scenario.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/scenarios/ctx_cancel_rollback/ctx_cancel_rollback_demo.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/scenarios/deadlock_routes/deadlock_routes_server.cpp` | 1 | POSIX 头×1 | DONE |
| `tests/scenarios/channel_deadlock/channel_deadlock_demo.cpp` | 1 | POSIX 头×1 | DONE |

### `src/rpc`（1 文件 / 4 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/rpc/transport.cpp` | 4 | POSIX 头×3、socket 相关×1 | DONE |

### `src/logging`（1 文件 / 3 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/logging/log.cpp` | 3 | 平台分支×3 | DONE |

### `src/config`（2 文件 / 3 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/config/so_manifest.cpp` | 2 | 动态库×2 | DONE |
| `src/config/so_reloader.cpp` | 1 | 动态库×1 | DONE |

### `tests/encoding`（1 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/encoding/test_scenarios.cpp` | 2 | 平台分支×1、POSIX 头×1 | DONE |

### `tests/windows`（1 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/windows/test_windows_smoke.cpp` | 2 | 时间×2 | DONE |

### `tests/frame`（1 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/frame/test_frame_codec.cpp` | 2 | 平台分支×1、proc/sysfs×1 | DONE |

### `tests/math`（1 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/math/test_math_env.hpp` | 2 | proc/sysfs×1、平台分支×1 | DONE |

### `tests/hash`（1 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/hash/test_hash_scenarios.cpp` | 2 | 平台分支×1、POSIX 头×1 | DONE |

### `tests/media`（2 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `tests/media/test_audio.cpp` | 1 | 动态库×1 | DONE |
| `tests/media/test_h264.cpp` | 1 | POSIX 头×1 | DONE |

### `src/encoding`（1 文件 / 2 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/encoding/base64.cpp` | 2 | 平台分支×2 | DONE |

### `src/compress`（1 文件 / 1 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/compress/deflate_writer.hpp` | 1 | 平台分支×1 | DONE |

### `src/hash`（1 文件 / 1 点）

| 文件 | 代码点 | 主要类别 | 状态 |
|---|---:|---|---|
| `src/hash/sha256.cpp` | 1 | 平台分支×1 | DONE |

## 3. 零代码点目录（**显式记录，避免被误报「漏收录」**）

> 以下 9 个 `tests/` 子目录经**重新全量扫描**确认：**0 个 Linux 相关代码点**（纯逻辑测试，
> 不含任何 POSIX/平台 API）。它们**不是漏收录**，而是无需迁移。
> 复核命令：对每个目录跑 13 类正则（平台分支/POSIX 头/epoll/futex/进程信号/mmap/POSIX IO/
> 目录/`/proc`/socket/时间/dlopen/pthread），命中数均为 0。

| 目录 | 文件数 | 代码点 | 结论 |
|---|---:|---:|---|
| `tests/cache` | — | **0** | 纯逻辑（缓存） |
| `tests/enhanced` | — | **0** | 纯逻辑 |
| `tests/metrics` | — | **0** | 纯逻辑（指标计算） |
| `tests/net` | 4 | **0** | 纯逻辑（`BweGcc`/`FecController`/`ReorderHistogram`/用户态网络模拟器） |
| `tests/platform` | — | **0** | 纯逻辑（平台抽象的 mock） |
| `tests/reflect` | — | **0** | 纯逻辑（反射） |
| `tests/resilience` | — | **0** | 纯逻辑 |
| `tests/tools` | — | **0** | 纯逻辑 |
| `tests/tunnel` | — | **0** | 纯逻辑（mux 编解码） |

> **注意**：`tests/net` 与 `tests/network` 是**两个不同目录**，名字相近但内容无关：
> `tests/network`（20 文件 / 204 点，含 `test_hook_sleep.cpp`）需要迁移分析；
> `tests/net`（4 文件 / 0 点，纯逻辑）不需要。此前有 agent 把 `tests/net/test_simulated_network.cpp`
> 误归入 `tests/network` 的 204 点，已修正。
