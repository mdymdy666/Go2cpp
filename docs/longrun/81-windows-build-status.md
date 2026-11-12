## 6. Windows 全量构建状态（2026-11-12 验收，103 → 0）

**结果**：`cmake --build E:\CodexWorkspace\Go2Cpp-sync-build --config Release -- /m:8`
→ `build_rc=0`、`error_count=0`、339 个 target 链接成功（主 agent 亲自复验，非仅 agent 汇报）。

| 提交 | 内容 | 效果 |
|---|---|---|
| `62a6e76` | media Windows 裁剪（audio 6 工厂 + CMake 排除 + setenv/SDL 守卫） | 103 → 41（media 相关 0） |
| `2cdfff4` | `ws_server.hpp` 的 `m_workers` 重复定义 | 修 C2086 |
| `82de60c` | bento 测试 POSIX 头 + `far` 空宏（→ `far_rtt`） | 31 → 0 |
| `a0b73d5` | user/app 示例 + bench 的 POSIX 依赖条件化 | 9 → 0 |

### 6.1 Windows 不构建的 18 个测试目标（依赖 POSIX 特性，Linux 全保留）

`socks5`、`keystore`、`peer_hub`、`peer_hub_secure`、`default_encryption`、`tcp_proxy`、`relay`、
`capability`、`udp_transport`、`netem_probe`、`command`、`file_transfer`、`zip`、`backup`、`upload`、
`fetch`、`file_browser` + `bento_bench_protocols`（`cmake/Go2CppBento.cmake` 的 WIN32 分支）。
**原因**：直接 include `arpa/inet.h`/`unistd.h`/`dirent.h`/`pthread.h`/`sys/resource.h`；
处理方式为按平台排除（不硬改源码），Linux 全量保留。

### 6.2 3 个运行期 P0（编译级已确认，本机无 Windows 运行环境）

1. **p2p `src/p2p/transport.cpp` 的 `int m_fd` 截断 SOCKET**（Windows 64 位）——改 `SocketHandle`
   两次尝试均编译失败（命名空间/头文件链），需完整重构，不能靠 sed；
2. **network `io_backend_wsa_poll.cpp` 快照内 socket 被并发 close** → `WSAEINVAL` 上抛 → poller 停摆；
   最小修复：持注册锁用 `getsockopt(SO_TYPE)` 剔除失效 fd 后重试；`io.cpp` 对 `-EINVAL/-EBADF` 只 continue；
3. **network tickle 的 shutdown 窗口**（`waiters==0` 早退丢唤醒）——当前 HEAD 不可复现，A4 判 P2。

### 6.3 platform 缺能力（下沉 agent 报告，按「先补 platform 一次」处理）

`WriteV`/`WSASend`（iovec 一次性提交）、`WaitFd`（多 fd poll）、`EnsureNetworkReady()`（跨平台 winsock 初始化）、
eventfd、`recvmmsg`、`MSG_ERRQUEUE`/`PMTUD` setsockopt。补齐后可删掉 tunnel/bento 各剩的 1 个 `#ifdef`。

### 6.4 已知 flaky（与跨平台改动无关，勿误判为回归）

`go2cpp_tests`：`tests/debug/test_debug_scheduler.cpp:272/283`（SpinMutex park 计时）、
`test_locks`、`test_timer_replay` 偶发失败；连跑 3 次约 1 次失败，单测独立目标，与本轮改动无交集。
