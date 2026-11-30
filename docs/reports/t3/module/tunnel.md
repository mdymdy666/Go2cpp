# tunnel 模块三阶段审查（大任务 3 · 重做版）

> **审查对象**：`src/tunnel/`（8 个实现文件，6,138 行）与 `include/go2cpp/tunnel/`（5 个头文件，2,002 行）。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支 / HEAD**：`feat/isolated` / `5086302`。
> **独立构建**：`.build-t3-tunnel`（`cmake -B .build-t3-tunnel -G Ninja -DCMAKE_BUILD_TYPE=Release
> -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），59 个构建步骤全部成功；
> 另构建 `tunnel_server`/`tunnel_client` 两个入口用于端到端演示。
> **代码所有权**：`src/tunnel/` 与 `include/go2cpp/tunnel/` **只读**；本次未改代码、未 commit。
> 可改范围仅本报告、`docs/modules/tunnel.md`、`examples/tunnel/`（未新建，见 §5.2）。

> **时效（2026-11-26）**：本文为 2026-11-17 / `5086302` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论摘要

| # | 项 | 结论 | 关键数字 / 证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标**：默认 ON、默认配置即可匿名发布路径模式 URL | `Go2CppTunnel.cmake:21` 默认 ON；7443/8443；token 空=无鉴权；raw 默认开、阈值 1 MiB |
| 2 | 扩展性 | **达标**：2 种通道、2 种路由、控制帧队列解耦 | 新增通道类型 23 处 / 7 文件；新增控制帧 3 处（队列层 0 改动）；新增路由 5 处代码 + 1 处文档 |
| 3 | 性能 | **达标**：有基准且可复跑 | 单连接 1951.28 MiB/s（1.39×）、4 并发 3818.75（1.46×）、p50 1.470 ms；本轮同窗 p50 6.706 vs 直连 0.134 ms（§3.5）；测试 5,500,897 checks / 48.63 s |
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

### 3.5 口径复核：6.80 vs 1.44 ms 的测量条件（R7，2026-11-29）

**原口径溯源**：6.80 ms 来自 `five-dim-acceptance-2026-11-27.md:29`，原始数据在
`module-audit-network-v2.md:58`：同一 `bench_tunnel`（96 次 64 KiB POST p50，**含每次建连**）
在 `5086302`（11-17，历史基线）为 **1.441 ms**、`621f116`（T-04 协程化）**6.758 ms**、
`ebafec1`（HEAD 同源）**6.798 ms**。**同机（同一 WSL2 实例）、同 bench、同指标，但不同窗口
（相隔 10 天）**，且 1.44 是「历史基线」而非同次运行内的直连对照——这是口径缺陷所在。

**同机同窗口重测**（`HEAD f4599c3`，`.build-caliber/cmake/bench_tunnel 5 4`，**`taskset -c 2`**；
一次性运行内直连/隧道交替，p50 为 96 次 64 KiB POST 含建连；主测 `loadavg 1.22`）：

| 指标 | 直连 | 隧道 | 同窗口比值 | 11-17 历史 |
|---|---:|---:|---:|---:|
| 64 KiB POST p50 | **0.131 ms** | **6.656 ms** | **50.8×** | 0.322 / 1.470 = 4.57× |
| 64 KiB POST p99 | 0.250 ms | 6.938 ms | 27.8× | 0.730 / 2.414 = 3.31× |
| 单连接吞吐 | 4757.33 MiB/s | 1718.90 MiB/s | 2.77× | 2707.03 / 1951.28 = 1.39× |
| 4 并发吞吐 | 3829.34 MiB/s | 1622.46 MiB/s | 2.36× | 5583.78 / 3818.75 = 1.46× |
| 完整性 | — | 1472 请求 / 10,750,001,152 B | **0 failures** | 0 failures |

- **三次复测的隧道 p50**：6.656（loadavg 1.22）、6.706（loadavg 3.15）、3.677（loadavg 1.32，
  该轮单连接吞吐 CV 27.47%，属干扰轮，p50 偏低，**不采信**）；两次正常轮 6.66/6.71 与
  `621f116` 的 6.758、`ebafec1` 的 6.798 差 ≤1.5% → **T-04 回归可复现**，不是窗口噪声。
- 同窗口真实延迟增量：本轮 **6.53 ms**（6.656−0.131）vs 历史 **1.15 ms**（1.470−0.322），
  **增量扩大 5.7×**。绝对比值 50× 受本轮直连更快（0.131 vs 0.322）放大，**不应单独引用**；
  有意义的可辩护说法是「隧道额外延迟 6.6 ms，历史同 bench 为 1.2 ms」。

**结论**：原 4.7×（6.80/1.44）是**跨窗口绝对值比**，口径不严谨；**同机同窗口重测确认仍严重超线**
（额外延迟 6.6 ms、增量 5.7×），不可关闭。机制仍指向 `include/go2cpp/tunnel/server.hpp:570-573`
的 2 ms worker poll 上限 × 每请求 2–3 次 park；修复属性能路径，待决策。**coturn/relay 与本题无关**
（tunnel 是 HTTP 反向隧道，同机直连基线即对照；本轮未使用 coturn）。

> 口径边界（如实）：主测 loadavg 1.22；延迟样本 96 次；WSL2 无 `cpufreq` 不可锁频；
> 吞吐绝对值不与 11-17 横比（直连基线本轮高 1.76×，属机器状态）。本轮未改任何代码。

### 3.5.1 修复记录：eventfd 唤醒替代轮询（T-04，2026-11-29，`2b91e4a`）

**根因（代码级）**：`detail::MuxFiberStream::Read`（`include/go2cpp/tunnel/server.hpp:361-403`）
在队列为空时 `FiberRuntime::Sleep(1)` 轮询 `bytes_in()`；协程运行时 worker 以 2 ms `poll`
超时兜底（`include/go2cpp/concurrency/coroutine.hpp:330`），因此每次 park 实际等 1–2 ms，
每请求 2–3 次 park → 固定约 6.5 ms。上文原引用 `server.hpp:570-573` 是旧行号
（FiberRelay 段），真实等待点在 `MuxFiberStream`。

**修复（方案 B：数据到达唤醒，零轮询）**：

- `StreamWake`（`include/go2cpp/tunnel/mux.hpp`）：POSIX `eventfd`；`MuxStream::PushData` /
  `MarkPeerClosed` / `MarkPeerWriteClosed` / `CloseWithCode` 在入队或置位后写一次计数。
  唤醒信号在流锁内拷贝 `shared_ptr`、锁外非阻塞 `write`；fd 生命周期由引用计数串行化，
  无「写已关闭 fd」竞态。
- `MuxFiberStream::Read`：先 `Drain()`、复查状态，再 `WaitFd(fd(), POLLIN, 1000)`；
  数据到达立即唤醒，1000 ms 仅作丢唤醒兜底（批量投递中间帧 `notify=false`，末帧必唤醒）。
- Windows / `eventfd` 创建失败自动退回 1 ms 轮询（`kPollMs=1`），行为与修复前一致。
- **不改 wire、不改 mux 线程模型**；线程模式的 `MuxStream::Read` 仍走条件变量。

**实测**（`.build-tun-poll`，`taskset -c 2 bench_tunnel 5 4`；同一构建先测修复前、后测修复后，
同窗口直连/隧道交替，每轮 96 次 64 KiB POST 含建连）：

| 指标 | 修复前 @`94166f8` | 修复后 @`2b91e4a` | 变化 |
|---|---:|---:|---:|
| 隧道 p50 | 6.838 ms | **0.520 ms** | −92.4% |
| 隧道 p99 | 7.446 ms | **1.077 ms** | −85.5% |
| 直连 p50 / p99 | 0.139 / 0.259 ms | 0.138 / 0.287 ms | 同量级 |
| 延迟增量（隧道−直连） | 6.699 ms | **0.382 ms** | 17.5× |
| 与历史增量 1.15 ms 之比 | 5.8× | **0.33×** | D2 ≤2× 达标 |
| 单连接吞吐 / 4 并发 | 1656 / 1475 MiB/s | 1662 / 1412 MiB/s | 噪声内持平 |
| 完整性 | 1472 请求 / 0 失败 | 1472 请求 / 0 失败 | — |

- 修复后 p50 复测：0.537（loadavg 1.73）、0.493（0.66）、0.491（1.17）、0.520（5 轮主测）。
- **CPU**（`/usr/bin/time -v bench_tunnel 2 4`）：修复版 user 0.11 s / sys 1.93 s；
  2 ms 轮询变异版 user 0.10 s / sys 2.01 s——差异在噪声内，本方案不增加 CPU 占用
  （空闲流不再每秒千次「原子读 + 定时唤醒」）。
- **变异（红→绿）**：`MuxFiberStream` 恢复 2 ms 轮询（`if (false && m_wake...)` + `kPollMs=2`）
  → 隧道 p50 **4.596 ms / p99 11.389 ms**（红）→ 还原 → **0.491 / 0.857 ms**（绿）。
  变异点即修复点（等待机制），不是无关断言。
- **功能回归**：`go2cpp_mux_session_test` **159 checks / 0 failures**；
  `go2cpp_tunnel_test` **5,501,162 checks / 0 failures**（timeout 300，rc=0）。

**口径结论**：按 D2「增量 ≤2× 历史」口径，0.382 ms 为历史 1.15 ms 的 **0.33×，达标**；
严格「隧道 ≤1.1× 直连」口径未达（3.8×，绝对差 0.38 ms，主要来自每请求多两跳回环 TCP
建连与协程调度，不是固定轮询）。**R7 的代码缺陷已修复，可关闭**。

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

---

> **以下三节为 2026-11-18 追加（分支 `feat/isolated`，HEAD `665539a`）**。审查范围：
> `include/go2cpp/tunnel/*.hpp`（2,002 行）、`src/tunnel/mux.cpp`（1,191 行）、
> `src/tunnel/server.cpp` 的 raw/splice 路径（:1407-1564）、`src/tunnel/net.cpp` 的
> `WriteV`/`ShutdownWrite`、以及 `include/go2cpp/relay/splice_pipe.hpp` 的 fd 契约。
> `src/`、`include/` **只读**：本次未改代码、未 commit；缺陷只记录不修（所有权外）。

## 8. 代码正确性缺陷清单（模板 §1）
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| #1 half-close / #2 CLOSE code | P1 | 已修（§8.5，先前） | 先前 |
| #3/#5/#9/#10/#11/#12 | P2 | 已修（§8.5，先前） | 先前 |
| #4 Dispatch 关闭瞬间尾帧 | P2 | 未修（需 PushData 三态 + CLOSE 去重） | — |
| #8 会话级排队上限 / 按流 credit | P1/P2 | 会话级已修（M4）；按流 WINDOW_UPDATE 未做（协议 v2） | 先前 |
| #13 取消路径无条件 Shutdown | P2 | 未修（需 EOF/取消区分 + drain 窗口） | — |
| #14 splice 错误被丢弃 | P3 | 已修（两条路径 WARN） | f7161ae |
| #6/#7 | P3 | 未修（统计偏差/仅 OOM 可触发） | — |


### 8.1 结论

共 15 条：**P1 2 条、P2 10 条、P3 3 条**。核心问题集中在三处：
**(a) mux 流状态机没有真正的 half-close / reset 区分**（P1×2）；
**(b) 流控只有「每流 8 MiB 上限 + 溢出杀流」，没有 credit 窗口**（P2）；
**(c) raw/splice 路径的停止语义不受取消上下文约束**（P2×3）。
splice 的 **fd 生命周期本身无 UAF**（`SplicePipe` 不拥有 fd，调用方以局部
`shared_ptr` 保活到 `Run()` 返回），缺陷在「停止时无条件 `Shutdown`」而非悬垂。

> **收尾更新（2026-11-18，大任务 4）**：§8 表内实为 **14 条**
> （P1×2 + P2×9 + P3×3；§8.1 原文「共 15 条」计数有误，已按实际条目处置）。
> 其中 **6 条已修**（附测试与变异红/绿），**8 条明确不修**并给理由；
> 逐条结论见 **§8.5 处置结论表**。


### 8.2 mux 流状态机（half-close / reset）

| # | P | 位置 | 缺陷 | 影响 | 建议 |
|---|---|---|---|---|---|
| 1 | **P1** | `mux.hpp:198-199`（只有 `m_closed`/`m_eof` 两个原子布尔）、`mux.cpp:466-469`、`mux.cpp:1074` | **无 half-close**：收到对端 `CLOSE` 即置 `m_eof`，此后 `Write` 直接失败；本端没有「已发 FIN 但仍可读」的状态。CLOSE 同时被当成 FIN 与 RST。 | 对端单向关闭后无法再回写响应（HTTP「客户端关请求、等响应」语义无法表达）；现实现靠 `EofClosingStream`（`net.hpp:353-371`）把 EOF 翻译成全关，可能砍断反方向在途响应。 | 区分 `FIN`/`RESET` 两种 CLOSE code；增加 `write_closed` 状态，仅在本端已发 FIN 后拒绝写；补「对端 FIN 后仍能写」用例。 |
| 2 | **P1** | `mux.cpp:1057-1076`（`DecodeClose` 后只用 `close.stream_id`）、`mux.cpp:71-78`、`:505`、`:938` | **CLOSE 的 `code` 被丢弃**：正常关闭（0）、队列溢出（1）、协议错误无法区分；`MuxStream` 不记录关闭原因。 | 上层无法区分优雅收尾与被重置，重试/计费/日志语义丢失；reset 语义事实上不存在。 | 把 `code` 存进 `MuxStream::close_reason()` 并向 `RelayPipe` 暴露；`FailStream` 用独立 code。 |
| 3 | P2 | `mux.cpp:435-439` | 本地 `Close()` 后 `Read` **先判 `m_closed` 再判队列**，队列中已接收数据被直接丢弃。 | 优雅关闭丢最后一段响应；keep-alive 复用下可能截断。 | 与 `m_eof` 分支对齐：先把队列排空再返回 EOF。 |
| 4 | P2 | `mux.cpp:1037-1049` | `Dispatch` 取到 `MuxStream::Ptr` 后**释放流表锁**再 `PushData`；期间本地 `Close()` 已 `RemoveStream`，`PushData` 见 `m_closed` 返回 true **静默丢弃**。 | 关闭瞬间对端已发送的数据被丢，且不回 RST，对端认为送达。 | `PushData` 返回「已关闭」三态；Dispatch 对已关闭流补发 CLOSE。 |
| 5 | P2 | `mux.cpp:744-830`（`SendData`）、`mux.cpp:466-481`（`Write`） | `SendData` 不查 `m_streams`，`Write` 只查本地 `m_closed`/`m_eof`。 | 对已关闭/错误 id 写入返回 true，数据在对端被静默丢弃；调用方误以为成功。 | 发送前查表，或让 `SendData` 返回 `false` 表示流不存在。 |
| 6 | P3 | `mux.cpp:481` | `Write` 仅在 `SendData` 成功后累加 `m_bytes_out`；而 `TcpConn::WriteV` 文档明确失败时**可能已有部分字节上线**（`net.hpp:121-122`）。 | 统计偏小；调用方若重试可能重复发送。 | 失败即把流标记为不可用（与连接失效同级）。 |
| 7 | P3 | `mux.cpp:71-78` | `MakeClosePayload` 用 `(void)EncodeClose(...)` 忽略编码失败；失败时 payload 为空，发出去会被对端 `DecodeClose` 判为畸形并 `Shutdown("malformed CLOSE")`。 | 极端内存失败下把「关一条流」升级为「断整条会话」。 | 检查返回值，失败时改为关闭会话或跳过发送并记日志。 |

### 8.3 窗口 / 流控

| # | P | 位置 | 缺陷 | 影响 | 建议 |
|---|---|---|---|---|---|
| 8 | **P1（会话级内存无界）/ P2（按流减速）** | `mux.hpp` `MuxConfig::session_queue_cap`、`mux.cpp` `Dispatch` kOpen/kData、`MuxStream::PushData/Read/析构` | **无按流 credit 窗口**：每流固定 `recv_queue_cap`（默认 8 MiB），溢出即 `FailStream`；发送端没有逐流减速信号。**2026-11-29 已补会话级总闸**：所有流排队字节之和超过 `session_queue_cap` 时 kOpen 回 `CLOSE(code=1)` 拒绝新流、kData 对该流 `FailStream`，总量不再增长；仍无 `WINDOW_UPDATE`，慢消费者是「断流」而非「减速」。 | 慢消费者流被杀死（不是背压）；**修复前** `max_streams` 默认 1024 × 8 MiB = 8 GiB（服务端 256 流时 2 GiB）可被单会话打爆；**修复后**单会话入站排队硬上限 64 MiB（库层默认），OOM 不可达。剩余影响：超限流被断、多流共享预算会误伤健康流。 | 按流 `WINDOW_UPDATE`（协议 v2）单独立项；总闸已落地，见 §8.3.2。 |
| 9 | P2 | `mux.cpp:987-999` | `Dispatch` 的 `kOpen` 分支只查 stream_id 唯一，**不查会话内流数上限**；限流完全在服务端 `HandlePublic`（`server.cpp:1315`）与 `TryAcquireRawSlot`（`server.cpp:1429-1452`）。 | 直接嵌入 `MuxSession` 的调用方（客户端侧、测试夹具、后续复用者）可被对端无限开流，每流 8 MiB 队列 → 内存耗尽。 | `MuxConfig` 增加 `max_streams`，`kOpen` 超限回 CLOSE(code=1)。 |
| 10 | P2 | `mux_aux.hpp:69`（`kMaxControlFrames=1024`）、`mux.cpp:238-241`、调用点 `:504`、`:938`、`:1082` | 控制帧队列满时**静默丢帧**；PONG 丢失可接受，但 **CLOSE 丢失**后对端流只能等 `idle_timeout_ms=90 s` 兜底。 | 队列积压（对端不读）时关闭语义延迟 90 s，流与 fd 悬挂。 | CLOSE 单独高优先级队列，或队列满时同步降级发送；至少记日志/metrics。 |

#### 8.3.1 relay 路径的半关闭接线（C40，2026-11-27）

`MuxStream::ShutdownWrite()` / `peer_write_closed()` 只在 mux 层可用；数据面
`RelayPipe`/`FiberRelay` 原先用 `EofClosingStream` 把「读到 EOF」翻译成全关
对端，HTTP/1.1「客户端发完请求就 `shutdown(SHUT_WR)`、服务端继续回响应」在
隧道里被砍断。现在 `TunnelClient::RelayLocal` 与 `TunnelServer::HandlePublic`
各用两个 `HalfCloseLink` + `HalfCloseTap` 接线：

- 本地/公网源端读到 EOF → 等「该方向已读字节全部写入隧道流」后调
  `MuxStream::ShutdownWrite()`（发 `CLOSE(kWriteShutdown=3)`），对端
  `peer_write_closed()` 为 true 但流表项保留、仍可回写；
- 隧道侧读到 EOF（对端写半关闭）→ 同样等字节追平后对本地/公网 socket 做
  `TcpConn::ShutdownWrite()`（`SHUT_WR`），反方向继续接收；
- 双方都 EOF 后由 `RelayLocal`/`HandlePublic` 的收尾统一 `Close()`；
- 读/写失败、超时、`ctx` 取消仍走全关（`HalfCloseTap::Close()` 在非干净
  EOF 时转发 `inner->Close()`），不改变故障语义。

等待「已读字节全部写出」是必须的：`HalfCloseTap::Read` 在 EOF 时若立刻发
`CLOSE(3)`，控制帧可能超过 `RelayPipe` 队列里尚未写出的 DATA，对端
`PushData` 在 `peer_write_closed` 后丢弃晚到帧，响应体被截断。`FiberRelay`
在方向结束时对目的端调用 `Close()`，协程模式下由 `HalfCloseTap` 把该调用
降级为写半关闭（`half_close_on_eof`）。

> **C54 补记（2026-11-28，Windows 验证）**：C40 的接线在 fiber 数据面有缺口——
> `detail::MuxFiberStream::Read`（`server.hpp:361`）只把 `peer_closed()`（完全关闭）
> 当 EOF，对 `peer_write_closed()`（`CLOSE(kWriteShutdown=3)`）继续轮询
> `bytes_in()`。于是「对端写半关闭」永远不产生读端 EOF：`FiberRelay` 的方向协程
> 不结束，`TunnelClient::Stop()` 等 relay 时卡死（Windows `go2cpp_tunnel_test` 的
> host routing 用例挂栈析构；半关闭用例 `test_tunnel.cpp:770/771` 红）。修复：
> `MuxFiberStream::Read` 增加 `peer_write_closed()` 分支，队列排空后返回
> `streams::IoEof()`（与 `MuxStream::Read` 同语义，本端仍可写）。验证：Windows
> `.build-win-verify` `TUNNEL_TEST_ONLY_HALF` 5 checks / 0 failures、host routing
> 修复前卡死 >10 min → 修复后通过；Linux `.build-tunwin` `go2cpp_mux_session_test`
> 127 checks / 0 failures、`TUNNEL_TEST_ONLY_HALF` 5 checks / 0 failures。

#### 8.3.2 B2 定级与最小实现（M4，2026-11-29）

**定级**：原表判 P2/不修，审计任务判 P1。复核后**拆成两半**：**会话级入站排队
无上限 = P1**（可被单会话打爆进程内存），**按流 credit 减速 = P2**（协议扩展，
影响体验不影响内存上界）。

**P1 证据**：`MuxConfig::recv_queue_cap` 默认 8 MiB、`max_streams` 默认 1024
（`mux.hpp:121-122,140-144`）→ 单会话最坏 **8 GiB**；服务端
`max_streams_per_tunnel=256` 时也有 **2 GiB**。单流溢出只杀该流，慢消费者 +
多流灌入（或对端故意 OPEN 后只灌不收）在容器预算内可直接 OOM；OOM 是进程级
故障，会拖垮同进程所有租户，不是「一条流体验差」。原「不修」的理由（协议
扩展成本）只对按流窗口成立，对总闸不成立。

**实现（最小可行，未改 wire）**：

- `MuxConfig::session_queue_cap`：默认 **64 MiB**，`0` = 不限制；
- `MuxSession::m_queued_total`：所有流 recv 队列字节之和，
  `MuxStream::PushData` 入队时 `AddQueuedBytes`、`Read` 消费与析构时
  `SubQueuedBytes`（析构才扣剩余：`Close`/`MarkPeerClosed` 后读线程仍要排空
  队列，§8.2 #3）；
- `Dispatch` `kOpen`：`queued >= cap` → 回 `CLOSE(code=1)`、不建流、不回调，
  `opens_rejected_by_credit()` 计数；
- `Dispatch` `kData`：`queued + 本帧 > cap` → `FailStream`（回 `CLOSE(1)`）并
  丢弃本帧；阈值含本帧长度，总量**不会超过上限**；
- 诊断：`MuxSession::queued_bytes_total()`。

**为什么不是停读背压**：接收循环是单线程，停读会同时挡住 PING/PONG/CLOSE，
对端 90 s 空闲超时会把整会话误杀；要「只暂停数据、不暂停控制帧」必须先有
按流 credit 的帧类型。总闸选择「超限断流」，语义与既有单流溢出保护一致，
但触发点提前到会话总量。

**测试**（`go2cpp_mux_session_test`，159 checks / 0 failures）：

- `TestSessionQueueCapStopsSlowStream`：接收端预算 4 帧、灌 8 MiB 且从不读 →
  水位全程 ≤ 上限、对端收 `CLOSE(code=1)`；
- `TestSessionQueueCapRejectsOpenThenRecovers`：两流各占一半预算 → 第三条
  OPEN 被拒（`opens_rejected_by_credit()≥1`）、读空后水位归零、第四条 OPEN
  成功并回传数据；
- 变异：DATA 路径有效上限 ×4096（256 KiB → 1 GiB）→ 4 条断言红
  （`!overflowed`/`rejected`/`close_code`/`<= cap`），还原后 159/0。

**顺带修复（HEAD 编译阻塞）**：`relay::Stream::ShutdownWrite()` 在 cc7483d
（九阶段 4a）改为返回 `bool`，而 `MuxStream::ShutdownWrite()`（C40）仍返回
`ErrorPtr`，HEAD 上任何包含 `mux.hpp` 的目标都编译失败（`conflicting return
type specified for virtual ... ShutdownWrite()`）。本轮把 mux 侧改为
`bool ShutdownWrite() override`（入队失败记 WARN 并返回 false），测试断言同步
改为 `MUX_CHECK(local->ShutdownWrite())`；半关闭语义不变。

**未做 / 后续**：按流 `WINDOW_UPDATE`（需要新帧类型 + 版本协商）；
`recv_queue_cap` 默认 8 MiB 仍偏大，建议随协议 v2 降到 1–2 MiB。

### 8.4 splice / raw 生命周期

| # | P | 位置 | 缺陷 | 影响 | 建议 |
|---|---|---|---|---|---|
| 11 | P2 | `server.cpp:1492-1497` | `ServeRawStream` 等数据连接绑定时只等 `waiter->bound`，**不监听 `m_stop_ctx`**；`raw_bind_timeout_ms` 默认 10 s。 | `Stop()` 最坏要等 10 s/流；并发 raw 流时 Stop 延迟叠加、连接堆积。 | 谓词加 `m_stop_ctx->Done()`/stop 标志，取消时回 503。 |
| 12 | P2 | `server.cpp:1510-1515` | 已预读的 `prefix`（HTTP 头 + 预读 body）用 `WriteAll(..., 30000)` 写数据通道，**不受 Stop 打断**。 | 客户端不读时服务端线程阻塞 30 s，Stop 卡住。 | 缩短超时并检查 stop；或先 `poll` 可写再写。 |
| 13 | P2 | `server.cpp:1523-1535` | `SplicePipe::Run` 返回后**无条件 `data_conn->Shutdown()` + `conn->Shutdown()`**；`Run` 因 `m_stop_ctx` 取消而返回时也会执行，已进内核缓冲的数据可能被 RST 截断。 | 服务端关闭期在途 raw 响应被截断（与 mux 路径的 drain 语义不一致）。 | 区分「两端 EOF」与「取消」：取消路径先 `ShutdownWrite` 再限时 drain。 |
| 14 | P3 | `server.cpp:1526` | splice 错误被 `(void)splice_pipe.Run(...)` 丢弃；同文件 mux 路径已改为记日志（`:1395-1401`）。 | raw 数据面故障不可观测。 | 记 WARN + metrics（与 mux 路径一致）。 |

**splice fd 生命周期核对（无 UAF）**：`SplicePipe` 构造注释明确「不拥有 fd，必须存活到
`Run` 返回」（`splice_pipe.hpp:91-92`）；`ServeRawStream` 中 `conn`（`:1454` 参数）、
`data_conn`（`:1490`）、`control`（`:1465`）三个 `shared_ptr` 都存活到 `:1526` 的
`Run` 返回之后，满足契约。`BindRawStream` 在 waiter 已被 erase 时直接 `Shutdown`
（`server.cpp:1550-1556`），晚到的绑定连接由 `shared_ptr` 析构关闭，无泄漏。

### 8.5 处置结论表（大任务 4 收尾，2026-11-18）

> **对象**：`feat/isolated` @ `c1d56d2`（工作区他人未提交的 `net_types.hpp` 未触碰）。
> **构建**：`.build-t4-tnp23`（Release，`GO2CPP_BUILD_TESTS=ON`、TLS/Bento OFF）。
> **口径**：§8.1 写「共 15 条」，但 §8.2–8.4 表内实际 **14 条**（P1×2 + P2×9 + P3×3）；
> 本表按实际 14 条逐条处置，修复点均执行「改坏 → 红 → 还原 → 绿」。

#### 8.5.1 逐条处置

| # | P | 缺陷（位置） | 处置 | 测试 / 变异 | 结论与理由 |
|---|---|---|---|---|---|
| 1 | P1 | 无 half-close，CLOSE 同时当 FIN 与 RST（`mux.hpp` 流状态、`mux.cpp` DecodeClose） | **已修（2026-11-27）** | `test_mux_session.cpp` `TestWriteHalfCloseStillReads`；变异（`kWriteShutdown` 当全关）→ `half`/`!peer_closed`/`streams_active`/`reply_result` 4 条红 | 兼容式扩展：复用 CLOSE 的 1 字节 `code` 新增 `kWriteShutdown=3`（**帧布局不变**，非新帧类型）。`ShutdownWrite()` 发 CLOSE(3)：本端 `Write` 失败、`Read` 继续；对端 `peer_write_closed()` 读 EOF 但**保留流表项**、仍可回写。旧对端把 code=3 当全关（降级、不断会话）→ wire 级半关闭要求两端同版本；协议 v2 再加显式能力位。 |
| 2 | P1 | CLOSE 的 `code` 被丢弃（`mux.cpp` DecodeClose / MuxStream） | **已修（2026-11-27）** | `test_mux_session.cpp` `TestCloseCodePropagates`（code=2 透传）+ `TestStreamLimitRejectsOpen` 补 `close_code()==1`；变异（收到 CLOSE 按 0 存）→ 3 条断言红 | `protocol.hpp` 新增 `CloseCode`/`kNoCloseCode`/`CloseCodeName`；`MuxStream` 新增 `close_code()`/`close_reason()`，收到 CLOSE 保存 code；`CloseWithCode(code)` 让发送侧指定原因。协议 v1 无 reason 字符串，`close_reason()` 是 code 的稳定短名（normal/resource-limit/protocol-error/write-shutdown）。 |
| 3 | P2 | 本地 `Close()` 后 `Read` 先判 `m_closed`，丢弃队列中已收数据（`mux.cpp` `MuxStream::Read`） | **已修** | `test_mux_session.cpp` `TestCloseDrainsReceivedQueue`；变异（提前判 closed）→ `drained.count`/`memcmp` 红 | 改为「队列空才返回 EOF」，先排空再 EOF；读线程仍会在排空后退出。 |
| 4 | P2 | `Dispatch` 释放流表锁后 `PushData`，与本地 `Close` 竞态静默丢数据（`mux.cpp` kData/kClose） | **不修** | — | 补偿需引入「已发 CLOSE」状态位与三态 `PushData`，并去重本地 `Close()` 已入队的 CLOSE；改动面大于收益。#5 收紧后误写不再谎报成功，剩余风险限于「关闭瞬间已在线上的尾帧」。 |
| 5 | P2 | `SendData` 不查流表，对已关闭/错误 id 写入返回 true（`mux.cpp` `SendData`） | **已修** | `TestSendDataRejectsClosedStream`；变异（删查表）→ `!SendData` 红 | 发送入口按流表判定，流已移除即返回 false；对端不再收到「成功但被丢弃」的 DATA。 |
| 6 | P3 | `Write` 仅在成功后累加 `m_bytes_out`，`WriteV` 部分写时统计偏小（`mux.cpp`） | **不修** | — | 纯统计偏差，无行为正确性影响；修正需把「部分写失败」整流通告并改 `MuxStream::Write` 返回语义与全部调用方，收益低。 |
| 7 | P3 | `MakeClosePayload` 忽略 `EncodeClose` 失败（`mux.cpp`） | **不修** | — | `EncodeClose` 只在载荷 >64 KiB 时失败，而 CLOSE 固定 5 字节，实际只有内存分配失败（OOM）能触发；无注入点，加分支不可测且 OOM 下主路径已不可用。 |
| 8 | **P1（会话级）/ P2（按流）** | 无按流 credit 窗口，慢消费者被 `FailStream`；会话级排队无上限（`mux.cpp`、`mux_aux.hpp`） | **部分已修（2026-11-29，M4）**：会话级排队上限 `MuxConfig::session_queue_cap`（默认 64 MiB）——kOpen 超限拒新流、kData 超限杀流；按流 `WINDOW_UPDATE` 未做 | `test_mux_session.cpp` `TestSessionQueueCapStopsSlowStream`（8 MiB 灌单流、接收端不读 → 水位 ≤ 上限、对端 CLOSE(1)）、`TestSessionQueueCapRejectsOpenThenRecovers`（两流各半预算 → 第三条 OPEN 被拒、读空后第四条恢复）；变异（DATA 有效上限 ×4096 ≈ 1 GiB）→ **4 条断言红**（`!overflowed`/`rejected`/`close_code`/`<= cap`），还原绿 159 checks/0 | yamux 式 `WINDOW_UPDATE` 是协议扩展（新帧类型 + 版本协商 + 两端兼容），本轮窗口内不做；总闸把单会话入站排队从「8 GiB 可达」压到 64 MiB 硬上限，代价是超限流被断而非减速（§8.3.2）。 |
| 9 | P2 | `Dispatch` 的 `kOpen` 不查会话内流数上限（`mux.cpp`） | **已修** | `TestStreamLimitRejectsOpen`（`max_streams=2`，第 3 条 OPEN 被回 CLOSE）；变异（`if (false)`）→ `third_closed` 红 | `MuxConfig` 新增 `max_streams`（默认 1024，0=不限制）；判定与插表同锁，超限回 `CLOSE(code=1)`、不建流不回调。 |
| 10 | P2 | 控制帧队列满时静默丢 CLOSE，对端只能等 90 s 空闲超时（`mux_aux.hpp`、`mux.cpp`） | **已修** | `TestCloseSurvivesControlQueueOverflow`（白盒，不启动线程）；变异（CLOSE 回普通队列）→ 2 条断言红 | CLOSE 走独立高优先级队列（发送线程绝对优先取）；普通队列满仍丢 PONG；CLOSE 队列满时降级同步发送，**绝不丢 CLOSE**。 |
| 11 | P2 | `ServeRawStream` 等绑定不监听 `m_stop_ctx`，Stop 最坏 10 s/流（`server.cpp`） | **已修** | `TestRawBindInterruptedByStop`（超时设 10 s，断言 Stop<2 s）；变异（删 stop 分支）→ Stop 9831 ms、断言红 | 取消上下文**不会 notify** 该条件变量，故改 100 ms 分片等待 + 每片查 stop；取消路径回 503（区别于绑定超时的 504）。实测 Stop 9831 ms → 198 ms。 |
| 12 | P2 | 预读 `prefix` 用 30 s 超时整段写，不受 Stop 打断（`server.cpp`） | **已修（加固，无独立用例）** | 无独立测试/变异；回归：现有 raw 用例全绿 | 改 64 KiB 分段、每段 3 s，并在每段前检查 stop：单次 Stop 最多阻塞一段。无独立用例的理由：需构造「数据通道已绑定 + 停止瞬间正在写 2 MiB 前缀」的不可重复时序；本轮如实标注，供代码所有者补集成用例。 |
| 13 | P2 | `SplicePipe::Run` 返回后无条件 `Shutdown`，取消路径可能截断内核缓冲（`server.cpp`） | **不修** | — | 需让 `SplicePipe::Run` 暴露「EOF vs 取消」返回值并引入限时 drain 窗口；fd 由 `TcpConn` 拥有、无 UAF，影响限于关闭瞬间的尾部，风险高于收益。 |
| 14 | P3 | splice 错误被 `(void)Run(...)` 丢弃（`server.cpp`） | **不修** | — | 纯可观测性，无行为缺陷；注入 splice 失败需 mock fd/错误注入层，成本高于收益。可随 #13 一起做。 |

**统计**：已修 8 条（#1 #2 #3 #5 #9 #10 #11 #12），部分已修 1 条（#8 会话级上限），不修 5 条（#4 #6 #7 #13 #14）；
P1 2 条已修（#1 兼容式 wire 级半关闭、#2 CLOSE code 透传），见 8.5.6 补记。任务口径中的「控制队列满丢 CLOSE / raw 停止不受 ctx
打断 / 按流窗口」在报告原表中分别是 P2 #10、P2 #11/#12、P2 #8；前两者已修，按流窗口不修。

#### 8.5.6 补记：D 阶段 r1 P1×2 修复（2026-11-27）

> 基线 `feat/isolated` @ `2af4496` + 工作区（未提交）。构建 `.build-tunfix`（Release、`GO2CPP_BUILD_TESTS=ON`、Bento OFF）。
>
> - **P1-a（#1 half-close）**：`MuxStream::ShutdownWrite()` 发送 `CLOSE(code=kWriteShutdown=3)`，
>   本端停写仍可读；对端 `peer_write_closed()` 后 Read EOF、流表项保留且仍可 Write 回数据。
>   帧布局不变（复用 CLOSE 的 code 字段），旧对端按全关降级；两端同版本才具备 wire 级半关闭。
> - **P1-b（#2 code 透传）**：`close_code()` / `close_reason()` / `CloseWithCode(code)`；
>   协议 v1 无 reason 字符串，`close_reason()` 是 code 稳定短名。
> - **验证**：`go2cpp_mux_session_test` **127 checks / 0 failures**；`ctest -R 'tunnel|mux'` **4/4 通过**；
>   `ctest -R 'p2p|relay'` **21/21 通过**（含补齐构建的 relay_lease_90s / clockjump / hub_tsan / p2p_cross）。
> - **变异**：code 按 0 存 → 3 条断言红；`kWriteShutdown` 当全关 → 4 条断言红（Read 阻塞，用例已加 half 守卫快速失败）。

#### 8.5.2 测试变更

| 文件 | 变更 | checks |
|---|---|---|
| `tests/tunnel/test_mux_session.cpp` | +4 用例（CLOSE 队列白盒、流数上限、Close 后排空、SendData 拒写） | 62 → **97**（failures=0） |
| `tests/tunnel/test_tunnel.cpp` | +1 用例（raw bind 等待受 Stop 打断） | 5,500,897 → **5,500,909**（failures=0） |
| `tests/tunnel/test_api_coverage.cpp` | 未改 | 0.06 s 通过 |

#### 8.5.3 变异记录（改坏 → 红 → 还原 → 绿）

| 修复点 | 改坏方式 | 红输出（摘要） | 还原 |
|---|---|---|---|
| #10 | `const bool critical = frame_type == 5` → `false` | `mux_session checks=97 failures=6`：CLOSE 入队返回 false、`critical.size()!=1` | 97/0 |
| #5 | 删除 `SendData` 流表查询块 | 同上：`!pair.server->SendData(id, "x", 1)` 失败 | 97/0 |
| #9 | `if (m_config.max_streams != 0 && ...)` → `if (false)` | 同上：`third_closed` 失败（第 3 条流未被 CLOSE） | 97/0 |
| #3 | `Read` 恢复「先判 `m_closed`」 | 同上：`drained.count != 5`、`memcmp` 失败 | 97/0 |
| #11 | 删除 bind 等待循环里的 stop 分支 | `tunnel checks=5,500,909 failures=1`：`Stop() 用时 9831 ms`、`elapsed < 2000.0` 失败 | 5,500,909/0 |

还原后实测：`Stop() 用时 198 ms`；两套测试 failures=0。

#### 8.5.4 验收命令

```bash
ctest --test-dir .build-t4-tnp23 -R tunnel --output-on-failure   # tunnel + tunnel_api：2/2 passed（52.56 s + 0.06 s）
ctest --test-dir .build-t4-tnp23 -R 'tunnel|mux_session' --output-on-failure  # 含 mux_session：3/3
```

**注意**：`-R tunnel` **不匹配** `mux_session`（测试名不含 tunnel），修复前的验收命令
覆盖不到 MuxSession 用例；建议日后统一用 `-R 'tunnel|mux_session'`（或给测试改名）。

**复跑抖动（如实记录）**：17:52 在同一构建上复跑 `ctest -R '^tunnel$'` 出现
`checks=5,500,909 failures=2`，两条均为**既有性能用例**的阈值断言
（`test_tunnel.cpp:1057 tunnel_cv < 10.0`、`:1075 tunnel_p50 < 6.0`）；同次输出自带
`[perf] WARN: 隧道 CV=15.4%（共享机器噪声；独占机器实测 2.8%）`，直连 p50 亦从基线
~1 ms 升到 3.4 ms。功能断言（含本轮新增用例）全部通过。判定为**共享机器负载导致的
性能 flaky，非功能回归**；建议独占机器复跑确认。

#### 8.5.5 「端到端示例挂起」定位结论：**未定位（已尝试 3 种方法）**

| # | 方法 | 证据 | 结果 |
|---|---|---|---|
| 1 | 历史证据检索 | `docs/longrun/90-checkpoint.md` §17.19、`docs/longrun/10-progress.md` 第 19 轮：示例「编译通过但运行挂起 >10 分钟，疑在 `client.Stop()/server.Stop()` 生命周期或 public 端口连接超时」，示例已回退删除、无代码留存 | 只有现象，无栈/无复现脚本 |
| 2 | 代码路径审查 + 定点修复 | 找到两个能造成「关闭等 10 s～90 s」的真实缺陷：#11 raw bind 等满 `raw_bind_timeout_ms`、#10 CLOSE 丢失后等 90 s 空闲超时；修复前后实测 Stop 9831 ms → 198 ms | 解释了「关闭慢」，**不能解释 >10 分钟整体挂起** |
| 3 | 双进程最小复现（本轮重建） | `tunnel-server` + `tunnel-client` + `python3 -m http.server`：3 次 `GET /shop/` 全 200（2–25 ms）；SIGTERM 后 client 0.1 s、server 0.2 s 退出；日志正常 `drain: 已发送 GOAWAY，等待 0 条会话` | **未复现挂起** |

**未定位**：原示例走库 API（`StartStack` + `Stop`），与 CLI 入口不等价；示例代码已删除，
无法原样复跑；本轮未抓到挂起时的线程栈。**下一步最小复现**（建议）：按
`10-progress.md` 第 19 轮的 API 序列重建 `examples/tunnel`（`client.Start` +
`WaitOnline` → `server.Start` → 请求 → `Stop`），用
`timeout 120 strace -f -tt -o /tmp/t4.strace ./example` 复跑，挂起时用
`gdb -p <pid> -batch -ex 'thread apply all bt'` 抓栈；重点看
`TunnelServer::Stop` 的 join 与 `TunnelClient` 重连线程。

## 9. public API 100% 覆盖矩阵（模板 §5）

### 9.1 口径

复用 `scripts/scan_public_api.py` 的 `public_methods` 状态机（`NAME_RE` + NOISE/长度过滤），
只遍历 `include/go2cpp/tunnel/*.hpp`，并按类归属，剔除：

- **构造函数 / 析构 / 删除拷贝**（非行为 API）；
- **`std::lock_guard` 等局部变量误报**（如 `conn()` 内联函数里的 `lock`）；
- **`TunnelServer::Entry`**：它是 `private:` 区段里的嵌套 `struct`，其成员不是公共 API
  （脚本按 `struct` 默认 public 会误收 19 个内部方法）。

结果：**public 方法 85 个 + `protocol.hpp` 自由函数 26 个 = 111 个公共符号**。
逐项在 `tests/tunnel/*.cpp` 中找**直接调用点**（`obj.method(` / `ptr->method(`；
自由函数 `name(`）；同一名字被多个 Stream 实现共享时，证据优先取
`tests/tunnel/test_api_coverage.cpp`（本次补测对 5 个适配器是**真实构造后调用**，
不是同名匹配）。

### 9.2 补测（缺失项全部补齐）

补测前覆盖：方法 58/85、自由函数 14/26，合计 **72/111 = 64.9%**。
缺失 39 项（27 方法 + 12 自由函数）全部补在：

- `tests/tunnel/test_api_coverage.cpp`（400 行，**纯 ASCII**，独立 `main()`）；
- 独立 target `go2cpp_tunnel_api_test`，ctest 名 `tunnel_api`，
  注册于 `cmake/Go2CppTunnel.cmake:114-123`（tunnel 测试的注册点就在此文件，
  不在 `cmake/Go2CppTests.cmake`）。

实测（HEAD `665539a` + 本次工作区改动，Release，`.build-t3-tunnel-api`）：

```bash
cmake --build .build-t3-tunnel-api --target go2cpp_tunnel_api_test -j 8
./.build-t3-tunnel-api/go2cpp_tunnel_api_test
# [api-test] checks=89 failures=0
```

### 9.3 矩阵（111/111）

| API | 声明 | 测试证据（首个直接调用） | 状态 |
|---|---|---|---|
| `TunnelClient::Start` | `client.hpp:132` | `test_api_coverage.cpp:184` | ✅ |
| `TunnelClient::Stop` | `client.hpp:135` | `test_api_coverage.cpp:192` | ✅ |
| `TunnelClient::WaitOnline` | `client.hpp:142` | `bench_tunnel.cpp:402` | ✅ |
| `TunnelClient::fatal` | `client.hpp:151` | `test_api_coverage.cpp:211` | ✅ |
| `TunnelClient::online` | `client.hpp:156` | `test_api_coverage.cpp:210` | ✅ |
| `TunnelClient::public_url` | `client.hpp:161` | `test_api_coverage.cpp:212` | ✅ |
| `TunnelClient::subdomain` | `client.hpp:164` | `test_api_coverage.cpp:208` | ✅ |
| `TunnelClient::Stats` | `client.hpp:167` | `test_tunnel.cpp:713` | ✅ |
| `TunnelClient::server_draining` | `client.hpp:170` | `test_api_coverage.cpp:209` | ✅ |
| `TunnelClient::data_connections` | `client.hpp:175` | `test_api_coverage.cpp:207` | ✅ |
| `TunnelClient::set_event_handler` | `client.hpp:180` | `test_tunnel.cpp:816` | ✅ |
| `FrameReader::Next` | `mux.hpp:88` | `test_tunnel.cpp:1748` | ✅ |
| `FrameReader::NextExact` | `mux.hpp:104` | `test_mux_session.cpp:105` | ✅ |
| `MuxStream::Read` | `mux.hpp:148` | `test_api_coverage.cpp:144` | ✅ |
| `MuxStream::Write` | `mux.hpp:150` | `test_api_coverage.cpp:314` | ✅ |
| `MuxStream::Close` | `mux.hpp:152` | `test_api_coverage.cpp:315` | ✅ |
| `MuxStream::peer_closed` | `mux.hpp:157` | `test_api_coverage.cpp:277` | ✅ |
| `MuxStream::bytes_in` | `mux.hpp:161` | `test_api_coverage.cpp:273` | ✅ |
| `MuxStream::bytes_out` | `mux.hpp:165` | `test_mux_session.cpp:302` | ✅ |
| `MuxStream::PushData` | `mux.hpp:179` | `test_api_coverage.cpp:271` | ✅ |
| `MuxStream::MarkPeerClosed` | `mux.hpp:182` | `test_api_coverage.cpp:276` | ✅ |
| `MuxSession::Create` | `mux.hpp:222` | `test_api_coverage.cpp:223` | ✅ |
| `MuxSession::Start` | `mux.hpp:246` | `test_api_coverage.cpp:184` | ✅ |
| `MuxSession::WaitHelloAck` | `mux.hpp:256` | `test_mux_session.cpp:200` | ✅ |
| `MuxSession::OpenStream` | `mux.hpp:264` | `test_api_coverage.cpp:246` | ✅ |
| `MuxSession::set_on_raw_open` | `mux.hpp:272` | `test_api_coverage.cpp:232` | ✅ |
| `MuxSession::AllocateStreamId` | `mux.hpp:279` | `test_api_coverage.cpp:287` | ✅ |
| `MuxSession::SendOpenRaw` | `mux.hpp:288` | `test_api_coverage.cpp:289` | ✅ |
| `MuxSession::DetachConn` | `mux.hpp:299` | `test_mux_session.cpp:460` | ✅ |
| `MuxSession::SendPayload` | `mux.hpp:302` | `test_api_coverage.cpp:281` | ✅ |
| `MuxSession::SendData` | `mux.hpp:334` | `test_api_coverage.cpp:280` | ✅ |
| `MuxSession::SendGoAway` | `mux.hpp:342` | `test_mux_session.cpp:390` | ✅ |
| `MuxSession::draining` | `mux.hpp:345` | `test_api_coverage.cpp:182` | ✅ |
| `MuxSession::Shutdown` | `mux.hpp:350` | `test_api_coverage.cpp:156` | ✅ |
| `MuxSession::Stop` | `mux.hpp:353` | `test_api_coverage.cpp:192` | ✅ |
| `MuxSession::alive` | `mux.hpp:356` | `test_api_coverage.cpp:297` | ✅ |
| `MuxSession::conn` | `mux.hpp:359` | `test_mux_session.cpp:459` | ✅ |
| `MuxSession::last_rx_ms` | `mux.hpp:365` | `test_api_coverage.cpp:282` | ✅ |
| `MuxSession::streams_total` | `mux.hpp:370` | `test_mux_session.cpp:283` | ✅ |
| `MuxSession::streams_active` | `mux.hpp:374` | `test_mux_session.cpp:455` | ✅ |
| `MuxSession::bytes_in` | `mux.hpp:376` | `test_api_coverage.cpp:273` | ✅ |
| `MuxSession::bytes_out` | `mux.hpp:380` | `test_mux_session.cpp:302` | ✅ |
| `MuxSession::hello_ack` | `mux.hpp:384` | `test_mux_session.cpp:267` | ✅ |
| `TcpConn::Dial` | `net.hpp:78` | `test_api_coverage.cpp:96` | ✅ |
| `TcpConn::FromFd` | `net.hpp:84` | `test_api_coverage.cpp:152` | ✅ |
| `TcpConn::Read` | `net.hpp:100` | `test_api_coverage.cpp:144` | ✅ |
| `TcpConn::WriteAll` | `net.hpp:110` | `test_api_coverage.cpp:139` | ✅ |
| `TcpConn::WriteV` | `net.hpp:134` | `test_tunnel.cpp:1621` | ✅ |
| `TcpConn::Shutdown` | `net.hpp:138` | `test_api_coverage.cpp:156` | ✅ |
| `TcpConn::ShutdownWrite` | `net.hpp:150` | `test_api_coverage.cpp:163` | ✅ |
| `TcpConn::closed` | `net.hpp:153` | `test_api_coverage.cpp:137` | ✅ |
| `TcpConn::write_closed` | `net.hpp:156` | `test_api_coverage.cpp:136` | ✅ |
| `TcpConn::handle` | `net.hpp:164` | `test_api_coverage.cpp:141` | ✅ |
| `TcpConn::PeerText` | `net.hpp:172` | `test_api_coverage.cpp:134` | ✅ |
| `TcpConn::LocalText` | `net.hpp:175` | `test_api_coverage.cpp:135` | ✅ |
| `TcpConn::PollFd` | `net.hpp:184` | `test_api_coverage.cpp:141` | ✅ |
| `TcpListener::Listen` | `net.hpp:250` | `test_api_coverage.cpp:91` | ✅ |
| `TcpListener::Accept` | `net.hpp:259` | `test_api_coverage.cpp:95` | ✅ |
| `TcpListener::Close` | `net.hpp:262` | `test_api_coverage.cpp:315` | ✅ |
| `TcpListener::BoundPort` | `net.hpp:265` | `test_api_coverage.cpp:96` | ✅ |
| `TcpListener::valid` | `net.hpp:268` | `test_api_coverage.cpp:117` | ✅ |
| `SocketStream::Read` | `net.hpp:300` | `test_api_coverage.cpp:144` | ✅ |
| `SocketStream::Write` | `net.hpp:302` | `test_api_coverage.cpp:314` | ✅ |
| `SocketStream::Close` | `net.hpp:304` | `test_api_coverage.cpp:315` | ✅ |
| `SocketStream::conn` | `net.hpp:307` | `test_mux_session.cpp:459` | ✅ |
| `SocketStream::NativeFd` | `net.hpp:310` | `test_api_coverage.cpp:309` | ✅ |
| `PrefixedStream::Read` | `net.hpp:333` | `test_api_coverage.cpp:144` | ✅ |
| `PrefixedStream::Write` | `net.hpp:335` | `test_api_coverage.cpp:314` | ✅ |
| `PrefixedStream::Close` | `net.hpp:337` | `test_api_coverage.cpp:315` | ✅ |
| `EofClosingStream::Read` | `net.hpp:362` | `test_api_coverage.cpp:144` | ✅ |
| `EofClosingStream::Write` | `net.hpp:364` | `test_api_coverage.cpp:314` | ✅ |
| `EofClosingStream::Close` | `net.hpp:366` | `test_api_coverage.cpp:315` | ✅ |
| `TunnelServer::Start` | `server.hpp:147` | `test_api_coverage.cpp:184` | ✅ |
| `TunnelServer::Stop` | `server.hpp:150` | `test_api_coverage.cpp:192` | ✅ |
| `TunnelServer::control_port` | `server.hpp:153` | `test_api_coverage.cpp:186` | ✅ |
| `TunnelServer::public_port` | `server.hpp:155` | `test_api_coverage.cpp:187` | ✅ |
| `TunnelServer::display_host` | `server.hpp:158` | `test_api_coverage.cpp:185` | ✅ |
| `TunnelServer::tunnels` | `server.hpp:161` | `test_api_coverage.cpp:178` | ✅ |
| `TunnelServer::PublicUrlFor` | `server.hpp:164` | `test_api_coverage.cpp:179` | ✅ |
| `TunnelServer::set_event_handler` | `server.hpp:167` | `test_tunnel.cpp:816` | ✅ |
| `TunnelServer::BeginDrain` | `server.hpp:173` | `test_api_coverage.cpp:188` | ✅ |
| `TunnelServer::draining` | `server.hpp:176` | `test_api_coverage.cpp:182` | ✅ |
| `TunnelServer::auth_required` | `server.hpp:181` | `test_api_coverage.cpp:180` | ✅ |
| `TunnelServer::connections_total` | `server.hpp:184` | `test_api_coverage.cpp:181` | ✅ |
| `TunnelServer::DetectLocalAddress` | `server.hpp:189` | `test_api_coverage.cpp:199` | ✅ |
| `free::RawStreamEnabledFromEnv` | `protocol.hpp:126` | `test_api_coverage.cpp:373` | ✅ |
| `free::RawStreamThresholdBytesFromEnv` | `protocol.hpp:135` | `test_api_coverage.cpp:378` | ✅ |
| `free::ShouldUseRawStream` | `protocol.hpp:147` | `test_api_coverage.cpp:368` | ✅ |
| `free::EncodeHello` | `protocol.hpp:252` | `test_mux_session.cpp:168` | ✅ |
| `free::DecodeHello` | `protocol.hpp:268` | `test_mux_session.cpp:113` | ✅ |
| `free::EncodeHelloAck` | `protocol.hpp:284` | `test_mux_session.cpp:123` | ✅ |
| `free::DecodeHelloAck` | `protocol.hpp:300` | `test_tunnel.cpp:393` | ✅ |
| `free::EncodeOpen` | `protocol.hpp:316` | `test_tunnel.cpp:406` | ✅ |
| `free::DecodeOpen` | `protocol.hpp:332` | `test_tunnel.cpp:408` | ✅ |
| `free::EncodeData` | `protocol.hpp:350` | `test_tunnel.cpp:417` | ✅ |
| `free::DecodeData` | `protocol.hpp:367` | `test_tunnel.cpp:423` | ✅ |
| `free::EncodeClose` | `protocol.hpp:383` | `test_tunnel.cpp:436` | ✅ |
| `free::DecodeClose` | `protocol.hpp:399` | `test_tunnel.cpp:438` | ✅ |
| `free::EncodeNonce` | `protocol.hpp:403` | `test_tunnel.cpp:445` | ✅ |
| `free::DecodeNonce` | `protocol.hpp:405` | `test_tunnel.cpp:448` | ✅ |
| `free::MakeChallenge` | `protocol.hpp:425` | `test_api_coverage.cpp:324` | ✅ |
| `free::ComputeAuthTag` | `protocol.hpp:435` | `test_api_coverage.cpp:332` | ✅ |
| `free::VerifyAuthTag` | `protocol.hpp:442` | `test_api_coverage.cpp:333` | ✅ |
| `free::EncodeChallenge` | `protocol.hpp:446` | `test_api_coverage.cpp:338` | ✅ |
| `free::DecodeChallenge` | `protocol.hpp:448` | `test_api_coverage.cpp:341` | ✅ |
| `free::EncodeAuth` | `protocol.hpp:452` | `test_api_coverage.cpp:349` | ✅ |
| `free::DecodeAuth` | `protocol.hpp:454` | `test_api_coverage.cpp:352` | ✅ |
| `free::EncodeGoAway` | `protocol.hpp:470` | `test_api_coverage.cpp:360` | ✅ |
| `free::DecodeGoAway` | `protocol.hpp:487` | `test_api_coverage.cpp:362` | ✅ |
| `free::IsValidSubdomain` | `protocol.hpp:495` | `test_tunnel.cpp:484` | ✅ |
| `free::MakeRandomSubdomain` | `protocol.hpp:502` | `test_tunnel.cpp:497` | ✅ |

### 9.4 汇总

| 口径 | 总数 | 已覆盖 | 覆盖率 |
|---|---|---|---|
| public 方法（类成员） | 85 | 85 | **100%** |
| `protocol.hpp` 自由函数 | 26 | 26 | **100%** |
| **合计** | **111** | **111** | **100%** |

补测直接覆盖的关键缺口（此前 0 调用点）：`TcpConn::Dial/FromFd/PeerText/LocalText/
PollFd/handle/write_closed`、`TcpListener::Listen/valid`、`MuxSession::Create/SendData/
SendOpenRaw/set_on_raw_open/last_rx_ms`、`MuxStream::PushData/MarkPeerClosed`、
`TunnelServer::display_host/tunnels/PublicUrlFor/BeginDrain/auth_required/
connections_total/DetectLocalAddress`、`TunnelClient::subdomain/server_draining/
data_connections`、`SocketStream::NativeFd`、`PrefixedStream`/`EofClosingStream` 的
`Read/Write/Close`，以及 12 个协议自由函数（挑战-应答、Challenge/Auth/GOAWAY 编解码、
raw 开关/阈值）。

### 9.5 未做项

- `MuxSession::Entry` 等内部方法不计入公共 API（理由见 9.1）；
- `FrameReader` 的构造函数、`IoResult::ok()` 等 trivially inline 项按脚本口径计入
  85 个方法内（`FrameReader` 构造不计；`IoResult::ok` 在 struct 默认 public 区，
  由现有 `test_tunnel.cpp` 的 `io.ok()` 覆盖）。

## 10. 安全审计（模板 §6）

| # | 检查点 | 位置 | 结论 | 证据 / 说明 |
|---|---|---|---|---|
| 1 | 整数溢出 / 无符号回绕 | `mux.cpp:522`、`:801-803`、`:640-644`、`protocol.cpp:673-690` | **未发现可利用溢出** | `m_queued_bytes + length` 上界 8 MiB + 64 KiB（`kMaxDataChunk`），`size_t` 不溢出；DATA 帧长 `chunk+4`，chunk ≤ 64 KiB，`uint32` 安全；stream id 单调递增，耗尽返回 0 而非回绕（`:641-644`）；阈值解析用 `stoll` + `consumed` 全长校验 + `catch(...)`（`protocol.cpp:678-690`）。 |
| 2 | 数组 / 缓冲区越界 | `protocol.cpp:363-379`（DecodeData）、`mux.cpp:776-813`（SendData 栈数组）、`mux.cpp:445-457`（Read 批量拷） | **无问题** | `DecodeData` 先查 `length < 4`，body 长度由 `length-4` 推出；`SendData` 的 `headers[kMaxSendBatchFrames][...]`、`vectors[2*kMaxSendBatchFrames]` 由 `frames < kMaxSendBatchFrames` 严格约束（`:793`）；`Read` 用 `min(size-copied, front.size())`。 |
| 3 | 生命周期（悬垂 / UAF / 双释放） | `mux.hpp:190`（weak_ptr）、`mux.cpp:884-886`（self-detach）、`splice_pipe.hpp:91-92`、`server.cpp:1454-1535`、`:1550-1556` | **无 UAF / 双释放**；停止路径有 3 条 P2（见 §8.4 #11-13） | `MuxStream` 只持 `weak_ptr<MuxSession>`，无循环引用；`Stop()` 对「当前线程」做 detach 避免 self-join（`:884-886`）；`SplicePipe` 不拥有 fd，`conn`/`data_conn` 局部 `shared_ptr` 保活到 `Run` 返回；`BindRawStream` 找不到 waiter 时直接 `Shutdown`，无悬挂。 |
| 4 | 未定义行为 | `mux.cpp:808`（iovec `const_cast`）、`mux.cpp:445-457`（memcpy）、`mux.cpp:1057-1062`（`Close close;`） | **无 UB** | `const_cast` 只用于 `writev` 的输入 iovec（内核不写该内存）；两处 `memcpy` 源/目的不重叠；`Close`/`Open` 等 POD 在解码失败时立即 return，不读未初始化字段；未使用严格别名技巧（`StoreU32Le` 按字节写）。 |
| 5 | 输入验证（长度/深度/嵌套） | `protocol.hpp:187`（`max_payload=64 KiB`）、`protocol.cpp:370-372`（`Str8` ≤255）、`protocol.cpp:495`（subdomain 1..63）、`protocol.cpp:487`（GOAWAY） | **基本充分；1 条 P3** | 帧载荷上限 64 KiB 由 `MakeTunnelFrameSpec` 固定，`FrameCodec` 按它拒绝超长；`OPEN.peer_ip` 走 `Str8`（1 字节长度，≤255）；子域名严格 `[a-z0-9-]`、1..63；**P3**：`GOAWAY.retry_after_ms` 为任意 `uint32`，客户端可被要求等 49 天——建议夹取上限。 |
| 6 | 错误处理（吞错/断言/泄漏） | `mux.cpp:238-241`、`:504`/`:938`/`:1082`、`server.cpp:1526`、`mux.hpp:237-245`、`mux.cpp:71-78` | **2 条 P2 + 2 条 P3 已记录** | 控制帧队列满静默丢 CLOSE（P2，§8.3 #10）；splice 错误 `(void)`（P3 #14）；`Start(nullptr)` 是文档化的 Loose API（P2，`mux.hpp:237-245`）；`MakeClosePayload` 忽略编码失败（P3 #7）。**无 `assert`/`abort` 在数据路径**；fd 由 `TcpConn`/`TcpListener` 析构关闭，线程在 `Stop()` 中 join（`mux.cpp:876-906`）。 |

### 10.1 安全结论

**未发现可远程利用的内存破坏**（溢出/越界/UAF/UB 五项均无）。可被远端触发的
风险是**资源耗尽类**，均已记录并给出修法：

1. **P2 流控缺失**（§8.3 #8/#9）：对端可用大量 OPEN + 慢读把单隧道排队内存推到 GiB 级；
   服务端有 `max_streams_per_tunnel=256` 兜底，库层无。
2. **P2 CLOSE 丢失**（§8.3 #10）：对端不读时关闭延迟到 90 s idle 超时。
3. **P2 raw 停止路径**（§8.4 #11-13）：Stop 时最坏 10 s/流 + 30 s 写阻塞。

### 10.2 未做项（含原因）

- **未做 L6 变异验证**：`src/` 只读，无法「改坏→红→还原」；补测只做了直接调用覆盖。
- **未跑 ASan/TSan 全量**：本次限时 40 分钟，只做了单目标编译 + 运行；建议后续用
  `.build-t3-tunnel-api` 加 `-fsanitize=address,thread` 跑 `tunnel_api` 与
  `go2cpp_mux_session_test`。
- **未修任何缺陷**：`src/`、`include/` 只读（文件所有权），15 条缺陷只记录不修。

## 9. B1 补测记录（2026-11-27，HEAD 46fa9f2，分支 feat/isolated）

> 构建：`.build-b1`（`cmake -S . -B .build-b1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> 本机 WSL2，Release；只改测试文件，未改产品代码。


- **④ 补齐**：`tests/tunnel/test_tunnel.cpp:1961` 已有 `TestA2Mixed`（6 并发 + 慢客户端 50–150 ms + 404 部分失败）此前未接入 main；本次在 `main` 增加调用，并在用例内补「中途断连」：向 public 端口声明 64 KiB body、只发 12 B 后 `Shutdown()`，服务端不崩，随后 5 个健康请求仍 200。
- 命令：`cd .build-b1 && ./go2cpp_tunnel_test`；结果 **checks=5,501,141 failures=0**（较原 5,500,897 +244，来自 A2-4）。
- 变异：本模块未做（下一轮补：改坏 `src/tunnel/server.cpp` 404 判定应使 `rejected_count==1` 红）。

## B 阶段复验（2026-11-28，`.build-b56c` @ `f16e4dd`）

- **④ 混合**：`tests/tunnel/test_tunnel.cpp:2015` `TestA2Mixed` 已接入 `main`（`:2602`），
  本轮新增仅回环开关 `TUNNEL_TEST_ONLY_A2_MIXED=1`（不改变全量 ctest 计数）。
  实跑：6 并发 worker + 慢客户端（偶数号先睡 50–150ms）+ 中途断连（声明 64 KiB 只发 12 字节即
  `Shutdown`）+ 部分失败（`/shop/missing` 必须非 200）→ `checks=5 failures=0`。
- **变异**：`src/tunnel/server.cpp` `RewriteRequestHead` 的 `out += path;` 改为固定
  `"/__mutation__"` → 5 个 checks 中 2 个（`ok_count==5`、`rejected==1`）变红（`failures=2`）；
  还原后 `checks=5 failures=0`。

## 九阶段重滚（2026-11-29，`.build-tun9b` @ `27130b8`）

- **① 调研**：`docs/research/tunnel-industry.md`（frp `pkg/proto/msg.go`/`client/control.go`、ngrok `agent/`、cloudflared `tunnel/`，file:function + URL + 抄/不抄）。
- **② 差距**：`docs/research/tunnel-gap.md`（6 项已落地逐行核实：mux 批量 `WriteV`、双侧 splice、PSK 挑战、半关闭、控制帧解耦、每流队列；9 项差距按 P1–P3）。
- **③ 二次滚动**：`docs/research/tunnel-roll2.md`——原计划三项架构里两项已落地，本轮只做 B1（控制面明文 token）。
- **④ 开发**（`27130b8`）：控制连接 `HELLO.token` 置空（v2），鉴权只走 `kChallenge`/`kAuth`；`GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN=1` 回退旧行为；数据连接仍发 session id。协议布局/版本不变。
- **⑤ 三件套①**：`docs/research/tunnel-stage5.md`——架构 4 视角 + 自检 6 项 + objdump 转发路径 **668** 条指令（`SendData` 293 / `Read` 215 / `Write` 160）+ 覆盖前 5 类。
- **验证**：`timeout 300 ./.build-tun9b/go2cpp_tunnel_test` → **checks=5,501,152 failures=0**（rc=0；含新增 5c）。
- **变异**：`client.cpp` 控制连接改回明文 → `FAIL test_tunnel.cpp:996: v2.empty()`（failures=1）→ 还原 → 全量绿。
- **未做**：L1/L2 帧转发 1e6、L3 10 万固定种子、L5 背压、≥2 库×5 维对照（现有 `bench_tunnel` 是 HTTP E2E，不是帧转发；见 stage5 §5，未编造数字）。

