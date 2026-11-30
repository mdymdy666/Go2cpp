# 高可用维度巡检报告（Go2Cpp）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支：`feat/isolated`；HEAD：`d39f6600c52e01d06b6adca4b49333e5f1be9807`（`git log -1` 复核 = d39f660）
- 范围：`src/tunnel`、`src/relay`、`src/rpc`、`src/p2p`、`src/distributed`、`src/storage`、`src/network`（含 `network/http2`、`quic` 的公共路径）及 tunnel 进程入口
- 方式：只读；`grep`/`read` 精读服务端 accept/请求循环、Stop/Shutdown、WAL/SST 落盘、信号与日志；未改代码、未 commit、未跑全量构建
- 判定：PASS=满足；RISK=能工作但缺保护/可观测；FAIL=明确缺失（无上限、无超时、会挂死/崩溃）
- 总体：检查 80 项（10 维度 × 8 组），PASS 54 / RISK 21 / FAIL 5

## 1. 检查矩阵（10 维度 × 8 模块组）

| 维度 | tunnel | relay | rpc | p2p | distributed | storage | network | 进程/信号 |
|---|---|---|---|---|---|---|---|---|
| 错误处理 | RISK | PASS | FAIL | RISK | RISK | RISK | PASS | PASS |
| 超时 | PASS | PASS | PASS | PASS | PASS | PASS | FAIL | PASS |
| 重试/退避 | PASS | PASS | RISK | PASS | PASS | PASS | RISK | PASS |
| 降级 | PASS | PASS | RISK | PASS | RISK | PASS | PASS | PASS |
| 资源泄漏 | RISK | PASS | RISK | PASS | FAIL | PASS | PASS | PASS |
| 背压 | PASS | PASS | PASS | PASS | FAIL | PASS | PASS | PASS |
| 限流/熔断 | PASS | RISK | RISK | PASS | RISK | RISK | RISK | PASS |
| 优雅关闭 | PASS | PASS | FAIL | PASS | RISK | PASS | RISK | PASS |
| 信号 | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS |
| 日志/可观测 | RISK | PASS | RISK | RISK | RISK | PASS | PASS | PASS |

> 熔断：全项目 grep 无 circuit breaker / 降级开关实现（仅 `503`、`ResourceExhausted`、TURN `Insufficient Capacity` 等拒绝式保护），记全局 RISK，不强制。

## 2. 问题清单

| # | 模块 | file:line | 类别 | 判定 | 建议修复 | 优先级 |
|---|---|---|---|---|---|---|
| 1 | tunnel | `src/tunnel/server.cpp:2058` | 关闭/泄漏 | FAIL | `WaitWorkers` 返回值被 `(void)` 丢弃；超时后 Stop 返回、对象可析构，detached worker 仍持 `this`（HandlePublic/HandleControl）→ UAF。超时应记 ERROR 并延长对象生命周期（shared 状态/泄漏式保活） | P0 |
| 2 | rpc | `src/rpc/server.cpp:936-941` | 关闭 | FAIL | `Stop()` 对每个连接 `Join()` 无超时；handler 无服务端 deadline，单个永久阻塞的 handler 就让 Stop/析构永久挂起。加 join 预算 + 超时日志（或强制 detach 并保活） | P0 |
| 3 | tunnel/rpc | `src/tunnel/server.cpp:2095-2127`、`src/rpc/server.cpp:888-901` | 错误处理 | FAIL | accept 返回空即 `continue`：EMFILE/ENFILE/POLLERR 下 poll 立即就绪 → 空转 100% CPU，且无日志。需按错误分类退避（1–100ms）+ ERROR 日志/指标，参考 `distributed/transport.cpp:462-465` 的 1ms 退避 | P0 |
| 4 | distributed | `src/distributed/transport.cpp:485` | 泄漏/崩溃 | FAIL | `std::thread(...).detach()` 未 try/catch，线程创建失败（EAGAIN）直接 `std::terminate`；且 AcceptLoop 无 `max_connections`，每连接一线程可被无限放大。加异常捕获 + 连接上限 | P0 |
| 5 | distributed | `src/distributed/transport.cpp:780-786` | 关闭 | RISK | `Stop()` 无超时等待 `workers==0`；`Dispatch()` 调协调者方法若卡住则 Stop 永久挂。加超时 + 超时后不析构协调者的保活策略 | P1 |
| 6 | network | `include/go2cpp/network/websocket.hpp:93` | 超时 | FAIL | `io_timeout` 默认 `Duration::max()`（无限）；服务端 WebSocket 读默认永久阻塞，慢/死连接长期占用 worker。默认应有限（如 30s）或强制构造参数 | P1 |
| 7 | network | `include/go2cpp/network/sse.hpp:127` | 超时 | FAIL | `write_timeout` 默认 `max()`；慢消费者让 SSE 写线程永久阻塞（心跳/事件循环停摆）。默认有限（如 10s）并映射 `Error::Backpressure` | P1 |
| 8 | tunnel | `src/tunnel/server.cpp:2199`、`:2586` | 错误处理 | RISK | `HandleControl`/`HandlePublic` 顶层无 try/catch，`bad_alloc`/`length_error` 从 detached worker 逸出 → `std::terminate`。加 `catch(...)` 关闭连接并记 ERROR | P1 |
| 9 | rpc/distributed | `src/rpc/server.cpp:322-329`、`src/distributed/transport.cpp:757` | 错误处理 | RISK | `ServerConnection::Start()` 与 `CoordinatorServer::Start()` 中 `std::thread` 构造未捕获；EAGAIN 时在 accept/启动路径抛出 → terminate。包 try/catch 并回 503/`Outcome::Failure` | P1 |
| 10 | storage | `src/storage/seglog.cpp:583-590` | 错误处理 | RISK | `SegLog::Close()` 忽略 `FlushBuffer/Sync/Close` 返回值，段尾 ENOSPC/EIO 静默；调用方无法知道最后一批记录是否落盘。返回 bool 或在失败时置故障态+ERROR（WAL 已正确，`wal.cpp:269-326`） | P1 |
| 11 | tunnel | `src/tunnel/client.cpp:335` | 关闭/泄漏 | RISK | 客户端 `Stop()` 同样 `(void)WaitWorkers(kStopTimeoutMs)`；超时后 TunnelClient 析构，DataLoop/RunLoop 仍访问 `this` | P1 |
| 12 | rpc | `src/rpc/server.cpp:445-476` | 错误处理 | RISK | `ReaderLoop` 无顶层 try/catch；`DecodeRequest`/`m_frames.clear()` 分配异常直接 terminate | P2 |
| 13 | tunnel | `src/tunnel/net.cpp:2009-2013` | 日志/错误处理 | RISK | accept 失败丢弃 `SockErrno()` 且无日志；上层只看到 nullptr。应携带 errno 返回并 WARN 一次（限频） | P2 |
| 14 | rpc | `src/rpc/server.cpp:890-897` | 日志 | RISK | `Accept(poll_ms, &status)` 的 `status` 完全未消费；listener 永久错误（EMFILE/EBADF）无任何日志 | P2 |
| 15 | p2p | `src/p2p/stun_server.cpp:218-221`、`:239-241` | 日志/错误处理 | RISK | `poll` 返回 -1 直接 `continue` 无退避；`recvfrom<=0` 静默返回（含 UDP 错误），线上无法区分丢包与故障 | P2 |
| 16 | p2p | `src/p2p/turn_rfc.cpp:1169-1172` | 错误处理 | RISK | `(void)AddAddress/AddU32/AddString` 吞编码失败，可能发出缺属性的 Success 响应；客户端只能等超时 | P2 |
| 17 | network | `include/go2cpp/network/http.hpp:761` | 关闭 | RISK | `Server::stop()` 只置 `m_stopped`，不关闭/中断正在 `serve_connection` 的连接；handler 阻塞时 stop 无法生效（无 join 语义，由调用方负责，文档需写明） | P2 |
| 18 | tunnel | `src/tunnel/server.cpp:672`、`src/tunnel/client.cpp:948,1016` | 错误处理 | RISK | `(void)FiberWriteAll(...503...)`、`(void)stream->Write(response)` 吞响应写失败，缺少「拒绝失败」的日志 | P2 |
| 19 | distributed | `src/distributed/transport.cpp:468-473` | 日志 | RISK | 超时设置失败走 `fprintf(stderr)` 而非项目日志系统，生产采集不到 | P2 |
| 20 | 全局 | `grep -rn "circuit breaker"` 无结果 | 限流/熔断 | RISK | 无熔断器：上游/DNS/磁盘持续失败时只能靠调用方重试；建议至少对 tunnel 注册与 RPC 队列加失败率熔断（不强制） | P2 |
| 21 | relay | `src/relay/relay_pipe.cpp:314-411` | 限流 | RISK | 有界队列（默认 8MiB/方向）+ stall 超时已具备，但无按连接/来源的准入；极端多连接仍可吃满内存（由上层 cap 控制） | P2 |
| 22 | network | `src/network/address_resolve.cpp:109-135` | 重试 | RISK | `getaddrinfo` 失败只 WARN 不重试，无备用解析/缓存；DNS 抖动直接表现为连接失败（有界，不崩） | P2 |
| 23 | p2p | `src/p2p/turn_server.cpp:236-241` | 日志 | RISK | `recvfrom<=0` 静默 return；relay 侧错误无计数，只能靠 `allocation_count` 推断 | P2 |
| 24 | network | `src/network/http.cpp:2001-2101` | 超时 | PASS | 读/写 10s 预算、`max_requests` 公平性、解析错误回 400 均已实现（记录为强项） | — |
| 25 | relay | `src/relay/relay_pipe.cpp:740-798` | 超时 | PASS | 写 deadline + 5ms watchdog + no-progress 上限 + Abort 双向关闭，是全项目最完整的超时实现 | — |

## 3. Top10 最危险问题（按优先级）

1. **tunnel Stop 超时后 UAF**（`src/tunnel/server.cpp:2058`）：`Stop()` 等待 worker 最多 `kHeadTimeoutMs+5s`（15s），超时后直接返回；`TunnelServer` 是栈对象/`shared_ptr` 时随即析构，而未结束的 `HandlePublic` worker 仍访问 `this`（`m_stop_cancel`、`m_inflight_*`、`m_metric_*`）。触发：大文件代理 + 客户端半停（读 0 但连接未 RST）或 TLS 大包写阻塞超过 15s。后果：重启/退出时随机 SIGSEGV。
2. **rpc Stop 永久挂起**（`src/rpc/server.cpp:936-941`）：用户 handler 阻塞（如等外部 HTTP 无超时）→ `Stop()` 的 `Join()` 永不返回，进程无法优雅退出；systemd 只能 SIGKILL，丢失在途响应。触发：任意一个不设 deadline 的慢 handler。
3. **accept 失败忙等**（`src/rpc/server.cpp:888-901`、`src/tunnel/server.cpp:2095-2127`）：进程 fd 达到 rlimit（tunnel 默认 `max_connections=1000` 与常见 `ulimit -n 1024` 接近）→ `accept` 返回 EMFILE → 立即 `continue` → poll 再次就绪（队列里仍有连接）→ 100% CPU 且无日志，新连接全部失败。触发：连接突增/大量半开连接。
4. **distributed 无上限 + detach 无异常保护**（`src/distributed/transport.cpp:485`）：每 accept 一个 detached 线程且无 `max_connections`；线程创建失败时 `std::thread` 构造抛异常，无人捕获 → `std::terminate`。触发：慢客户端批量建连（协调者端口默认无鉴权/无限流）。
5. **distributed Stop 无限等待**（`src/distributed/transport.cpp:780-786`）：`Dispatch()` 内 `coordinator->...` 任一次慢调用/锁等待即可让 `Stop()` 永久阻塞。
6. **WebSocket 默认无限读超时**（`include/go2cpp/network/websocket.hpp:93`）：默认构造即永久阻塞；服务端按默认配置部署后，死连接（拔网线，无 FIN）永久占住处理线程，直到进程重启。
7. **SSE 默认无限写超时**（`include/go2cpp/network/sse.hpp:127`）：慢消费者（TCP 窗口 0）让写线程永久阻塞，SSE 心跳停摆，且同一线程上的其它广播被拖死。
8. **tunnel worker 无顶层异常保护**（`src/tunnel/server.cpp:2199`、`:2586`）：`HandleControl/HandlePublic` 内大量 `std::string`/`vector` 分配；一旦 `bad_alloc` 从 detached 线程逸出 → `std::terminate`，整个 tunnel-server 退出。
9. **线程创建失败未捕获**（`src/rpc/server.cpp:322-329`、`src/distributed/transport.cpp:757`）：`EAGAIN`（线程数达到 RLIMIT_NPROC）时在 accept 线程内抛异常 → terminate；与 #4 同源但发生在启动路径，影响面更广。
10. **SegLog::Close 吞掉落盘失败**（`src/storage/seglog.cpp:583-590`）：段尾 `FlushBuffer/Sync/Close` 返回值全丢；磁盘满时最后一批日志以为已持久，重启后段尾截断且无日志。触发：ENOSPC/EIO（容器磁盘配额打满）。

## 4. 结论

- **强项**：`relay`（有界队列 + 双向关闭 + watchdog，`relay_pipe.cpp:314-411,740-798`）、`storage` WAL/SST（EINTR/部分写/ENOSPC 上抛/目录 fsync，`wal.cpp:269-326`、`kv.cpp:1610-1655`）、`p2p` TURN/STUN（`max_allocations=256`、poll 超时、丢包计数）、`network/http`（读写预算 + `max_requests`）、tunnel 的准入与优雅关闭（`max_connections`/`max_registrations`/`max_streams`/drain 超时/GOAWAY）。
- **弱项**：`distributed`（无连接上限、detach 无保护、Stop 无超时）与 `rpc`（accept 忙等、Stop 无限 join、handler 无 deadline）是四维中「高可用」最薄的两块；`tunnel` 功能与保护最全，但 Stop 的超时结果被丢弃（UAF 窗口）是唯一 P0 级实现缺陷。
- **横向缺失**：全项目无熔断器；`(void)` 吞返回值共 278 处（多数为 Close/Send 的合理 fire-and-forget，但 accept/Write 关键路径混在其中）。
- **建议修复顺序**：P0 #1–#4（先补 Stop 超时语义与 accept 退避，改造成本低、收益最大）→ P1 #6/#7（改默认超时，兼容旧行为需版本说明）→ P1 #10（SegLog Close 返回 bool）。
- **未覆盖**：未跑压测/故障注入（只读审计约束）；未逐行审 `network/io.cpp` 的 io_uring 后端与 `network/quic`（非服务端主循环，抽查未见错误吞没）。
