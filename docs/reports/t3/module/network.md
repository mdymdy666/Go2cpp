# T3 模块审查：network（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated` / `ee91307`（审查基线；工作期间 HEAD 前进到 `15e933a`，
  该提交只改 `docs/longrun/`，`src/network`、`include/go2cpp/network` 无改动）
- **审查时间**：2026-11-17 18:05–18:40（Asia/Shanghai）
- **构建**：`.build-t3-network`（`cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），本次新增；基准复用 `.build-a3/a3_network_bench`
- **只读范围**：`src/network/**`、`include/go2cpp/network/**` 未改动（`git status` 可证）
- **写入范围**：本报告、`docs/modules/{network,http1,http2,tls,ws,sse}.md`、`examples/network/`（新建）

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标** | TLS 默认 ON；PICOQUIC/BENTO/APP 默认 OFF；HTTP/1 服务端 10s 超时；HTTP/2 核心已编入 `go2cpp_network` |
| 2 | 扩展性 | **部分达标** | IO 后端/HTTP2 Transport 新增 = 1 文件 + 0–1 处注册；HTTP/2 新帧类型 3 处、HTTP/1 无 Transport 缝 = 架构债 |
| 3 | 性能 | **达标（有理由缺项）** | N1 静态 1.0647×（CV 2.68%/2.58%，5 轮）；parse 310.92ns（CV 1.53%）；ws/sse/http2 无基准（理由见 §3.4） |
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

### 3.4 无基准的协议（ws/sse/http2）

| 协议 | 状态 | 理由 |
|---|---|---|
| WebSocket | **无基准** | `tests/bench/` 无 ws bench target；`tests/network/bench_net_batch.cpp` 只测 socket 批量收发，不含帧编解码；要测得先补 `a3_network_bench --ws`（需新代码，超出本轮只读范围） |
| SSE | **无基准** | 同上；`bench_tls.cpp` 是 TLS 吞吐，不含 SSE 编码/心跳；现有 `test_sse.cpp` 只断言正确性 |
| HTTP/2 | **无端到端基准** | 有 `test_http2_stress` 的延迟数字（p50 1.23µs、p90 1.54µs、p99 1.92µs，见 `docs/modules/http2.md` §5.3，2026-10-26 基线），但那是 `MemoryTransport` 纯协议、非真实 socket；真实 h2 闭环需 TLS/ALPN 服务端，环境无 nghttpd |
| HTTP/3 | **无** | `GO2CPP_WITH_PICOQUIC=OFF`，连编译都没有 |

结论：本模块唯一有可复现基准的是 HTTP/1 静态/解析段；其余协议**没有可比数字**，按「无基准」如实记录，不编造。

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
3. 性能：N1 **1.0647×**（CV 2.68%/2.58%，5 轮，绑核 2/4）；parse **310.92 ns**（CV 1.531%）；ws/sse/http2 无基准有明确理由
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
| WS/SSE/HTTP2 无基准 | 需新增 `tests/bench` 目标（只读范围外），且 H2 真实基准需 TLS 服务端 |
| `examples/README.md` 未收录 network | 不在文件所有权范围 |
| QUIC/HTTP3 无 ctest | `GO2CPP_WITH_PICOQUIC=OFF`，环境无 picoquic/picotls；开启需外部源码树 |

### 7.4 复现命令汇总

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 构建（本次新增目录）
cmake -B .build-t3-network -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-network --target go2cpp_network -j8
# 基准
taskset -c 2,4 .build-a3/a3_network_bench --parse 400000
# 示例（先起服务端，再客户端；或直接一体演示）
examples/network/build_and_run.sh
```
