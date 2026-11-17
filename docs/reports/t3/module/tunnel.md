# tunnel 模块三阶段审查（大任务 3 · 重做版）

> **审查对象**：`src/tunnel/`（8 个实现文件，6,138 行）与 `include/go2cpp/tunnel/`（5 个头文件，2,002 行）。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支 / HEAD**：`feat/isolated` / `5086302`。
> **独立构建**：`.build-t3-tunnel`（`cmake -B .build-t3-tunnel -G Ninja -DCMAKE_BUILD_TYPE=Release
> -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），59 个构建步骤全部成功；
> 另构建 `tunnel_server`/`tunnel_client` 两个入口用于端到端演示。
> **代码所有权**：`src/tunnel/` 与 `include/go2cpp/tunnel/` **只读**；本次未改代码、未 commit。
> 可改范围仅本报告、`docs/modules/tunnel.md`、`examples/tunnel/`（未新建，见 §5.2）。

## 0. 结论摘要

| # | 项 | 结论 | 关键数字 / 证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标**：默认 ON、默认配置即可匿名发布路径模式 URL | `Go2CppTunnel.cmake:21` 默认 ON；7443/8443；token 空=无鉴权；raw 默认开、阈值 1 MiB |
| 2 | 扩展性 | **达标**：2 种通道、2 种路由、控制帧队列解耦 | 新增通道类型 23 处 / 7 文件；新增控制帧 3 处（队列层 0 改动）；新增路由 5 处代码 + 1 处文档 |
| 3 | 性能 | **达标**：有基准且可复跑 | 单连接 1951.28 MiB/s（1.39×）、4 并发 3818.75（1.46×）、p50 1.470 ms；测试 5,500,897 checks / 48.63 s |
| 4 | public API | **达标**：无真实 tests-only 泄漏；85 个 public 方法声明 | 脚本 97 行 / 74 唯一名 → 剔除构造等 12 行 = 85；tests-only 候选 2 条，均保留 |
| 5 | 用法演示 | **已改进**：测试覆盖充分；`examples/tunnel/` 不新建，文档命令块实测通过 | 23 个已接入用例 + mux_session 62 checks；演示命令 14 ms 返回 200 |
| 6 | 文档时效 | **已改进**：`docs/modules/tunnel.md` 修正 14 处 | 292 → 335 行；协议表补 11/12、参数表补齐、实测数字更新 |
| 7 | 结论 | **达标 + 已改进** | 不修项均给出理由（§7.2） |

---

## 1. 默认配置：CMake option + 两个 Config 默认值

### 1.1 构建开关与默认产物

| 证据 | 内容 |
|---|---|
| `cmake/Go2CppTunnel.cmake:21` | `option(GO2CPP_WITH_TUNNEL "Build the public tunnel module (tunnel-server/client)" ON)`——**默认 ON** |
| `cmake/Go2CppTunnel.cmake:23-25` | `OFF` 时打印 `tunnel: OFF (GO2CPP_WITH_TUNNEL=OFF)` 并 `return()` |
| `cmake/Go2CppTunnel.cmake:28-33` | 依赖 `go2cpp_frame` / `go2cpp_relay_pipe`，缺失直接 `FATAL_ERROR` |
| `cmake/Go2CppTunnel.cmake:36-45` | 静态库 `go2cpp_tunnel`（tunnel 5 文件 + bento crypto/x25519/backoff + metrics.cpp） |
| `cmake/Go2CppTunnel.cmake:74` / `:79` | `tunnel_server` / `tunnel_client`，输出名 `tunnel-server` / `tunnel-client` |
| `cmake/Go2CppTunnel.cmake:93` / `:104` / `:116` | 测试 `go2cpp_tunnel_test`、`go2cpp_mux_session_test`、基准 `bench_tunnel` |
| 本次 configure 日志 | `-- tunnel: ON (go2cpp_tunnel, tunnel-server/client, test=tunnel, bench=bench_tunnel)` |

默认构建即可得到库 + 两个命令行入口；`GO2CPP_BUILD_TESTS=ON` 时再得到 2 个测试目标与 1 个基准目标。
即**默认可用能力 = 不打开任何额外选项就能部署服务端/客户端**。

### 1.2 `TunnelServerConfig` 默认值（`include/go2cpp/tunnel/server.hpp:63-96`）

| 字段 | 默认值 | 行号 | 说明 |
|---|---|---|---|
| `control_host` | `0.0.0.0` | :65 | 控制端口监听地址 |
| `control_port` | `7443` | :67 | 客户端连入端口 |
| `public_host` | `0.0.0.0` | :69 | 公网 HTTP 监听地址 |
| `public_port` | `8443` | :71 | 浏览器访问端口 |
| `display_host` | 空（自动探测） | :73 | URL 展示 host |
| `domain` | 空 | :75 | 空 = 路径前缀路由；非空 = 子域名路由 |
| `token` | 空 | :77 | 空 = 不鉴权 |
| `max_streams_per_tunnel` | `256` | :79 | mux 流 + raw 流共用上限 |
| `recv_queue_cap` | `8 MiB` | :81 | 每 mux 流接收队列 |
| `idle_timeout_ms` | `90000` | :83 | 无入站帧判死 |
| `ping_interval_ms` | `15000` | :85 | 心跳间隔 |
| `strip_prefix` | `true` | :87 | 路径模式剥前缀 |
| `with_checksum` | `false` | :89 | 帧尾 CRC（两端一致） |
| `accept_timeout_ms` | `500` | :91 | accept 切片，影响 Stop 响应 |
| `drain_timeout_ms` | `5000` | :93 | 优雅关闭等待上限 |
| `raw_bind_timeout_ms` | `10000` | :95 | raw 数据连接回拨等待上限 |

### 1.3 `TunnelClientConfig` 默认值（`include/go2cpp/tunnel/client.hpp:52-87`）

| 字段 | 默认值 | 行号 |
|---|---|---|
| `server_host` / `server_port` | `127.0.0.1` / `7443` | :54 / :56 |
| `local_host` / `local_port` | `127.0.0.1` / `8080` | :58 / :60 |
| `subdomain` / `token` | 空 / 空（服务端随机分配 / 不鉴权） | :62 / :64 |
| `dial_timeout_ms` | `5000` | :66 |
| `reconnect_min_ms` / `reconnect_max_ms` | `500` / `15000` | :68 / :69 |
| `recv_queue_cap` | `8 MiB` | :71 |
| `idle_timeout_ms` / `ping_interval_ms` | `90000` / `15000` | :73 / :74 |
| `max_local_streams` | `128` | :76 |
| `with_checksum` | `false` | :78 |
| `hello_timeout_ms` | `10000` | :80 |
| `data_conns` | `0`（全部走控制连接） | :82-84 |
| `reconnect_jitter` | `0.2`（±20%） | :86 |

### 1.4 默认可用能力（代码路径）

- **默认匿名可发布**：`TunnelServer` 构造函数只在 `token` 非空时置 `m_auth_required = true`
  （`src/tunnel/server.cpp:543-548`）；无 token 时发全零挑战、不校验 tag
  （`src/tunnel/server.cpp:886-915`）。因此默认配置无需任何鉴权材料即可上线。
- **默认路径模式**：`scheme = m_config.domain.empty() ? "path" : "host"`
  （`src/tunnel/server.cpp:1097`），公网 URL 为 `http://<display_host>:8443/<子域名>/`
  （`src/tunnel/server.cpp:1582-1599`）。
- **默认 raw 数据通道**：`RawStreamEnabledFromEnv()` 在环境变量未设/为空时返回 `true`
  （`src/tunnel/protocol.cpp:655-671`）；阈值默认 `1024*1024`
  （`src/tunnel/protocol.cpp:673-691`），`ShouldUseRawStream` 对 `content_length > 1 MiB`
  返回 true（`:693-708`）。即**不配任何环境变量，大 body 自动走 per-stream 裸 TCP**。
- **默认观测**：`/__tunnel__/status` 在路由之前返回 JSON（`src/tunnel/server.cpp:1185-1191`）。

### 1.5 默认配置实测

用默认 Config（仅覆盖端口为内核分配 + `display_host`）的两个测试栈覆盖端到端：
`tests/tunnel/test_tunnel.cpp:609-649` 的 `StartStack` 只改端口/`display_host`/token 等必要项，
其余 idle/recv/max_streams/checksum 全部走默认；5,500,897 checks 全过（§3.3）。

---

## 2. 扩展性：通道类型 / 控制帧队列 / 路由

### 2.1 通道类型：2 种

| 通道 | 实现 | 关键行号 | 适用 |
|---|---|---|---|
| **MuxSession（帧化多路复用）** | `MuxSession` + `MuxStream`，12B 帧头按 `stream_id` 复用 | `mux.hpp:215`（MuxSession）、`mux.hpp:140`（MuxStream）、`protocol.hpp:98`（`kOpen=3`） | ≤1 MiB 请求、控制帧、握手 |
| **per-stream raw（裸 TCP）** | `kOpenRaw=11` / `kRawBind=12`，绑定后两端 `splice(2)`，无帧头 | `protocol.hpp:106-107`、`server.cpp:1454`（ServeRawStream）、`server.cpp:1538`（BindRawStream）、`client.cpp:795`（RelayRawStream） | 大 body（默认 >1 MiB） |

### 2.2 新增一种通道类型要改几处：以 per-stream raw 为模板 = **23 处 / 7 文件**

| 层 | 处数 | 证据（file:line） |
|---|---|---|
| 协议 | 8 | `protocol.hpp:106`、`:107`（帧类型）；`:113-116`（flags bit1）；`:119-126`（开关声明）；`:128-135`（阈值声明）；`protocol.cpp:655`（开关实现）；`:673`（阈值实现）；`:693`（选路） |
| mux | 5 | `mux.hpp:269-272`（OnRawOpen + setter）；`:288`（SendOpenRaw 声明）；`mux.cpp:684`（实现）；`:1006`（kOpenRaw 分发）；`:1026`（kRawBind 丢弃分支） |
| 服务端 | 6 | `server.hpp:95`（raw_bind_timeout_ms）；`server.cpp:1035`（raw 数据连接握手）；`:1335`（按大小分流）；`:1429`（TryAcquireRawSlot）；`:1454`（ServeRawStream）；`:1538`（BindRawStream） |
| 客户端 | 4 | `client.cpp:361`（HELLO flags）；`:379`（set_on_raw_open）；`:415`（kRawBind 写出）；`:795`（RelayRawStream） |
| 测试 | +3 个用例 | `tests/tunnel/test_tunnel.cpp:1079`（ACK 后裸字节不被预读）、`:1140`（raw 空闲超时）、`:1719`（RAW_BIND 超时 504） |

结论：通道类型是**显式分层**的（协议/mux/服务端/客户端各一层），新增第三种约需
**23 处代码、跨 7 个文件、外加 3 个测试**；没有隐式插件注册表，改动量可预期但不低。

### 2.3 控制帧队列（`src/tunnel/mux_aux.hpp`，模块内部头）

- 结构：`MuxSessionAux`（mutex + cv + `deque<MuxControlFrame>` + sender 线程 + stop 标志）
  ——`mux_aux.hpp:54-65`；队列上限 `kMaxControlFrames = 1024`——`:69`。
- 入队：`QueueControlFrame`（`:91-92`，实现 `mux.cpp:224-250`）；满则返回 false（不阻塞）。
- 发送线程：`ControlSendLoop`（`:99`，实现 `mux.cpp:252-...`），由 `MuxSession::Start`
  创建（`mux.cpp:605`）；会话构造登记（`mux.cpp:554`）、析构注销（`mux.cpp:175`）。
- 现用调用点：CLOSE 入队 `mux.cpp:938`；PONG 入队 `mux.cpp:504` / `:1082`。
- **新增一种控制帧只需 3 处**：`protocol.hpp:95` 的 `FrameType` 加值、`mux.cpp` 的
  `Dispatch` 加 case、业务点调 `QueueControlFrame`；`mux_aux.hpp` **0 改动**。
  这是本模块扩展性最好的部分：PONG/CLOSE 不占接收线程，慢写不会拖死整条会话
  （`mux_aux.hpp:15-25` 记录了 30 s 写超时导致整会话停摆的原始故障）。

### 2.4 路由：2 种（`src/tunnel/server.cpp`）

| 路由 | 触发 | 行号 |
|---|---|---|
| 路径前缀 | 首段 `/<sub>/` 且 `Lookup(sub)` 命中；`strip_prefix` 决定是否剥掉 | `:1190-1215` |
| Host 子域名 | `Host: <sub>.<domain>`；非本域 404、本域未注册 502 | `:1216-1260` |
| 兜底 | 未命中：`/` 索引页，其它 404；已知隧道离线 502 | `:1262-1275` |

**新增第三种路由（如 header/端口映射）= 5 处代码 + 1 处文档**：
`RouteResult`（`:496-504`）、`HandlePublic` 路由块（`:1188-1260`）、`scheme` 选择（`:1097`）、
`BuildPublicUrl`（`:1582-1599`）、`TunnelSnapshot::scheme` 与状态页（`server.hpp:110`）；
另需改 `docs/modules/tunnel.md` §2/§4 的路由说明。

### 2.5 扩展性计数汇总

| 扩展动作 | 处数 | 文件数 |
|---|---|---|
| 新增通道类型（raw 模板） | 23 | 7 |
| 新增控制帧类型 | 3 | 2（protocol.hpp + mux.cpp） |
| 新增路由模式 | 5（+1 文档） | 2（server.cpp + server.hpp） |

---

## 3. 性能

### 3.1 基准存在性：**有基准**

- `tests/tunnel/bench_tunnel.cpp`：直连 vs 隧道、单连接 8 MiB×64、4 并发 8 MiB×16、
  96 次 64 KiB POST 延迟、5 轮中位/CV、完整性校验。
- **未注册 ctest**：`cmake/Go2CppTunnel.cmake:116-118` 明确注释「不注册 ctest（8 MiB 往返、
  耗时且随机器负载变化），需要时手动 `ninja bench_tunnel && ./bench_tunnel`」。
- 测试内另有性能用例：`tests/tunnel/test_tunnel.cpp:970`（5 轮×40 次 p50/CV）、
  `:1797`（A2-1 100 万次编解码）、`:1830`（A2-2 10 万次随机编解码）。

### 3.2 本次实测（2026-11-17，HEAD `5086302`，Release，WSL2 8 核）

命令：

```bash
cd /UserData/CodexWorkSpace/Go2cpp/.build-t3-tunnel
/usr/bin/time -f 'wall=%es' ./bench_tunnel 5 4
```

| 指标 | 直连 | 隧道 | 比值 / 备注 |
|---|---|---|---|
| 单连接吞吐（5 轮中位） | 2707.03 MiB/s | **1951.28 MiB/s** | **1.39×**；隧道 CV 8.03% |
| 4 并发吞吐（5 轮中位） | 5583.78 MiB/s | **3818.75 MiB/s** | **1.46×**；隧道 CV 4.61% |
| 64 KiB POST p50 | 0.322 ms | **1.470 ms** | 4.57×（含每次建连） |
| 64 KiB POST p99 | 0.730 ms | **2.414 ms** | 3.31× |
| 完整性 | — | 1472 请求 / 10,750,001,152 B | **0 failures** |
| 全程耗时 | — | **3.70 s** | 含 5 轮吞吐 + 4 并发 + 延迟 |

> 8 MiB body > 1 MiB 阈值，吞吐数字走 **per-stream raw**（splice）；64 KiB POST
> 走 mux 帧化路径。两条路径的代价被分别量化。

### 3.3 测试时序（5,500,897 checks 的构成）

命令与结果：

```bash
./go2cpp_tunnel_test    # wall=48.63s maxrss=44108KB
./go2cpp_mux_session_test  # wall=0.13s maxrss=5928KB
```

| 目标 | checks | failures | 耗时 |
|---|---|---|---|
| `go2cpp_tunnel_test` | **5,500,897** | **0** | **48.63 s** |
| `go2cpp_mux_session_test` | **62** | **0** | **0.13 s** |

5,500,897 的构成：A2-1 100 万次 DATA 编解码 × 5 条校验 = 5,000,000；
A2-2 10 万次随机编解码 × 5 = 500,000 + 截断分支 196；
其余约 **700 条**为功能/端到端断言（`test_tunnel.cpp:1797-1867` 的循环计数，
不是 550 万个独立功能断言）。48.63 s 主要来自 raw 空闲/绑定超时、重连、并发等真实等待用例。

### 3.4 结论

有基准、可复跑、数字可解释：**吞吐开销 1.39×（单连接）/ 1.46×（4 并发）**，
延迟绝对值 1.5 ms 量级；相对历史 M17（1.27× / 2385 MiB/s）本次机器偏低但同量级
（本次直连基线也更高），不构成回归。**达标**。

---

## 4. public API 面

### 4.1 统计口径与总数

全仓脚本基线（`python3 scripts/scan_public_api.py --max 400`）：

```text
public_methods=2969 tests_only=394
```

tunnel 限定（复用同一 `public_methods` 状态机与 NOISE/长度过滤，仅遍历
`include/go2cpp/tunnel/*.hpp`）：

| 口径 | 数字 |
|---|---|
| 原始命中行 | **97** |
| 唯一方法名 | **74** |
| 剔除构造函数 / 删除拷贝 / `lock` 误报 | 12 行（client 2、mux 3、net 5、server 2） |
| **public 方法声明（净）** | **85**（client 11、mux 32、net 29、server 13） |
| 补 `struct` 默认 public 的 `IoResult::ok()`（`net.hpp:56`） | **86** |
| 唯一方法名（净） | **64** |

> 说明：脚本只识别显式 `public:` 区段，故 `struct` 的默认 public 方法（仅 `IoResult::ok()`）
> 会被漏掉；protocol.hpp 是自由函数，不计入「方法」。

### 4.2 tests-only 候选逐条判定（脚本判据：`src/tunnel` 引用 0 次、tests >0）

| 候选 | 位置 | tests 引用 | 判定 | 理由 |
|---|---|---|---|---|
| `valid` | `net.hpp:268` `TcpListener::valid()` | 360（全仓同名） | **保留** | 内联状态查询（`IsValidSocket`），零 ABI/运行时成本；监听有效性的公共契约 |
| `peer_closed` | `mux.hpp:157` `MuxStream::peer_closed()` | 4 | **保留** | 半关闭语义的观测 API，内联；测试用它断言 CLOSE 后状态。生产未读不等于泄漏 |

**无真实 tests-only 泄漏**：两条都是公共类型的只读状态方法，且均为头文件内联。

### 4.3 private 候选逐条判定（在 public 区、但形态像实现细节）

| 候选 | 位置 | 生产引用 | 判定 | 理由 |
|---|---|---|---|---|
| `MuxSession::AllocateStreamId` | `mux.hpp:279` | `server.cpp:1475` | **保留 public** | server/client 分 TU 调用；`friend` 化需改两个实现文件 |
| `MuxSession::SendOpenRaw` | `mux.hpp:288` | `server.cpp:1483` | **保留 public** | 同上；raw 协议的唯一提交点 |
| `MuxSession::DetachConn` | `mux.hpp:299` | `server.cpp:1056` | **保留 public** | 注释已限定「仅未 Start 连接」；跨 TU 移交所有权 |
| `MuxSession::SendPayload` | `mux.hpp:302` | server/client + 测试夹具 | **保留 public** | 测试直接驱动 HELLO 帧（`test_tunnel.cpp:2069`），改 private 需 friend 测试 |
| `MuxSession::SendData` | `mux.hpp:334` | `server.cpp` mux 路径 | **保留 public** | mux 数据面唯一出站提交点 |
| `MuxStream::PushData` / `MarkPeerClosed` | `mux.hpp:179` / `:182` | 仅 `mux.cpp` 内部 | **可 private，但本次不修** | 同 TU 可改 private + `friend MuxSession`；会破坏测试夹具直接构造/驱动流的用法（`test_mux_session.cpp`），收益低 |
| `SocketStream` / `PrefixedStream` / `EofClosingStream` | `net.hpp:289` / `:324` / `:353` | server/client 使用 | **保留 public** | 是 `relay::Stream` 适配层，测试与生产共用 |
| `TunnelServer::PublicUrlFor` / `tunnels` / `BeginDrain` | `server.hpp:164` / `:161` / `:173` | 运维/状态 | **保留 public** | 状态查询与优雅关闭是部署 API |

### 4.4 结论

85 个 public 方法声明对 6.1k 行实现，接口面克制；**没有把 tests-only 私有实现
放上公共头**。唯二可收窄项是 `MuxStream::PushData/MarkPeerClosed`，属于
「低收益 + 需改测试夹具」的洁癖项，**明确不修**（§7.2）。**达标**。

---

## 5. 用法演示

### 5.1 `tests/tunnel` 覆盖

- `test_tunnel.cpp` 定义 24 个用例，`main`（`:2269-2295`）接入 **23 个**：
  协议/子域名/TCP、端到端、Host 路由、鉴权/拒绝、数据连接、重连、并发、性能、
  raw ACK 预读、raw 并发上限、raw 空闲超时、relay 半关/空闲、零字节读、WriteV 边界、
  RAW_BIND 超时 504、A2 编解码压测 ×2、mux 发送阻塞隔离、stream id 唯一性。
- **1 个未接入**：`TestA2Mixed()` 定义在 `test_tunnel.cpp:1868`，但 `main` 未调用
  （`grep -n TestA2Mixed` 只命中定义）——混合场景 0 覆盖。tests 只读，未改；建议后续接入。
- `test_mux_session.cpp`：5 个用例（`:254` 握手双向、`:309` 并发流、`:376` GOAWAY、
  `:405` Shutdown 唤醒、`:442` 生命周期/统计），**62 checks / 0.13 s**。
- 端到端能力覆盖：目录页、状态页 JSON、路径转发、POST 回显、1 MiB 二进制哈希、
  404 透传、鉴权拒绝、raw 大 body、重连；mux_session 侧覆盖 GOAWAY 与关闭唤醒。

### 5.2 `examples/tunnel/`：**不新建**（理由）

`ls examples` 无 `tunnel`（现有 audio_e2e、bounded_queue、concurrency、file_transfer、
kv、logging、media_e2e、minimal、network、rpc、sdl_render）。不新建的理由：

1. **形态不匹配**：tunnel 的最小演示是「服务端进程 + 客户端进程 + 本地 HTTP 后端」三件套，
   而 `examples/` 的 CMake 是单可执行目标；放进 examples 需要为一个示例引入进程管理，
   与其它示例的形态不一致。
2. **已有等价覆盖**：`test_tunnel.cpp` 在同进程内起 server/client/MiniHttpServer，
   覆盖与示例完全相同的调用序列（`StartStack` + `Start` + `WaitOnline` + HTTP 请求），
   且是 CI 可跑的。
3. **挂起风险**：此前端到端示例运行挂起已回退；双进程示例的失败模式（客户端重连、
   端口占用）不适合作为「示例」的默认体验。

**替代**：文档 §4.2/§4.3 的命令块就是可运行的最小演示（本次实测见 §5.3）。

### 5.3 文档命令块实测（60 s 内）

```bash
cd .build-t3-tunnel
python3 -m http.server 18080 --bind 127.0.0.1 &
./tunnel-server --control-port 17443 --public-port 18443 --display-host 127.0.0.1 &
./tunnel-client --server 127.0.0.1:17443 --local 18080 --subdomain shop --quiet &
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18443/shop/
# 实测：status=200 elapsed_ms=14（本机回环；body 为本地目录页）
```

结论：**不新建 examples 不损失用法可验证性**；命令块 14 ms 返回 200。**已改进**。

---

## 6. 文档时效：`docs/modules/tunnel.md` 与代码一致性

### 6.1 过期处与修正（14 处）

| # | 过期内容（旧） | 修正后 | 依据 |
|---|---|---|---|
| 1 | 顶部「默认 ON，**POSIX only**」 | 默认 ON；Linux 用 splice，Windows 回退用户态中继 | `Go2CppTunnel.cmake` 注释「Windows: 已拆门」+ `server.cpp:1519-1526` 回退 |
| 2 | 架构图「每条浏览器连接 = 一条 MuxStream」 | ≤1 MiB 走 MuxStream；更大走 per-stream raw | `ShouldUseRawStream`（`protocol.cpp:693-708`） |
| 3 | §2.1 数据连接「只承载 OPEN/DATA/CLOSE」 | 补 raw 数据连接只承载一个流原始字节；补 raw 段 | `server.cpp:1033-1075` |
| 4 | §2.1 模式表缺 raw | 加 per-stream raw 行 | `protocol.hpp:106-107` |
| 5 | §2.2 复用面缺 splice | 加 SplicePipe 行 | `server.cpp:1524`、`client.cpp:839` |
| 6 | 帧头 flags「HELLO 用 bit0」 | bit0=数据连接，bit1=per-stream raw | `protocol.hpp:112-116` |
| 7 | 协议表止于 type 10 | 补 OPEN_RAW(11) / RAW_BIND(12) | `protocol.hpp:95-108` |
| 8 | 服务端参数表缺 3 项 | 补 `--control-host`/`--public-host`/`--crc` | `server_main.cpp:87-97` |
| 9 | 客户端无参数表 | 补 8 项参数表 | `client_main.cpp:73-87` |
| 10 | §5 限流/背压只写 RelayPipe | 区分 mux 队列与 raw socket 背压 | `server.cpp:1331-1350` |
| 11 | §6「历史快照 2026-11-03 前」 | 改为 2026-11-17 复跑 + 新数字，保留历史注记 | 本次 bench/test 实测 |
| 12 | §7「每流 5 条线程」「8 MiB 队列」写给所有流 | 区分 mux（5 线程/8 MiB）与 raw（1 看门狗/splice） | `client.cpp:840-867` |
| 13 | §8 代码结构缺 3 个文件；测试命令只跑 tunnel | 补 `mux_aux.hpp`、`test_mux_session.cpp`、`bench_tunnel.cpp`；命令加 mux_session/bench | `ls tests/tunnel`、`cmake:104-118` |
| 14 | §6「C++ 测试 153 项检查」 | **5,500,897 checks / 0 失败 / 48.63 s**（含构成说明） | 本次实测 |

修正规模：共 14 处；`git diff --stat docs/modules/tunnel.md` →
**67 insertions(+), 24 deletions(-)**；文件 292 → **335 行**。

### 6.2 发现的只读代码注释问题（未改，所有权外）

| 位置 | 问题 | 建议 |
|---|---|---|
| `include/go2cpp/tunnel/server.hpp:12` | 注释仍写「每浏览器连接 = 一条 MuxStream」 | 应改为「≤1 MiB = MuxStream；更大 = raw」 |
| `include/go2cpp/tunnel/protocol.hpp:131-133` | 注释「Content-Length 缺失一律走 mux」与 `threshold==0` 时「全 raw（含未知长度）」自相矛盾；实现见 `protocol.cpp:701-703` | 改为「除 `GO2CPP_TUNNEL_RAW_THRESHOLD=0` 外，未知长度走 mux」 |

### 6.3 一致性抽查（函数名/默认值/示例）

- 文档中的函数名 `TunnelServer::Start/Stop`、`TunnelClient::Start/WaitOnline`、
  `MuxSession::OpenStream`、`EncodeHello/DecodeHello` 等均能在头文件命中（§4.1 的扫描）。
- 文档服务端输出（`tunnel-server 已启动 / 控制端口 / 公网端口 / 公网地址`）与
  `server_main.cpp:237-257` 一致；客户端输出（`公网 URL / 本地目标`）与
  `client_main.cpp:280-289` 一致。
- metrics 名称与 `server.cpp:559-573`、`client.cpp:59-64` 完全一致。
- 协议载荷顺序（HELLO `ver/flags/sub/local_port/token`）与 `protocol.cpp:257-269` 一致。

---

## 7. 结论

### 7.1 逐项结论

| # | 项 | 结论 |
|---|---|---|
| 1 | 默认配置 | **达标**：默认 ON，默认值自洽且匿名可用；16 个服务端 / 17 个客户端字段全部有据 |
| 2 | 扩展性 | **达标**：通道/控制帧/路由三层扩展点明确，计数可复核 |
| 3 | 性能 | **达标**：有基准，1.39×/1.46× 开销，延迟 1.5 ms 量级，完整性 0 失败 |
| 4 | public API | **达标**：85 声明，无 tests-only 泄漏；2 条候选均保留 |
| 5 | 用法演示 | **已改进**：不建 examples 有明确理由，文档命令块 14 ms 实测通过 |
| 6 | 文档时效 | **已改进**：14 处过期修正，2 处只读注释问题记录在案 |
| 7 | 总结论 | **达标 + 已改进** |

### 7.2 明确不修项与理由

1. **`examples/tunnel/` 不新建**：双进程 + 本地后端的形态与 examples 单目标不符；
   `test_tunnel.cpp` 已同进程覆盖同一调用序列；此前示例挂起已回退（§5.2）。
2. **`MuxStream::PushData/MarkPeerClosed` 不收窄为 private**：同 TU 可改，但会破坏
   测试夹具直接驱动流的用法，且不减少公共 ABI 风险；收益低于改动成本（§4.3）。
3. **`protocol.hpp:131-133` 注释矛盾不修**：`include/` 只读；已在本报告记录，
   建议代码所有者下次触碰该头时修正。
4. **`TestA2Mixed` 未接入 main 不修**：`tests/` 只读；已记录（§5.1），建议接入。
5. **`server.hpp:12` 过期注释不修**：只读；已在 §6.2 记录。

### 7.3 复现命令索引

```bash
# 构建（独立目录，禁止复用其它 agent 的 build）
cmake -B .build-t3-tunnel -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-tunnel --target go2cpp_tunnel_test go2cpp_mux_session_test \
  bench_tunnel tunnel_server tunnel_client -j 8

# 测试（5,500,897 checks / 48.63 s；62 checks / 0.13 s）
.build-t3-tunnel/go2cpp_tunnel_test
.build-t3-tunnel/go2cpp_mux_session_test

# 基准（3.70 s）
.build-t3-tunnel/bench_tunnel 5 4

# public API（全仓基线 2969/394）
python3 scripts/scan_public_api.py --max 400

# 文档 diff
git diff --stat docs/modules/tunnel.md
```
