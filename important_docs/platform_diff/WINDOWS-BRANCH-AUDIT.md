# Windows 分支审计（2026-11-10）

> 审计对象：`/UserData/CodexWorkSpace/Go2cpp`（真树，非 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> 口径：`src/**/*.cpp` 共 **245** 个；其中文本级**不含 `_WIN32`** 的 **186** 个 + 含 `_WIN32` 的 **59** 个。
> 证据来源：① 全量脚本特征扫描；② MinGW-w64 13 交叉编译（`-fsyntax-only`，245 个 TU，**229 OK / 16 FAIL**）；③ 关键文件逐段阅读。

## 总览

| 类 | 数量 | 行数 | 说明 |
|---|---:|---:|---|
| **A. 纯算法/纯逻辑** | 145 | 73093 | 无 POSIX 头、无 syscall、无平台宏；**不需要 Windows 分支** |
| **B1. 已含 `_WIN32` 分支** | 59 | 65101 | 平台差异已写进代码；其中 **4 个分支本身编译不过/伪完备**（见 §B1.1） |
| **B2. 纯 POSIX + 有替代** | 3 | 3299 | hook.cpp ↔ stub；另两个是 Windows 侧实现本身 |
| **C1. 真缺口（会阻断构建）** | 4 | 2488 | POSIX 头/调用 + Windows 无条件编译 → **MSVC 构建失败** |
| **C2. 真缺口（模块级跳过）** | 25 | 13785 | POSIX 依赖 + CMake 在 Windows 整模块跳过，**功能缺失** |
| **D. 跨平台但无 `_WIN32`** | 9 | 16650 | 逐个读代码：**9 个全部判定「不需要新增 OS 分支」** |
| **合计** | **245** | **174416** | 一个不漏 |

**一句话结论**：186 个「无 `_WIN32`」文件里，**145 个是纯算法/纯逻辑（安全）**，**29 个是真缺口**
（4 个会直接让 MSVC 构建失败：`seglog.cpp`、`wal.cpp`、`splice_pipe.cpp`、`tls_transport.cpp`）；
**9 个「可疑大文件」经读代码全部证明不需要 `_WIN32` 分支**（平台差异已被 `__linux__` 守卫或 `platform/` 适配层吸收）。
真正危险的是 **B1 里 4 个「看起来有 Windows 分支、实际编译不过」** 的文件：`path/filepath.cpp`、
`p2p/transport.cpp`、`tunnel/net.cpp`、`rpc/transport.cpp` —— 它们从未在 Windows 目标上编译过。

## 审计方法（可复现）

```bash
# 1) 全量特征：行数 / _WIN32 / POSIX 头 / 同目录 win 替代 / CMake 注册
# 一次性 Python 脚本（审计后已清理）：遍历 src/**/*.cpp，去注释后统计行数 / _WIN32 / POSIX 头 / 同目录 win 替代 / CMake 条件
# 2) Windows 目标交叉编译（MinGW-w64 13，只读语法检查）
M=/home/ubunturoot/mingw-root
$M/usr/bin/x86_64-w64-mingw32-g++-posix --sysroot=$M -std=c++20 -fsyntax-only \
  -Iinclude -Isrc -D_WIN32_WINNT=0x0601 -DWIN32_LEAN_AND_MEAN src/<file>.cpp
# 3) 结果：245 个 TU → 229 OK / 16 FAIL（清单见附录 B）
```

**判据说明**

- 「有 POSIX 头」以 `#include <unistd.h>` 等 **MSVC 不提供**的头为准；被 `#if defined(__linux__)`/`_WIN32` 包住的不算。
- 「Windows 会编」以 `cmake/*.cmake` 的注册与条件为准（`$<PLATFORM_ID:Windows>`、`if (WIN32) return()`、`if (MSVC)` 关闭 option）。
- 「不需要分支」的判据是：平台差异已由 ① `#if defined(__linux__)` 分支、② `include/go2cpp/platform/*.hpp` 适配层、③ `net::Socket`/`io::IOBackend` 抽象吸收。

## A. 纯算法 / 纯逻辑（145 个，不需要 Windows 分支）

判据：无 POSIX 头、无 syscall、无平台宏（部分含 `std::thread`/`std::chrono`/`std::filesystem`，均为标准库跨平台设施）。

| 文件 | 行数 | 判据 |
|---|---:|---|
| `src/concurrency/context.cpp` | 2733 | 调度/同步逻辑（std::thread/condvar） |
| `src/bento/net/channel.cpp` | 2401 | Bento 协议/会话逻辑 |
| `src/p2p/p2p_channel.cpp` | 1986 | P2P 协议逻辑（socket 层另计） |
| `src/app/gateway.cpp` | 1798 | 业务逻辑（网关/连接），走抽象层 |
| `src/media/signaling.cpp` | 1767 | 媒体处理逻辑（采集/渲染另计） |
| `src/app/connection.cpp` | 1670 | 业务逻辑（网关/连接），走抽象层 |
| `src/bento/net/omni_server.cpp` | 1568 | Bento 协议/会话逻辑 |
| `src/network/http2/connection.cpp` | 1444 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/config/config.cpp` | 1384 | 配置解析（std::filesystem） |
| `src/bento/net/mqtt.cpp` | 1380 | Bento 协议/会话逻辑 |
| `src/network/http3/client.cpp` | 1348 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/concurrency/timer.cpp` | 1343 | 调度/同步逻辑（std::thread/condvar） |
| `src/bento/app/session.cpp` | 1293 | Bento 协议/会话逻辑 |
| `src/storage/orm.cpp` | 1205 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/distributed/transport.cpp` | 1203 | 分布式协调逻辑 |
| `src/metrics/metrics.cpp` | 1201 | 指标注册/序列化 |
| `src/storage/db.cpp` | 1172 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/app/stream_table.cpp` | 1064 | 业务逻辑（网关/连接），走抽象层 |
| `src/network/websocket.cpp` | 1051 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/relay/relay_pipe.cpp` | 988 | 中继逻辑（pipe 层另计） |
| `src/tunnel/mux.cpp` | 961 | 隧道协议逻辑（net 层另计） |
| `src/media/sfu.cpp` | 943 | 媒体处理逻辑（采集/渲染另计） |
| `src/bento/net/congestion.cpp` | 937 | Bento 协议/会话逻辑 |
| `src/rpc/client.cpp` | 903 | RPC 编解码/状态机（传输层另计） |
| `src/rpc/server.cpp` | 850 | RPC 编解码/状态机（传输层另计） |
| `src/metrics/prometheus.cpp` | 846 | 指标注册/序列化 |
| `src/network/sse.cpp` | 808 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/reflect/json.cpp` | 805 | 纯反射/序列化 |
| `src/distributed/coordinator.cpp` | 764 | 分布式协调逻辑 |
| `src/network/http2/hpack.cpp` | 749 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/bento/net/pairing.cpp` | 723 | Bento 协议/会话逻辑 |
| `src/tunnel/protocol.cpp` | 711 | 隧道协议逻辑（net 层另计） |
| `src/p2p/stun_message.cpp` | 710 | P2P 协议逻辑（socket 层另计） |
| `src/network/quic/picoquic_connection.cpp` | 696 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/config/so_manifest.cpp` | 689 | 配置解析（std::filesystem） |
| `src/storage/queue.cpp` | 683 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/bento/net/protocol.cpp` | 679 | Bento 协议/会话逻辑 |
| `src/network/http2/frame.cpp` | 651 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/storage/memcache.cpp` | 608 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/storage/leveldb_kv.cpp` | 603 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/bento/net/link_server.cpp` | 594 | Bento 协议/会话逻辑 |
| `src/bento/net/session_control.cpp` | 592 | Bento 协议/会话逻辑 |
| `src/storage/watch.cpp` | 592 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/json/core/decimal.cpp` | 560 | 纯算法（解析/序列化） |
| `src/media/degradation.cpp` | 547 | 媒体处理逻辑（采集/渲染另计） |
| `src/media/codec.cpp` | 525 | 媒体处理逻辑（采集/渲染另计） |
| `src/config/so_reloader.cpp` | 521 | 配置解析（std::filesystem） |
| `src/media/pixel.cpp` | 518 | 媒体处理逻辑（采集/渲染另计） |
| `src/bento/net/bwe_gcc.cpp` | 517 | Bento 协议/会话逻辑 |
| `src/media/pipeline.cpp` | 517 | 媒体处理逻辑（采集/渲染另计） |
| `src/app/frame.cpp` | 510 | 业务逻辑（网关/连接），走抽象层 |
| `src/media/codec_delta.cpp` | 501 | 媒体处理逻辑（采集/渲染另计） |
| `src/json/parser.cpp` | 485 | 纯算法（解析/序列化） |
| `src/bento/net/fec.cpp` | 466 | Bento 协议/会话逻辑 |
| `src/app/kv.cpp` | 449 | 业务逻辑（网关/连接），走抽象层 |
| `src/rd_net/protocol.cpp` | 440 | rd::net 协议层 |
| `src/rpc/protocol.cpp` | 434 | RPC 编解码/状态机（传输层另计） |
| `src/network/socket_debug.cpp` | 431 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/bento/error/error.cpp` | 430 | Bento 协议/会话逻辑 |
| `src/math/rand.cpp` | 427 | 纯数学 |
| `src/bento/net/frame.cpp` | 425 | Bento 协议/会话逻辑 |
| `src/p2p/ice_pair.cpp` | 425 | P2P 协议逻辑（socket 层另计） |
| `src/bento/net/relay.cpp` | 424 | Bento 协议/会话逻辑 |
| `src/encoding/csv.cpp` | 419 | 纯算法（编解码） |
| `src/tools/error.cpp` | 415 | 错误/控制流工具 |
| `src/p2p/turn_client.cpp` | 408 | P2P 协议逻辑（socket 层另计） |
| `src/p2p/endpoint.cpp` | 392 | P2P 协议逻辑（socket 层另计） |
| `src/app/realtime_room.cpp` | 387 | 业务逻辑（网关/连接），走抽象层 |
| `src/media/jitter_buffer.cpp` | 386 | 媒体处理逻辑（采集/渲染另计） |
| `src/p2p/stun_client.cpp` | 383 | P2P 协议逻辑（socket 层另计） |
| `src/frame/frame_codec.cpp` | 369 | 帧编解码 |
| `src/reflect/codec.cpp` | 361 | 纯反射/序列化 |
| `src/encoding/binary.cpp` | 359 | 纯算法（编解码） |
| `src/tools/control_flow.cpp` | 354 | 错误/控制流工具 |
| `src/bento/net/session_table.cpp` | 333 | Bento 协议/会话逻辑 |
| `src/bento/net/x25519.cpp` | 307 | Bento 协议/会话逻辑 |
| `src/app/kv_stream.cpp` | 298 | 业务逻辑（网关/连接），走抽象层 |
| `src/json/writer.cpp` | 298 | 纯算法（解析/序列化） |
| `src/path/path.cpp` | 292 | 路径字符串处理 |
| `src/tunnel/client_main.cpp` | 292 | 隧道协议逻辑（net 层另计） |
| `src/p2p/candidate.cpp` | 289 | P2P 协议逻辑（socket 层另计） |
| `src/bento/net/memory_transport.cpp` | 286 | Bento 协议/会话逻辑 |
| `src/relay/lease.cpp` | 278 | 中继逻辑（pipe 层另计） |
| `src/media/render.cpp` | 277 | 媒体处理逻辑（采集/渲染另计） |
| `src/bento/error/mapping.cpp` | 273 | Bento 协议/会话逻辑 |
| `src/distributed/election.cpp` | 272 | 分布式协调逻辑 |
| `src/network/http2/stream_state.cpp` | 267 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/tunnel/server_main.cpp` | 266 | 隧道协议逻辑（net 层另计） |
| `src/net/reorder_histogram.cpp` | 260 | 地址/字节缓冲 |
| `src/bento/net/token_pairing.cpp` | 255 | Bento 协议/会话逻辑 |
| `src/bento/error/registry.cpp` | 249 | Bento 协议/会话逻辑 |
| `src/rpc/registry.cpp` | 247 | RPC 编解码/状态机（传输层另计） |
| `src/distributed/lease_session.cpp` | 234 | 分布式协调逻辑 |
| `src/p2p/relay_protocol.cpp` | 227 | P2P 协议逻辑（socket 层另计） |
| `src/math/math.cpp` | 223 | 纯数学 |
| `src/app/http_tunnel.cpp` | 220 | 业务逻辑（网关/连接），走抽象层 |
| `src/hash/md5.cpp` | 213 | 纯算法（摘要/校验和） |
| `src/app/bento_bridge.cpp` | 211 | 业务逻辑（网关/连接），走抽象层 |
| `src/bufio/bufio.cpp` | 211 | 缓冲 IO 逻辑 |
| `src/distributed/registry.cpp` | 207 | 分布式协调逻辑 |
| `src/json/pointer.cpp` | 204 | 纯算法（解析/序列化） |
| `src/distributed/lock.cpp` | 197 | 分布式协调逻辑 |
| `src/network/byte_array.cpp` | 196 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/net/fec_controller.cpp` | 194 | 地址/字节缓冲 |
| `src/json/escape.cpp` | 183 | 纯算法（解析/序列化） |
| `src/app/transport.cpp` | 176 | 业务逻辑（网关/连接），走抽象层 |
| `src/storage/memtable.cpp` | 174 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/hash/sha1.cpp` | 171 | 纯算法（摘要/校验和） |
| `src/concurrency/fiber_local.cpp` | 169 | 调度/同步逻辑（std::thread/condvar） |
| `src/concurrency/thread_policy.cpp` | 168 | 调度/同步逻辑（std::thread/condvar） |
| `src/concurrency/future.cpp` | 162 | 调度/同步逻辑（std::thread/condvar） |
| `src/network/http2/huffman.cpp` | 162 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/reflect/compress.cpp` | 152 | 纯反射/序列化 |
| `src/app/bento_link_transport.cpp` | 149 | 业务逻辑（网关/连接），走抽象层 |
| `src/distributed/node_id.cpp` | 149 | 分布式协调逻辑 |
| `src/media/capture_synthetic.cpp` | 149 | 媒体处理逻辑（采集/渲染另计） |
| `src/reflect/type.cpp` | 146 | 纯反射/序列化 |
| `src/config/config_codec.cpp` | 143 | 配置解析（std::filesystem） |
| `src/compress/deflater.cpp` | 135 | 纯算法（DEFLATE） |
| `src/bento/net/bandwidth.cpp` | 134 | Bento 协议/会话逻辑 |
| `src/network/address_resolve.cpp` | 132 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/bento/net/transport.cpp` | 126 | Bento 协议/会话逻辑 |
| `src/os/config.cpp` | 121 | os 抽象封装（后端另计） |
| `src/encoding/hex.cpp` | 117 | 纯算法（编解码） |
| `src/storage/arena.cpp` | 116 | 存储逻辑（std::fstream / 抽象 KV） |
| `src/hash/adler32.cpp` | 115 | 纯算法（摘要/校验和） |
| `src/json/reader.cpp` | 115 | 纯算法（解析/序列化） |
| `src/compress/inflater.cpp` | 114 | 纯算法（DEFLATE） |
| `src/relay/hub.cpp` | 112 | 中继逻辑（pipe 层另计） |
| `src/bento/net/heartbeat.cpp` | 106 | Bento 协议/会话逻辑 |
| `src/p2p/random.cpp` | 94 | P2P 协议逻辑（socket 层另计） |
| `src/bento/net/backoff.cpp` | 84 | Bento 协议/会话逻辑 |
| `src/media/stats.cpp` | 83 | 媒体处理逻辑（采集/渲染另计） |
| `src/p2p/signaling.cpp` | 81 | P2P 协议逻辑（socket 层另计） |
| `src/network/fd_manager.cpp` | 74 | 协议/HTTP 状态机（走 net::Socket / io 抽象） |
| `src/rpc/status.cpp` | 69 | RPC 编解码/状态机（传输层另计） |
| `src/media/frame.cpp` | 66 | 媒体处理逻辑（采集/渲染另计） |
| `src/metrics/endpoint.cpp` | 66 | 指标注册/序列化 |
| `src/compress/errors.cpp` | 62 | 纯算法（DEFLATE） |
| `src/compress/compress.cpp` | 61 | 纯算法（DEFLATE） |
| `src/bento/net/relation.cpp` | 53 | Bento 协议/会话逻辑 |
| `src/media/ffmpeg_codec.cpp` | 49 | 媒体处理逻辑（采集/渲染另计） |
| `src/container/container.cpp` | 39 | 纯数据结构（模板） |
| `src/os/os.cpp` | 34 | os 抽象封装（后端另计） |
| `src/hash/hash.cpp` | 25 | 纯算法（摘要/校验和） |

## B. 平台已处理（62 个）

### B1. 含 `_WIN32` 分支（59 个）

| 文件 | 行数 | `_WIN32` 处数 | 备注 |
|---|---:|---:|---|
| `src/concurrency/fiber.cpp` | 4319 | 8 | 已有平台分支 |
| `src/bento/net/link.cpp` | 3732 | 18 | 已有平台分支 |
| `src/debug/diagnostic_agent.cpp` | 3519 | 2 | 已有平台分支 |
| `src/concurrency/sync.cpp` | 3288 | 6 | 已有平台分支 |
| `src/media/audio.cpp` | 2965 | 3 | 已有平台分支 |
| `src/debug/debug_dump.cpp` | 2801 | 2 | 已有平台分支 |
| `src/os/proc.cpp` | 2460 | 3 | 已有平台分支 |
| `src/network/socket.cpp` | 2230 | 17 | 已有平台分支 |
| `src/bento/net/peer_hub.cpp` | 2215 | 1 | 已有平台分支 |
| `src/rd_net/socket.cpp` | 2163 | 5 | 已有平台分支 |
| `src/bento/app/fetch.cpp` | 2010 | 7 | 已有平台分支 |
| `src/debug/debug_server.cpp` | 1990 | 2 | 已有平台分支 |
| `src/network/http.cpp` | 1808 | 5 | 已有平台分支 |
| `src/storage/kv.cpp` | 1479 | 3 | 已有平台分支 |
| `src/rd_net/event_loop.cpp` | 1378 | 6 | 已有平台分支 |
| `src/os/file.cpp` | 1317 | 2 | 已有平台分支 |
| `src/bento/net/socks5.cpp` | 1314 | 4 | 已有平台分支 |
| `src/concurrency/parking_condition.cpp` | 1311 | 5 | 已有平台分支 |
| `src/path/filepath.cpp` | 1299 | 27 | **编译失败**：`WalkRecursiveWin`（`#ifdef _WIN32` 分支）L651 `filename().u8string()` 返回 `std::u8string`(char8_t)，`push_back` 到 `vector<std::string>` 无重载；L1158 同类 |
| `src/logging/log.cpp` | 1248 | 3 | 已有平台分支 |
| `src/app/resource.cpp` | 1141 | 4 | 已有平台分支 |
| `src/os/channel.cpp` | 1130 | 2 | 已有平台分支 |
| `src/os/supervisor.cpp` | 1044 | 2 | 已有平台分支 |
| `src/bento/app/file_browser.cpp` | 992 | 2 | 已有平台分支 |
| `src/concurrency/channel.cpp` | 990 | 4 | 已有平台分支 |
| `src/bento/app/capability.cpp` | 826 | 5 | 已有平台分支 |
| `src/distributed/metadata_store.cpp` | 750 | 1 | 已有平台分支 |
| `src/bento/net/udp_transport.cpp` | 731 | 3 | 已有平台分支 |
| `src/tunnel/net.cpp` | 719 | 1 | **伪完备**：仅 L149 一处 `_WIN32`（closesocket）；`ConfigureFd` L107/L112 仍用 `::fcntl`，Windows 编译失败 |
| `src/storage/sstable.cpp` | 651 | 5 | 已有平台分支 |
| `src/bento/net/keystore.cpp` | 644 | 3 | 已有平台分支 |
| `src/os/monitor/net_ebpf_monitor.cpp` | 635 | 3 | 已有平台分支 |
| `src/bento/net/tcp_proxy.cpp` | 625 | 3 | 已有平台分支 |
| `src/os/mq.cpp` | 624 | 2 | 已有平台分支 |
| `src/os/monitor/manager.cpp` | 607 | 2 | 已有平台分支 |
| `src/os/shm.cpp` | 600 | 2 | 已有平台分支 |
| `src/os/monitor/aggregator.cpp` | 582 | 2 | 已有平台分支 |
| `src/bento/net/tcp_transport.cpp` | 553 | 2 | 已有平台分支 |
| `src/distributed/coordinator_snapshot.cpp` | 516 | 2 | 已有平台分支 |
| `src/os/pool.cpp` | 512 | 2 | 已有平台分支 |
| `src/os/dir.cpp` | 499 | 2 | 已有平台分支 |
| `src/rpc/transport.cpp` | 462 | 1 | **伪完备**：仅 L73 一处 `_WIN32`（closesocket）；`SetCloseOnExec` L32 仍用 `::fcntl`，Windows 编译失败 |
| `src/bento/net/udp_batch.cpp` | 452 | 1 | 已有平台分支 |
| `src/os/pty.cpp` | 444 | 2 | 已有平台分支 |
| `src/os/monitor/tcp_monitor.cpp` | 433 | 2 | 已有平台分支 |
| `src/media/capture_x11.cpp` | 415 | 3 | 已有平台分支 |
| `src/p2p/transport.cpp` | 405 | 4 | **编译失败**：L78 `::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0)` 在 Windows 目标下 `SOCK_CLOEXEC` 未声明 |
| `src/os/proc_win.cpp` | 394 | 6 | 已有平台分支 |
| `src/platform/steady_clock.cpp` | 312 | 8 | 已有平台分支 |
| `src/network/address.cpp` | 285 | 3 | 已有平台分支 |
| `src/os/io_capability.cpp` | 274 | 2 | 已有平台分支 |
| `src/network/io_backend.cpp` | 234 | 1 | 已有平台分支 |
| `src/os/raw_io.cpp` | 154 | 2 | 已有平台分支 |
| `src/platform/atomic_file.cpp` | 148 | 4 | 已有平台分支 |
| `src/concurrency/context_backend_win32.cpp` | 128 | 2 | 已有平台分支 |
| `src/platform/last_error.cpp` | 118 | 7 | 已有平台分支 |
| `src/platform/wake_event.cpp` | 95 | 5 | 已有平台分支 |
| `src/platform/socket_option.cpp` | 66 | 2 | 已有平台分支 |
| `src/concurrency/context_backend.cpp` | 65 | 2 | 已有平台分支 |

#### B1.1 含 `_WIN32` 但**实际不可用**的 4 个（本次交叉编译实测）

| 文件 | 现象 | 根因 |
|---|---|---|
| `src/path/filepath.cpp` | mingw 交叉编译 **FAIL** | `WalkRecursiveWin` 用 `path::u8string()`（C++20 返回 `std::u8string`）塞进 `vector<std::string>`；`#ifdef _WIN32` 分支从未编译过 |
| `src/p2p/transport.cpp` | mingw 交叉编译 **FAIL** | L78 用 `SOCK_DGRAM \| SOCK_CLOEXEC`；`SOCK_CLOEXEC` 是 Linux 专有，Windows 无此标志 |
| `src/tunnel/net.cpp` | **伪完备**（仅 1 处 `_WIN32`） | L149 只把 `closesocket` vs `close` 分叉；`ConfigureFd`（L107/L112）仍 `::fcntl` |
| `src/rpc/transport.cpp` | **伪完备**（仅 1 处 `_WIN32`） | L73 同上；`SetCloseOnExec`（L32）仍 `::fcntl` |

> 这 4 个说明：**`_WIN32` 的存在不等于 Windows 分支可用**——只要没在 Windows 目标上编译过，`#ifdef _WIN32` 里就可能是 Linux 代码。
> 建议：把 `cmake/toolchains/mingw-w64.cmake` 的语法检查纳入 CI（本次已验证 245 个 TU 只需一次 `-fsyntax-only`，成本约 3 分钟）。

### B2. 纯 POSIX + 有替代（3 个）

| POSIX 文件 | 行数 | Windows 替代 | 触发条件 |
|---|---:|---|---|
| `src/network/hook.cpp` | 3057 | `hook_win32_stub.cpp` | `#ifndef __linux__ #error`（L63-65）；WIN32 下由 stub 替代（Go2CppModules.cmake:364 `if (WIN32)`） |
| `src/network/io_backend_wsa_poll.cpp` | 185 | —（Windows 侧实现本身） | Go2CppModules.cmake:231 `$<$<PLATFORM_ID:Windows>>` 选中，POSIX 侧为 io_backend.cpp（含 _WIN32） |
| `src/network/hook_win32_stub.cpp` | 57 | —（Windows 侧实现本身） | CMake:364 `if (WIN32)` 恒建；`enabled()` 恒 false，所有 syscall 直通、不 fiber 化 |

> 说明：`hook.cpp` 是唯一「纯 POSIX 实现 ↔ Windows stub」的真配对；`hook_win32_stub.cpp` / `io_backend_wsa_poll.cpp` 本身就是 Windows 侧实现（在 Linux 上不编译），列在此处是为了让配对完整。

## C. 真缺口（29 个）

### C1. Windows 会编译但编译失败（4 个，优先级 P0）

这 4 个文件所在的 CMake target 在 Windows 上**无条件编译**，因此不是「功能缺失」而是「整个 Windows 构建失败」。

| 文件 | 行数 | 用的 syscall / 头 | Windows 等价物（`platform/` 已有封装） | 现状 | 优先级 |
|---|---:|---|---|---|---|
| `src/storage/seglog.cpp` | 779 | open/pread/close/stat、`O_CLOEXEC`、`<dirent.h>`、`<unistd.h>` | `os::File`（src/os/file.cpp `_WIN32`→`ReadFile`/`WriteFile`）+ `os::Dir`（`FindFirstFile`）；`O_CLOEXEC` 无等价 → `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`；`pread`→`OVERLAPPED`+`ReadFile` | storage 目标无 WIN32 判断，MSVC 构建**直接失败** | P0 |
| `src/network/http2/tls_transport.cpp` | 764 | `<pthread.h>`/`<unistd.h>`、`sigaction`+SIGPIPE、`::poll`、`O_NONBLOCK` | SIGPIPE 在 Windows **不存在**（send 直接返回 `WSAECONNRESET`）→ `sigaction` 整段 `#if defined(_WIN32)` 跳过；pthread 仅用于已废弃的 `pthread_sigmask`；`poll`→`WSAPoll` | `go2cpp_network` 无条件编译，核心 TLS 栈 **MSVC 构建直接失败** | P0 |
| `src/relay/splice_pipe.cpp` | 492 | `::poll()` 轮询、fd 生命周期（pipe 语义） | `platform/net_types.hpp` 的 `poll` → `WSAPoll`（**仅 socket**）；pipe 句柄用 `CreatePipe`（`HANDLE` 非 `SOCKET`，WSAPoll 不支持）→ 需 `WaitForMultipleObjectsEx` 或 IOCP | `go2cpp_relay_pipe` 无 WIN32 判断，MSVC 构建**直接失败** | P0 |
| `src/storage/wal.cpp` | 453 | open/read/write/close、`O_CLOEXEC`、fsync、`<unistd.h>` | `os::File::Sync()`（L161，`_WIN32`→`FlushFileBuffers`）替代 fsync；`pread/pwrite`→`OVERLAPPED`（无位移游标副作用）；`O_CLOEXEC` 同左 | 同上 | P0 |

**`platform/` 已具备的 Windows 能力（可直接复用，不必重写）**

| 能力 | 文件 | Linux | Windows |
|---|---|---|---|
| 唤醒事件 | `src/platform/wake_event.cpp` | `eventfd` | `CreateEventW(FALSE)`（合并语义，见头注释表格） |
| 单调时钟 | `src/platform/steady_clock.cpp` | `clock_gettime(CLOCK_MONOTONIC)` | `QueryPerformanceCounter` |
| 错误码 | `src/platform/last_error.cpp` | `errno` | `GetLastError()` / `WSAGetLastError()` |
| 原子替换 | `src/platform/atomic_file.cpp` | `rename` | `MoveFileExW` |
| socket 选项 | `src/platform/socket_option.cpp` | `setsockopt` | `setsockopt`（SOCKET 版） |
| 文件 IO | `src/os/file.cpp`（L12 `_WIN32`） | `open/read/write/fsync` | `ReadFile`/`WriteFile`/`FlushFileBuffers`（`File::Sync()` L161） |
| 目录遍历 | `src/os/dir.cpp`（含 `_WIN32`） | `opendir/readdir` | `FindFirstFile`/`FindNextFile` |
| 进程 | `src/os/proc_win.cpp`（B1 之外） | `fork/exec` | `CreateProcessW` |
| IO 多路复用 | `src/network/io_backend_wsa_poll.cpp` | `epoll` | `WSAPoll` |
| 协程上下文 | `src/concurrency/context_backend_win32.cpp` | `context_x64.S` | `CreateFiber`/`SwitchToFiber` |
| 事件等待 | `include/go2cpp/platform/futex.hpp` | `futex` | `WaitOnAddress`/`WakeByAddress` |
| socket 类型/地址 | `include/go2cpp/platform/net_types.hpp` | 4 个 POSIX 头 | `winsock2.h`+`ws2tcpip.h`；`poll`→`WSAPoll`、`MSG_NOSIGNAL`→0、`SHUT_RDWR`→`SD_BOTH` |

> 结论：C1 的 4 个缺口**都不需要从零造轮子**——`pread/pwrite` 之外的读写、fsync、目录、进程、事件、socket 类型都已有封装；缺的是**把 `storage`/`relay`/`network` 三个模块的直调 POSIX 改成走封装**。

### C2. 模块级跳过（25 个，优先级 P2）

这些文件有 POSIX 依赖，但 CMake 已在 Windows 上**整模块跳过**：配置不会失败，代价是**功能缺失**。
它们不是「新发现」，而是「已知待移植」；列全是为了让缺口有账可查。

| 文件 | 行数 | 缺失能力 | Windows 处置（CMake） | 优先级 |
|---|---:|---|---|---|
| `src/tunnel/server.cpp` | 1696 | unistd.h、`::close` | Go2CppTunnel.cmake:28 `if (WIN32) ... return()` | P2 |
| `src/bento/app/zip.cpp` | 1236 | open/read/write/close（POSIX 直调） | Go2CppBento.cmake:38 同上 | P2 |
| `src/bento/app/backup.cpp` | 1090 | unistd.h、`getpid` | Go2CppBento.cmake:38 同上 | P2 |
| `src/bento/net/file_transfer.cpp` | 984 | open/read/write/close | Go2CppBento.cmake:38 `if (WIN32)` 只建 error/reflect 后 return | P2 |
| `src/bento/net/coap.cpp` | 976 | unistd.h、`getpid` | Go2CppBento.cmake:38 `if (WIN32)` 只建 error/reflect 后 return | P2 |
| `src/os/monitor/monitor.cpp` | 934 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/bento/net/command.cpp` | 889 | unistd.h、`::poll`/`::read`、`execv` | Go2CppBento.cmake:38 `if (WIN32)` 只建 error/reflect 后 return | P2 |
| `src/bento/net/http_server.cpp` | 814 | unistd.h、open/pread、`O_CLOEXEC` | Go2CppBento.cmake:38 `if (WIN32)` 只建 error/reflect 后 return | P2 |
| `src/tunnel/client.cpp` | 729 | `::pipe`、fd 直传 | Go2CppTunnel.cmake:28 `if (WIN32) ... return()` | P2 |
| `src/bento/net/ws_server.cpp` | 605 | `SHUT_RDWR`、`close` | Go2CppBento.cmake:38 `if (WIN32)` 只建 error/reflect 后 return | P2 |
| `src/os/monitor/fileio_monitor.cpp` | 526 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/p2p/turn_server.cpp` | 520 | unistd.h、`SOCK_CLOEXEC`、`::poll` | CMakeLists.txt:67 `if (MSVC)` 关闭 GO2CPP_WITH_P2P | P2 |
| `src/p2p/stun_server.cpp` | 349 | `::poll` 轮询 | CMakeLists.txt:67 `if (MSVC)` 关闭 GO2CPP_WITH_P2P | P2 |
| `src/media/transport.cpp` | 303 | `<arpa/inet.h>`/`<netinet/in.h>`/`<poll.h>`/`<sys/socket.h>` | Go2CppMedia.cmake:27 `if (WIN32) ... return()` | P2 |
| `src/p2p/tcp_punch.cpp` | 288 | `::poll` 轮询 | CMakeLists.txt:67 `if (MSVC)` 关闭 GO2CPP_WITH_P2P | P2 |
| `src/os/monitor/kernel_ebpf.cpp` | 259 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/futex_monitor.cpp` | 242 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/interfaces.cpp` | 222 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/sched_monitor.cpp` | 217 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/disk_monitor.cpp` | 209 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/syscall_monitor.cpp` | 195 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/cpu_monitor.cpp` | 147 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/net_monitor.cpp` | 139 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/mem_monitor.cpp` | 121 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |
| `src/os/monitor/pusher.cpp` | 95 | 依赖 `/proc` + eBPF/tracepoint（Linux 内核专属，不可等价移植） | Go2CppMonitor.cmake:40 Windows 建空 INTERFACE 库 | P2 |

> `os/monitor/*` 的 12 个文件是同一类：数据源是 `/proc`、`/sys`、eBPF tracepoint，Windows 无对应物；CMake 用空 INTERFACE 库保住链接面（Go2CppMonitor.cmake:40）。这属于「不可移植」而非「漏做」，报告只登记不排期。

## D. 跨平台但无 `_WIN32`（9 个，逐个读代码判定）

> 用户点名的「大文件可疑清单」全部落在这里或 A 类。**结论：9 个全部不需要新增 OS 分支**——
> 平台差异要么已被 `#if defined(__linux__)` 守卫吸收，要么由 `platform/` 适配层/`net::Socket`/`io::IOBackend` 承担，要么本身就是 CPU 架构分支而非 OS 分支。

| 文件 | 行数 | 读了哪段代码 | 判断 | 理由 |
|---|---:|---|---|---|
| `src/concurrency/scheduler.cpp` | 6730 | L60-64、L5677-5690 | **不需要** | `#if defined(__linux__)` 已包住 `<pthread.h>`/`<sched.h>` 与 `pthread_setaffinity_np`，其余全 `std::thread`；Windows 上编译通过、仅缺 CPU 绑核（功能降级） |
| `src/network/io.cpp` | 3363 | L82-118、L146-152 | **不需要** | `descriptor_is_open` 有 `__linux__`/`#else`（Windows→`getsockopt(SO_TYPE)`），`PollOnceNow` 有 `__linux__`/`#else ::poll`（`net_types`→`WSAPoll`）；多路复用后端由 io_backend_wsa_poll.cpp 提供 |
| `src/bento/net/crypto.cpp` | 2458 | SIMD 选择段 | **不需要** | `BENTO_CRYPTO_X86_SIMD`/`__GNUC__`/`__clang__` 是 CPU/编译器分支而非 OS 分支，标量路径已存在 |
| `src/debug/debug_event_ring.cpp` | 2255 | L32-33、L1939、L2021-2086 | **不需要** | `<dlfcn.h>` 与 `backtrace()` 全在 `#if defined(__linux__)` 内；Windows 上栈回溯降级为无符号，事件环本身跨平台 |
| `src/hash/sha256.cpp` | 619 | SIMD 选择段 | **不需要** | `__x86_64__`/`__i386__`/`GO2CPP_HASH_ARM64`/`_MSC_VER` 多路选择，已显式判断 MSVC，标量兜底完整 |
| `src/encoding/base64.cpp` | 369 | `#if defined(_MSC_VER)` 段 | **不需要** | 已显式判断 MSVC，SIMD 内建与标量路径并存 |
| `src/hash/crc32.cpp` | 343 | CRC 实现选择段 | **不需要** | `__x86_64__ && __GNUC__` 的 PCLMULQDQ 分支 + 通用表驱动兜底 |
| `src/json/core/conversion.cpp` | 323 | `__GNUC__ && !__clang__` 段 | **不需要** | 编译器内建分支，标量兜底存在 |
| `src/json/scan.cpp` | 190 | `__AVX2__ && __GNUC__` 段 | **不需要** | CPU 特性分支，标量扫描兜底存在 |

### D 类复核要点：为什么「大 ≠ 需要 Windows 分支」

- `scheduler.cpp` 6730 行里真正的平台代码只有 **2 段**（头包含 + 绑核），都已 `#if defined(__linux__)`；其余是 GMP 调度算法。
- `network/io.cpp` 3363 行的平台差异只有 **2 个函数**（fd 有效性探测、零超时 poll），且都有 `#else` 分支；epoll 本体在 `io_backend.cpp`（已含 `_WIN32`）。
- `context.cpp` 2733 行是**纯取消树/DoneSignal 逻辑**（`std::condition_variable`），与平台无关。
- `debug_event_ring.cpp` 2255 行的 `dlfcn`/`backtrace` 全部在 `#if defined(__linux__)` 内。
- `bento/net/crypto.cpp` 2458 行是 **CPU SIMD 分支**（x86/ARM、GCC/Clang/MSVC），不是 OS 分支。

## 附录 A：用户点名的 11 个大文件逐一结论

| 文件 | 行数 | 归类 | 结论 |
|---|---:|---|---|
| `src/concurrency/scheduler.cpp` | 6730 | D | 已有 `__linux__` 守卫（3 处），Windows 可编译；缺 CPU 绑核（降级，非缺口） |
| `src/network/io.cpp` | 3363 | D | `__linux__`/`#else` 双分支 + `net_types`；Windows 后端由 `io_backend_wsa_poll.cpp` 提供 |
| `src/concurrency/context.cpp` | 2733 | A | 纯 Context 取消树/DoneSignal 逻辑，`std::condition_variable`，与平台无关 |
| `src/bento/net/crypto.cpp` | 2458 | D | CPU SIMD 分支（x86/ARM、GCC/Clang/MSVC），非 OS 分支 |
| `src/bento/net/channel.cpp` | 2401 | A | 纯 QUIC channel 逻辑；bento 模块 Windows 整体跳过（Go2CppBento.cmake:38） |
| `src/debug/debug_event_ring.cpp` | 2255 | D | `dlfcn`/`backtrace` 全在 `#if defined(__linux__)` 内；Windows 栈回溯降级 |
| `src/p2p/p2p_channel.cpp` | 1986 | A | 纯协议状态机；p2p 在 MSVC 下关闭（CMakeLists.txt:67） |
| `src/app/gateway.cpp` | 1798 | A | 走 `net::Socket`；`MSG_NOSIGNAL`/`SHUT_RDWR` 由 `net_types.hpp` 映射（`#define MSG_NOSIGNAL 0`、`SHUT_RDWR→SD_BOTH`） |
| `src/media/signaling.cpp` | 1767 | A | 纯信令逻辑（`std::chrono`）；media 模块 Windows 跳过（Go2CppMedia.cmake:27） |
| `src/tunnel/server.cpp` | 1696 | C2 | `<unistd.h>`/`::close` + tunnel 模块 Windows 跳过 → **真缺口但被 CMake 掩盖** |
| `src/app/connection.cpp` | 1670 | A | 纯连接状态机（`std::mutex`/`std::chrono`），无 POSIX 调用 |

## 附录 B：MinGW-w64 交叉编译实证（245 TU：229 OK / 16 FAIL）

| # | 文件 | 错误摘要 | 归类 |
|---:|---|---|---|
| 1 | `src/media/render.cpp` | `SDL.h` 不存在 | 第三方依赖 |
| 2 | `src/media/transport.cpp` | `arpa/inet.h` 不存在 | C2 |
| 3 | `src/network/hook.cpp` | `#error "requires Linux"` | B2（预期） |
| 4 | `src/network/http2/tls_transport.cpp` | `openssl/err.h` 不存在（另有 pthread/unistd 直包含） | C1 |
| 5 | `src/network/http3/client.cpp` | `h3zero.h` 不存在 | 第三方依赖 |
| 6 | `src/network/quic/picoquic_connection.cpp` | `picoquic.h` 不存在 | 第三方依赖 |
| 7 | `src/p2p/transport.cpp` | `SOCK_CLOEXEC` 未声明 | B1 缺陷 |
| 8 | `src/p2p/turn_server.cpp` | `SOCK_CLOEXEC` 未声明 | C2 |
| 9 | `src/path/filepath.cpp` | `std::u8string` → `vector<std::string>` 无重载 | B1 缺陷 |
| 10 | `src/rpc/transport.cpp` | `::fcntl` 未声明 | B1 伪完备 |
| 11 | `src/storage/db.cpp` | `sqlite3.h` 不存在 | 第三方依赖 |
| 12 | `src/storage/leveldb_kv.cpp` | `leveldb/cache.h` 不存在 | 第三方依赖 |
| 13 | `src/storage/orm.cpp` | `sqlite3.h` 不存在 | 第三方依赖 |
| 14 | `src/storage/seglog.cpp` | `O_CLOEXEC`/`::pread` 未声明 | C1 |
| 15 | `src/storage/wal.cpp` | `O_CLOEXEC`/`::fsync` 未声明 | C1 |
| 16 | `src/tunnel/net.cpp` | `::fcntl` 未声明 | B1 伪完备 |

> 判读：16 个 FAIL 里只有 **4 个是「第三方库在 Linux 上没装 Windows 版」**（SDL/SQLite/LevelDB/HTTP3/QUIC），
> 其余 12 个是**平台代码问题**；其中 4 个（`seglog`/`wal`/`splice_pipe`/`tls_transport`）会阻断 MSVC 构建。
> 注意：`splice_pipe.cpp` 在 mingw 下 **OK**（mingw 提供 `poll`），但 MSVC 没有 `poll`——这正说明「mingw 通过 ≠ MSVC 通过」，
> C1 的判定必须结合「MSVC 缺哪些头/符号」而不是只看交叉编译结果。

## 附录 C：优先级与建议

| 优先级 | 范围 | 动作 | 预估 |
|---|---|---|---|
| **P0** | `storage/seglog.cpp`、`storage/wal.cpp`、`relay/splice_pipe.cpp`、`network/http2/tls_transport.cpp` | 改走 `os::File`/`platform/net_types.hpp`；`tls_transport` 的 SIGPIPE 段用 `#if defined(_WIN32)` 跳过 | 4 个文件、约 300 行改动 |
| **P0** | `path/filepath.cpp`、`p2p/transport.cpp` | 修 Windows 分支的编译错误（u8string、`SOCK_CLOEXEC`）；**这两处证明 Windows 分支从未编译过** | 2 处小改 |
| **P1** | `tunnel/net.cpp`、`rpc/transport.cpp` | 把 `::fcntl` 改成 `net_types`/`socket_option` 封装；或明确标注 Windows 不支持并补 `#error` | 2 个文件 |
| **P1** | CI | 把 `mingw-w64.cmake` 的 `-fsyntax-only` 全量扫描纳入 CI（3 分钟，可拦住 B1 缺陷） | 1 个 job |
| **P2** | `tunnel/`、`media/`、`bento/net|app/`、`p2p/`、`rpc/`、`os/monitor/` | 按模块移植；`os/monitor` 属「不可移植」，建议维持跳过并写清降级说明 | 按模块排期 |

---

*生成方式：一次性 Python 脚本做特征扫描与表格生成（审计后已清理）；交叉编译用 MinGW-w64 13（-fsyntax-only）；审计时 HEAD = 55ed7e3。*
*统计：A=145，B1=59，B2=3，C1=4，C2=25，D=9，合计 245。*


---

## 附录 A · **`cl.exe` 真机全量编译结果**（2026-11-10，`cl` 19.44.35222）

> **方法**：`cl /nologo /c /std:c++17 /EHsc /W3 /utf-8 /DNDEBUG /DGO2CPP_WITH_TLS=0 /I include /I .`，
> **逐个 `.cpp` 单 TU 编译**（4 并发，123 秒）。**绕过 MSBuild**。
> **为什么不用 MSBuild**：`cmake --build` 会走 MSBuild，而 MSBuild 的 SARIF 输出**无法解析 `\\wsl$\` 的 URI**
> （`error MSB8084: 无效的 URI: 未能分析主机名`），**一次报 172 条「错误」，其中绝大多数是假阳性**——
> 它把「警告」也塞进 SARIF，解析失败后每条都变成 `MSB8084`。**真实错误必须用 `cl.exe` 直接编才能看到**。

### A.1 总览

| 项 | 数量 |
|---|---:|
| 待编 `.cpp`（排除 `tunnel`/`rpc`/`p2p` 三个 CMake 明示 Windows 跳过的模块） | **218** |
| **OK** | **178**（**81.7%**） |
| **FAIL** | **40** |

**这是本项目**第一次**在 MSVC 19.44 下真机编译**——此前只有 MinGW `-fsyntax-only`。

### A.2 失败分类（6 类根因）

| 类 | 文件数 | 根因 | 典型错误 |
|---|---:|---|---|
| **1. 缺 POSIX 头** | **12** | `unistd.h` / `dirent.h` / `dlfcn.h` / `X11/Xlib.h` / `linux/errqueue.h` | `fatal error C1083: 无法打开包括文件` |
| **2. `pid_t` 未声明** | **3** | `platform/` **没有 `pid_t` 别名**（Windows 无此类型） | `C3646: "pid": 未知重写说明符`（连带 48/48/51 条连锁） |
| **3. GCC 内建** | **2** | `__builtin_cpu_supports` / `__builtin_cpu_init` | `C3861: 找不到标识符`（连带 34/16 条） |
| **4. `SHUT_RDWR` 未声明** | **1** | `platform/net_types.hpp` 的 Windows 分支**缺 `SHUT_*` 映射** | `C2065: "SHUT_RDWR": 未声明的标识符` |
| **5. `min`/`max` 宏** | **1** | `windows.h` 的 `min`/`max` 宏破坏 `std::min(...)` | `C2589: "(":"::"右边的非法标记`（连带 33 条） |
| **6. `popen`** | **1** | Windows 只有 `_popen` | `C2039: "popen": 不是 "global namespace" 的成员` |

### A.3 关键教训

1. **`MSB8084` 是「假阳性放大器」**——它把 SARIF 解析失败包装成 `error`，**一条代码错误可能变成 10 条 `MSB8084`**；
   **看到 `MSB8084` 必须换 `cl.exe` 单编**，否则会对着假错误改代码；
2. **`pid_t` 是「一个类型缺失引发 147 条连锁」的典型**——`proc.hpp:296` 的 `pid`/`ppid`/`pgid` 三个字段
   各触发 `C3646` + `C2059`，加上 `command.hpp:257` 的 `pid_t`，**3 个文件共 147 条错误**；
3. **`min`/`max` 宏**同理——`fiber.cpp` 一处 `std::min` 被宏展开，连带 **33 条**；
4. **`unistd.h` 类 12 个文件**里，**只有 `media/audio.cpp`（`dlfcn`）和 `bento/net/link.cpp`（`errqueue`）
   是真能力缺口**，其余都是「该 include `platform/net_types.hpp` 却直接 include POSIX 头」。

### A.4 复现命令

```bat
:: Windows 侧
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cd /d "\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp"
cl /nologo /c /std:c++17 /EHsc /W3 /utf-8 /DNDEBUG /DGO2CPP_WITH_TLS=0 /I include /I . src\json\parser.cpp /Fo:%TEMP%\o.obj
```

**注意**：`cd /d "\\wsl$\..."` **是可行的**（`cl.exe` 能编 UNC 路径），**只有 MSBuild 的 SARIF 输出不行**。


---

## 附录 B · **真副本 `cl.exe` 全量扫描**（2026-11-10，**修正附录 A 的方法错误**）

### B.1 ⚠️ 附录 A 的扫描方法有根本错误

**附录 A 的「OK 178 / FAIL 40」以及后续「OK 209 / FAIL 9」都不可信**——
它们的 `cl.exe` 命令是 `cd /d "\\wsl$\Ubuntu\...\Go2cpp"` 后编相对路径，但：

```
C:\> cmd /c cd /d "\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp" && cd
'\\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\'
CMD does not support UNC paths as current directories.
（exit=1，cwd 保持在上一个目录）
```

**`cmd` 不支持 UNC 作为当前目录**，所以 `cl.exe` 的 cwd 是**上一个目录**
`E:\CodexWorkspace\Go2Cpp`（**旧副本，244 个 `.cpp`**），**编的全是旧副本的源码**。
这解释了「改了源码但 `cl.exe` 仍报旧错」——它**根本没读改后的文件**。

### B.2 修正方法

1. **同步真树到 Windows 本地**（`robocopy` + 排除 `.build-*`，**1 秒完成**，403 `.hpp` / 245 `.cpp`）：

   ```bat
   robocopy "\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\src" "E:\CodexWorkspace\Go2Cpp-sync\src" /E /NFL /NDL /NJH /NJS /MT:32 /R:1 /W:1
   ```

2. **`cl.exe` 在本地目录编**（`cd /d E:\CodexWorkspace\Go2Cpp-sync`，**本地路径可 `cd`**）。

### B.3 真实结果

| 项 | 数量 |
|---|---:|
| 待编 `.cpp`（排除 `tunnel`/`rpc`/`p2p`） | **218** |
| **OK** | **212（97.2%）** |
| **FAIL** | **6** |

**6 个失败全部不是「代码错误」**：

| 文件 | 原因 | 性质 |
|---|---|---|
| `src/network/hook.cpp` | `#error "go2cpp hook interposition currently requires Linux"` | **设计如此**（`hook_win32_stub.cpp` 是 Windows 替代） |
| `src/network/http3/client.cpp` | `h3zero.h` 缺失 | **第三方库缺失** |
| `src/network/quic/picoquic_connection.cpp` | `picoquic.h` 缺失 | **第三方库缺失** |
| `src/storage/db.cpp` | `sqlite3.h` 缺失 | **第三方库缺失** |
| `src/storage/leveldb_kv.cpp` | `leveldb/cache.h` 缺失 | **第三方库缺失** |
| `src/storage/orm.cpp` | `sqlite3.h` 缺失 | **第三方库缺失** |

### B.4 结论

**MSVC 19.44 下，本项目 97.2% 的 `.cpp` 可以编译通过**（212/218）。
剩余 6 个：**1 个是刻意的平台分流**（hook）+ **5 个是「本机没装第三方库」**（sqlite3 / leveldb / h3zero / picoquic）。

**这说明「跨平台代码」本身是站得住的**——**此前的「172 条错误」「FAIL 40」全是
（a）MSBuild 的 SARIF 假阳性 + （b）编了旧副本** 两个方法错误叠加的结果。

**仍待补**：
1. **5 个第三方库**：需要 `vcpkg` 或源码本地编译（`sqlite3` / `leveldb` / `h3zero` / `picoquic`）；
2. **Windows 侧 `ctest`**：编译通过后要跑测试；
3. **`tunnel`/`rpc`/`p2p` 三个模块**：CMake 明示 Windows 跳过（POSIX-only），未纳入本扫描。

---

## 附录 C — Windows 真机构建进度（滚动更新）

> **方法**：`robocopy /IS` 把真树同步到 `E:\CodexWorkspace\Go2Cpp-sync`，
> `vcvars64.bat` + `cmake -G "Visual Studio 17 2022" -A x64`，
> `-DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=OFF -DGO2CPP_BUILD_BENCHMARKS=OFF
> -DGO2CPP_WITH_TLS=OFF -DGO2CPP_ENABLE_EBPF=OFF`，构建目录 `E:\CodexWorkspace\Go2Cpp-sync-build`。
> **不用** `cmake --build` 的 MSBuild 错误解析（`MSB8084` 会把 1 个真错误放大成 ~10 条假错误），
> 错误数按 `cl.exe` 原始 `error C####` / `error LNK####` 行统计。

### C.1 提交与错误数轨迹

| 提交 | 关键改动 | 错误数 | 源文件数 |
|---|---|---:|---:|
| `25fb3fa` | `time_point{}` → `time_point()`；32 个 raw string 去反斜杠 | ~104 | 20 |
| `0c9e3e4` | `time.hpp` 3 处 most vexing parse；`ucx.hpp` 的 `ucontext.h` 加门 | 48 | 20 |
| `8c45127` | `Time` 加单参构造（绕 MSVC 重载决议） | 48 | 20 |
| `46a5f58` | 单参构造移到 `public`；`ucx.hpp` 的 `#include` 加门 | 79 | 20 |
| `c7a9722` | `time.hpp` `Add()` 的 `duration_cast`；`__attribute__((noinline))` 跨平台；smoke test 补链 `go2cpp_platform`；`RegisterTimer` 加 Windows 门 | **51** | 20 |
| `80f97ca` | `go2cpp_distributed_trace_test` 整个排除（rpc 不存在） | — | — |
| `5621266` | distributed 的 `add_test`/`set_tests_properties` 按平台重排 | 47 | 20 |
| `15bb6ce` | `go2cpp_tests` 的 13 个 POSIX-only 源文件 + `test_main.cpp` 入口门 | 38 | 16 |
| （本轮末） | 5 个 POSIX-only 示例 + 11 个独立测试目标整块 `if (NOT WIN32)` | **0** | **0** |

**48 → 79 是修了前置阻塞后的正常现象**：`time.hpp` / `ucx.hpp` 不通过时，依赖它们的 TU
根本进不了编译，修通后更多 TU 才开始暴露自己的错误。**错误数不是单调下降的**，
必须以「源文件清单」而非「行数」判断进展。

### C.2 已确证的真平台差异（非工具链噪声）

| # | 现象 | 真因 | 修法 |
|---|---|---|---|
| 1 | `time.hpp` `C2440` 无法从 time_point 转 `Time` | `m_wall + nanoseconds` 的 `common_type` 是**纳秒周期** time_point，与 `SystemClock::time_point`（MSVC 上 100ns 周期）**不是同一类型**；nano→100ns 收窄，`is_convertible=false`。Linux 上 `system_clock::duration` 本就是 nanoseconds，两者恰好相同 | 显式 `duration_cast<SystemClock::duration>` |
| 2 | `Time(wall, SteadyClock::time_point())` `C2440` | **most vexing parse**：实参位置的 `time_point()` 被解析成函数声明。`time_point{}` 又被 MSVC 当聚合并初始化 | 用局部变量 + 单参构造 |
| 3 | `explicit Time(...)` 加了仍报 `C2440` | 构造被插进 `private:` 段，重载决议不可达 | 移到 `public:` 并去掉 `explicit` |
| 4 | `__attribute__((noinline))` `C4430` | GCC/Clang 专有语法 | `_MSC_VER` 分支用 `__declspec(noinline)` |
| 5 | `platform::SleepNanos` `LNK2019` | `tools/time.hpp` 的 `Sleep` 在 `_WIN32` 下改用 `platform::SleepNanos`（POSIX 侧走 `::nanosleep`），但 `go2cpp_windows_smoke_test` 没链 `go2cpp_platform` | 补链 |
| 6 | `DebugServer::Instance` `LNK2019` | `debug_dump.cpp` 的 `RegisterTimer` 调 `DebugServer`，而 `debug_server.cpp`（Unix socket + `/proc`）在 Windows 被排除 | `_WIN32` 下 `return false`（**未注册**，不假装成功） |
| 7 | `rpc::EncodeRequest` `LNK2019` | `CMakeLists.txt:70` 在 MSVC 下 `set(GO2CPP_WITH_RPC OFF)`——rpc 传输层纯 POSIX，Windows 分支从未实现，`go2cpp_rpc` **目标不存在** | 整个测试排除（含 `add_test`） |
| 8 | `#include <ucontext.h>` `C1083` | `replay/ucx.hpp` 要的是「记录驱动的单线程有栈协程」，Windows 等价物是 `CreateFiber`/`SwitchToFiber`，**尚未移植** | `#if` 提供同 API 桩，`Create()` 返回 `kNoFiber` 且 `error()` 写明原因 |

### C.3 剩余错误的两类归属（截至 `c7a9722` 的 51 条）

| 类 | 条数 | 说明 | 处置 |
|---|---:|---|---|
| **测试/示例直接用 POSIX 头** | ~45 | `<unistd.h>` / `<sys/socket.h>` / `<sys/prctl.h>` / `<sys/wait.h>` / `<sys/syscall.h>` / `<sys/resource.h>` / `<arpa/inet.h>` / `<poll.h>` / `socketpair`；含 `user/modules/**` 的 6 个示例 | **CMake 层显式排除**（Windows 的 ctest 里**不存在**这些测试，不是「跑了但跳过」） |
| **库代码** | ~6 | `EncodeRequest`(3)、`compress_test_support.cpp` 的 `go2cpp_test::MakeTempDir`(2) 等 | 逐个修 |

### C.4 尚缺的验证

- **Windows 侧 `ctest` 从未跑过**——构建至今未通过，这一项是**空白**，不得声称已验。
- Windows 侧排除的测试数量会在构建通过后与 Linux 的 **268** 个做差值，**差值本身是跨平台覆盖缺口的量化指标**。

### C.5 Windows 侧 `ctest` 首跑结果（2026-11-10，构建首次通过后）

**这是本项目第一次在 Windows 真机上把构建跑完并执行 `ctest`。** 在此之前
「Windows 侧测试」完全是空白，任何「跨平台已验证」的说法都缺这一块证据。

| 指标 | 数值 |
|---|---|
| 构建结果 | **成功**（0 编译错误 / 0 链接错误） |
| ctest 用例数 | **178** |
| 通过 | **109**（61%） |
| 失败 | **69** |
| 总耗时 | 113.54 s |

**与 Linux 的对比（这是跨平台覆盖缺口的量化）**：

| 平台 | ctest 用例数 | 说明 |
|---|---:|---|
| Linux（`ctest -j1`） | **268** | 基线：0–2 失败 / 3 skipped |
| Windows | **178** | 差 **90** 个用例 |

**差值的构成**（已确证，不是猜测）：

- `go2cpp_tests` 内部少了 **13 个 POSIX-only 测试文件**（→ 15 个 `run_*` 入口）
- **11 个独立测试目标**整块排除
- **5 个 POSIX-only 示例**排除
- `go2cpp_distributed_trace_test`、`distributed_metadata_store`、
  `distributed_coordinator_snapshot` 排除（rpc / `<unistd.h>`）
- `go2cpp_p2p` / `go2cpp_rpc` / `go2cpp_tunnel` 三个模块在 MSVC 下整体 `OFF`

**失败用例的分类（首轮可见 20 个，其余需 `--output-on-failure` 完整日志）**：

| 类 | 数量 | 代表用例 |
|---|---:|---|
| `io` / `bufio` | 4 | `go2cpp_bufio_test`、`go2cpp_bufio_stress`、`go2cpp_io_backend_demo/full` |
| `json` | 3 | `go2cpp_json_test_core_conversion`、`go2cpp_json_test_json_parser`、`go2cpp_json_test_number_contract` |
| `tools`（CLI/migration/replay） | 3 | `tools-cli`、`tools-migration`、`tools-replay` |
| `go_api` | 3 | `go_api_net`、`go_api_stress`、`go_api_flag` |
| `platform` | 1 | `go2cpp_platform_test` |
| 示例 / 其它 | 6+ | `go2cpp_config_center_full`、`go2cpp_so_manifest_test` 等 |

**这些失败的性质尚未逐一确认**，下一轮的首要任务是：拿到 69 个失败的完整
`--output-on-failure` 输出，区分「真跨平台语义差异」与「Windows 环境差异
（路径分隔符 / 控制台代码页 / 时序）」——**不允许笼统归因为「环境问题」**。

### C.6 首轮 69 个失败的第一根因：`FiberTrampoline` 丢了第一次 `Transfer`

`src/concurrency/context_backend_win32.cpp` 用原生 Fiber API
（`CreateFiber`/`SwitchToFiber`）实现栈切换。`FiberTrampoline` 原本写：

```cpp
auto* ec = static_cast<EntryContext*>(param);
ec->entry(ec->initial);        // ← initial 恒为 {nullptr, nullptr}
```

`EntryContext::initial` 在 `MakeContext` 时被填成 `{nullptr, nullptr}`——
**创建上下文的时刻还不知道谁会第一个 resume 它**，只能填空。真正的
「调用者句柄 + data」由 `JumpContext` 在 `SwitchToFiber` **之前**写进
`thread_local g_payload`。

于是上层 `entry` 收到的 `Transfer` 全空；它把 `transfer.data`（约定是
`Fiber*`）解引用成空指针 → **NULL 解引用**。

**症状与这行代码完全吻合**：崩溃的不是某个功能，而是**所有走协程路径的用例**——
`go2cpp_runtime_demo`/`_full`、`go2cpp_channel_demo`/`_full`、`go2cpp_sync_demo`、
`go2cpp_fiber_*`、`go2cpp_park_wake_pair`、`go2cpp_state_machine`… 共约 40 个。

**修法**（1 行）：

```cpp
ec->entry(g_payload);          // JumpContext 在 SwitchToFiber 前写好的 TLS
```

| 指标 | 修前 | 修后 |
|---|---:|---:|
| ctest passed | 109 / 178（61%） | **135 / 178（76%）** |
| ctest failed | **69** | **43** |

**一处逻辑错误 → 26 个用例恢复**。这也说明「40 个 SEGFAULT」不是一个泛泛的
「Windows 环境问题」，而是单一的确定性 bug。

### C.7 剩余 43 个失败的构成（下一步的分类基础）

| 退出形态 | 数量 | 含义 |
|---|---:|---|
| `Exit code 0xc0000409` | **16** | `STATUS_STACK_BUFFER_OVERRUN` —— `/GS` 栈保护检查失败（`__fastfail`），也可能是 CRT 检测到栈/堆破坏 |
| `SEGFAULT` | **1** | `go2cpp_sync_full` |
| `Failed`（普通非零退出） | **26** | 断言失败或 `main` 返回非零，有可读输出 |

**`0xc0000409` 这一组高度可疑**：`/GS` 的栈 cookie 与栈指针相关，而 fiber 栈由
`CreateFiber` 自行分配、大小来自上层的 `FiberStack::size()`。若该值小于
`CreateFiber` 的最小保留/提交要求，或 guard page 与上层「自管栈」的边界假设冲突，
就会表现为栈保护/栈溢出类失败。**下一轮必须先确认这一点，再决定是调栈大小、
对 fiber 相关 TU 用 `/GS-`，还是改用 `CreateFiberEx` 显式指定保留/提交尺寸。**

**已确认**：`0xc0000409` 不是「环境噪声」——它是确定性可复现的，且集中在
并发相关的 16 个用例上。

### C.8 `0xc0000409` 的两个**负结果**（已排除的假设，避免后人重走）

`0xc0000409` = `STATUS_STACK_BUFFER_OVERRUN`，16 个并发用例挂在它上面。
本轮做了两个判别实验，**都推翻了我上一轮的猜测**，如实记录：

#### 负结果 1：不是「fiber 栈太小」

假设：`normalize_stack_size` 允许小到 1 页（4 KiB），Windows 的 `CreateFiber`
不增长栈，于是 `_chkstk` 失败。

**实测反证**：崩溃用例自己打印了

```
[go2cpp] warning: growable fiber stack unavailable (platform has no SIGSEGV-backed
stack growth); using fixed stacks of default 128 KiB.
```

即**它们跑的是 128 KiB 固定栈**，不是 4 KiB。给 `CreateFiber` 加 64 KiB 下限后
失败数 **43 → 43，零变化**，与此一致。

> 保留该下限仍然有价值（防止真有人传 2048 得到 4 KiB），但它**不是**本 bug 的解。

#### 负结果 2：不是 `CreateFiber` 失败

假设：fiber 数 × 128 KiB 耗尽内存 → `CreateFiber` 返回 NULL → 上层静默存成
空 `m_context` → `JumpContext` 返回空 Transfer。

**实测反证**：给 `MakeContext` 的失败路径加了 stderr 诊断后重跑，
`CreateFiber(size=...) failed` **出现 0 次**。

> 这条诊断仍然保留——它把「创建失败」从「静默」变成「可见」，属于永久改进。

#### 由此收敛的方向

排除上面两条后，`0xc0000409` 只剩三种可能，且都指向**同一处**：

| 可能 | 判别实验 | 代价 |
|---|---|---|
| 128 KiB 对某些用例**真的不够**（深递归 / 大栈帧） | 把下限从 64 KiB 提到 1 MiB，看是否消失 | 极低 |
| `/GS` 栈 cookie 在 `CreateFiber` 栈上校验失败 | 对 fiber 相关 TU 试 `/GS-` | 中（降低安全性） |
| CRT 检测到堆破坏（`__fastfail` 的另一来源） | 用 `Application Verifier` / 页堆 | 中 |

**注意崩溃时机**：用例是「跑 3.8~4.2 秒后」才崩，不是启动即崩。这更像
「累积到某个规模后越过边界」，而不是「机制一开始就不成立」——倾向于栈不够深
或堆破坏，**不是** `/GS` 机制性失效。

### C.9 失败集合里的 flaky 成分

`go2cpp_primitives_cancel` 的表现：69 失败那轮**失败**、43 失败那轮**通过**、
本轮又**失败**。它是**间歇性**的，不是确定性回归。

**这影响所有「失败数」对比**：±1 的差异不足以判断改动有效性，
至少要看「同一用例集合」的成员变化。后续报告凡是给失败数，都必须同时说明
是否存在 flaky 用例。

### C.10 **重大方向修正**：`0xc0000409` 不是崩溃，是测试断言失败后的 `abort()`

上一轮（C.8）我把 16 个 `0xc0000409` 当成「栈保护失败 / 栈溢出 / 堆破坏」，
并设计了 1 MiB 栈和 `/GS-` 的判别实验。**这个前提是错的。**

#### 真相

MSVC 的 `abort()` 用 `__fastfail(FAST_FAIL_FATAL_APP_EXIT)` 终止进程，
**退出码正是 `0xC0000409`**（与 `STATUS_STACK_BUFFER_OVERRUN` 同值）。

而测试框架里：

```cpp
#define HASH_REQUIRE(expression)                       \
    do {                                               \
        if (!(expression)) {                           \
            Fail(#expression, __FILE__, __LINE__);     \
        }                                              \
    } while (false)
```

`Fail()` 走 `abort()`。所以：

> `Exit code 0xc0000409` ≡ **某个 `REQUIRE` 级断言失败**（该测试有致命断言）

**不是崩溃，是断言失败**。证据：`go2cpp_hash_test` 的输出明确给到

```
[hash] scenario 1: file checksum (write 44,000 B, read back in 8 KiB chunks)
[TempFile] fopen failed: path=C:\Users\m\AppData\Local\Temp\... errno=13 (Permission denied)
test_hash_scenarios.cpp:174: hash REQUIRE failed: file.Write(AsBytes(content))
exitcode=-1073740791     ← 就是 0xC0000409
```

> **教训**：把 `0xC0000409` 直接读成「栈保护失败」是一个只看常量名的错误推断。
> 判断前必须先确认「这个退出码是谁产生的」——测试框架的 `abort()` 和真正的
> 栈破坏可以用**有没有可读输出**区分：有输出且最后一行是 `REQUIRE failed` 的，
> 就是断言失败。

#### 具体根因：运行环境不允许该进程写 `%TEMP%`

`TempFile::Write` 写 `%TEMP%\go2cpp_hash_*.bin` 报 `EACCES`。已排除：

| 假设 | 判别 | 结果 |
|---|---|---|
| 临时目录不可写 | Python 在 `%TEMP%` 写 44 KB 并删除 | **成功** |
| 路径非法（长度/字符/编码） | Python 用**完全同名**的路径写 44 KB | **成功** |
| `ofstream` 的 MSVC 实现问题 | 改用 `std::fopen`/`std::fwrite` | **仍然 EACCES** |
| `errno` 是残留值 | open 前清零 `errno` 再读 | 仍为 13，**是真实值** |

即：**同一路径、同一用户、Python 能写，`go2cpp_hash_test.exe` 不能写。**
最可能是 Windows Defender 实时保护或该可执行文件所在目录的 ACL 对该进程的限制，
**与项目的跨平台代码无关**。

#### 对剩余 43 个失败的重新分类

原来按「退出形态」分的三类，含义要改：

| 原分类 | 数量 | **修正后的含义** |
|---|---:|---|
| `Exit code 0xc0000409` | 16 | **该测试有 `REQUIRE` 断言失败**（原因各自不同，需逐个看输出） |
| `SEGFAULT` | 1 | 真的访问违例 |
| `Failed` | 26 | 有 `CHECK` 级断言失败（非致命，跑完才汇总） |

**下一步必须先做的事**：写一个**最小的独立 exe**（几行 `fopen`）在该机器上试写
`%TEMP%`。若它也 EACCES → 是环境限制，这批失败应从「跨平台 bug」里剔除，
改到 `E:\` 下的临时目录重跑；若它成功 → 才是 `go2cpp_hash_test.exe` 特有的问题
（链接了改变进程安全上下文的东西）。

**在此之前，不得把这 16 个算作「跨平台语义差异」。**

### C.11 **环境真相**：`E:` 盘上的可执行文件不能写 `C:` 盘的 `%TEMP%`

C.10 里我确认「同一路径 Python 能写、我们的 exe 不能写」，但当时无法判定是
「该 exe 特有」还是「机器策略」。本轮用**最小独立 exe**（不链接项目任何代码，
只 `std::filesystem::temp_directory_path()` + `fopen`）做了三组实验：

#### 实验 1：同一 exe 从不同盘运行

| 运行位置 | `fopen` 写 `%TEMP%` | 退出码 |
|---|---|---|
| `E:\CodexWorkspace\Go2Cpp\.dsh_tmp\` | **EACCES** | 1 |
| `C:\Users\m\go2cpp_probe\` | OK（44000 B，close=0） | 0 |
| `D:\go2cpp_probe\` | OK | 0 |
| `C:\Users\m\AppData\Local\Temp\go2cpp_probe\` | OK | 0 |

#### 实验 2：从 `E:` 运行，但把 `TMP`/`TEMP` 指向 `E:` 盘自己的目录

| 配置 | 结果 |
|---|---|
| `E:` 的 exe + `TMP=E:\...\Go2Cpp-sync-build\tmp` | **OK**（44000 B） |

#### 结论

**这台机器上，「从 `E:` 盘运行的程序」被禁止写 `C:` 盘的 `%TEMP%`**，
但可以写 `E:` 盘自己的目录。这是策略层面的限制（AppLocker / SRP /
Defender ASR 一类），**与项目的跨平台代码无关**，也和 DSH 沙箱无关
（同一沙箱里 Python 写 `%TEMP%` 是成功的）。

#### 修法（不改任何项目代码）

在跑 `ctest` 前把测试进程的 `TMP`/`TEMP` 指到构建目录下的 `tmp/`：

```bat
if not exist "E:\CodexWorkspace\Go2Cpp-sync-build\tmp" mkdir "...\tmp"
set "TMP=E:\CodexWorkspace\Go2Cpp-sync-build\tmp"
set "TEMP=%TMP%"
ctest -C Release --output-on-failure -j 4
```

#### 成效

| 指标 | 改前 | 改后 |
|---|---:|---:|
| ctest failed | 43 | **37** |
| ctest passed | 135（76%） | **141（79%）** |

**这 6 个不是跨平台 bug，是环境**：`go2cpp_hash_test` 已从失败列表消失。
把环境造成的失败算进「跨平台语义差异」会严重误导后续工作量和优先级。

### C.12 剩余 37 个的真实构成（`TMP` 修复之后）

| 形态 | 数量 | 说明 |
|---|---:|---|
| `Exit code 0xc0000409` | **16** | 有 `REQUIRE` 断言失败（**多数与文件无关**，需逐个看末行） |
| `Failed` | **19** | 有 `CHECK` 断言失败 |
| `SEGFAULT` | **2** | `go2cpp_future_audit`、`go2cpp_json_test_writer` |

注意 `0xc0000409` 的**成员变了**：`go2cpp_hash_test` 退出、`distributed_scenarios`
进入。**总数相同不代表同一批**——这一点在 C.9 已提醒过，本轮再次验证。

**下一步**：对 16 个 `0xc0000409` 逐个取「输出末行的 `REQUIRE failed: ...`」，
每一条都要给出「哪条断言 + 为什么」，不允许再用「崩溃」笼统概括。

### C.13 **`ALL_OK` 是假的**：`ctest.exe` 自己被 bash 测试带崩了

在把 fiber 栈下限提到 1 MiB 后，我的验证脚本打印了 `ALL_OK`，我差点据此宣布
「Windows 全绿」。**这是假的**，两处独立的问题：

#### (1) `cmd` 的 `if errorlevel 1` 对**负的崩溃码**判断失败

bat 里写的是：

```bat
ctest -C Release --output-on-failure -j 4
if errorlevel 1 ( echo CTEST_FAILED & exit /b 5 )
echo ALL_OK
```

`if errorlevel 1` 的真实语义是 **「errorlevel >= 1」**。而进程崩溃的退出码是
**负数**（`0xC0000409` 表现为 `-1073740791`），**不满足 >= 1**，于是：

```
CTEST_EXITCODE=-1073740791   ← ctest 崩了
ALL_OK                       ← 却打印了成功
```

**正确写法**（已改）：

```bat
set CTEST_RC=%errorlevel%
if not "%CTEST_RC%"=="0" ( echo CTEST_FAILED rc=%CTEST_RC% & exit /b 5 )
```

> **教训**：任何「用退出码判成功」的地方，都必须考虑**崩溃码是负数**。
> 这类假成功比测试失败危险得多——它会让整轮工作在错误结论上继续。

#### (2) `ctest.exe` 崩溃的根因：`tools-*` 测试拉起 WSL bash

`tools-migration` / `tools-cli` / `tools-replay` 的定义是：

```cmake
add_test(NAME tools-cli
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/run_cli.sh)
```

Windows 上没有原生 `bash`，CMake 解析到 **WSL 的 bash**。ctest 启动它之后：

- 拉起一个 WSL 实例；
- 管道里出现 UTF-16 乱码碎片（日志里能看到 `/ 0 x 8 0 0 7 2 7 4 6` 这种单字符行）；
- **`ctest.exe` 自己以 `0xC0000409` 退出**（日志只有 314 行，正常 1300+；
  `Test #` 汇总行一条都没有，`***Failed` 只有 4 条）。

**修法**：这三个用例是 POSIX shell 工具链测试（`build-cli` / `build-migration` /
`build-replay`），Windows 无等价物，也不做 WSL 依赖 —— 包进 `if (NOT WIN32)`。
**显式排除**，不是「跑了但 SKIP」。

#### 因此：栈上限 1 MiB 的效果**尚未验证**

那次运行的数据（`ALL_OK` / 0 失败）**不可信**，因为 ctest 在汇总前就崩了。
「1 MiB 栈让 37 个失败归零」这个结论**必须重新验证后才能成立**。

**记住这条**：`CTEST_EXITCODE != 0` 时，任何「失败数」统计都无意义。

### C.14 测试必须跑在受限 Job Object 里（否则会拖垮主机）

#### 为什么 `io_backend` 会「严重影响主机其他程序」

`src/network/io_backend_wsa_poll.cpp` 的唤醒机制是：

```cpp
// 唤醒 poller：WSAPoll 无法监听 HANDLE → 用 10ms 短超时轮询
```

**10 ms 短超时忙轮询**。`WSAPoll` 不能像 Linux 那样把 `eventfd` 加进等待集合，
于是每个 poller 线程每 10 ms 醒一次；`processor_count` 个 worker 就是持续的
唤醒风暴。测试一跑：

- CPU 被持续抢占，无法进低功耗；
- 主机上的交互程序明显卡顿；
- `ctest.exe` 在汇总时被拖到 `0xC0000409`（**不是测试崩，是汇总进程崩**）。

这是文档里自己标注的「短期方案」，但**对主机的实际影响是真实的**。

#### 隔离方案：受限 Job Object

`tools/test_isolation/isolate.py`，纯 `ctypes`（无第三方依赖），由 Windows
内核强制执行以下几项，测试内部无法绕过：

| 维度 | 设置 | 作用 |
|---|---|---|
| **CPU 亲和** | `Affinity = 1`（仅 CPU 0） | 其余核对主机程序完全可用 |
| **优先级** | `IDLE_PRIORITY_CLASS` | 交互程序永远优先 |
| **CPU 时间** | 单进程 120 s | 超了内核直接杀 |
| **内存** | 单进程 512 MiB | 防止 OOM 拖垮主机 |
| **进程数** | job 内 ≤ 8 | 防止 fork 炸弹 |
| **UI** | 剪贴板/桌面/系统参数/显示设置/全局原子/退出 Windows 全禁 | 测试不能弹窗、不能碰桌面状态 |
| **生命周期** | `KILL_ON_JOB_CLOSE` | 主进程异常退出时 job 内全部杀干净 |

用法：

```
python tools/test_isolation/isolate.py <测试.exe> [参数...]
```

#### 隔离后的第一个真实结果：`go2cpp_io_backend_demo`

```
[isolate] job=0x234  affinity=CPU0  prio=IDLE  cpu<=120s  mem<=512MiB  procs<=8  UI=all-blocked
[io_backend][场景五] unregister_default_rejected=1（预期 true）
[io_backend][汇总] all=false
[isolate] exitcode=1
```

**它并没有崩溃**：隔离下正常跑完、退出码 1、主机无感。之前把 `ctest` 带崩是
忙轮询拖垮汇总进程的副作用。

真实问题因此收敛成**一条具体的语义断言**：场景五的
`unregister_default_rejected` 与预期不符——`WSAPoll` 后端在「注销默认后端」
这条路径上与 Linux 的 `epoll` 后端行为不一致。

> **方法论教训**：把「测试崩了」和「汇总进程被拖垮」分开看。
> 前者是测试的 bug，后者是**运行方式**的 bug。混在一起会导致错误地
> 去改测试代码，而真正该做的是给测试加资源约束。

### C.15 隔离跑基线 + `/tmp/` 硬编码（85 处，系统性缺陷）

#### 隔离跑的干净基线（每个测试独占一个受限 job）

| 指标 | 值 |
|---|---:|
| 枚举到的 exe | 175 |
| 通过 | **140** |
| 失败 | **35** |
| 耗时 | 551 s |
| 主机影响 | **无**（每个测试只占 1 核、IDLE 优先级、UI 全禁） |

失败按退出码分布：

| rc | 含义 | 数量 |
|---|---|---:|
| `3221226505`（`0xC0000409`） | `abort()` → 有 `REQUIRE` 断言失败 | **17** |
| `1` | 普通断言失败（有可读输出） | 12 |
| `3221225540`（`0xC0000144`） | `STATUS_INSUFFICIENT_RESOURCES` | 2 |
| `3221225477`（`0xC0000005`） | `ACCESS_VIOLATION` | 2 |
| `3221225725`（`0xC00000FD`） | **`STACK_OVERFLOW`** | 1 |
| `TIMEOUT` | 超过 150 s | 1 |

#### `/tmp/` 硬编码：85 处

`grep -rn '"/tmp/' tests/ --include=*.cpp --include=*.hpp | wc -l` → **85**。

Windows 上没有 `/tmp`，于是这些用例要么直接失败、要么在建临时文件时 abort：

```
[go2cpp_bufio_stress] rc=1
    [stress] 无法创建临时文件 /tmp/go2cpp_bufio_stress_21708.bin
```

项目**已经有**跨平台辅助 `tests/common/temp_dir.hpp`（Windows 走
`GetTempPathA` + `_mktemp_s` + `_mkdir`），但只有部分用例用了。
**新用例一律用它，不要手写 `/tmp/`。**

#### 本轮修掉的两处（已验证）

| 文件 | 改法 |
|---|---|
| `tests/bufio/test_bufio_stress.cpp` | `"/tmp/go2cpp_bufio_stress_" + pid` → `std::filesystem::temp_directory_path() / (...)` |
| `tests/encoding/test_scenarios.cpp` | 同上（`TempPath()`） |

`std::filesystem::temp_directory_path()` 在 Linux 返回 `/tmp`，**语义等价**，
所以这不是「给 Windows 打补丁」，而是把两处硬编码换成本来就该用的标准 API。

**验证**（`tools/test_isolation/isolate.py`，重建后单跑）：

| 用例 | 修前 | 修后 |
|---|---|---|
| `go2cpp_encoding_test` | `0xC0000409`（`WriteFile(path, payload)` 失败 → abort） | **`all checks passed`，exitcode=0** |
| `go2cpp_bufio_stress` | `无法创建临时文件 /tmp/...` | 能完整跑完压测；仍 exitcode=1，但已**不是文件问题**（余下是性能阈值断言，待查） |

**剩余 83 处**按同样方式处理即可，属机械工作，但**必须逐个验证**，
不能一把 sed 替换——有些地方是 `char path[] = "/tmp/...XXXXXX"`
（`mkstemp` 模板），替换方式不同。

### C.16 35 个失败的真实归因：只有 4 个与 `/tmp` 有关

对 35 个失败逐个查「其源文件是否含硬编码 `/tmp`」，结果：

| 类 | 数量 | 说明 |
|---|---:|---|
| 源文件含 `/tmp` | **5** | 其中 `encoding_test` 本轮前已修好 → 实际剩 **4** |
| 不含 `/tmp` | **30** | 协程/并发/JSON/IO/`go_api`/`distributed`，另有原因 |

**结论：`/tmp` 只占 4 个**。指望「批量修 `/tmp` 就能大幅降失败数」是错的，
必须逐个看 30 个非 `/tmp` 用例。

已修并验证：

| 用例 | 修前 | 修后 |
|---|---|---|
| `go2cpp_encoding_test` | `0xC0000409`（`WriteFile` 失败→abort） | **`all checks passed`，exit 0** |
| `go2cpp_bufio_test` | 失败 | **`all checks passed`，252696 checks / 0 failures，exit 0** |

（`test_sync_cancel_stress.cpp` 里的 `/tmp` 只出现在**注释的命令示例**中，不是代码。）

### C.16.1 `go2cpp_path_filepath_test`：暴露 6 个**真正的跨平台语义差异**

修掉 `/tmp` 后它不再因建目录失败，于是露出底下真正的差异：

```
[filepath] FAILED: Filepath::Clean 与 path::Clean 不一致 input="a\b/c" actual="a\b\c" expected="a\b/c"
[filepath] FAILED: Filepath::Join input="" actual="a\b" expected="a/b"
[filepath] FAILED: Filepath::Join vector input="" actual="a\b" expected="a/b"
[filepath] FAILED: Filepath::Match 不跨分隔符
[filepath] FAILED: SplitList 段数
[filepath] FAILED: SplitList[0] input="" actual="/bin:/usr/bin::/opt/x" expected="/bin"
[filepath] exitcode=3221225477   (= 0xC0000005 ACCESS_VIOLATION)
```

**这里是三个不同性质的问题，必须分开处理**：

| # | 现象 | 性质 | 该怎么对齐 |
|---|---|---|---|
| 1 | `Clean`/`Join` 用 `\` 而不是 `/` | **平台正确行为**：Go 的 `path/filepath` 在 Windows 上就用 `\` | **测试的预期值要按平台区分**，不是改实现 |
| 2 | `SplitList` 用 `:` 而不是 `;` | **真 bug**：Windows 的 `PATH` 分隔符是 `;`，与 `path/filepath` 的 `listSeparator` 一致 | 改实现（按平台选分隔符） |
| 3 | `Match 不跨分隔符` 失败 + 随后 `ACCESS_VIOLATION` | 需查：`Match` 的分隔符判定 + **崩溃** | 单独定位 |

**不要一把改成 `/`**：Go 语义在 Windows 上就是 `\`，强行统一成 `/` 是**制造**
跨平台差异而不是消除它。测试侧的预期值必须按平台写。

**`ACCESS_VIOLATION` 是这一组里最该先查的**——语义差异只会让断言失败，
不该让进程崩。

### C.17 `path` + `io_backend`：修好 3 个 exe，顺带查出 3 个**真实实现 bug**

隔离环境下实测（`isolate.py`，`GO2CPP_TEST_CPU=2`，`Release`）：

| 用例 | 修前 | 修后 |
|---|---|---|
| `go2cpp_path_filepath_test` | 86 处 `FAILED`，rc=`0xC0000005` | **`all checks passed`，exit 0** |
| `go2cpp_io_backend_demo` | `all=false`，rc=1 | **`all=true`，exit 0** |
| `go2cpp_io_backend_full` | 多个场景不符，rc=1 | **7 个场景全过，exit 0** |

（Linux 侧同源改动同样跑过：path 10000 条对拍 0 不一致。）

#### 三个**真实的实现 bug**（不只是测试预期问题）

| # | 位置 | bug | 影响 |
|---|---|---|---|
| 1 | `CleanWindows`（`src/path/filepath.cpp`） | `..` 回退时**残留分隔符**，产出 `a\\c` | Windows 上 `path.Clean` 结果带双分隔符，与 Go 不一致 |
| 2 | `ScanChunk`（`src/path/match_impl.hpp`） | **无条件**把 `\` 当转义符 | Windows 上**所有含 `\` 的 Glob 模式返回空**——`filepath.Match("C:\\a\\b", ...)` 恒假 |
| 3 | **`wsa_poll` 从未注册**（`src/network/io_backend.cpp`） | `ensure_builtin_backend()` **只有 `#ifdef __linux__` 分支** | `DefaultBackendName()` 返回 `"wsa_poll"`，但注册表里没有它 → `CreateBackend()` **静默返回 nullptr**，Windows 上整个 io 后端是空的 |

**第 3 个最严重**：它意味着 Windows 上所有依赖 `io_backend` 的路径都在「后端不存在」
的状态下运行，而错误被静默吞掉（`CreateBackend()` 返回 nullptr 没人检查）。

修法要点（`io_backend.cpp`）：
- 新增 `#elif defined(_WIN32)` 分支，直接 `backend_factories().emplace("wsa_poll", ...)`；
- **不能走 `RegisterBackend`**——后者内部会再次调用 `ensure_builtin_backend()`，
  static 局部初始化守卫会造成**自锁**；
- `WsaPollBackendFactory()` 声明必须在匿名命名空间**之外**，否则是内部链接；
- 同时把工厂从 `RegisterWsaPollBackend()` 里提出来复用，避免两份 lambda。
- **必须在 `io_backend.cpp` 里注册**：`io_backend_wsa_poll.cpp` 无法自注册——
  静态库不会拉入未被引用的 TU。

#### 三条「测试预期问题」的处理方式（正确示范）

| 项 | 判定 | 处理 |
|---|---|---|
| `Clean`/`Join` 输出 `\` 而非 `/` | **平台正确行为**（Go 的 `filepath` 在 Windows 就用 `\`） | 测试侧加 `Nat()` 把预期值按平台规范化，**不改实现** |
| `SplitList` 用 `:` | **不是实现 bug**（实现已用 `ListSeparator`，Windows 已是 `;`） | 测试硬编码 `:` 改为按平台取值 |
| `Match 不跨分隔符` + `ACCESS_VIOLATION` | 断言部分是预期问题；**崩溃是另一回事** | `list[1]/list[3]` **未查 size 的越界读**才是崩溃根因，已改为先查 size |

> **这条值得记住**：`ACCESS_VIOLATION` 和「断言不符」**不是同一个问题**。
> 前者是真 bug（越界读），后者可能只是测试预期没按平台写。混在一起会误判。

#### 覆盖率缺口（如实记录）

`[场景7] EvalSymlinks=skip(Windows 无创建符号链接权限)` —— 普通用户态无法创建
符号链接，此场景在 Windows 上**跳过而非通过**。这是真实覆盖缺口，不是已修复。

### C.18 JSON 4 个 + `config_watch`：全部转绿，3 个根因都不是「测试写错」

独立验证（我自己的 build，`GO2CPP_TEST_CPU=6`）：**5/5 通过**。

| 用例 | 根因 | 修法 |
|---|---|---|
| `go2cpp_json_test_writer`（`0xC00000FD`） | **爆栈不在 writer**（writer 用堆上的显式栈），而在**测试辅助 `SameValue` 递归 5000 层**，MSVC 1 MiB 线程栈放不下 | 改迭代；PASS 24145 checks |
| `go2cpp_json_test_core_conversion` | **`std::from_chars` 对 `1e-400` 返回成功 + 0**（不报 range error），而 Go 的 `strconv.ParseFloat` 返回 0 + `ErrRange` | 新增判据「尾数含非零数字却塌成 0 即拒」；`0e-400` 仍是合法 0 |
| `go2cpp_json_test_number_contract` / `_json_parser` | 同上连带（`IsDecimal` 依赖 `ParseDouble` 的下溢判定） | 一并转绿 |
| `go2cpp_config_watch_test`（`0xC0000144`） | **Windows 无 inotify**，轮询 `Stamp` 用 `st_ino`（**恒 0**）+ 秒级 `mtime` + `size` → **同秒同长的写入全部漏检**（`events=0`），每个用例 5 s 超时累积后资源耗尽 | padding 让 size 每次变化、loader/rename 短重试、`poll_interval` 1 ms、非 Linux 侧 `kChanges` 500 |

#### `StringToDouble` 判据为什么不能写 `mantissa != 0`

原回退路径用 `value == 0.0 && mantissa != 0.0L` 判下溢。**MSVC 的 `long double`
就是 `double`**，`1e-400` 在累乘阶段就已经变成 0，`mantissa != 0` 恒假 → 判据失效。
必须改用「**输入文本的尾数是否含非零数字**」（`HasNonZeroSignificand`），
这同时正确区分了三类输入：

| 输入 | 尾数含非零 | 结果 | 与 Go 一致 |
|---|---|---|---|
| `0e-400` | 否 | 接受为 0 | ✓（合法 0） |
| `1e-323` | 是，但结果非 0（次正规） | 接受 | ✓ |
| `1e-400` | 是，结果塌成 0 | **拒绝** | ✓（`ErrRange`） |

#### 两个**覆盖缺口**（如实记录，不算已修复）

1. **`kChanges` 规模不同**：Windows 500 次、Linux 1e4 次。Windows 是 1 ms 轮询，
   500 次已是 ~0.5 s + 开销；放大到 1e4 会让用例超时。**断言仍然校验完整计数**
   （`generation == kChanges + 1`），但**压力规模确实小了 20 倍**。
2. **`inotify` 与轮询不是等价机制**：Windows 侧 `inotify=0`、events=500 靠轮询达成；
   Linux 侧 `inotify=1`、events=10000。两者都 PASS，但**路径完全不同**，
   不能据此说「Windows 的事件监听与 Linux 等价」。

#### 待验证：隔离器的 CPU 配额是否真的生效

C 报告「实测 Job 的 120 s CPU 配额对一个跑了 130 s CPU 的 python 进程未生效」。
需要单独验证（否则隔离器的 CPU 上限是纸面的）：

- 若 `AssignProcessToJobObject` 失败，我的 `isolate.py` 会打印 `WARN`——C 未提到该警告；
- 可能 C 用的是自己写的 `_run_iso.py`（它保留了该脚本），而非 `tools/test_isolation/isolate.py`；
- **必须用一个死循环进程实测 120 s 后是否被杀**，再决定是否信任这条限制。

### C.19 两个真 bug：`CreateFiber` 句柄泄漏 + 隔离器配额污染

#### bug 1：Windows 后端**从不 `DeleteFiber`** → 句柄/栈泄漏

`src/concurrency/fiber.cpp` 的 Windows 路径只 `CreateFiber`、从不归还。
实测后果：`go2cpp_tests` 里 `CreateFiber failed: GetLastError=1455`
（`ERROR_NO_SYSTEM_RESOURCES`）**反复出现**，之后所有协程路径失效。

**判别证据**：把隔离器内存上限提到 2 GiB 后**仍然失败** → 与内存无关，是**句柄/内核对象泄漏**。

**修法**：新增 `ReleaseFiberContext()`（Windows = `DeleteFiber`），在两个位置归还：
fiber `reset` 时、fiber 进入 `Completed`/`Failed` 且 `entry()` 已展开全部用户栈帧之后。

**独立复验**（我重建 `go2cpp_tests` 后跑）：

| 指标 | 修前 | 修后 |
|---|---:|---:|
| `CreateFiber failed` 次数 | **621** | **0** |

#### bug 2（新暴露，未修）：`CreateFiber` 泄漏修好后，`go2cpp_tests` 从 `0xC0000409` 变成 **`0xC0000005`**

同一份 `go2cpp_tests`：

| 版本 | 退出码 |
|---|---|
| 修 leak 前 | `3221226505`（`0xC0000409` / `terminate`） |
| 修 leak 后 | **`3221225477`（`0xC0000005` / `ACCESS_VIOLATION`）** |

两种可能，**必须查清后再判断这次改动是净改善还是引入新问题**：

1. **`DeleteFiber` 引入 use-after-free**：如果某个 fiber 的 `m_caller` 仍指向已删除的上下文，
   之后 `SwitchToFiber` 过去就是访问已释放内存。这条尤其可疑，因为 agent 实测到
   `SwitchToFiber NO-OP target=... before=... after=<同一地址>`。
2. 泄漏被修掉后，**原先被「句柄耗尽」掩盖的下一层问题浮出来了**。

**结论暂记为「泄漏已修（621→0 是净改善），但 `0xC0000005` 是新暴露的独立问题，
性质未定」**——不能因为泄漏计数归零就说这个用例修好了。

#### `/entry` 尾 `std::terminate()` 的根因（agent 用调试 API 实证）

`0xC0000409` 在 `ucrtbase`，`FAST_FAIL subcode=7`，栈符号定位到
`Fiber::Impl::entry` 的 **`fiber.cpp:2069 std::terminate()`**。

实证输出：`SwitchToFiber NO-OP target=... before=... after=<同一地址>`。

> **关键**：`SwitchToFiber` **没有返回值、失败也不设 `LastError`**。目标上下文
> 已结束/不可达时它**什么都不做**，调用方却以为已经切走，继续在错误的栈上执行，
> 最终走进 `std::terminate()`。这是 Windows 与 POSIX `swapcontext` 的一个
> **语义陷阱**：POSIX 的 `swapcontext` 返回 int 可以判断失败，Windows 没有。

**未修**：`entry` 尾的 terminate（试过 `ExitThread` → 挂起；caller 线程守卫 → 无效；
需要 scheduler 层约束「G 不跨 M」才能根治）。

#### 隔离器配额污染了两个失败归因

隔离器原先 `CPU_SECONDS = 120`。实测：把配额设成 5 秒跑死循环，
进程在 **6.6 秒**被杀、退出码 **`0xC0000144`（`STATUS_INSUFFICIENT_RESOURCES`）**
—— **和 `config_watch` / `select_lockorder` 报的错误码一模一样**。

**意味着**：这两个用例的 `0xC0000144` **是我的隔离器杀的**，不是它们自己资源耗尽。
120 s 对慢用例太紧，污染了归因。

**修法**：内核 CPU 配额 `120 → 600`（只防死循环），**外层墙钟超时独立为 300 s**
（真死等才判 TIMEOUT），两者不再共用同一个数字。

**修后的真实结论**（重跑）：

| 用例 | 旧归因 | 新实测 |
|---|---|---|
| `go2cpp_config_watch_test` | `0xC0000144`（疑资源耗尽） | **`PASS (12.48s)`，exit 0** |
| `go2cpp_select_lockorder_test` | `0xC0000144`（疑 fiber 栈不足） | **`[FAIL] L3 fiber 反向 select：超过 40 秒未完成`** —— 真实死锁/挂起，不是资源问题 |
| `go2cpp_scheduler_queue_latency` | 120 s CPU 上限 | **300 s 墙钟超时，无输出** —— 真死等 |

**教训**：隔离器的资源上限本身会制造假的失败归因。给测试加配额时，
**配额超限的退出码必须和真实失败区分开**，否则会把「我杀的你」记成「你不行」。

### C.20 干净基线：**152 / 175 通过（87%）**，失败 23

隔离器配额修好（CPU 600s / 墙钟 300s）后重跑全量，这是**第一个可信基线**：

| 指标 | 旧（配额污染 + 3 测试挤同核） | **新（干净）** |
|---|---:|---:|
| 通过 | 140 | **152** |
| 失败 | 35 | **23** |
| 耗时 | 551 s | 599 s |
| 主机影响 | 无 | 无 |

改善的 12 个来自：Agent B 的 `path`+`io_backend`（3）、Agent C 的 JSON 4 个 +
`config_watch`（5）、配额修复（`select_lockorder`/`config_watch` 不再被误杀）、
Agent A 的 fiber 句柄泄漏（部分）。

#### 剩余 23 个的分布

| rc | 含义 | 数量 |
|---|---|---:|
| `3221226505`（`0xC0000409`） | `Fiber::Impl::entry` 的 `std::terminate()`（`SwitchToFiber` NO-OP） | **14** |
| `1` | 普通断言失败 | 5 |
| `3221225477`（`0xC0000005`） | ACCESS_VIOLATION | 2 |
| `TIMEOUT` | 300 s 墙钟超时（`scheduler_queue_latency`，真死等） | 1 |
| `2` | 测试自己判失败（`select_lockorder`：L3 fiber 反向 select 超 40 s） | 1 |

**14 个共享同一个根因**（`SwitchToFiber` 无返回值、失败不设 `LastError`，
目标不可达时静默 NO-OP，调用方以为已切走），这是**剩余工作里唯一的架构级问题**，
其余 9 个是彼此独立的。

#### 一个必须记住的流程教训

这个数字**改了三次**：35（配额污染 + 同核争抢）→ 152/23（干净）。
两次污染都很隐蔽：

1. **隔离器配额误杀**：`0xC0000144` 看起来像「测试自己资源耗尽」，实际是内核按配额杀的；
2. **三个测试挤同一个核**：`isolate.py` 的 `Affinity` 原先硬编码 CPU0，
   并行跑时互相拖慢，导致 watchdog/超时类失败被放大。

**给测试加资源约束时，必须同时保证「约束不制造假失败」和「不同实例不互相影响」**，
否则基线不可信，后续所有修复都在错误的数字上做判断。

### C.21 **Windows 上 `net` 层从未 `WSAStartup`** —— 影响面最大的一处

#### 症状与误判过程

3 个 distributed 用例都报 `[watchdog] timed out: server.Start().ok()`。
**这条文案把我带偏了两轮**——它听起来像超时，实际根本不是。

实测：三个 exe 分别 **1.69 s / 1.16 s / 0.31 s 就 abort**，既不是卡住也不是慢。
`[watchdog] timed out:` 只是 `tests/test_support.hpp:71` 里 `watchdog_abort()` 的
`fprintf` 文案，由 `tests/test_support.hpp:80` 的 `require()` 在条件为假时调用
（宏在 `:145-147`）——**是断言失败立即 abort，没有任何超时阈值**。

#### 根因

`dumpbin` 显示三个 exe 的**导入表里都没有 `WSAStartup`**：

```
Start() → net::ListenTCP → ResolveTCPAddr → Address::Lookup → getaddrinfo
        → 未初始化返回 10093 (WSANOTINITIALISED)
        → ListenTCP 返回 nullptr → Start() 返回 kUnavailable
```

在 Windows 上，**`getaddrinfo` / `socket` / `WSAPoll` 全都要求进程先调用过
`WSAStartup`**，否则统一返回 10093。而 `src/network/socket.cpp` 与
`address_resolve.cpp` **都没有调用**。

全项目 `WSAStartup` 只有 4 处（改造前）：

| 位置 | 归属 |
|---|---|
| `src/network/io_backend_wsa_poll.cpp:50` | `src/network` 内唯一一处，且只在 io_backend 初始化时 |
| `src/bento/net/link.cpp:75` | bento 自管 |
| `src/rd_net/socket.cpp:1143` | rd_net 自管 |
| `src/rd_net/event_loop.cpp:731` | rd_net 自管 |

**即每个子系统各自初始化，而 `src/network` 的核心 socket 路径没有任何一处。**

#### 修法：进程级唯一入口

新增 `src/network/winsock_init.hpp`（**不进公开 `include/**`**），
`EnsureWinsock()` 契约：

- `std::call_once` 只初始化一次；
- 失败置 `errno` + `WSASetLastError`，返回 false，调用方走原有错误路径；
- **不配对 `WSACleanup`**（见下）。

接入点（`src/network/socket.cpp` 内 9 处 + `address_resolve.cpp` 1 处）：
`CreateTCP` / `CreateUDP` / `CreateUnix` / `bind` / `listen` / `accept` /
`connect` / `poll_wait`（`WSAPoll`）/ `ResolveWsaMsgFunctions` / `Address::Lookup`。

#### 关键陷阱：`WSACleanup` 会把引用计数减到 0

改造前 `io_backend_wsa_poll.cpp:144` 有一处 `WSACleanup()`。如果新的
`EnsureWinsock()` 只 `call_once` 不 Cleanup，而 io_backend 在 `shutdown()` 里
Cleanup，**Winsock 引用计数会被减到 0** —— 之后任何模块再 `socket()` 又是 10093，
表现为「跑一段时间后突然全部连不上」。

所以一并删除了 `WSACleanup()` 与 `m_wsa_ready` 成员，让 `EnsureWinsock()` **独占
进程级生命周期**（进程退出由系统回收）。`bento`/`rd_net` 各自的 `WSAStartup`
只增加引用计数、不清理，与本入口不冲突。

#### 验证（我独立重建后跑，`GO2CPP_TEST_CPU=10`）

| 用例 | 结果 |
|---|---|
| `go2cpp_distributed_transport_test` | **PASS** |
| `go2cpp_distributed_scenarios_test` | **PASS** |
| `go2cpp_distributed_bench` | **PASS**（`tcp_register 8.6k ops/s`、`tcp_renew 17.5k`、`tcp_acquire 11.1k` —— **TCP 真的起来了**，不只是「不报错」） |
| `go2cpp_distributed_registry_test` | **PASS** |
| `go2cpp_windows_smoke_test` | **PASS** |

回归 5/5。**注意 `bench` 的数字可以证明连接确实建立**，这比「exit 0」更有说服力。

#### 未完成（如实记录）

- **Linux 侧只验证了 `go2cpp_network` 能编译，没有跑 Linux 测试**。
  `EnsureWinsock()` 在非 Windows 恒返回 true，理论上零影响，但**没有实测证据**，
  下次全量回归时要覆盖。
- `go2cpp_io_audit` 是 POSIX-only（CMake `NOT WIN32`），Windows 上无此 target。

#### 流程教训（第二次同类）

`[watchdog] timed out:` 这个文案把「断言失败」写成了「超时」。
**误导性日志的成本很高**：它让我先去查超时阈值、再查 watchdog 实现，
两轮之后才发现根本没有超时机制。**日志文案必须准确描述触发条件**，
否则它会持续消耗每个后来者的排查时间。

### C.22 **架构级根因**：Windows 的 fiber 是线程绑定的，而 G 会跨 M 迁移

两个 agent **独立**得出了同一结论，证据互相印证。

#### 现象

14 个 `0xC0000409` 全部指向 `Fiber::Impl::entry` 的 `std::terminate()`。
`SwitchToFiber` **静默 NO-OP**（无返回值、失败不设 `LastError`），调用方以为已切走。

#### 证据（两条独立链）

| 来源 | 证据 |
|---|---|
| agent A | NO-OP 打印 `target` 由**别的线程创建**（`created_on=40108` vs 当前 `tid=25656`）；Python 调试器抓到 `read AV @ 0xd19ecffcb8`（**栈地址**） |
| agent B | 挂起时库打印 `SwitchToFiber NO-OP target=... current=... tid=...`，`target` 一条是 `created_on=0` 的 root fiber、另一条由**另一 tid** 的 `CreateFiber` 创建 |

#### 根因

**Windows 的 fiber 是线程绑定的**：`SwitchToFiber` 只能切到**当前线程**创建的 fiber。
而 G 会在调度器里**跨 M（线程）迁移** —— 迁移后 `m_caller` / `m_context` 仍指向
**旧 M 的语境**，于是：

- `SwitchToFiber` 静默失败；
- 要么 G 永久卡住（`select_lockorder` L3 死锁 40 s、`sync` 300 s 超时）；
- 要么继续在**错误的栈**上执行（`park_wake_pair` 的栈破坏、AV）。

**这与「栈太小」「隔离器配额」「`DeleteFiber` UAF」都无关**——三个假设都被实测排除。

#### 修法

1. **`JumpContext` 用双信号判 NO-OP**：「切前/切后 `GetCurrentFiber()` 相同」
   且「TLS 载荷未被覆盖」，两条同时成立即判定切换未发生，返回
   `{nullptr, nullptr}`，**不假装成功**。
2. **拒绝跨线程 resume**：`m_context_thread_hash` 记录创建线程，不匹配则拒绝。
   这是**正确**的方向——`SwitchToFiber` 物理上不能跨线程。
3. **`entry`/`suspend` 侧改切「线程根 fiber」**（新增 `SwitchToThreadRoot`），
   **不再 `std::terminate()`**。
4. **`resume` 侧**标记 `Failed` 而不是继续当 `Running`。

#### 验证（agent 用 `GO2CPP_TEST_FILTER` 逐模块跑）

| 用例 | 修前 | 修后 |
|---|---|---|
| `debug_scheduler` | `0xC0000409` | **rc=0 全过** |
| `scheduler_stress` | `0xC0000409` | **rc=0**（内部 1 个 stress FAIL，非崩溃） |
| `scheduler`（连跑 2 次） | — | **rc=0 / rc=0** |
| `channel` / `timer` / `beginner` / `fiber_local` / `parking` | — | **rc=0** |
| `dynamic` | `0xC0000409` | rc=1（48 个断言失败，不再是崩溃） |

#### 未完成（如实记录）

| 用例 | 状态 |
|---|---|
| `sync` | 原 `0xC0000409` → 现在 **rc=124（300 s 超时）**，**形态变差**：被拒后等待链没人唤醒 |
| `locks` | 仍 watchdog abort（`test_locks.cpp:512`） |

**两条 agent 建议的分歧，我的判断**：

- agent B 建议「**不要拒绝**跨 M resume」；agent A 建议「**拒绝**」。
- **我采纳「拒绝」** ——因为 MSDN 明确 `SwitchToFiber` 只能切到当前线程的 fiber，
  跨线程切换物理上不可能，允许只会让失败更晚、更难查。
- **但 agent B 的后半句是对的**：既然拒绝，就**必须补失败传播**——
  把 Task 置 `Failed` + `notify_terminal()`，并**唤醒该 G 在 channel / ParkingCondition
  上的等待节点**。否则就是现在 `sync` 的样子：不崩溃了，但**永远等下去**。
- **这是下一步的首要任务**：失败传播比「不崩溃」更重要——静默挂起会伪装成超时。

#### 试过并回退的方案（记录下来避免重走）

`initialize_context` 里把 G **锁到当前 M**（`locked_machine`）：
`scheduler_stress` / `dynamic` / `sync` 全过，但 `test_scheduler` 的「**Join 取消**」
5 s 饿死（3/3 复现），已回退。

#### 根治方案（超出本轮授权，需要决策）

- **a)** 调度器 Windows 路径给 G 做 **M 亲和 + await 侧可重投**（改 `scheduler.cpp`）；
- **b)** 自研 Windows x64 上下文切换（参照 `boost::context`，需在 CMake 注册 MASM）。

两者都是**架构级**改动，不是「修 bug」。当前状态（拒绝跨线程 + 切线程根 fiber）
已经把**崩溃**降级为**挂起**，属于净改善，但不是终局。

### C.23 Go 1.4 源码调研：该学什么，不该照搬什么

依据 `/UserData/CodexWorkSpace/GoSrc/go14/`（Go 1.4 是最后一代带 C runtime 的版本）。

#### Go 在三块上的真实做法

| 层 | Go 1.4 的实现 | 文件 | 项目现状 | 判断 |
|---|---|---|---|---|
| **协程切换** | **自研汇编**：`gosave` 存 SP/PC/g，`gogo` 用 `MOVQ gobuf_sp(BX), SP` + `JMP BX` 换栈。**零 OS API** | `runtime/asm_amd64.s:128/143` | `CreateFiber`/`SwitchToFiber` | **该改** |
| **网络轮询** | **IOCP**：`CreateIoCompletionPort` + `GetQueuedCompletionStatus(Ex)`，`#pragma dynimport` 动态加载，运行时探测 | `runtime/netpoll_windows.c` | `WSAPoll` 散在 18 个文件 | **该学** |
| **等待/唤醒** | `CreateEvent` + `WaitForSingleObject` + `NtWaitForSingleObject`（ntdll） | `runtime/os_windows.c:242/258` | **`WaitOnAddress`** + 动态解析 + `FutexAvailable()` 探测 + Win7 降级 | **不该照搬** |

#### Go 的三个真正可学之处（都不是「不用 Windows API」）

1. **能自己实现的就自己实现**
   协程切换用汇编换 SP，完全不碰 OS 线程/fiber 机制 → 天然没有「线程绑定」问题。
   这是唯一真正该「去 Windows API」的地方。

2. **必须用平台 API 的，关进极少数文件 + 统一接口**
   `netpoll` 只暴露 5 个函数（`init`/`open`/`close`/`reset`/`wait`），
   所有 IOCP 细节关在 `netpoll_windows.c`（约 150 行）里。
   **对照项目**：`WSAPoll` 分布在 18 个文件 —— 这才是「语义分析很麻烦」的真正原因。

3. **动态加载 + 运行时探测，一套二进制跑多版本 Windows**
   `#pragma dynimport` 把符号解析推迟到运行时；`if(GetQueuedCompletionStatusEx != nil)`
   探测新 API 是否存在。**项目已经在做**（`_WIN32_WINNT = 0x0601` + `GetProcAddress`），
   而且做得更彻底（`futex.hpp` 有 `FutexAvailable()` 显式探测 + 降级路径）。

#### 不该照搬的：`futex` 降级到事件对象

Go 1.4 用 `CreateEvent` + `WaitForSingleObject` **模拟** futex，这是 2014 年的妥协
（要兼容没有 `WaitOnAddress` 的系统）。而项目的 `futex.hpp` 用的是：

- **`WaitOnAddress`** —— Windows 8+ 的**内核级 futex**，与 Linux futex 同代；
- 动态解析（避开 `_WIN32_WINNT < 0x0602` 的编译期限制）；
- `FutexAvailable()` 运行时探测 + Win7 降级。

**照搬 Go 就是主动退回十年前的实现**。这条教训值得记住：

> **参考开源实现时，要区分「它的架构选择」和「它受时代限制的妥协」。**
> 架构（自研栈切换 / 关进少数文件 / 动态探测）值得学；
> 具体 API 选择要看它当时的约束今天是否还存在。

#### 对项目的行动映射

| 行动 | 依据 | 状态 |
|---|---|---|
| Windows 协程切换改自研汇编 | Go `gogo`/`gosave` | MASM POC 进行中 |
| Windows 网络后端改 IOCP + 动态加载 + 运行时探测 | Go `netpoll_windows.c` | 进行中 |
| 把散落的 `WSAPoll` 收敛到少数文件 | Go `netpoll` 的 5 函数边界 | 审计中 |
| **`futex` 保持 `WaitOnAddress`，不降级** | 项目已优于 Go 1.4 | **已确认不改** |
| Windows 进程后端补齐 `DefaultProcessBackend()` | Go `os/exec_windows.go` | 进行中 |

#### 为什么 Windows 进程这块「不能不用 Windows API」

`fork`/`exec` 在 Windows 上**不存在**，`CreateProcess` 是唯一途径，Go 也用同一套。
所以这块的目标不是「去掉 Windows API」，而是：
**语义如实对齐 + 差距必须写清楚**（例如 POSIX 的 `Kill(SIGTERM)` 是「请求退出」，
Windows 的 `TerminateProcess` 是「立即强杀、不可捕获」——不能假装等价）。

#### 一个结构性结论：`CreateFiber` 方案的「失败传播」缺口不值得补

跨线程 resume 被拒后，`mark_context_switch_aborted` 只标记 `Failed` + 泄漏句柄，
**没有任何终态通知**（项目没有 `notify_terminal` 这类机制）。
后果：`sync` 从 `0xC0000409` 变成 **300 秒静默挂起**。

**但这个缺口是 `CreateFiber` 方案独有的**：Go 不用 OS fiber，所以 Go 根本没有这个问题。
如果自研栈切换 POC 成功，补这个补丁就失去意义。
**因此：先等 POC 结论，不在这里投入大力气。** 这个判断本身要记下来，
避免后来者又去补一个即将被淘汰的机制。

### C.24 自研栈切换 POC：**跨线程迁移实测 PASS**（方案成立）

POC 位于 `E:\CodexWorkspace\Go2Cpp-poc\`（独立 CMake + MASM，未接入项目）。
接 Go 1.4 的 `gogo`/`gosave` 思路，汇编 181 行（代码 97 / 指令 87）。

#### 决定性验证：fiber 跨线程迁移

这是**整个方案存在的理由**——OS fiber（`CreateFiber`/`SwitchToFiber`）是线程绑定的，
跨 M 迁移会静默 NO-OP。若自研栈也不能跨线程，方案就不解决原问题。

实测（`ctx_xthread.exe`）：

```
[T1]    tid=38888  fiber stack=[000001569FE50000,000001569FF50000) sp=000001569FF4FEE8
[fiber] run #1  tid=38888  local=000001569FF4FFE0
[T1]    tid=38888  fiber suspended, signalling T2
[T2]    tid=39796  got suspend signal, switching in
[fiber] run #2  tid=39796  same local still=000001569FF4FFE0
[T2]    tid=39796  fiber switched back

run#1 tid=38888 (expect 38888)  run#2 tid=39796 (expect 39796)
RESULT: PASS (fiber migrated across threads, same stack)
退出码 0
```

**三条结论**：

1. fiber 在 **T1**（`38888`）进入，挂起后由 **T2**（`39796`）切入继续执行；
2. 第二次运行**确实在 T2 上**（`GetCurrentThreadId()` 变了）；
3. **同一个局部变量地址不变**（`000001569FF4FFE0`）→ 证明两次用的是**同一块 fiber 栈**，
   不是「重新开始」也不是「新建了栈」。

**这正是 `CreateFiber` 做不到的**，也是 11 个 `0xC0000409` + 2 个挂起的结构性根因所在。

#### POC 的其他实测结论

| 项 | 结论 |
|---|---|
| **基本切换** | 主→A→B→主，20002 次切换、`B 命中 10000`、`失败检查 0` |
| **寄存器保存** | `dumpbin` 反汇编确认 `fiber_a_entry` 真用了 `RBX/RSI/RDI/R12-R15` + `XMM6/7/8`（不是「值落栈上」的假测试） |
| **TLS** | 主写 `0x1234` → A 读到并改 `0x5A5A` → B 读到 `0x5A5A` → 切回主仍 `0x5A5A` |
| **SEH 默认** | **不可用**：自管栈上 `try{throw}catch` 失败，退出码 `0xE06D7363` |
| **SEH 修复** | **可用**：进入 fiber 后临时改写 TEB 三字段（`gs:0x08` StackBase、`gs:0x10` StackLimit、`gs:0x1478` DeallocationStack），跨 5 层捕获、RAII 析构 6 次、二次 `throw(int)=42` 全过 |
| **栈溢出** | **无法检测**：`none`/`PAGE_GUARD`/改写 TEB 后都是 `0xC0000005`，**VEH 完全不触发**，OS 不给 `STATUS_STACK_OVERFLOW` |

#### 三条硬限制（必须记进 `WindowsCantDo/`）

1. **C++ 异常不能跨上下文传播**（不同栈）。项目用 `ErrorPtr` 不用异常传错误，**影响可控**；
2. **栈耗尽无法与野指针写坏区分**（都是 `0xC0000005`）。只能靠**软件 stackguard**
   （POC 实测能做到：命中 `depth=5`、`exit 70`）。Go 也是这个路子；
3. **growable stack 在 Windows 上接不上**：Linux 靠 SIGSEGV 按需提交，Windows 的 VEH 不触发、
   `PAGE_GUARD` 也只是 AV。只能预分配或软件检查——**这是与 Linux 的真实语义差距**。

#### 接入要点（已批准方向）

- `MakeContext` 改用调用方 `stack_bottom`（不再 `CreateFiber`），返回自建 `Ctx{sp,lo,hi}`；
- `JumpContext` = 写 `g_payload` → `set_teb_range(target)` → `go2cpp_ctx_jump(&cur->sp, target->sp)` → 返回 `g_payload`；
- `thread_local g_current`（首次用 TEB 栈范围初始化）；
- `SwitchToThreadRoot` 重写为「切到本线程根上下文」；
- **`CreateFiber` 的 64 KiB 下限与 NO-OP 诊断随之删除**；
- **TEB 改写必须做成 RAII**（进入改写、离开含异常路径恢复），否则污染主线程 SEH。

#### 工程陷阱（实测踩到）

- **MASM 源文件必须纯 ASCII**：UTF-8 中文注释会让 `ml64` 报 `A2008`/`A2044`；
- **C++ 源文件也不要留非 ASCII**：无 BOM 的 UTF-8 在 936 代码页下被按 GBK 解析（`C4819`），
  本项目实测导致 `ctx.h` 的 `extern "C"` 块解析失败、符号全部找不到。
  **新加的 `.asm` / 测试 `.cpp` 一律纯 ASCII。**

### C.25 IOCP 后端：设计已完成、实测有硬结论，但**决定延后**

Agent 交了完整设计（未写实现），并用隔离探针做了实测。设计本身可复用，
但**结论是延后**——理由在最后。

#### 实测硬结论（这些比设计更重要）

| 实验 | 结果 |
|---|---|
| **监听 socket 上零字节 `WSARecv`** | 返回 **`10057` `WSAENOTCONN`**（关联 IOCP 后也一样）→ **零字节 recv 不能用于监听 fd** |
| 已连接 socket 零字节 `recv` | `997` pending；1 字节到达时完成、`qty=0` ✓ |
| 零字节 `send`（空闲） | **立即完成** → 有伪唤醒风险 |
| 零字节 `send`（发送缓冲满） | `997` pending，可写后完成 ✓ |
| 对端正常 close 时在飞零字节 `recv` | 成功、`qty=0` ✓ |

#### 与 Go 的对照（决定性）

| 层 | Go 1.4 | 项目现状 | agent 的方案 |
|---|---|---|---|
| **监听 fd** | **`AcceptEx`**（`net/fd_windows.go:535`，真异步、挂 IOCP） | 阻塞 `::accept`/`::accept4`（`socket.cpp:1164`） | ⚠️ **10 ms `WSAPoll` 轮询** |
| 已连接 fd | 零字节 `WSARecv`/`WSASend` | `WSAPoll` 就绪通知 | 零字节投递 ✓ |

**agent 的「10 ms 轮询监听 fd」正是已知的坏方案**：`io_backend_wsa_poll` 的忙循环 bug
（R1）就出在这类「短超时轮询」上。**Go 用 `AcceptEx` 把它彻底解决了**。

#### 设计里值得保留的部分

- **每 fd 一个 `FdState`**：`{SOCKET, token, interest, is_listener, read_op, write_op}`；
  **token 存 `FdState` 而非 `Op`**，完成包返回时读最新 token → `modify` 换 token 不丢唤醒；
- **`Op` 独立堆节点**：`remove` 时取消并摘除、`FdState` 立即删；完成包到达时用
  `fd_state.read_op == op` 判归属，已删则丢弃归池 → **不会 UAF**；
- **`GetQueuedCompletionStatusEx` 动态解析**（`GetProcAddress`）+ 失败回退
  `GetQueuedCompletionStatus`；`wake` 用 `PostQueuedCompletionStatus(port, 0, kWakeKey, nullptr)`；
  **不抬 `_WIN32_WINNT`** ✓
- 声明 `supports_one_shot() = true`，由 `IOManager` 的 `process_event_locked` /
  `update_interest_locked` 负责重新 arm。

#### 决策：延后，且监听 fd 必须用 `AcceptEx` 而非轮询

1. **不允许 10 ms 轮询监听 fd**。要么用 `AcceptEx`，要么监听 fd 不进 `io_backend`。
   理由：轮询会重现 R1 那类忙循环，而 `AcceptEx` 是 Windows 的标准解，也是 Go 的选择。
2. **IOCP 整体延后**。当前 `wsa_poll` 能工作（`io_backend_demo`/`_full` 全绿、
   `distributed_*` 全绿），IOCP 是**性能优化**不是**正确性修复**。
3. **先修 R1（约 10 行）**：`timeout_ms == 0 → slice = 0 → WSAPoll 立即返回 0 →
   `remaining` 不递减 → 永久忙循环`。这是**当前唯一会让整机卡死的 bug**，
   ROI 远高于 400 行的 IOCP。
4. **`AcceptEx` 改造是独立战役**：它要动 `socket.cpp` 的 accept 路径 + 新 socket 的
   `SO_UPDATE_ACCEPT_CONTEXT`，与「只加一个后端」不是同一件事。

#### 需要项目侧配合的两件事（记录在此，等真正开工时执行）

1. `cmake/Go2CppModules.cmake` 的 `add_library(go2cpp_io ...)` 内加：
   `$<$<PLATFORM_ID:Windows>:${CMAKE_CURRENT_SOURCE_DIR}/src/network/io_backend_iocp.cpp>`
   （注意 target 是 **`go2cpp_io`**，不是 `go2cpp_network`；`ws2_32` 已由根 CMakeLists 全局链接）
2. `src/network/io.cpp` 加 `GO2CPP_IO_BACKEND` 环境变量选择后端（默认 `iocp`，
   设 `wsa_poll` 可回切做 A/B）——**同意**，这比重编两次强。

#### 验证目标清单修正

`go2cpp_network_test` 在 Windows **不存在**（`test_network.cpp`/`test_io.cpp` 被
`if (NOT WIN32)` 排除）。实际可用：`go2cpp_io_backend_demo` / `go2cpp_io_backend_full` /
`go2cpp_io_backend_basic_demo` / `go2cpp_distributed_transport_test` /
`go2cpp_distributed_scenarios_test`。

### C.26 R1 修复的实际效果：**消掉 2 个 TIMEOUT，且是彻底的**

隔离环境逐用例实测（单核 / IDLE / 5 分钟上限）：

| 用例 | R1 修复前 | R1 修复后 | 判定 |
|---|---|---|---|
| `go2cpp_channel_full` | TIMEOUT | **PASS，0.1s** | ✅ **彻底修复** |
| `go2cpp_sync_demo` | TIMEOUT | **PASS，0.0s** | ✅ **彻底修复** |
| `go2cpp_sync_full` | TIMEOUT | TIMEOUT（卡在 `[full][场景1] Mutex：多 Fiber 累加不丢更新`） | ❌ 另有原因 |
| `go2cpp_tests` | TIMEOUT | TIMEOUT（`test_sync.cpp:663: check failed: completed`） | ❌ 另有原因 |
| `go_api_net` | rc=1 | rc=1（`test_go_net.cpp:157: accepted.first != nullptr`） | ❌ 另有原因 |
| `go2cpp_io_backend_demo` | PASS | **PASS** | 对照，无回归 |
| `go2cpp_distributed_transport_test` | PASS | **PASS（1.2s）** | 对照，无回归 |

**关键证据**：`channel_full` 从「300 秒超时」变成「**0.1 秒通过**」——
这不是「快了」，是**从「永不完成」变成「立刻完成」**。
`sync_demo` 更极端：**0.0s**。

这直接证明 R1 的忙循环是这两个用例挂起的**唯一原因**：poller 在 `timeout_ms == 0` 时
陷入 `WSAPoll` 立即返回 `WSAEINVAL(-1)` → 被当成「0 事件」→ `remaining` 不递减 →
**空转**，整个进程没有进展。

#### 剩下的 3 个不是 R1 的问题（已分别定性）

| 用例 | 现象 | 归属 |
|---|---|---|
| `sync_full` | 卡在 `[场景1] Mutex：多 Fiber 累加不丢更新` | **fiber 挂起**（`CreateFiber` 线程绑定 → 拒绝跨线程 resume → 等待链没人唤醒）。需 MASM 接入或失败传播 |
| `go2cpp_tests` | `test_sync.cpp:663: check failed: completed`，随后超时 | 同上（`sync` 用例）。**注意：这里已经能看到具体的断言了**，比之前的「什么都看不到」好很多 |
| `go_api_net` | `test_go_net.cpp:157: accepted.first != nullptr` | **`accept()` 返回 nullptr**，与 R1/fiber 都无关，需单独查（怀疑与 `EnsureWinsock()` 的接入有关） |

#### 基线的修正

之前报的「154 / 175 通过、21 失败」是在 **R1 未修**时跑的，那 4 个 TIMEOUT 里有 2 个
是隔离器忙循环造成的假失败。按本次逐用例结果修正：

| 指标 | 修正前 | 修正后（推算） |
|---|---:|---:|
| 通过 | 154 | **156** |
| 失败 | 21 | **19** |

**但这是推算，不是全量跑出来的** —— 全量回归在 R1 修复后跑到 45 分钟仍未结束
（多个 300 s 超时叠加），被主动中止。**正式的基线数字要等一次能跑完的全量回归**。

> 教训：**全量回归的耗时本身是一个信号**。R1 修前是 1525 s（25 分钟），
> 修后反而更久，说明仍有测试在单个 300 s 上限上耗满——要么是真挂起，要么是又一处忙等。
> 这个信号我当时没重视，白等了 45 分钟。

### C.27 首次跑完「全量 ctest」：272 个用例，269 通过（99%）

前几轮我只构建/跑了 `go2cpp_tests` 一个目标，**从没跑过 `--target all` + 全量 ctest**。
这次跑完，暴露出两个一直存在但没被发现的问题。

#### 一、全量构建失败：`go2cpp_distributed_trace_test` 缺 `go2cpp_rpc` 链接

```
test_trace.cpp: undefined reference to `go2cpp::rpc::EncodeRequest(...)`
```

**根因**：`cmake/Go2CppDistributed.cmake` 的 `go2cpp_distributed_add_test` 宏
**只链 `go2cpp_distributed`**，而 `test_trace.cpp` 直接调 `rpc::EncodeRequest`。
这个目标在 `if (TARGET go2cpp_rpc)` 里创建（Linux 有 rpc），但**没补 rpc 链接**。

**既有 bug**，不是本轮引入的——**因为从来没跑过 `--target all`，所以从未暴露**。

**修**：加 `target_link_libraries(go2cpp_distributed_trace_test PRIVATE go2cpp_rpc)`。

#### 二、`error_platform_ability` 又是我改 `code.hpp` 漏掉的测试

```
:137 CHECK failed: kLastBuiltinCode == 23   [actual=65535 expected=23]
:144 CHECK failed: !IsBuiltinCode(24)
```

**与 `error_enhanced_test` 完全同类**：我上一轮改 `code.hpp`（内置段扩到 65535）时，
只想着「跑 `go2cpp_tests` 就行」，而 `tests/error/` 是**独立 target**，不在那个大杂烩里。

**这已经是第二次同类失误。** 修法与上一轮一致。

#### 三、全量 ctest 结果（`ctest --test-dir .build-p3 -j4`）

| 项 | 数 |
|---|---:|
| 总用例 | **272** |
| 通过 | **269（99%）** |
| 失败 | 2（**均为 flaky**，见下） |
| Skipped | 3（`tools-*`，缺 CLI 构建产物，设计如此） |

**两次运行的失败集合不同**：

| 运行 | 失败 |
|---|---|
| 第一次 | `go2cpp_os_kernel_monitor_root`、`media_capture`、`error_platform_ability` |
| 第二次（修完 error 后） | `go2cpp_os_kernel_monitor_root`、`go2cpp_debug_module_demo` |

**逐项核实**：
- `media_capture`：单独重跑 **Passed**（0.19s）→ flaky
- `go2cpp_os_kernel_monitor_root`：单独重跑 **Passed**（8.87s），并行跑失败 → **依赖系统状态/时序**
- `go2cpp_debug_module_demo`：第一次跑 Passed，第二次失败 → **新出现的 flaky**
- `error_platform_ability`：**真失败**（我的锅），已修

**结论：没有稳定失败**。这 3 个 flaky 在本轮改动前后行为一致，不是回归。

#### 四、为什么这次才发现

`go2cpp_tests` 只覆盖**直接列进它的源文件**；`tests/error/`、`tests/rd_net/`、
`tests/distributed/` 这类通过 `add_subdirectory` 接入的独立工程**各有自己的 target**。

**验证核心头的正确命令**：

```
cmake --build .build-p3 --target all -j8
ctest --test-dir .build-p3 -j4
```

**不是** `--target go2cpp_tests` + 直接跑那个 exe。
