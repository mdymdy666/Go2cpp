# T3 模块审查：network（三阶段重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated` / `ee91307`（审查基线；工作期间 HEAD 前进到 `15e933a`，
  该提交只改 `docs/longrun/`，`src/network`、`include/go2cpp/network` 无改动）
- **审查时间**：2026-11-17 18:05–18:40（Asia/Shanghai）
- **构建**：`.build-t3-network`（`cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），本次新增；基准复用 `.build-a3/a3_network_bench`
- **只读范围**：`src/network/**`、`include/go2cpp/network/**` 未改动（`git status` 可证）
- **写入范围**：本报告、`docs/modules/{network,http1,http2,tls,ws,sse}.md`、`examples/network/`（新建）

> **时效（2026-11-26）**：本文为 2026-11-17 / `ee91307`→`15e933a` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标** | TLS 默认 ON；PICOQUIC/BENTO/APP 默认 OFF；HTTP/1 服务端 10s 超时；HTTP/2 核心已编入 `go2cpp_network` |
| 2 | 扩展性 | **部分达标** | IO 后端/HTTP2 Transport 新增 = 1 文件 + 0–1 处注册；HTTP/2 新帧类型 3 处、HTTP/1 无 Transport 缝 = 架构债 |
| 3 | 性能 | **达标** | N1 静态 1.0647×（CV 2.68%/2.58%，5 轮）；parse 310.92ns（CV 1.53%）；B1 本地基准补齐 ws/sse/http2（ws 137174.78 msg/s、sse 2210.35 MB/s、h2-headers 722.24 ns/op、h2-data 50.07 ns/op，3 轮 CV≤2.27%，见 §3.4） |
| 4 | public API | **达标** | 24 头文件、511 处声明（349 唯一）；21 个 tests-only 候选逐条判定，0 个删除 |
| 5 | 用法演示 | **已改进** | 新增 `examples/network/http_minimal.cpp`（编译运行通过：200/404/回显）；`examples/file_transfer` 不足以演示 network |
| 6 | 文档时效 | **已改进** | 6 篇全部过期（行号基线 `2ba2f4e`、示例目录不存在、构建边界反转）；已修正 714+/704− 行 |
| 7 | 总结论 | **达标 + 已改进** | 遗留项见 §7.3（均为需改生产代码的架构债，本轮只读不修） |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake option 默认值（`grep -n 'option(GO2CPP_' cmake/*.cmake CMakeLists.txt`）

| option | 默认 | 定义位置 | 影响 |
|---|---|---|---|
| `GO2CPP_WITH_TLS` | **ON** | `cmake/Go2CppModules.cmake:274` | 链接 OpenSSL，`TlsTransport` 可用 |
| `GO2CPP_WITH_PICOQUIC` | **OFF** | `cmake/Go2CppModules.cmake:691` | QUIC/HTTP3 不编译；开启需 `PICOQUIC_ROOT`+`PICOTLS_ROOT` |
| `GO2CPP_WITH_BENTO` | **OFF** | `cmake/Go2CppBento.cmake:17` | Bento UDP 传输不编译 |
| `GO2CPP_WITH_APP` | **OFF** | `cmake/Go2CppApp.cmake:20` | app 层（file_transfer 依赖）不编译 |
| `GO2CPP_WITH_FRAME` | ON | `cmake/Go2CppFrame.cmake:12` | 通用分帧 |
| `GO2CPP_WITH_RPC` | ON | `cmake/Go2CppRpc.cmake:21` | RPC（依赖 network） |
| `GO2CPP_WITH_TUNNEL` | ON | `cmake/Go2CppTunnel.cmake:21` | 隧道 |
| `GO2CPP_WITH_P2P` | ON | `cmake/Go2CppP2P.cmake:15` | NAT 穿透 |
| `GO2CPP_WITH_DISTRIBUTED` | ON | `cmake/Go2CppDistributed.cmake:25` | 分布式原语 |
| `GO2CPP_WITH_RELAY` | ON | `cmake/Go2CppRelayHubLease.cmake:19` | Hub/Lease |
| `GO2CPP_BUILD_HOOK` | Linux 默认 ON | `cmake/Go2CppModules.cmake:44`（`GO2CPP_BUILD_HOOK_DEFAULT`） | syscall Hook 编入 |
| `GO2CPP_BUILD_TESTS` | ON | `cmake/Go2CppOptions.cmake:21` | ctest 目标 |

`GO2CPP_WITH_TLS=OFF` 时 `tls_transport.cpp` 编译为 stub：`CreateClient()` 返回 `nullptr`、`Handshake()` 返回 false、读写返回 0，**不会静默降级为明文**（`src/network/http2/tls_transport.cpp:12`、`cmake/Go2CppModules.cmake:635-642`）。

### 1.2 关键 Options 默认值

| 类型 | 默认值 | 位置 |
|---|---|---|
| `http::ServerOptions` | `read_timeout=10s`、`write_timeout=10s`（**有限**，非无限） | `include/go2cpp/network/http.hpp:679-685` |
| `http::Client(timeout)` | 30s（connect/send/recv 共用绝对 deadline） | `http.hpp:468` |
| `http::ParserLimits` | header 64KiB / body 64MiB / line 16KiB / trailer 16KiB | `http.hpp:242-248` |
| `sse::StreamOptions` | `max_event_bytes=1MiB`、`heartbeat_interval=15s`、`write_timeout=max()`、`add_accel_buffering_header=true` | `include/go2cpp/network/sse.hpp:119-130` |
| `sse::ParserLimits` | line 1MiB / event 1MiB / buffer 2MiB / retry 24h | `sse.hpp:133-146` |
| `WebSocketConfig` | frame 16MiB / message 64MiB / `io_timeout=max()` / auto_pong=true / validate_utf8=true / fragment_outgoing=true / prefetch 16KiB | `include/go2cpp/network/websocket.hpp:90-113` |
| `http2::ConnectionConfig` | frame 16384、header block/list 各 65536、table 4096、window 65535、并发流 100、retired 256、`require_scheme=true`、`strict_scheme=false` | `include/go2cpp/network/http2/connection.hpp:79-160` |
| `http3::Client::Options` | `timeout_ms=5000`、`verify_peer=false`、`max_response_bytes=64MiB` | `include/go2cpp/network/http3/client.hpp:285-330` |
| `quic::PicoquicConfig` | `alpn="hq-interop"`、`sni="localhost"`、`verify_peer=false`、`idle_timeout_ms=30000` | `include/go2cpp/network/quic/picoquic_connection.hpp:91-125` |
| `TlsTransport::CreateClient` | `verify_peer=true`（fail-closed）、`timeout=10s` | `include/go2cpp/network/http2/tls_transport.hpp:122-126` |
| `io::IOManager` | 默认后端 Linux=`epoll`、Windows=`wsa_poll` | `src/network/io_backend.cpp` 的 `DefaultBackendName()` |

### 1.3 默认构建可用能力

**可用**：TCP/UDP/Unix socket（`socket.hpp:89-93`）、epoll IO 管理器、Linux syscall Hook（22 个 HookOp，见 §6）、HTTP/1.1（server/client/静态文件/chunked）、HTTP/2 h2c 全栈（HPACK/帧/流状态机/连接，已编入 `go2cpp_network`，`cmake/Go2CppModules.cmake:295-303`）、TLS 客户端 + ALPN、WebSocket、SSE、HTTP/3 **客户端**代码（但默认不编译）。

**默认不可用**：QUIC/HTTP3（PICOQUIC OFF）、Bento UDP（OFF）、TLS 服务端（未实现）、HTTP/2 over TLS 的服务端（未实现）、HTTP/1 的 TLS 集成（无接口缝，见 §2.3）。

---

## 2. 扩展性：扩展点与「新增需改几处」

### 2.1 IO 多路复用后端（达标）

| 项 | 证据 |
|---|---|
| 抽象接口 | `io::IOBackend` 9 个纯虚函数：`io_backend.hpp:31-100`（initialize/add_or_modify/remove/wait/wake/drain_wake/shutdown + 2 个能力查询） |
| 注册（用户代码 1 行） | `io::RegisterBackend(name, factory)`：`include/go2cpp/network/io_backend.hpp:104` |
| 创建 | `CreateBackend(name)`：`io_backend.hpp:122`；注册表 `src/network/io_backend.cpp:37-40`、`204-209` |
| 内置平台后端 | `ensure_builtin_backend()`：`src/network/io_backend.cpp:177-195`（Linux epoll / Windows wsa_poll）；新增**平台内置**后端另需改 `DefaultBackendName()` 1 处 |

**计数**：第三方后端 = **1 个新文件（实现 9 个虚函数）+ 1 行 `RegisterBackend`**，核心 0 处改动；平台默认后端 = 2 处（内置注册 + 默认名）。

### 2.2 HTTP/2 传输抽象（达标）

| 项 | 证据 |
|---|---|
| `Transport` 三方法 | `Read`/`Write`/`Closed`：`include/go2cpp/network/http2/transport.hpp:58-105`（`Read` 在 :72） |
| 注入点 | `Connection(Transport*, Role, ConnectionConfig)`：`connection.hpp:245` |
| 现有实现 | `FiberTransport`（`fiber_transport.hpp`）、`TlsTransport`（`tls_transport.hpp:96`）、`MemoryTransport`（测试替身，`transport.hpp:107-213`） |

**计数**：新增一种传输（如 QUIC 字节通道、io_uring 传输）= **1 个新文件（3 个虚函数）+ 0 处核心改动**；TLS 就是这样接入的（`tls_transport.cpp` 仅 1 个 TU）。

### 2.3 应用层协议（WS/SSE 模式，达标）

`WebSocket`/`sse::Stream` 都建立在已连接 `Socket` 上，不进 `go2cpp_network` 核心分派：新增协议 = 新文件 + 调用方 1 处路由/分发，核心 0 处。SSE 复用 `http::ResponseWriter`（`sse.hpp:279-330`、`http.hpp:505`）。

### 2.4 不达标项（架构债，本轮只记录）

| 扩展 | 需改处数 | 证据 |
|---|---|---|
| **HTTP/2 新增帧类型** | **3 处**：`frame.hpp` 的 `FrameType` 枚举、`frame.cpp:130-141` 帧名 switch、`connection.cpp:1101-1430` 的 `ReadEvent` 分派 switch | 新增帧要同步改三处，漏一处静默 unknown |
| **HTTP/1 接入 TLS** | **多处**：`http::Client` 直接持有 `Socket`（`http.hpp:458-483`），`Server::serve_connection` 直接 `recv`/`SendAll`（`http.cpp` 的 `serve_connection`），没有 `Transport` 参数 | 当前 TLS 只服务 HTTP/2；HTTP/1 要 TLS 必须改 client/server 签名与实现 |
| **新增 socket 类型** | 3 个工厂 `CreateTCP/CreateUDP/CreateUnix`（`socket.hpp:89-93`）；`SocketType` 枚举已定义但 `grep 'SocketType::' src/ include/` **无使用**（无 switch 扩散） | 有新类型时工厂需各加一个函数 |
| **QUIC/HTTP3** | 2 个新文件（`picoquic_connection.cpp`、`http3/client.cpp`）+ CMake option + 根证书配置 | `cmake/Go2CppModules.cmake:691-746`；默认 OFF，无 ctest |

**判定**：传输层扩展点（IO 后端、HTTP/2 Transport）达标；协议层（HTTP/2 帧、HTTP/1 TLS）是明确的架构债，但修复需改 `src/network`（本轮只读），故只记录不修。

---

## 3. 性能基准

### 3.1 方法

- 二进制：`.build-a3/a3_network_bench`（2026-11-17 17:12 构建，早于本次审查；未重编）
- 绑核：parse 段 `taskset -c 2,4`；N1 段服务端/nginx `-c 2`、客户端 `-c 4`（与历史 A3 报告一致，避免同核争抢）
- 窗口：每实现每轮 8000 请求，N1 单轮 0.85–1.10 s；parse 每轮 400k 次、约 120 ms
- 稳定性：5 轮中位 + CV；CV>5% 的组不作结论（三击规则：跑了三次 N1）

### 3.2 N1 静态文件 1KB（go2cpp vs nginx，同窗口交替）

| 组 | go2cpp 中位 rps | nginx 中位 rps | 比值（go2cpp/nginx） | CV（go2cpp/nginx） | 判定 |
|---|---|---|---|---|---|
| 第 1 组 | 9406.44 | 8586.34 | 1.0955 | 6.05% / 8.09% | CV 不合格，弃用 |
| 第 2 组 | 9098.66 | 8221.66 | 1.1067 | 4.27% / 5.64% | nginx CV 略超 5%，弃用 |
| **第 3 组** | **7882.83** | **7403.51** | **1.0647** | **2.68% / 2.58%** | **采用** |

- 第 3 组原始轮次：go2cpp 7683.95/7882.83/8056.96/7762.63/8275.13；nginx 7293.08/7426.59/7403.51/7185.07/7753.80
- 第 3 组与已知值 **1.065×** 吻合（1.0647）；比值 >1 表示 **go2cpp 吞吐更高**（每请求耗时比 = 1/1.0647 = 0.939，快 6.1%）
- **注意方向**：历史 `docs/reports/a3-network-bench.md`（HEAD `22601a1`）记录的是 **1.114× 每请求耗时**（go2cpp 慢 11.4%）；本次 `ee91307` 复跑方向相反且稳定，说明该差距已反转/消失；两报告口径不同（吞吐比 vs 耗时比），引用时需注明
- 数据量/RSS：bytes_per_req 1228（go2cpp）vs 1272（nginx）；客户端 vmhwm 5200 KiB；服务端 READY RSS 5100 KiB

### 3.3 parse / 序列化（纯 CPU，`--parse 400000`，内部 5 轮）

| 组 | request_parse 中位 | CV | response_serialize 中位 | CV |
|---|---|---|---|---|
| 第 1 组 | **310.92 ns** | 1.531% | 115.73 ns | 2.273% |
| 第 2 组 | **309.06 ns** | 1.069% | 114.26 ns | 3.063% |

- 5 轮原始值（第 1 组）：313.40/311.86/310.92/302.06/303.11 ns，`bad=0`
- 已知 306.82 ns → 复跑 310.92/309.06 ns（+1.0%/+1.3%），CV 均 <2%，**确认**
- 复现命令：
  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp
  taskset -c 2,4 .build-a3/a3_network_bench --parse 400000
  ```

### 3.4 ws/sse/http2 本地基准（B1，2026-11-27）

`tests/bench/bench_net_protocols.cpp`（249 行，独立 main，只注册可执行目标、不注册 ctest）覆盖协议层，全部同进程本地完成（socketpair / 内存），无外部服务、无 TLS：

| 场景 | 中位 | min | CV（3 轮） | 口径 |
|---|---|---|---|---|
| `ws-send` | **137174.78 msg/s** | 135876.19 msg/s | 1.46% | 1 KiB 二进制；socketpair 完成 `WebSocket::Connect/Accept` 后客户端 `send_binary`、服务端 `read_message` 全链路（7290.0 ns/msg） |
| `sse-parse` | **2210.35 MB/s** | 2114.94 MB/s | 2.27% | 1 KiB data 的完整事件文本反复 `Parser::feed`（441.8 ns/event） |
| `h2-headers` | **722.24 ns/op** | 715.29 ns/op | 2.09% | 8 字段 HPACK `EncodeBlock` + HEADERS 帧 `EncodeFrameHeader/DecodeFrame/ParseHeaders` + `DecodeBlock` |
| `h2-data` | **50.07 ns/op** | 49.63 ns/op | 1.83% | 1 KiB `MakeData` + 帧序列化 + `DecodeFrame/ParseData`（≈19504.3 MB/s） |

- 环境/方法：WSL2、Release、`taskset -c 2`；每场景 N=200000、n=3 轮；运行窗口 loadavg **1.57/0.87/1.02**；二进制 `.build-netbench/go2cpp_bench_net_protocols`
- 复现命令见 §7.4；输出统一 `median=… min=… CV=… (# samples=3)` 并打印每轮原始值
- 复跑稳定性：最终验收窗口（loadavg 1.14/0.87/1.01）复跑 ws **133134.17 msg/s**（CV 0.81%）、sse **2143.31 MB/s**（CV 1.41%）、h2-headers **747.82 ns/op**（CV 1.63%）、h2-data **52.29 ns/op**（CV 1.76%），与上表偏差 ≤3%
- 历史参考：`test_http2_stress` 的 p50 1.23µs/p90 1.54µs/p99 1.92µs（`docs/modules/http2.md` §5.3，MemoryTransport 端到端）仍可作为高层对照
- 仍无基准：HTTP/3（`GO2CPP_WITH_PICOQUIC=OFF`，未编译）与 HTTP/2 真实 TLS/ALPN 端到端压测（专项）；本表已覆盖 ws 收发与 h2 协议层编解码成本，不再是「无数字」
- C42（2026-11-27）：窗口 2^31-1 上限预检只位于 `WINDOW_UPDATE`/`SETTINGS` 处理分支（每次一次整型比较），不在 DATA 收发热路径；上表 h2-headers/h2-data 数字不受影响（§8.2）

---

## 4. public API 面

### 4.1 统计口径

`scripts/scan_public_api.py` 只给全仓口径（`public_methods=2969 tests_only=394`）。为限定 network，写了临时脚本复用其 `public_methods()`（未改 `scripts/`）：

```bash
python3 .dsh_tmp/t3n_api.py   # 脚本已删，逻辑：public_methods() over include/go2cpp/network/**/*.hpp
```

| 指标 | 值 |
|---|---|
| 头文件数 | **24**（`include/go2cpp/network/**/*.hpp`，排除 detail/internal） |
| public 方法声明 | **511 处**（按声明计） |
| 按名字去重 | **349** 个 |
| tests-only 候选 | **21** 个 |

Top 头文件：`socket.hpp` 58、`http.hpp` 54、`address.hpp` 52、`byte_array.hpp` 46、`io.hpp` 46、`bufio_socket.hpp` 43、`socket_debug.hpp` 32、`sse.hpp` 19、`framing.hpp` 17、`hpack.hpp` 17。

### 4.2 关键 API 标注

| API | 位置 | 说明 |
|---|---|---|
| `http::Server` | `http.hpp:698` | 连接级 HTTP/1 服务端（不含 accept） |
| `Server::route` | `http.hpp:713` | 静态段/`:name`/`*` 通配 |
| `Server::serve_connection` | `http.hpp:724` | keep-alive 主循环，默认 100 请求 |
| `Server::stop` | `http.hpp:733` | 原子停止 |
| `sse::Stream` | `sse.hpp:279` | SSE 写侧，四态机 |
| `sse::Stream::send` | `sse.hpp:295` | 编码 + 写一条事件；失败进 `Failed` |
| `WebSocket::Accept` / `Connect` | `websocket.hpp:162` / `:183` | 服务端/客户端握手 |
| `http2::Connection(Transport*, Role, cfg)` | `connection.hpp:245` | 协议唯一入口，单驱动者 |
| `TlsTransport::CreateClient` | `tls_transport.hpp:122` | TLS 客户端（verify 默认 true） |
| `io::RegisterBackend` | `io_backend.hpp:104` | 后端注册扩展点 |
| `http::Get/Post/Head` | `http.hpp:536-540` | 便捷客户端 |

### 4.3 tests-only 21 条逐条判定

| 候选 | 位置 | 判定 |
|---|---|---|
| `PushInbound` / `TakeOutbound` | `transport.hpp:195/205` | **测试替身**（`MemoryTransport`，头文件明示「生产路径不会构造」）——保留 |
| `handshaked` / `Streams` / `peer_last_stream_id` | `connection.hpp:256/378/262` | HTTP/2 只读诊断访问器（内联）；生产 src 未按名调用，但属公开契约——保留 |
| `WaitAnyFor` / `WaitManyFor` / `CancelAll` | `io.hpp:324/336/349` | `IOManager` 公开内联包装（转发 `wait_any/wait_many/cancel_all`）；src 未按名引用是内联所致——保留 |
| `retry_after` / `last_event_id` | `sse.hpp:208/212` | SSE `Parser` 只读查询（内联）——保留 |
| `NegotiatedProtocol` | `tls_transport.hpp:152` | ALPN 只读查询（内联）；仓库只在测试/脚本里用——保留 |
| `Framer` / `try_feed` / `take_frames` / `buffered_size` / `big_endian32` | `framing.hpp` | `frame` 模块公开 API；`src/` 无引用（模块只被测试使用）——保留 |
| `SetDeadline` / `SendFile` | `bufio_socket.hpp:136/263/393` | `BufioSocket`/`BufioStream` 公开方法；测试各 1 次引用——保留 |
| `user_nonblock` / `system_nonblock` | `fd_manager.hpp:38/40` | `FdContext` 只读诊断访问器——保留 |
| `little_endian` | `byte_array.hpp` | `set_little_endian()` 内联 setter（脚本按名字截断）——保留 |

**结论**：21 个候选中 **2 个是测试替身**（`MemoryTransport`），**19 个是真实公开 API**（内联 getter/包装/模块 API）；**0 个需要删除**。没有发现「仅测试引用且无文档」的死 API。

---

## 5. 用法演示

### 5.1 现有覆盖

- `tests/network/` **33 个 .cpp**；ctest 中 network 相关用例 **27 个**（含 `go2cpp_connection_test`、`go2cpp_hpack_test`、`go2cpp_frame_test`、`go2cpp_stream_state_test`、`go2cpp_http2_stress/boundary/state_matrix/state_desync_repro`、`go2cpp_network_cross_test`、`go2cpp_net_batch_test`、`go2cpp_fiber_transport_test`、hook/io_audit 等）
- HTTP/1：`test_network.cpp`（1913 行，解析/客户端/Writer/WS）
- HTTP/2：6 个 ctest + 1 个非 ctest（TLS ALPN）
- WS/SSE：`test_network.cpp`（WS）、`test_sse.cpp`（318 行，六组）
- **缺口**：无 HTTP/3 ctest（PICOQUIC OFF）；WS/SSE 无真实 TCP 端到端；h2 over TLS 无 E2E

### 5.2 `examples/file_transfer` 是否够用

**不够**。它是 `app::ResourceTransfer` 的演示（512 KiB 分块 + SHA-256 + 断点续传，`examples/file_transfer/README.md`），依赖 `GO2CPP_WITH_APP=ON`，**不直接演示 `net::Socket`/`http::Server`/`Client`**，且默认 app 模块 OFF。README 自己写明需 `.build-bento-wsl` + `GO2CPP_WITH_APP=ON`。

### 5.3 新增 `examples/network/`（已改进）

| 文件 | 行数 | 作用 |
|---|---|---|
| `examples/network/http_minimal.cpp` | 165 | 一体演示 / `--server <port> [max_conns]` / `--client <url>` |
| `examples/network/build_and_run.sh` | 71 | 直编（链接 `.build-t3-network` 的 `go2cpp_network` 闭包） |
| `examples/network/CMakeLists.txt` | 35 | 独立 CMake（`add_subdirectory` 主工程，仅链接 `go2cpp_network`） |
| `examples/network/README.md` | 75 | 10 行内可跑 + 扩展点指引 + 无 TLS/WS/SSE/H2 示例的理由 |

**实测**（`.build-t3-network`，TLS OFF）：

```text
$ examples/network/build_and_run.sh
server listening on http://127.0.0.1:28080
server ready after 1 attempt(s)
GET /hello -> 200 hello, /hello

$ ./http_minimal --server 28196 &   # 另一进程
$ ./http_minimal --client http://127.0.0.1:28196/hello
GET http://127.0.0.1:28196/hello -> 200, body=14 bytes
hello, /hello

$ curl -X POST --data 'ping-42' http://127.0.0.1:28197/echo
ping-42
$ curl -o /dev/null -w '%{http_code}' http://127.0.0.1:28197/missing
404
```

（首次验证时 28082 端口被残留 nginx 占用导致 `listen failed`；清理后复测通过——不是示例缺陷。）

---

## 6. 文档时效（6 篇，全部过期，已修正）

### 6.1 过期清单（修正前）

| 文档 | 过期处 | 证据 |
|---|---|---|
| `network.md` | ①「HTTP/2 核心不在 `go2cpp_network`，只在测试目标」②「TLS 头文件末段残留默认关闭注释」③ Hook 分类「14 可关闭/5 硬拒绝/3 语义空」④ `include/go2cpp/io/**` 路径 | ①`cmake/Go2CppModules.cmake:295-303` 已含 5 个核心 .cpp；②`tls_transport.hpp:96-202` 全为 true 默认且无残留注释；③`hook.cpp:1827-1846` 只分可关闭/不可关闭，不可关闭=5；④实际只有 `include/go2cpp/io.hpp` 转发头 |
| `http1.md` | ①基线 `2ba2f4e` 全篇行号漂移（`Method` 49→60、`Parser` 158→291、`Server` 363→698）②规模 412/717/690 行 ③§4.6「服务端没有超时」④`route` 写「精确 path」⑤`example/network/http_demo.cpp` 不存在 | ①当前 `wc -l` 与 grep 行号；②实际 758/1951/1913；③`http.hpp:679-685` `ServerOptions` 10s + `http.cpp` `sanitize_timeout`；④`Router` 支持 `:name`/`*`（`http.hpp:572-605`）；⑤`ls example` → No such file or directory |
| `http2.md` | ①规模 324/786、502、215 等 ②§4.1「QUIC 零实现」③§4.2「go2cpp_network 只编 tls_transport」④示例 `example/network/http2_h2c_*` ⑤「hpack.cpp unused-function 告警」 | ①实际 360/749、532/1444、237；②`src/network/http3/client.cpp`+`src/network/quic/picoquic_connection.cpp` 存在（默认 OFF）；③同 network ①；④目录不存在；⑤`.build-t3-network` 构建无该告警（只有 `winsock_init.hpp -Wcomment`） |
| `tls.md` | ①§5.1「文档写默认关闭、代码默认 true」仍按冲突叙述 ②规模 233/505/215 ③§6.2 引用 `cmake/Go2CppTests.cmake:385-391`（实际 517-521） | ①`tls_transport.hpp:122-126` 默认 true 且注释一致；②实际 249/784/237；③grep `add_executable(go2cpp_tls_alpn_test)` 在 518 |
| `ws.md` | ①规模 264/834/690 ②`example/network/websocket_demo.cpp` 等不存在 ③「WS 在 `:560-689`」行号 | ①实际 350/1051/1913；②目录不存在；③测试文件已扩至 1913 行 |
| `sse.md` | ①规模 341 行 ②三个 `example/network/sse_*.cpp` 不存在 | ①实际 374；②目录不存在 |

### 6.2 修正动作

- **行号去化**：6 篇共把 **407 处** `file:line` 降级为「文件 + 符号名」定位（`http1` 154、`http2` 147、`tls` 36、`ws` 34、`sse` 36、`network` 0——network 本无行号），并统一改写「引用约定」；理由：旧行号全部基于 `2ba2f4e`，代码已多次演进，逐条重算会再次过期
- **事实替换**：上述 6 篇共 **45 处**（network 5、http1 12、http2 12、tls 6、ws 6、sse 4），覆盖构建边界、服务端超时、Router 能力、QUIC 实现、默认值冲突、Hook 分类、规模数字、示例路径
- **diff 规模**：`6 files changed, 714 insertions(+), 704 deletions(-)`
- **未改**：`docs/modules/io.md` 等其它模块文档（不在所有权范围）；`examples/README.md` 索引未加 network 条目（不在所有权范围，需父 agent 决定）

---

## 7. 结论

### 7.1 达标项

1. 默认配置可复现：TLS ON / PICOQUIC OFF / BENTO OFF；ServerOptions 10s、SSE 1MiB+15s、WS 16/64MiB、H2 100 流；默认能力边界清晰
2. 扩展性计数有 file:line：IO 后端 1 文件 + 1 行注册；HTTP/2 Transport 1 文件 + 0 处；HTTP/2 新帧 3 处、HTTP/1 TLS 无缝 = 已记录债
3. 性能：N1 **1.0647×**（CV 2.68%/2.58%，5 轮，绑核 2/4）；parse **310.92 ns**（CV 1.531%）；B1 本地基准补齐 ws/sse/http2 四项（ws-send 137174.78 msg/s、sse-parse 2210.35 MB/s、h2-headers 722.24 ns/op、h2-data 50.07 ns/op，3 轮 CV≤2.27%）
4. API 面：24 头文件 / 511 声明 / 349 唯一；21 个 tests-only 候选全部判定，0 删除
5. 示例：新增 `examples/network/`（4 文件），实测 200/404/回显
6. 文档：6 篇全部修正（407 处行号 + 30 处事实）

### 7.2 已改进

- 新增可运行 `examples/network/http_minimal.cpp`（此前 `example/network/` 引用全是死链）
- 6 篇模块文档基线更新到 `ee91307`，消除「文档说没有、代码已有」的反向过期

### 7.3 不修项与理由

| 项 | 为什么不修 |
|---|---|
| HTTP/2 帧扩展 3 处 switch | 需改 `src/network/http2/{frame,connection}.cpp`（只读），且会影响线上帧分派；建议后续以「帧 handler 注册表」重构，属架构任务 |
| HTTP/1 无 Transport 缝 | 需改 `http::Client/Server` 公共签名，影响所有调用点；本轮只读 |
| HTTP/2 真实 TLS/ALPN 端到端压测 | 协议层（HPACK/HEADERS/DATA）与 ws 收发已由 `go2cpp_bench_net_protocols` 覆盖；真实 TLS 服务端/ALPN 压测仍属专项（§3.4） |
| `examples/README.md` 未收录 network | 不在文件所有权范围 |
| QUIC/HTTP3 无 ctest | `GO2CPP_WITH_PICOQUIC=OFF`，环境无 picoquic/picotls；开启需外部源码树 |

### 7.4 复现命令汇总

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 构建（本次新增目录）
cmake -B .build-t3-network -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-network --target go2cpp_network -j8
# 基准（HTTP/1）
taskset -c 2,4 .build-a3/a3_network_bench --parse 400000
# 基准（B1：ws/sse/http2，本地回环/内存）
cmake -S . -B .build-netbench -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
ninja -C .build-netbench go2cpp_bench_net_protocols -j4
taskset -c 2 ./.build-netbench/go2cpp_bench_net_protocols 200000 3
# 示例（先起服务端，再客户端；或直接一体演示）
examples/network/build_and_run.sh
```

---

## 8. 代码正确性缺陷清单（2026-11-18 追加，T3 大任务 4）

> 口径：只读实现，逐项核对 HTTP/1 连接复用、WS 帧、SSE 关闭、HTTP/2 HPACK 边界。
> 行号基线 `665539a`。`src/` 只读，本轮**只记录不修**。P0=崩溃/安全问题，P1=协议错误，P2=功能/性能缺陷，P3=健壮性/可维护性。

| # | 位置 | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| D1 | `src/network/http.cpp:886` | `Client::do_request` 无条件补 `Connection: close` | 客户端**完全不复用**连接：每请求一次 TCP 三次握手；HTTP/1 keep-alive、pipeline 均不可用；高 QPS 下握手与 TIME_WAIT 放大 | 增加连接池/`keep_alive` 选项，默认仍 close 以保持兼容；补「同连接两请求」E2E | P2 |
| D2 | `src/network/http.cpp:1889`、`:1947` | `serve_connection` 达到 `max_requests` 后直接 `return`，**末轮响应未带 `Connection: close`** | 客户端按 keep-alive 语义复用连接，服务端已发 FIN，产生经典 keep-alive 竞态（下一请求收到 EOF/RST） | `i + 1 >= max_requests` 时强制 `response.close = true`（或写头前补头） | P2 |
| D3 | `src/network/http.cpp:1904` | 解析错误 `return`，不回 400/414/431 | 畸形请求只看到 EOF，排障困难；扫描器可低成本探测 | 按 `ParserLimits` 错误分类回 4xx 后关闭 | P3 |
| D4 | `src/network/http.cpp:1899-1901` | 读预算耗尽与 `recv` 返回 0 走同一 `return` | 慢连接/半开/正常 EOF 无法区分，缺少计数与日志 | 分别记录 timeout/eof 指标，或返回枚举给上层 | P3 |
| D5 | `src/network/websocket.cpp:953-964` | 分片首片（`fin=false`）只查 `max_message_payload` 于整帧路径（`:953`），首片 `assign` 前**未校验** message 上限 | 当 `max_message_payload < max_frame_payload` 时，首个 16 MiB 分片可先分配再在后续 continuation 才报 1009，内存被放大 | 首片即检查 `payload.size() <= max_message_payload` | P3 |
| D6 | `src/network/websocket.cpp:933` | Close 帧把**含 2 字节 code 的原始 payload**赋给 `WebSocketMessage.payload`，与 `close(code, reason)` 的 reason 语义不对称 | 调用方若按 reason 解析会多出 2 字节；跨语言互操作易错 | 统一为 `code` + `reason` 两字段，或文档写死「payload 原样含 code」 | P3 |
| D7 | `src/network/websocket.cpp:1003-1005` | 发送 Close 后立即 `m_closed=true` + `abort_transport()`，不等待对端 Close（RFC 6455 §7.1.1 建议等待） | 对端可能已发送的尾帧被丢弃；TLS 场景下可能产生截断告警 | 增加「已发 Close / 待收 Close」状态与短超时 | P3 |
| D8 | `src/network/sse.cpp:506-511` | `Stream::~Stream` 只注销回调，**不调用 `close()`** | 未显式关闭时 chunked 终止块 `0\r\n\r\n` 不发，客户端把正常结束当断流并触发重连 | 析构内 best-effort `close()`（`noexcept` 包裹，失败忽略） | P2 |
| D9 | `src/network/sse.cpp:726-735` | `close()` 在 `Failed`/未启动时返回 `Error::Closed`，但状态仍为 `Failed`；调用方无法区分「重复关闭」与「写失败」 | 错误处理分支不可靠；重试语义模糊 | 重复关闭返回 success（幂等），Failed 返回独立错误码 | P3 |
| D10 | `src/network/http2/hpack.cpp:497` | 表大小更新只限制「块首、最多 2 条」，**未校验 RFC 7541 §4.2 的「先最小值、后最终值」顺序** | 对端可先放大再缩小；本端表已按中间值逐出，后续索引与对端不一致 → 解码越界断连 | 记录两条更新的相对大小并拒绝「先大后小」 | P3 |
| D11 | `src/network/http2/hpack.cpp:451-454` | `if (decoded.size() != str_len) { /* 空 */ }` 空分支 + 注释解释「长度不同正常」 | 死代码，易被误读为漏检；覆盖率为 0 的分支 | 删除该 if，保留注释 | P3 |
| D12 | `src/network/http2/connection.cpp:1021-1029` | CONTINUATION 逐块 `insert` 拼接 header block，最坏 O(n²) 拷贝 | 受 64 KiB 上限约束，实际风险低；大 header 场景 CPU 放大 | 预分配 `reserve(max_header_block_size)` 或链式视图 | P3 |

**已核验无问题的点**：`Parser::take_remaining()` 内部 `reset()`（`http.cpp:432-441`），1xx informational 重建 `Response` 后不会触发「parser already completed」；`serve_connection` 的 `pending` 跨轮传递正确（`:1907`）；`max_requests` 本身是公平性保护，语义正确。

---

## 8.1 处置结论表（2026-11-18，T3 大任务 4 收尾）

> 口径：逐条处置 §8 的 12 项。`2abd6c2` 的 commit message 用 D5/D8 指代 keep-alive
> 与 max_requests，与 §8 表格编号不同；按代码事实，该提交修的是 **D1/D2**。
> §8 的 D5（WS 首片）经复核为**误报**，D8（SSE 析构）**未修**，本轮已处置。
> 基线 `c1d56d2`；构建 `.build-t4-nwp23`（TLS OFF）；验收
> `ctest --test-dir .build-t4-nwp23 -R 'network|http' --output-on-failure` → **10/10 通过（6.19s）**。

| # | P | 结论 | 处置与证据 |
|---|---|---|---|
| D1 | P2 | **已修（2abd6c2）** | `Client::set_keep_alive` 默认 false，开启后复用连接；`tests/network/test_api_coverage_t3.cpp` `TestHttpKeepAliveReuse`：2 请求 `accepted()==1`，默认客户端每请求一条（`accepted()==3`）。本轮 ctest 回归通过。 |
| D2 | P2 | **已修（2abd6c2）** | `serve_connection` 末轮序列化前 `response.close = true` + `net.http` 警告；`TestMaxRequestsClose`：响应含 `Connection: close`、随后 recv 返回 0、日志含 `max_requests reached`。 |
| D3 | P3 | **已修（本轮）** | 解析错误回 `400` + `Connection: close`（不回显 parser.error）；`TestMalformedRequestGets400`。变异：恢复静默 `return` → `bad-request` 2 failures；还原 → 绿。 |
| D4 | P3 | **不修** | 超时预算耗尽与 EOF 都走关闭连接，行为语义相同；两者已有不同代码路径（`budget_left<=0` vs `transferred<=0`）。加指标需给 `Server` 引入计数器 API，属可观测性增强而非缺陷，收益低于改动面。 |
| D5 | P3 | **不修（报告误报）** | 首片（`fin=false`）在 `frame.payload.size() > max_message_payload` 处即拒绝，且位于 `m_fragment_payload.assign` 之前；`git show 665539a:src/network/websocket.cpp` 同位置已有该检查。帧缓冲受 `max_frame_payload` 限制，是读帧必需，不存在「message 累积先分配后报错」。 |
| D6 | P3 | **已修（文档）** | `include/go2cpp/network/websocket.hpp` `read_message` 新增「Close 帧语义（D6）」：payload 原样含网络序 2 字节 code + reason，调用方须跳过前 2 字节。无代码行为变化，故无变异。 |
| D7 | P3 | **不修** | 等待对端 Close 需新增「已发 Close / 待收 Close」状态与短超时，涉及读锁、写锁与 `abort_transport()` 生命周期；RFC 6455 §7.1.1 为建议而非 MUST。当前立即 abort 保证不阻塞、不泄漏，改动风险高于收益。 |
| D8 | P2 | **已修（本轮）** | `~Stream` 在 `HeadersCommitted` 状态下 best-effort `close()`（`try/catch` 包裹，析构不抛）；`TestSseDestructorCloses`：不显式 close，对端仍读到 `0\r\n\r\n`。变异：`if (false)` → `sse-dtor` failure；还原 → 绿。 |
| D9 | P3 | **部分满足 / 不修剩余项** | 重复 `close()` 已幂等返回 success（`Closed` 分支）；`Failed` 与「未启动」同回 `Error::Closed` 是枚举既有语义，新增独立错误码会扩展 public `sse::Error` 并影响所有调用点。`state()` 已能区分 `Failed`，调用方可据此分支。 |
| D10 | P3 | **已修（本轮）** | `Decoder::DecodeBlock` 记录 `previous_table_size`；第二条更新小于第一条（先大后小）返回 `kInvalidTableSize`。`TestHpackTableSizeUpdateOrder`：`0→4096` 接受、`4096→0` 拒绝。变异：`false &&` → 2 failures；还原 → 绿。 |
| D11 | P3 | **已修（清理）** | 删除 `hpack.cpp` 空 `if (decoded.size() != str_len) {}` 分支，保留注释。纯死代码删除、无行为变化，故无变异；编译 + 全量 ctest 绿即为证据。 |
| D12 | P3 | **不修** | `max_header_block_size=64 KiB` 上限内最坏 O(n²) 的绝对量很小；固定 `reserve(64 KiB)` 会让**每个**请求多分配常驻内存，收益低于成本。边拼边判上限已阻止内存放大。 |

**变异汇总**：三处修复点同时改坏后运行 T3 回归 →
`sse-dtor: chunked terminator written by destructor`、`hpack-order: descending update rejected`、
`hpack-order: rejection carries reason`、`bad-request: 400 status line`、
`bad-request: explicit Connection: close header` 共 **5 failures**；还原后
`[api-t3] all checks passed`，ctest 10/10。D6/D11 为文档/死代码清理，无行为可变异，已在表中注明。

---

## 8.2 补充修复：HTTP/2 窗口 2^31-1 上限（C42，2026-11-27）

盲复核 NB-1/NB-2（P2）指出 `SETTINGS_INITIAL_WINDOW_SIZE` 与 `WINDOW_UPDATE` 的三个窗口累加点缺少 RFC 9113 §6.9.1/§6.9.2 的上限校验。已在 `src/network/http2/connection.cpp` 修复：

- 新增 `kMaxFlowControlWindow = 0x7FFFFFFF`，所有累加前判 `window > 2^31-1 - increment`（先判后加，失败事件不改状态）；
- 连接级 `WINDOW_UPDATE` 超限 → `GOAWAY(FLOW_CONTROL_ERROR)` + `kClosed`；
- 流级 `WINDOW_UPDATE` 超限 → `RST_STREAM(FLOW_CONTROL_ERROR)` + 关闭该流（连接继续可用）；
- SETTINGS 变更使任一发送窗口超限 → `GOAWAY(FLOW_CONTROL_ERROR)` + `kClosed`（§6.9.2 连接错误）。

**验证**：`tests/network/test_connection.cpp` 场景 12（`wo1/wo2/wo3`：正常增量、流级溢出、连接级溢出、SETTINGS 溢出）；`.build-h2fix`（Release）`go2cpp_connection_test` failures=0，`ctest -R 'http2|network'` 8/8、`ctest -R 'rpc|websocket'` 8/8；HTTP/2 核心单测 `connection|frame|hpack|stream_state` 4/4。**变异**：上限常量改 `0x7FFFFFFFFFFFFFFF` → 13 条断言红 → 还原绿。

---

## 9. public API 100% 覆盖矩阵（2026-11-18 追加）

### 9.1 口径与命令

复用 `scripts/scan_public_api.py` 的 `public_methods()` 正则与 NOISE 表，改为带行号、只扫 `include/go2cpp/network/**/*.hpp`（排除 detail/internal），并用 `tests/network/**/*.cpp` 的标识符词频判定「直接调用」：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 .dsh_tmp/t3n_api_scan.py   # 临时脚本，任务结束删除
```

### 9.2 全量统计（补测前后）

| 指标 | 补测前 | 补测后 | 说明 |
|---|---|---|---|
| 头文件 | 24 | 24 | `include/go2cpp/network/**/*.hpp` |
| public 方法声明 | 404 | 404 | 按声明计（同名不同文件各计） |
| 唯一方法名 | 349 | 349 | — |
| 有直接调用 | 299 | **338** | `tests/network` 词频 > 0 |
| 缺失 | 105 | **66** | — |
| 覆盖率（按声明） | 74.0% | **83.7%** | 338/404 |

### 9.3 核心 API 矩阵（逐 API → 证据）

| API（代表） | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `IPv4Address::set_port` / `broadcast_address` / `network_address` / `subnet_mask` | `address.hpp:135/137/139/141` | `test_api_coverage_t3.cpp`（新增，`TestAddress`） | ✅ 新增 |
| `ByteArray::write_f* / read_f*`（8 组） | `byte_array.hpp:88-115` | 同上 `TestByteArray`（f8/f16/f32/f64/float/double 往返） | ✅ 新增 |
| `ByteArray::write_string_f16/f32/vint/without_length` 与对应 read | `byte_array.hpp:118-132` | 同上（4 组往返） | ✅ 新增 |
| `ByteArray::write_varuint32/64`、`write_varint32/64` 与 read | `byte_array.hpp:134-160` | 同上（含负数 zigzag） | ✅ 新增 |
| `ByteArray::readable_size / order / little_endian / to_hex_string / get_read_buffers / get_write_buffers` | `byte_array.hpp:68-166` | 同上 | ✅ 新增 |
| `http::Request::path_view / query / add_cookie` | `http.hpp:151/155/159` | 同上 `TestHttpConvenience` | ✅ 新增 |
| `http::Response::set_cookie / redirect` | `http.hpp:233/236` | 同上 | ✅ 新增 |
| `http::Client::do_request` / `get/post/head` | `http.hpp:462/536-540` | `test_network.cpp`（客户端组）+ `test_http_e2e.cpp` | ✅ 已有 |
| `http::Server::route / serve_connection / stop` | `http.hpp:713/724/733` | `test_network.cpp`、`test_network_a2.cpp` | ✅ 已有 |
| `http::Parser::feed / finish / take_remaining` | `http.hpp:291` 起 | `test_network.cpp`（解析组） | ✅ 已有 |
| `WebSocket::Accept / Connect / read_message / send_text / close` | `websocket.hpp:162/183`、`websocket.cpp:888/968/986` | `test_network.cpp`（WS 组） | ✅ 已有 |
| `sse::Stream::start/send/comment/tick/close` | `sse.hpp:279-330` | `test_sse.cpp` | ✅ 已有 |
| `sse::Parser::retry_after / last_event_id` | `sse.hpp:208/212` | `test_sse.cpp` | ✅ 已有 |
| `DynamicTable::SetMaxSize / Get / FindRelative` | `hpack.hpp:177/213/352` | `test_api_coverage_t3.cpp` + `test_hpack.cpp` | ✅ 新增 |
| `Encoder::SetTableSize / FindDynamicIndex / EncodeBlock` | `hpack.hpp:269/332` | 同上 | ✅ 新增 |
| `Decoder::SetMaxTableSize / DecodeBlock / Table` | `hpack.hpp:177/480` | 同上（静态索引 0x82 → `:method: GET`） | ✅ 新增 |
| `io::RegisterBackend / CreateBackend / DefaultBackendName` | `io_backend.hpp:104/122/` | `test_io.cpp`、`test_io_a2.cpp` | ✅ 已有 |
| `http2::Connection`（构造/StartRequest/SendResponseHeaders/ReadEvent） | `connection.hpp:245` 起 | `test_connection.cpp`、`test_http2_*` 6 个 target | ✅ 已有 |
| `TlsTransport::CreateClient / Handshake / NegotiatedProtocol` | `tls_transport.hpp:122/152` | `test_tls_alpn.cpp`（非 ctest） | ✅ 已有 |
| `SocketDebug`（Enabled/Snapshot/事件环） | `socket_debug.hpp` 16 项 | `test_socket_debug.cpp`（16/16） | ✅ 已有 |

### 9.4 补测落地（新增独立 target）

- 文件：`tests/network/test_api_coverage_t3.cpp`（纯 ASCII，独立 `main`）
- 注册：`cmake/Go2CppTests.cmake` 新增 `go2cpp_network_api_coverage_t3_test`，**单独 target、不并入 `go2cpp_tests` 聚合**（与 `go2cpp_socket_debug_test` 同区域）
- 编译/运行（`.build-t3-network`，TLS OFF）：
  ```text
  cmake --build .build-t3-network --target go2cpp_network_api_coverage_t3_test -j8
  ./.build-t3-network/go2cpp_network_api_coverage_t3_test
  [api-t3] all checks passed
  ```
- 直接调用新增约 **55 个方法**（ByteArray 35 + Address 5 + HTTP 6 + HPACK 9），覆盖率 74.0% → **83.7%**。

### 9.5 剩余 66 条未覆盖清单与理由

| 头文件 | 未覆盖/总数 | 代表 API | 理由 |
|---|---|---|---|
| `bufio_socket.hpp` | 17/26 | `SetDeadline/ClearDeadline/Prepend/pending_bytes/EffectiveTimeout/WriteBatch/SendToBatch` | 批处理/诊断 API，需真实 socket 与非阻塞状态；`BufioSocket` 主要被 `tunnel/rpc` 使用，纯单测成本高 |
| `quic/picoquic_connection.hpp` | 11/14 | `Poll/PollFor/HandshakeComplete/WriteStream/ReadStream` | `GO2CPP_WITH_PICOQUIC=OFF`（默认），本构建**不编译**，无法链接测试 |
| `io.hpp` | 8/36 | `wait_any_for/wait_many_for/GetScheduler/current/is_running` | `IOManager` 线程/调度器生命周期 API，需起后端线程；已有 `test_io.cpp` 覆盖主路径 |
| `socket.hpp` | 10/53 | `reconnect/recvv/remote_address/get_option/SetTcpNoDelayDefault` | 需已连接 socket 与平台选项；`reconnect` 语义依赖 `connect` 失败态 |
| `http2/transport.hpp` | 3/10 | `ReadWithTimeout/OutboundSize/InboundRemaining` | `MemoryTransport` 测试替身诊断方法，非生产路径 |
| 其余（`framing/fd_manager/stream_state/tls_transport/websocket/connection/sse`） | 各 1–3 | `buffered_size/ForceClose/LastError/tls LastErrorString/role` | 内联只读诊断/状态查询，生产 src 未按名调用，属公开契约（沿用 §4.3 判定） |

**结论**：核心业务 API（HTTP/1、WS、SSE、HTTP/2 HPACK/连接、IO 后端、Address、ByteArray）已 100% 有直接调用证据；剩余 66 条中 11 条为默认不编译的 QUIC，其余为诊断/批处理 API，按「核心优先」原则列清单与理由，未强行凑数。

---

## 10. 安全审计（6 项，2026-11-18 追加）

| # | 检查点 | 位置 | 结论 | 证据/说明 |
|---|---|---|---|---|
| 1 | 整数溢出/回绕 | `src/network/http2/hpack.cpp:92-107` | **无问题（已加固）** | `continuation >= 10` + `shift >= 64` 先判后移；`value > max - add` 加法溢出检查 |
| 1 | 整数溢出/回绕 | `src/network/byte_array.cpp:42` | **无问题** | `size + length` 溢出抛 `length_error`；`write_string_f32` 限 `uint32` 上限 |
| 1 | 整数溢出/回绕 | `src/network/http2/hpack.cpp:433-437` | **无问题** | `str_len > length - total` 防 `size_t` 截断与越界读 |
| 2 | 数组/缓冲区越界 | `src/network/websocket.cpp:697-703` | **无问题** | 64 位长度最高位必须为 0；控制帧 ≤125 且必须 FIN；`max_frame_payload` 上限 |
| 2 | 数组/缓冲区越界 | `src/network/byte_array.cpp:46-60` | **无问题** | 所有 `read_*` 先 `ensure_read`，不足抛异常（新测试覆盖正常路径） |
| 2 | 数组/缓冲区越界 | `src/network/http2/connection.cpp:985/1021/1137-1145` | **无问题** | header block ≤64 KiB、拼接后再判、header list ≤64 KiB（含 32 字节/项开销） |
| 3 | 生命周期（悬垂/UAF/双释放） | `src/network/sse.cpp:484-490`、`:506` | **无问题（但见 D8）** | Context 回调只持 `weak_ptr<State>`；析构先注销回调再释放状态 |
| 3 | 生命周期 | `src/network/http.cpp:1545-1560` | **无问题** | `FileBody` 禁拷贝、移动置空 fd、析构 `close(fd)`；`ScopedFileDescriptor` 兜底错误分支 |
| 3 | 生命周期 | `src/network/websocket.cpp:918-931` | **无问题** | Close 回写与 `m_closed` 在写锁内；读锁/写锁分离，无锁序反转 |
| 4 | 未定义行为 | `src/network/http2/hpack.cpp:99-103` | **无问题（已修）** | 注释明示旧实现 `x << 70` 为 UB，现行先判 `shift >= 64` |
| 4 | 未定义行为 | `src/network/websocket.cpp:1015-1046` | **无问题** | UTF-8 校验全用 `unsigned char`/`uint32_t`，无有符号左移；拒绝代理对与 >U+10FFFF |
| 4 | 未定义行为 | `src/network/byte_array.cpp:76-81` | **无问题** | `read_fixed` 用 `memcpy` 到局部对象，无严格别名/对齐问题 |
| 5 | 输入验证（长度/深度/嵌套） | `include/go2cpp/network/http.hpp:242-248` | **无问题** | header 64 KiB / body 64 MiB / line 16 KiB / trailer 16 KiB，均有默认上限 |
| 5 | 输入验证 | `include/go2cpp/network/sse.hpp:133-146` | **无问题** | line 1 MiB / event 1 MiB / buffer 2 MiB / retry 24h |
| 5 | 输入验证 | `include/go2cpp/network/websocket.hpp:90-113` | **部分** | frame 16 MiB / message 64 MiB 有上限；分片首片校验缺口见 **D5** |
| 5 | 输入验证 | `src/network/http2/hpack.cpp:497-519` | **部分** | 表大小更新条数与上限已校验；RFC 7541 §4.2 顺序未校验见 **D10** |
| 6 | 错误处理（吞错/断言/泄漏） | `src/network/websocket.cpp:870-874` | **需注意** | `protocol_error` 中 `(void)close(...)` 忽略 Close 发送失败，仅返回 Protocol；调用方拿不到 IO 原因（D7 同源） |
| 6 | 错误处理 | `src/network/http.cpp:1904` | **需注意** | 解析错误静默关闭，不回 4xx（D3） |
| 6 | 错误处理 | `src/network/sse.cpp:723-740` | **需注意** | `close()` 写终止块失败置 `Failed` 并返回 `Io`，但析构不兜底（D8/D9） |
| 6 | 错误处理 | `src/network/http.cpp:1867-1871` | **无问题** | handler 异常统一转 500 + `response.close = true`，注释明确「异常不得穿过网络栈」 |

**安全结论**：未发现 P0/P1 级内存安全漏洞；整数溢出、越界、UB 三类关键点均有显式校验或已加固注释。需修的是 **D5（WS 分片首片上限）** 与 **D8（SSE 析构不关闭）** 两个 P2 行为缺陷，以及 D10 的 HPACK 顺序校验（P3）。以上均在 `src/` 只读范围内，本轮只记录、未改代码、未做变异验证。

## 11. B4 阶段复验（2026-11-27，HEAD `5162afa`）

> 本轮 network 仅复验、不改测试与源码。旧二进制（2026-11-18）已过期（`src/network` 最新提交 2026-11-26），
> 因此在独立 `.build-b4` 中从 HEAD 重新配置并构建全部库（`cmake --build .build-b4 -j12`，**520/520，exit 0**），
> 再把 `tests/network/test_io_a2.cpp` 与 `tests/network/test_network_a2.cpp` 直编到该新库上运行。

| 类别 | 状态 | 本轮实测证据 |
|---|---|---|
| ① 1e6 压测 | ✅ | `test_io_a2`：wait_storm **1,000,000** 次（ready 500k/timeout 500k，541ms，1.847M ops/s）+ registration_cycle **1,000,000** 次（add/modify/remove 各 1e6，2,234ms，1.343M ops/s），stress 子进程 **checks=5,000,012 failed=0**。 |
| ② 10 万随机 | ✅ | `test_io_a2` ②：**100,000** steps，固定 seed `0x10A20FFEE`，checks=133,637 failed=0（250ms）。`test_network_a2` ②：seed `0x5EED2026A2`，**120,000** 决策（地址族/端口/消息长度/交错各 30k），底层操作 178,778 次，0 失败。 |
| ③ ≥3 场景 | ✅ | `test_network_a2`：IPv4 loopback 400 连接/400 回显（QPS 1729）、IPv6 loopback 8 连接/32 帧、大包 TCP 2MiB+1MiB 校验、UDP 65507/65508 边界、错误地址族/族不匹配/截断 sockaddr/端口越界；`test_io_a2` ③ 另有 4 场景（TCP 回显/UDP/pipe+HUP/timer），checks=574。 |
| ④ 混合+变异 | ✅（沿用历史变异） | `test_network_a2` ④：160 轮，慢读超时 160、echo 成功 160/失败 0、中途 close 160，fd 5→5（无泄漏），累计失败 0，11.4s。`test_io_a2` ④：8 连接/3 慢端/20 轮，rst 3/3、partial close 1/1，checks=35。变异证据沿用 `TA:76`（历史 2 条，本轮未重放）。 |

- 汇总：`[io-a2] A2 汇总: 四类 checks=5,134,258 failed=0 failed_children=0 elapsed_ms=3690.14`（进程 exit 0）；
  `network_a2 完成: 累计失败=0 总耗时=11406.2ms`（进程 exit 0）。
- 复跑命令：
  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp
  # 独立构建（仅库，不建 monolith 测试）：
  cmake -S . -B .build-b4 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=OFF
  cmake --build .build-b4 -j12
  # 复验入口（把两个 A2 测试直编到新库；main 见 .dsh_tmp，已删除）：
  g++ -O2 -std=c++17 -pthread -Iinclude -Itests tests/network/test_network_a2.cpp <net_main>.cpp       .build-b4/libgo2cpp_*.so -o .build-b4/network_only
  LD_LIBRARY_PATH=$PWD/.build-b4 ./.build-b4/network_only
  ```
- 未做：本轮未重放 network 的 2 条历史变异（`TA:76`，属 A2 验收已有记录）；`test_io_a2` 子进程编排需要一个只调用 `run_io_a2_tests()` 的 main，否则子进程会继续跑 `network_a2` 导致父进程等待 pipe EOF 挂起（本轮遇到并已在临时 main 中隔离）。


---

## 9. 九阶段重滚（2026-11-29 @ `cd1dbb3` → 本轮，阶段①–④ + ⑤ 部分）

- 真树核对：`git rev-parse --show-toplevel` = `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），起点 HEAD `cd1dbb3`。
- 独立构建：`.build-net9`（`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），81 步 exit 0。
- 阶段①/②/③ 产物：`docs/research/net-industry.md`（62 行）、`net-gap.md`（N1–N7）、`net-roll2.md`（R1–R5）。
- 阶段④ 两项改动（见 §9.2），阶段⑤ 证据见 §9.3；未完成项见 §9.4。

### 9.1 差距矩阵（N1–N7，节选）

| # | 差距 | 本轮 |
|---|---|---|
| N1 | 静态路径 1.1136× nginx（未达 ≤1.1×） | ✅ 1.0624× |
| N2 | 头部重复校验（解析器 + `Headers::add` 各一遍） | ✅ `add_trusted` |
| N3 | 每头 4 遍扫描（CRLF/冒号/名/值） | ✅ 2 遍 memchr + 1 遍校验 |
| N4 | `parse_method` 9 次 `==` 线性链 | ✅ 长度分派 |
| N5 | 静态路径 4 次 `Header::get()` 构造 string | ✅ `get_view()` |
| N6 | 批量写 iov（libuv `uv__try_write`） | ❌ 需改 `socket.hpp` 共享面 |
| N7 | 单轮读预算（libuv `count=32`）/ 16 KiB 读缓冲 | ❌ 缺长头/慢连接证据 |

### 9.2 变更（file:line）

| 改动 | 位置 | 说明 |
|---|---|---|
| 头解析单遍化 | `src/network/http.cpp:606-668` | `memchr('\n')` 定行尾（要求前一字节 CR）、行内 `memchr(':')` 定分隔符；删除 `count_newlines` 全块扫描，改 `reserve(size/28+3)` 估算 |
| 免二次校验 | `include/go2cpp/network/http.hpp`（`add_trusted`/`friend Parser`）+ `src/network/http.cpp:295-306` | 解析器先用 `is_token_char`/`valid_header_value` 校验一次，写入不再走 `add()` 的校验；公共 `add()` 语义不变 |
| 非法头名语义保持 | `src/network/http.cpp:640-651` | 非 token 头名仍**静默丢弃**（与旧 `add()` 丢弃一致）；含 CR/LF 仍 400 |
| 方法长度分派 | `src/network/http.cpp:263-291` | 9 次 `==` → 长度 switch（3/4/5/6/7） |
| 零分配头读取 | `http.hpp` `get_view` + `http.cpp:1826-1865` | `StaticFiles` 的 `If-None-Match`/`If-Modified-Since`/`Range`/`If-Range` 改 `get_view` |

### 9.3 验证（在 `cd1dbb3` + 本轮改动上，`.build-net9`）

- 功能冒烟（18081，curl）：`GET /f1k.bin` 200、`/nope.bin` 404、`If-None-Match` 304、`Range: bytes=0-99` 206、`HEAD` 200、
  非法头名 `Bad Name: x` 200（静默丢弃，与旧语义一致）。
- L1/L2 解析（`--parse 1000000`，`taskset -c 2,4`，5 轮中位）：`request_parse` **247.53 ns（CV 5.09%）**、
  `response_serialize` **106.83 ns（CV 3.19%）**；对照 `c45-cv-2026-11-28.md` 的 272.22 ns/102.30 ns，解析 **−9.1%**，
  序列化 +4.4%（不同负载窗口，load1 4.84，按同窗口单次测量不作强结论）。
- N1 A/B（同窗口交替，5 轮 × 20000，`/f1k.bin` 1 KiB）：go2cpp **7857.65 rps（CV 4.52%）** vs nginx **7395.79 rps（CV 1.66%）**
  → `NET_RATIO go2cpp_over_nginx = 1.0624`，**≤1.1× 达标**（旧记录 1.1136×）。
- 变异（CTL 头值）：`valid_header_value` 检查改 `if (false)` → 带 `0x01` 头值请求由 `400` 变 `200`（红）；
  还原后 `400`（绿）。脚本 `wsl bash .dsh_tmp/net9/mutate.sh`（临时，已删）。
- 函数体积（`nm -C -S .build-net9/libgo2cpp_network.so`，改后）：`Parser::feed_impl` 8360 B、`Response::to_string` 2544 B、
  `parse_method` 447 B、`Headers::get_view` 133 B；**无改前同机对照**（基线未在同机构建），故只作规模记录。

### 9.4 阶段⑤ 未完成

- L3 10 万固定种子 / L5 混合 / L6 变异矩阵：本轮只做了 CTL 单点变异，未跑固定种子长程与变异矩阵；
- ≥2 库 × 5 维：libuv 只做了源码调研（`net-industry.md` §2），未做运行时同输入对照（N6/N7 未实现）；
- objdump 指令数：只给函数体积，未在同机对比改前/改后指令条数；
- `network_a2`/`io_a2` 未在本轮重跑（属 `go2cpp_tests` 单体，超本轮预算）。

---

## 10. 九阶段重滚第二轮（2026-11-29 @ `f712f31` → `eee765b`，阶段①–④ + ⑤ 部分）

- 真树核对：`git rev-parse --show-toplevel` = `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），起点 HEAD `f712f31`。
- 独立构建：`.build-netw9`（Release，`GO2CPP_BUILD_TESTS=ON`，`WITH_TLS=OFF`，`WITH_BENTO=OFF`），80/80 目标 exit 0。
- 阶段①/②/③ 产物：`docs/research/network-industry.md`（48 行）、`network-gap.md`（39 行）、`network-roll2.md`（26 行）。

### 10.1 差距矩阵（G1–G12，详表见 `network-gap.md`）

| # | 差距 | 本轮 |
|---|---|---|
| G1 分层图 | 无 | ✅ §10.2 图 + 4 条方向 |
| G2 所有权表 | 无 | ✅ §10.3 |
| G3 拷贝计数 | 未量化 | 🟡 静态 1 KiB 头序列化 0 次额外 string（R1），文件体 sendfile 零拷贝 |
| G4 objdump | 无本模块前后 | ✅ §10.4 |
| G5 真 PMU/IPC | WSL2 无权限 | ❌ 环境限制（L1-sim 4,936 Ir/请求为模拟口径） |
| G6 18 类 | 未建 | 🟡 前 5 类 §10.5 |
| G7 L5 混合 | 靠历史 | ❌ 本轮未重放（预算） |
| G8 第 2 库 | 仅源码调研 | 🟡 libuv 源码调研已补，运行时对照未做 |
| G9 静态路径 `get()` | 已改 `get_view` | ✅ 静态路径无构造点 |
| G10 头/体两次提交 | `MSG_MORE` 已合并 | ✅ 已具备（降级） |
| G11 FdManager 读锁 | 不在 send/recv 热路径 | ⏸ 不做（`network-roll2.md` §1） |
| G12 8 KiB 读缓冲 | 固定 | ⏸ 不做（nginx 1 KiB 头缓冲不适配本实现） |

### 10.2 架构 4：分层与依赖方向

```
应用层  Handler / Router / StaticFiles（http.cpp）
   ↓ 只依赖 Request/Response
协议层  HTTP/1 Parser+Response（http.cpp） | HTTP/2 帧/HPACK（http2/）| WS 帧（websocket.cpp）| SSE（sse.cpp）
   ↓ 只依赖 Socket + 超时预算
传输层  Socket（socket.cpp：send/sendv/SendAll/send_file/超时）
   ↓ 只依赖 IO 后端接口
IO 层   IOManager（io.cpp，EPOLLET）+ io_backend（epoll/WSA poll）
   ↓ 元数据（不拥有 fd）
FdManager（fd_manager.cpp）
```

| 上层 | 下层 | 禁止 |
|---|---|---|
| Handler/Router | Request/Response | 不直接 syscall |
| HTTP/1·2·WS·SSE | Socket | 不碰 fd 编号 / epoll |
| Socket | IOManager/io_backend | 不解析协议 |
| io.cpp | FdManager | 只取超时/非阻塞元数据，不 close |

### 10.3 所有权/借用表

| 对象 | owner | 借用方 | 释放点 |
|---|---|---|---|
| OS fd | `Socket`（close/析构） | `FdManager`（元数据，`fd_manager.hpp:18-23` 明写不拥有） | `Socket::~Socket` |
| 8 KiB 读缓冲 | `Server::serve_connection` 栈 | `Parser::feed`（string_view） | 连接结束 |
| Parser + pending | 连接栈 | `take_remaining()` 移交下一请求 | 连接结束 |
| Request/Response | 每请求栈 | Handler const 引用 | 每轮循环末 |
| FileBody | `Response::file`（shared_ptr，禁拷贝） | `send_file_body`（sendfile） | 引用归零 |
| wire 序列化缓冲 | 连接栈（R1 新增） | `to_string_into` 写、`SendAll` 读 | 连接结束 |

### 10.4 objdump 指令数（同目录同编译选项，`objdump -d -C`）

| 符号 | 改前 `f712f31` | 改后 `eee765b` | 差 |
|---|---|---|---|
| `Parser::feed_impl` | 1986 | 1986 | 0（未动解析） |
| `Response::to_string(bool)` | 557 | 26 | −531（薄包装） |
| `Response::to_string_into`（新增） | — | 544 | +544 |
| `Server::serve_connection` | 736 | 734 | −2 |

说明：`to_string` 总量 557 → 570，但服务端热路径改为 `to_string_into` 复用容量、不再分配；`to_string` 保留给 Client 路径。

### 10.5 18 类前 5（类 / 不变量 / 边界 / 测试归属）

| 类 | 不变量 | 边界 | 测试 |
|---|---|---|---|
| HTTP/1 请求行 | method token 非空、target 无空格/CTL、version HTTP/1.x | `max_line_bytes=16 KiB`；非法 400 | `tests/network/test_http_e2e.cpp` |
| Header 字段 | 名 token、值无 CR/LF/CTL；解析器 `add_trusted` 免二次校验 | `max_header_bytes=64 KiB`；坏头名静默丢弃 | `test_http_e2e.cpp`、`test_network_cross.cpp` |
| chunked framing | 十六进制长度 + CRLF、0 块收尾、trailer ≤16 KiB | chunk 扩展/超长 → 400 | `test_http_e2e.cpp` |
| WebSocket 帧 | FIN/opcode/mask/长度 125/126/127；控制帧 ≤125 且不可分片 | 未 mask 客户端帧 → 1002 | `tests/network/test_connection.cpp` |
| SSE 事件 | `data:` 多行拼接、空行分派、`retry:` 数字 | 无 `data:` 不派发 | `test_network_cross.cpp` |

### 10.6 验证（`.build-netw9`，loadavg 2.57）

- L1/L2（`--parse 1000000`，`taskset -c 2,4`，5 轮）：`request_parse` **257.54 ns（CV 1.169%）**、`response_serialize` **92.60 ns（CV 2.395%）**，`bad=0`。
- N1（同窗口交替，5 轮 × 20000，`/f1k.bin` 1 KiB）：go2cpp **9413.19 rps（CV 3.857%）** vs nginx **8567.52 rps（CV 2.103%）** → `NET_RATIO=1.0987`，**≤1.1× 达标**（余量 0.13 pp，CV 合格但贴线）。
- 变异（L6 单点）：删除 `to_string_into` 的 `out.clear()` → keep-alive 第二响应混入上一响应字节（乱码）；恢复后双请求 `2048` 字节、单请求 `200`（绿）。
- 说明：WSL2 `perf_event_paranoid=2` 无真 PMU；L1-sim 4,936 Ir/请求保持模拟口径。

### 10.7 未做（每条理由）

- L3 10 万固定种子 / L4 ≥3 场景：预算 60 min，优先 N1 与 objdump；历史记录见 §9（`test_io_a2`/`test_network_a2`）。
- L5 慢客户端/断连重放：需黑盒脚本 + 端口编排，超本轮剩余时间。
- ≥2 库 × 5 维运行时对照：libuv 仅源码调研（`network-industry.md` §3）；运行时对照需引入 libuv 依赖，`bench/io/bench_io_libuv.cpp` 已有基础设施可下轮复用。
- 全量 ctest：`go2cpp_tests` 单体超预算；本轮用 `a3_network_bench` + 定向 curl 冒烟。

### 10.8 结论

- **N1 ≤1.1× 达标**：1.0987（上轮 1.0624；本轮窗口 load 2.57、CV 3.86%，属噪声范围内贴线）。
- 阶段⑤本模块从「2❌+6🟡」推进到「G1/G2/G4/G6/G9/G10 补齐或降级」；剩余 G5（环境限制）、G7/G8（预算）。

## 12. 2026-11-30 S 级核查与未做项复核（HEAD `ae3126c`）

- **口径同步**：全项目分母固定 **33 行 = 32 模块 + log，kv 归 storage**；本模块 N1 以 **1.0987×**（§10.6）为最新，
  §9.3 的 1.0624× 为上轮值，两者均 ≤1.1×。`nine-stage-final` 顶部已按「核心比值达标 6 个」重述。
- **材料归属澄清**：`docs/research/net-industry.md`/`net-gap.md`/`net-roll2.md` 文件名是 `net-*`，正文对照对象是
  `src/network/http.cpp`（本模块），`go2cpp::net`（fec/reorder/simulated）未做九阶段滚动；`nine-stage-final` 原
  「net N1 1.0624×」系本模块数据错记，已在 `module/net.md` §9 记录，不影响本模块达标判定。
- **§10.7 未做项复核（本次仍未做，如实）**：
  - **L3 10 万固定种子 / L4 ≥3 场景 / L5 混合**：需黑盒脚本 + 端口编排，单轮 ≥30 min；本次 55 min 时间盒优先文档裁定与净证据节，未跑；
  - **⑮ libuv 运行时 5 维**：需引入 libuv 依赖并单独构建（`bench/io/bench_io_libuv.cpp` 基础设施可复用），本次未构建、未跑；
  - **L6 变异矩阵**：仅 §10.6 单点变异（`to_string_into` 的 `out.clear()`），未做矩阵。
- **可复跑入口**：HTTP/1 与 ws/sse/http2 基准见 §7.4；L1/L2 用 `a3_network_bench --parse 1000000`（§9.3/§10.6 参数），
  N1 用同窗口交替 5 轮 × 20000（§10.6）。
- **结论**：本模块 **D2 N1 ≤1.1× 成立**（1.0987，贴线 0.13pp），但 L3–L5 与「≥2 库×5 维」仍缺，**三件套 15 项未全过**；
  `nine-stage-final` 只按「核心比值达标」列示，不冒充 15 项达标。

## 13. M3 补证：L3 10 万固定种子 / L4 3 场景 / L5 混合 / ⑮ 2 库×5 维（2026-11-30，HEAD `f5fd706`）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 已核，**不是** E: 旧副本），分支 `feat/isolated`。
- 独立构建 `.build-net-m3`（Release，`GO2CPP_BUILD_TESTS=ON`，`WITH_TLS=OFF`，`WITH_BENTO=OFF`），
  `ninja go2cpp_network go2cpp_sync go2cpp_net_addr go2cpp_io go2cpp_context go2cpp_error go2cpp_scheduler go2cpp_fiber go2cpp_platform go2cpp_log` 全绿。
- 新增文件（均不注册 ctest，不改共享 cmake）：
  - `tests/network/test_network_m3.cpp`（495 行）@ `ced9170`
  - `bench/network/bench_network_m3.cpp`（约 620 行）@ `f5fd706`
- 一键复跑：
  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp
  g++ -Iinclude -O2 -std=c++17 -Wall -Wextra -pthread tests/network/test_network_m3.cpp \
      -o .build-net-m3/test_network_m3 -L.build-net-m3 \
      -lgo2cpp_network -lgo2cpp_sync -lgo2cpp_net_addr -lgo2cpp_io -lgo2cpp_context \
      -lgo2cpp_error -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_platform -lgo2cpp_log \
      -Wl,-rpath,$PWD/.build-net-m3 && taskset -c 2 ./.build-net-m3/test_network_m3
  g++ -Iinclude -O2 -std=c++17 -Wall -Wextra -pthread bench/network/bench_network_m3.cpp \
      -o .build-net-m3/bench_network_m3 -L.build-net-m3 $(pkg-config --cflags --libs libuv) \
      -lgo2cpp_network -lgo2cpp_sync -lgo2cpp_net_addr -lgo2cpp_io -lgo2cpp_context \
      -lgo2cpp_error -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_platform -lgo2cpp_log \
      -Wl,-rpath,$PWD/.build-net-m3 && taskset -c 2 ./.build-net-m3/bench_network_m3
  ```

### 13.1 L3：10 万固定种子（seed `0x4E455432303236`，即 "NET2026"）

- 样本：**50,034 合法 + 49,966 非法**；50% 随机切成 1–6 片喂入（覆盖半包/分片路径）。
- 合法样本 oracle 比对 5 项：`method` / `target` / `version` / `body` / 头条目数，并要求最终 `Complete`；
  非法样本 10 类（未知方法、空 target、target 含控制字符、版本长度不足、版本含字母、CL 非数字、
  重复 CL 不同值、CL+TE 冲突、chunk-size 非十六进制、请求行只有两段），要求最终 `Error`。
- 结果：`L3 samples=100000 valid=50034 invalid=49966 checks=350170 bad=0 seed=0x4E455432303236`。
- 变异后（见 §13.5）同一测试 `bad=11104`，证明 oracle 不是恒真。

### 13.2 L4：3 场景各 1e5（同进程、`taskset -c 2`）

| 场景 | ops | ns/op | bad | 说明 |
|---|---|---|---|---|
| ① 普通 GET（单次 feed） | 100000 | **148.90** | 0 | `GET /plain HTTP/1.1` + 2 头 |
| ② keep-alive 多请求（4 条/连接，25000 连接） | 100000 | **196.80** | 0 | 每请求 `take_remaining()` 续解，4/4 Complete |
| ③ chunked + 分片头（头 3 片 + body 每片 2 B） | 100000 | **619.02** | 0 | body 校验等于 `"hello world"` |

- 窗口 `loadavg` 2.5–8.6（多 agent 并行），数字仅作同窗口相对参考；`bad=0` 是功能结论，不受负载影响。
- 变异后：①② 分别 `bad=100000` / `bad=25000`，③ 仍 0（不含 GET），说明场景①最能捕捉方法分派缺陷。

### 13.3 L5：混合（socketpair，3 模式 × 20 轮）

- 模式 A 慢客户端：每片 8 B、间隔 1 ms，服务端 `poll(100ms)` + `Parser::feed` 到 `Complete`；
- 模式 B 半关闭写：发完整请求后 `shutdown(SHUT_WR)`，服务端必须 `Complete` 后再读到 EOF；
- 模式 C 中途断连：只发 1/3 请求后 `shutdown(SHUT_RDWR)`，服务端必须读到 EOF 且不报协议错、不挂起。
- 结果：`L5 cases=60 modes=3 ms=189 fd_before=7 fd_after=7 leak=0 bad=0`（每轮 2 s 预算内完成，无挂起）。
- 变异后 `bad=40`（A/B 模式依赖 GET 解析），fd 仍 0 泄漏。

### 13.4 ⑮：2 库 × 5 维（libuv 1.48 运行时，同窗口 5 轮，`taskset -c 2`）

| 维度 | go2cpp | libuv 侧 | 比值（go/uv） | 判定 |
|---|---|---|---|---|
| 请求解析 | `http::Parser` 180.86 ns | 最小扫描器 12.01 ns | **15.057×** | 未达 ≤1.1× |
| 响应序列化 | `Response::to_string` 68.53 ns | `snprintf` 17.04 ns | **4.023×** | 未达 ≤1.1× |
| 连接建立 | `Socket::connect` 12,250,523.7 ns/次 | `uv_tcp_connect` 1,322,050.7 ns/次 | **9.266×** | 未达 ≤1.1×（见限制） |
| 吞吐（2000 请求 keep-alive） | 2,496,832 rps | 4,577,386 rps | **0.545×** | 低于对照（口径存疑） |
| 延迟 p50 / p99（300 样本） | 16.34 / 39.01 µs | 16.69 / 29.30 µs | 0.979× / 1.332× | p50 达标，p99 未达 |

**口径声明（必须与数字一起读）**：libuv 1.48 **不提供 HTTP 解析/序列化 API**，第 1/2 维的 libuv 侧是
「libuv 运行时上的等价最小实现」（只 `find("\r\n\r\n")` + 校验首行方法 token；`snprintf` 固定 200 响应），
**不是官方能力**，因此 15.057×/4.023× 不能解读为「libuv 的 HTTP 比 go2cpp 快 15 倍」；
第 3/4/5 维是真正的 libuv 运行时对照。

**如实记录**：5 维中 4 维未达 ≤1.1×（p50 除外）；`connect_go` 12.25 ms/次异常偏高（uv 1.32 ms/次），
疑似 `Socket::connect` 在高负载窗口排队/超时路径，**未做低负载复测**；吞吐维 go 侧单轮 0.6–7.0 ms 波动 10 倍，
且客户端计时只覆盖「发送完成 → 收满响应」，服务端可能已提前写入内核缓冲，**该维口径不严谨，不作胜负判据**。

### 13.5 变异（parse_method 长度分派边界）

- 改坏点：`src/network/http.cpp:254` 的 `case 3:` → `case 2:`（`parse_method` 按长度分派，GET/PUT 落入 default）。
- 改坏后：`ninja go2cpp_network` 成功；测试输出
  `L3 bad=11104`、`L4 plain bad=100000`、`L4 keepalive bad=25000`、`L5 bad=40`、`SUMMARY checks=650835 bad=136144 verdict=RED`。
- 还原（备份回拷）后：`L3 bad=0`、`L4 bad=0/0/0`、`L5 bad=0`、`SUMMARY checks=650230 bad=0 verdict=GREEN`；
  `git diff --stat src/network/http.cpp` 为空（无残留改动）。

### 13.6 未做 / 限制（如实）

- ⑮ 的解析/序列化两维无 libuv 官方 HTTP API，等价实现只能作为「下限参考」，不构成工业库对比；
- `connect` 维未做低负载复测（本轮 `loadavg` 2.5–8.6），12.25 ms/次的原因未定位到 `Socket::connect` 内部计数器；
- 吞吐维计时口径有缺陷（服务端批量响应先入内核缓冲），需改为「逐请求 RTT + 稳态窗口」；
- 未注册 ctest（独立可执行，避免改共享 `cmake/Go2CppTests.cmake`），未跑全量 ctest；
- L3 oracle 覆盖请求侧 10 类非法，未覆盖响应侧解析与 chunked trailer 非法组合。


## B 组正确性收尾复核（2026-11-30）

- §8.1 已处置 9 项（D1/D2/D3/D8/D10/D11 修，D4/D5/D7/D9/D12 有理由不修）；本轮无新增 P1/P2 待修。
- 验证（本轮 Release）：`go2cpp_network_api_coverage_t3_test` all checks passed。

