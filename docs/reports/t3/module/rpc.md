# T3 模块审查：rpc（三阶段重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated` / `5086302`（工作区另有他人 untracked 文件 `.dsh_tmp_p2c/`、`tests/bench/*`、`tests/network/http_loadgen.go`，与本模块无关、未触碰）
- **审查时间**：2026-11-17 18:44–19:10（Asia/Shanghai）
- **构建**：`.build-t3-rpc`（`cmake -B .build-t3-rpc -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），42 个目标
  全部构建成功（rc=0）
- **只读范围**：`src/rpc/**`、`include/go2cpp/rpc/**`（`git status` 可证未改动）
- **写入范围**：本报告、`docs/modules/rpc.md`、`examples/rpc/`（`rpc_demo.cpp` /
  `README.md` / `build_and_run.sh`）

> **时效（2026-11-26）**：本文为 2026-11-17 / `5086302` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标（有 1 个死选项）** | `GO2CPP_WITH_RPC=ON`、`GO2CPP_RPC_TESTS=ON`；`timeout=5000ms`、帧 4 MiB、流 1024 帧/16 MiB、server 4 worker/4096 队列；`tcp_no_delay` 字段未接线 |
| 2 | 扩展性 | **达标** | `Transport` 3 纯虚 + 3 钩子；新传输 = 1 类 + 0 核心改动；新 handler 形态 = 1–2 处；新帧类型 = 4 处 |
| 3 | 性能 | **达标** | 有专用基准 `bench_rpc.cpp`（5 项）；本轮 5 轮 `taskset`：协议 **83.6 ns/op**、序列化 **33.3 ns/op**、RPC p50 **101.1 µs**、echo p50 **19.7 µs**、连接复用 **20.7x**；1e6 延迟 p50 **108.9 µs** / p99 **234.4 µs** |
| 4 | public API | **达标（2 个待修项）** | 脚本口径 `public_methods=68`、`tests_only=5`，逐条判定 0 删除；`tcp_no_delay` 死字段、`set_timeout` 非原子已记录 |
| 5 | 用法演示 | **已改进** | tests 5 个可执行、合计 **2,730,775 checks / 0 failures**；`examples/rpc` 从 1 场景扩到 4 场景（unary/错误/取消/流式），rc=0 |
| 6 | 文档时效 | **已改进** | `docs/modules/rpc.md` 发现 20+ 处过期（线程模型、flags、性能数字、`/tmp` 死链），已全部修正；行号基线 `5086302` |
| 7 | 总结论 | **达标 + 已改进** | 未修项均为「需改 `src/rpc`」或「平台既有规避」，见 §7.3 |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake option

| option | 默认 | 定义位置 | 行为 |
|---|---|---|---|
| `GO2CPP_WITH_RPC` | **ON** | `cmake/Go2CppRpc.cmake:21` | 建 `go2cpp_rpc`（STATIC）+ 测试目标；OFF 直接 `return()`（`:23-25`） |
| `GO2CPP_RPC_TESTS` | **ON** | `cmake/Go2CppRpc.cmake:75` | 测试目标开关，但还需 `GO2CPP_BUILD_TESTS` 为 ON（`:77`） |

依赖目标检查：`go2cpp_frame` / `go2cpp_reflect` / `go2cpp_log` / `go2cpp_platform`
（`cmake/Go2CppRpc.cmake:27-33`）；链接面 `go2cpp_rpc → frame + reflect + log +
platform + Threads`（`:66-67`），**不依赖 `go2cpp_network`**（只有 WebSocket 测试
才额外链 network，`:122-127`）。

### 1.2 ClientOptions / ServerOptions 默认值

`ClientOptions`（`include/go2cpp/rpc/client.hpp:122-140`）：

| 字段 | 默认值 | 语义 |
|---|---|---|
| `connect_timeout` | **1000 ms** | 建立连接超时（`client.cpp:992`） |
| `timeout` | **5000 ms** | 单次调用默认超时（`TryCall`/`CallStatus`/`PendingCall::Wait`） |
| `max_payload_bytes` | **4 MiB** | 单帧载荷上限，必须与服务端一致（`client.cpp:176` 的 `MakeFrameSpecFromOptions`） |
| `checksum` | **true** | 帧 CRC-32/IEEE |
| `max_stream_frames` | **1024** | 客户端流缓冲帧数上限，超过以 `kResourceExhausted` 结束 |
| `max_stream_bytes` | **16 MiB** | 客户端流缓冲字节上限 |
| `tcp_no_delay` | **true** | 声明「开 TCP_NODELAY」——**当前未接线**（见 §4.3） |
| `caller_read` | **true** | 可 poll 传输由调用线程自读；Windows 强制 false（`client.cpp:180-187`） |

`ServerOptions`（`include/go2cpp/rpc/server.hpp:124-148`）：

| 字段 | 默认值 | 语义 |
|---|---|---|
| `max_payload_bytes` | **4 MiB** | 单帧载荷上限，必须与客户端一致 |
| `checksum` | **true** | 帧 CRC |
| `backlog` | **128** | listen backlog |
| `accept_poll_ms` | **20** | accept 轮询间隔；`Stop` 最坏延迟 |
| `max_connections` | **1024** | 在线连接上限，超出立即关闭 |
| `worker_threads` | **4** | 每连接工作线程数（0 按 1） |
| `max_pending_requests` | **4096** | 每连接待执行队列上限，满时回 `kResourceExhausted` |
| `inline_fast_sync_calls` | **true** | 读线程直通快速同步调用 |
| `inline_cost_threshold_us` | **100** | 直通耗时阈值（µs），超过后永久回退 worker |

### 1.3 默认可用能力

**开箱可用**（默认选项、默认构建）：

- 同步 `Call`/`TryCall`/`CallStatus`、异步 `AsyncCall` + `Cancel`、`Ping` 心跳；
- 服务端流 `OpenStream` + `ServerStream::Send`/`Finish`/`cancelled`；
- `TcpTransport`/`TcpListener`（Linux 与 Windows 同一份实现，`transport.hpp:5`）、
  `WebSocketTransport` 适配器（头文件模板，需 `go2cpp_network` 目标）；
- 4 MiB 帧、CRC 校验、5 s 调用超时、1 s 连接超时；
- 服务端 1024 连接 × 4 worker × 4096 队列；客户端流缓冲 1024 帧 / 16 MiB；
- 追踪上下文可选注入（`kFlagTrace`，默认不置位时字节流与旧版一致）。

**默认不可用**（刻意划界）：IDL/代码生成、TLS、压缩、服务发现/负载均衡/重连、
deadline 传播、metadata/拦截器（`docs/modules/rpc.md` §1）。

**默认配置的两个已知偏差**：

1. `tcp_no_delay` 字段没被 `src/rpc` 读取，`TcpTransport` 在 connect 与 accept 后
   **无条件** `SetNoDelay`（`src/rpc/transport.cpp:65-68`、`:523-524`）——即
   「false」不生效；
2. `caller_read=true` 在 Windows 被硬编码为 false（`src/rpc/client.cpp:180-184`），
   原因是 Windows 本机验证会挂死（代码注释）。即同一默认值在 Windows 上
   行为不同：走独立读线程，延迟更高。

---

## 2. 扩展性：扩展点与「新增需改几处」

### 2.1 `Transport` 接口（可替换传输）

`Transport`（`include/go2cpp/rpc/transport.hpp:88-134`）只有 3 个纯虚：

| 动作 | 行号 | 约束 |
|---|---|---|
| `WriteAll(data, size, status)` | `transport.hpp:99` | 写完或失败，不允许部分写成功后返回成功 |
| `Read(data, size, status)` | `transport.hpp:108` | 阻塞到 ≥1 字节/EOF/错误；0=对端关闭，-1=错误 |
| `Close()` | `transport.hpp:111` | 可跨线程唤醒阻塞读；幂等；之后写快速失败 |

另有 3 个**可选**钩子（都有默认实现）：`fd()`（`:117`，返回 `SocketHandle`，
默认 `kInvalidSocket`）、`pollable()`（`:123`，默认 false）、`WaitReadable()`
（`:130`，默认 -1）。

注入点已经就绪：

- 客户端 `Client(std::unique_ptr<Transport>, ClientOptions)`：`client.hpp:375`；
- 服务端 `Server::AddConnection(std::unique_ptr<Transport>)`：`server.hpp:210`。

**新增一种传输 = 1 个新类（实现 3 纯虚）+ 0 处核心改动**；若要启用客户端自读，
再实现 `pollable`/`WaitReadable` 2 个钩子。`WebSocketTransport` 就是这么接的
（`websocket_transport.hpp`，`tests/rpc/test_rpc_websocket.cpp:102`）。

### 2.2 `GO2CPP_RPC_SERVICE` 注册

- 宏定义：`registry.hpp:708-711`，展开成 `RpcMethods(Service*)` 的 ADL 重载；
- 方法表上限 **12 个**（`GO2CPP_RPC_DETAIL_ENTRY_12`，`registry.hpp:688-711`）；
- 注册入口：`ServiceRegistry::AddService`（`registry.hpp:547`，模板；
  `Server::Register` 在 `server.hpp:178` 转调）；ADL 找不到方法表时静态断言
  提示（`registry.hpp:550-554`）；
- 显式注册（不用宏）：`AddBindings`（`registry.hpp:570`）+ `Method<M>("Name")`
  （`registry.hpp:496-505`）。

**新增一个服务/方法 = 1 行宏 + 1 行 Register**；若要改线上方法名或参数类型，
`Method<&S::M>("Other")` 显式形式可避免改宏。

### 2.3 流式 / 取消扩展点

| 扩展点 | 位置 | 说明 |
|---|---|---|
| 服务端流发送 | `server.hpp:83` `Send<T>`、`:99` `SendSerialized`、`:106` `Finish` | handler 内逐条推；返回后框架补 `StreamEnd` |
| 服务端取消感知 | `server.hpp:109` `cancelled()`；`registry.hpp:116-120` `CallContext::cancelled()`/`done()` | 长循环轮询 |
| 客户端流接收 | `client.hpp:206` `Next<T>`、`:239` `Finish`、`:242` `Cancel` | 超时/取消/背压均已有 |
| 协议标志 | `protocol.hpp:87-95` `kFlagStreaming`/`kFlagTrace`/`kFlagSyncOnly` | 版本内扩展点；不置位时向前兼容 |

### 2.4 「新增需改几处」计数

| 扩展动作 | 必改处数 | 位置 |
|---|---|---|
| 新增一种**传输** | **1 个类 + 0 处核心** | 实现 `transport.hpp:99/108/111`；`client.hpp:375` / `server.hpp:210` 已预留注入点 |
| 新增一种 **handler 签名形态** | **1–2 处** | `registry.hpp:290-465`（`MethodBinder` trait）+ `server.cpp:707-727`（流式/非流式分发） |
| 新增一种**帧类型** | **4 处** | `protocol.hpp:77-85`（enum）+ `:144-204`（Encode/Decode）+ `server.cpp:436-446` + `client.cpp:732-744` |
| 新增**流/取消语义** | **0 处** | 复用 `ServerStream` / `CallContext` / `ClientStream` / `kFlag*` |
| 新增**服务/方法** | **2 行** | `GO2CPP_RPC_SERVICE` + `server.Register` |

结论：扩展性达标；传输与流/取消都有正式缝，新增帧类型需要动 4 处（协议层固有
成本，不算架构债）。

---

## 3. 性能

### 3.1 有没有基准

**有专用基准**：`tests/rpc/bench_rpc.cpp`（384 行），CMake 目标
`go2cpp_rpc_bench`（`cmake/Go2CppRpc.cmake:114-117`，不注册 ctest）。5 项：

| 项 | 调度 | 规模 |
|---|---|---|
| 序列化下限 | `RPC_BENCH_ONLY=serialize` | 默认 1e7 |
| 协议完整路径（EncodeRequest + CRC32 帧 + Feed + DecodeRequest） | `RPC_BENCH_ONLY=protocol` | 默认 1e7 |
| TCP echo 1B 网络下限 | `RPC_BENCH_ONLY=echo` | 默认 1e4 |
| RPC 同步调用（复用连接） | `RPC_BENCH_ONLY=rpc` | 默认 1e6，可调 |
| 前/后对比（每次新建连接 vs 复用） | `RPC_BENCH_ONLY=legacy` | 默认 2000 |

另：`tests/rpc/test_rpc.cpp` 的 1e6 延迟用例（`test_rpc.cpp:511`）与服务端
压测（`rpc_a2_stress.hpp`）也输出时序数字。

### 3.2 本轮 5 轮 `taskset` 数据

命令（每轮独立进程，Release，`taskset -c 2-9`）：

```bash
for i in 1 2 3 4 5; do
  RPC_BENCH_ONLY=protocol  taskset -c 2-9 .build-t3-rpc/go2cpp_rpc_bench
  RPC_BENCH_ONLY=serialize taskset -c 2-9 .build-t3-rpc/go2cpp_rpc_bench
done
for i in 1 2 3 4 5; do
  RPC_BENCH_ONLY=rpc RPC_BENCH_ITERS=200000 taskset -c 2-9 .build-t3-rpc/go2cpp_rpc_bench
done
```

| 指标 | 5 轮原始值 | 中位 / 均值 | 口径 |
|---|---|---|---|
| 协议完整路径 | 86.5 / 82.4 / 85.5 / 80.2 / 83.2 ns/op | 中位 **83.2**，均值 **83.6** | 1e7 次/轮，含 CRC32 与半包重组 |
| 序列化 + 反序列化 | 33.3 / 34.5 / 32.2 / 32.7 / 33.6 ns/op | 中位 **33.3**，均值 **33.3** | 1e7 次/轮，`UserId`（9 B） |
| RPC `Call<User>` p50 | 101.8 / 101.1 / 106.6 / 98.9 / 99.1 µs | 中位 **101.1** | 20 万次/轮，复用连接 |
| RPC 均值 | 114.5 / 114.2 / 120.0 / 112.7 / 111.9 µs | 均值 **114.6** | 同上 |
| RPC 吞吐 | 8724 / 8749 / 8329 / 8867 / 8928 次/s | 中位 **8749** | 同上 |
| TCP echo 1B p50 | 19.7 / 18.8 / 20.8 µs | 中位 **19.7** | 1e4 次/轮，3 轮 |
| 连接复用加速 | 前 406.7 µs p50（均值 1886.7）→ 后 98.6 µs p50（均值 91.1） | **20.7x** | 2000 次/轮 |

1e6 端到端（`go2cpp_rpc_test`，含 1e5 并发）：

```text
clients=8 threads=32 total=100000 ok=100000 fail=0 wall=479.4ms throughput=208611/s
n=1000000 ok=1000000 fail=0 wall=122623.0ms throughput=8155/s
p50=108.9us p90=179.6us p99=234.4us p999=316.1us max=6628.0us mean=122.5us
```

### 3.3 结论

- 协议 + 序列化相对 101 µs 的 RTT 只占约 **0.08%**，瓶颈在 syscall 与服务端
  唤醒/分派，不在编解码；
- echo 19.7 µs vs RPC 101.1 µs ≈ **5.1x**，其中包含「入队 + worker 唤醒 +
  handler 调用 + 序列化 + 写锁」；客户端读线程唤醒已被 `caller_read` 省掉；
- 与旧文档（协议 109.2 / 序列化 70.5 ns/op、echo 106.2 µs、5.6x）相比，
  当前实现明显更快，旧数字已过期（§6）。

**基准本身的 2 个小瑕疵**（tests 只读，未改）：

1. `bench_rpc.cpp:10` 注释写 `RPC_BENCH_LEGACY_ITERS` 默认 1e4，实际
   `main:379` 是 2000；
2. 基准输出只有单轮分位，没有 CV/多轮统计（本报告用 5 轮手工取中位规避）。

---

## 4. public API 面

### 4.1 脚本统计（`scripts/scan_public_api.py`）

脚本口径（扫描 `include/go2cpp/**/*.hpp` 的 `public:` 区段方法名，按「src 中 0
引用、tests 中 >0 引用」判 tests-only）：

```text
$ python3 scripts/scan_public_api.py --max 120
public_methods=2969 tests_only=394
```

rpc 子集（用同一逻辑过滤 `include/go2cpp/rpc/*.hpp`）：

```text
rpc public_methods=68
rpc tests_only=5
TryCall        client.hpp            test=19  src=0
CallStatus     client.hpp            test=17  src=0
AsyncCall      client.hpp            test=7   src=0
AddService     registry.hpp          test=4   src=0
WebSocketTransport websocket_transport.hpp test=3 src=0
```

脚本的已知噪声（不重复计入）：把返回类型/数据成员 `Status`、`constexpr`、
`lock`、`m_id`、`m_sender`、`memcpy` 当方法名；`public_methods=68` 是文本口径，
按「真实 public 方法（不含构造/析构/数据成员）」人工去噪后约 **75** 个。

### 4.2 tests-only 候选逐条判定

| 候选 | 定义 | 使用位置 | 判定 |
|---|---|---|---|
| `TryCall` | `client.hpp:429` | `tests/rpc/test_rpc.cpp:139` 等 19 处、`examples/rpc/rpc_demo.cpp` | **用户 API，保留**（无异常版本，文档 §6 承诺） |
| `CallStatus` | `client.hpp:464` | `test_rpc.cpp:144-147/208-209` 等 17 处 | **用户 API，保留**（无返回值调用） |
| `AsyncCall` | `client.hpp:486` | `test_rpc.cpp:281` 等 7 处、`examples/rpc` | **用户 API，保留**（异步 + 取消入口） |
| `AddService` | `registry.hpp:547` | `test_rpc_protocol.cpp:57/59/97/135` | **注册入口（模板），保留**；`Server::Register` 间接调用（`server.hpp:179`） |
| `WebSocketTransport` | `websocket_transport.hpp:65` | `test_rpc_websocket.cpp:87/102` | **可选传输适配器，保留**；当前 WebSocket 端到端唯一路径 |

`Call` 是用户 API（`client.hpp:404`；`test_rpc.cpp:133` 等 40 处使用），脚本因
src 中存在同名符号（`CallState` 等）没有把它列为候选；`ping_wait` 是协议细节
（`detail::CallState::ping_wait`，`client.hpp:153`），位于 `rpc::detail` 命名空间，
不属于 public API，保留。

### 4.3 private / 协议细节候选判定

| 候选 | 位置 | 判定 |
|---|---|---|
| `ClientOptions::tcp_no_delay` | `client.hpp:136` | **死选项**：`src/rpc` 无任何读取；`TcpTransport` 无条件开 TCP_NODELAY。公共字段承诺了无效能力 → 应删或接线；本轮 `src` 只读，**不修**，已写入报告与模块文档 §8/§11 |
| `ServerStream` 公开构造 | `server.hpp:74`（`explicit ServerStream(shared_ptr<detail::StreamSender>)`） | 暴露 `detail::StreamSender`；框架内部用（`server.cpp:710`），理想应为 private+friend。**不修**（改头文件超出只读范围，且破坏框架构造） |
| `Client::set_timeout` | `client.hpp:391` | 注释称「线程安全：仅影响之后发起的调用」，实现是普通写 `m_options.timeout`，与并发读（`TryCall`/`WaitCall`）构成数据竞争。**契约与实现不一致**；本轮只读不修，模块文档已注明「非原子，需外部同步」 |
| `detail::CallState/StreamState/Connection` | `client.hpp:145/163/71` | `detail` 命名空间内部类型，**不算 public API**；`ping_wait` 是 Pong 防串线细节 |
| `Transport::fd/pollable/WaitReadable` | `transport.hpp:117/123/130` | 有默认实现的可选钩子，**保留**（诊断/自读路径需要） |

**结论**：无删除项；2 个应修项（`tcp_no_delay`、`set_timeout` 契约）与 1 个
封装瑕疵（`ServerStream` 公开构造）记录在案，均需改 `src/rpc`/头文件，本轮
只读约束下明确不修。

---

## 5. 用法演示

### 5.1 tests 覆盖（足够）

| 测试 | checks | 覆盖 |
|---|---|---|
| `go2cpp_rpc_protocol_test` | **206** | 注册/重名/非法名/冻结、5 种 handler 签名、协议往返、trace 尾部、畸形输入、10 万随机帧、1e6 协议压测（40.6 ns/op） |
| `go2cpp_rpc_test` | **159** | 5 类签名、错误码、超时恢复、异步取消、非流式取消传播（`CallContext`）、有界队列、异常隔离、8×4 并发 1e5、1e6 延迟、伪造 call_id、断连 |
| `go2cpp_rpc_stream_test` | **1457** | 1000 条顺序、接收超时恢复、取消传播、64 帧背压、4 并发流、断连 |
| `go2cpp_rpc_cross_test` | **2,728,879** | 跨平台 golden 字节/帧头/半包、错误域、AF_UNIX、`SocketHandle` 位宽、A2 压力（含随机帧） |
| `go2cpp_rpc_websocket_test` | **74** | 握手 + 调用 + 流 + 心跳 + 关闭 |
| 合计 | **2,730,775** | 全部 0 failures |

`ctest --test-dir .build-t3-rpc -R go2cpp_rpc`：4 个默认测试全过
（ctest 总耗时 135.45 s，含 websocket Not Run 0 s）；websocket 测试在首次构建未构建时显示 `Not Run`，单独构建后
`74 checks, 0 failures`（rc=0）。

### 5.2 `examples/rpc`（已改进）

改进前：只演示 1 个 unary 调用（97 行），没有流式/错误/Cancel。

改进后（`examples/rpc/rpc_demo.cpp`，200 行）：

1. unary：`Call<EchoReply>("Echo.Echo", ...)`；
2. 错误路径：`TryCall("Echo.Missing", ...)` → `NOT_FOUND`；
3. 异步取消：`AsyncCall("Echo.Slow")` + 20 ms 后 `Cancel()` → `CANCELLED`；
4. 服务端流：`OpenStream("Echo.Watch", {3})` + `Next` 逐条 → `OK`。

同步更新 `README.md`（4 场景说明 + 预期输出 + `BUILD_DIR` 用法）与
`build_and_run.sh`（去掉了对 `go2cpp_network/sync/io/...` 的无关链接，只留
`rpc/frame/reflect/log/platform/hash`；默认构建目录从 `.build-p204` 改为
`.build`，避免旧副本目录）。

验证（真实运行，rc=0）：

```text
$ BUILD_DIR=.build-t3-rpc examples/rpc/build_and_run.sh
server listening on 127.0.0.1:36449
call: reply = echo: hello
error: code = NOT_FOUND
cancel: code = CANCELLED
stream: seq = 0, text = chunk-0
stream: seq = 1, text = chunk-1
stream: seq = 2, text = chunk-2
stream: end code = OK
```

### 5.3 结论

tests 覆盖已经足够（含流式/错误/Cancel/背压/断连/跨平台）；示例是短板，已补到
4 个场景并实测 rc=0。**已改进**。

---

## 6. 文档时效（`docs/modules/rpc.md`）

行号基线：旧文档为审查前版本（`git show 5086302:docs/modules/rpc.md`，362 行）。
发现并修正的过期处：

| # | 旧位置 | 过期内容 | 代码证据 / 修正 |
|---|---|---|---|
| 1 | 旧 3 行 | 状态日期 2026-11-01 | 改为 2026-11-17 复核、HEAD 5086302 |
| 2 | 旧 6 行 | 性能报告指向 `/tmp/rpc.md` | 该文件不存在；改为 `docs/reports/t3/module/rpc.md` |
| 3 | 旧 58 行 | `go2cpp_rpc` 只链 frame+reflect+Threads | 实际还链 `log`+`platform`（`cmake/Go2CppRpc.cmake:66-67`） |
| 4 | 旧 62-63 行 | 目标表缺 `cross_test`；websocket 条件不全 | 补 `go2cpp_rpc_cross_test`，条件写 `TARGET go2cpp_network AND NOT WIN32`（`:90-91`、`:122`） |
| 5 | 旧 66-70 行 | 构建/复现用 `.build-bento-wsl` | 统一改 `.build`（通用目录，且不再引用旧副本） |
| 6 | 旧 74 行 | 环境变量只列 3 个 | 补 `RPC_CONCURRENT_CLIENTS`、`RPC_PROTOCOL_ITERS`、`RPC_BENCH_ONLY` 等（`test_rpc.cpp:7-9`、`bench_rpc.cpp:7-10`、`:362`） |
| 7 | 旧 147 行 | flags 只写「bit0=流式」 | 实际 3 位：`kFlagStreaming=0x1`、`kFlagTrace=0x2`、`kFlagSyncOnly=0x4`（`protocol.hpp:87-95`） |
| 8 | 旧 148 行 | 未提 trace 尾部 | 补 32 字节 TraceContext 尾部与「不置位时兼容 v1」（`protocol.hpp:21-24`） |
| 9 | 旧 161-169 行 | 签名表缺 `CallContext` | 补第 6 种形态（`registry.hpp:38`、`registry.hpp:92-120`） |
| 10 | 旧 202-203 行 | 「等待路径先自旋 100 µs」 | 当前无自旋：`caller_read` + `WaitReadable` + 读权轮转（`client.cpp:178-187`、`:408-418`） |
| 11 | 旧 211 行 | 「一条连接一个读线程」 | 默认 `caller_read=true` 时无独立读线程；非 pollable/Windows 才起（`client.cpp:202-207`、`:180-184`） |
| 12 | 旧 217-236 行 | 服务端图「普通请求读线程直接执行」、每连接 2 线程 | 实际 1 reader + 4 worker 池 + 有界队列；仅 `kFlagSyncOnly` 快调用可直通（`server.cpp:499-521`、`:321-323`） |
| 13 | 旧 235-236 行 | `ServerOptions` 只列 5 项 | 补 `worker_threads`/`max_pending_requests`/`inline_fast_sync_calls`/`inline_cost_threshold_us`（`server.hpp:124-148`） |
| 14 | 旧 240 行 | 「Transport 只要求四个动作（含 fd）」 | 3 纯虚 + 3 可选钩子（`transport.hpp:99/108/111/117/123/130`） |
| 15 | 旧 242 行 | 「POSIX 阻塞 socket + poll」 | 已跨平台（Winsock 同一份实现，`transport.hpp:5`、`transport.cpp`） |
| 16 | 旧 243 行 | 「客户端与服务端都开 TCP_NODELAY」 | 实际无条件开；`tcp_no_delay` 未接线（`transport.cpp:65-68`、`:523-524`） |
| 17 | 旧 254-285 行 | 性能表全部旧数字（109.2/70.5 ns、97.3 µs、106.2 µs、5.6x、0.92x） | 本轮 5 轮：83.6/33.3 ns、101.1 µs、19.7 µs、20.7x、5.1x（§3） |
| 18 | 旧 287-298 行 | 物理下限「两次跨线程唤醒（含客户端读线程）」 | 自读路径去掉客户端读线程，只剩服务端唤醒（`client.cpp:178-179`） |
| 19 | 旧 302-319 行 | objdump 表当成现行 | 标注「2026-11-01 历史构建，本轮未复测」 |
| 20 | 旧 321-329 行 | 测试表缺 cross；1e6/并发数字旧 | 补 cross；更新 8155 次/s、208611 次/s、2,730,775 checks |
| 21 | 旧 334-341 行 | 复现命令旧目录/缺 websocket | 改 `.build`，补 cross/websocket 与实测通过说明 |
| 22 | 旧 347-350 行 | 「流式串行（worker 单线程）」「普通 handler 阻塞读线程」 | 均不成立：4 worker 池、慢 handler 不在读线程（`server.cpp:321-323`、`:499-521`） |
| 23 | 旧 47 行 | 「12 个方法覆盖全部签名形态」 | UserService 确实 12 个方法，但不含 `CallContext`（在 `test_rpc.cpp:39` 的 ProbeService），已拆开描述 |

另：旧文档 §8 说「自定义传输：实现 Transport 即可」——正确，已保留并补充 3 个
钩子的边界。

修正后 `docs/modules/rpc.md` 不再引用 `/tmp`，全部行号/默认值/命令均可按
`5086302` 复现。

---

## 7. 结论

### 7.1 达标项

1. **默认配置**：RPC 默认 ON，默认即可用 unary/async/stream/cancel/ping；
   超时、帧上限、队列、worker、流缓冲都有有限默认值（§1）。唯一缺陷是
   `tcp_no_delay` 死字段。
2. **扩展性**：`Transport` 3 纯虚 + 注入点；服务注册 ADL；流/取消均有公开钩子；
   新增传输 1 类 0 改动、新增 handler 形态 1–2 处、新增帧类型 4 处（§2）。
3. **性能**：有专用基准，5 轮 `taskset` 数据完整；协议 83.6 ns/op、序列化
   33.3 ns/op、RPC p50 101.1 µs、echo 19.7 µs、复用加速 20.7x（§3）。
4. **public API**：脚本口径 68 个 public 方法、5 个 tests-only 全部判定保留；
   无删除项（§4）。
5. **用法演示**：tests 2,730,775 checks 全过；`examples/rpc` 已扩到 4 场景，
   rc=0（§5）。
6. **文档时效**：23 处过期全部修正（§6）。

### 7.2 已改进

- `docs/modules/rpc.md`：重写为 2026-11-17 复核版（线程模型、flags、选项、
  性能数字、测试表、复现命令全部对齐 `5086302`）。
- `examples/rpc/rpc_demo.cpp`：1 场景 → 4 场景（unary/错误/取消/流式）。
- `examples/rpc/README.md`：同步 4 场景、预期输出、构建目录说明。
- `examples/rpc/build_and_run.sh`：去掉无关链接库（只留 rpc 实际依赖），
  默认构建目录改 `.build`，`BUILD_DIR=.build-t3-rpc` 实测 rc=0。

### 7.3 明确不修（理由）

| 项 | 位置 | 不修理由 |
|---|---|---|
| `tcp_no_delay` 未接线 | `client.hpp:136` vs `transport.cpp:68` | 修复需改 `src/rpc/transport.cpp`/`client.cpp`，本轮源码**只读**；已上报父任务与模块文档 |
| `set_timeout` 非原子 | `client.hpp:391` | 同上；改为 `std::atomic<milliseconds>` 或加锁涉及 API/ABI 取舍，超出只读范围 |
| `ServerStream` 公开构造 | `server.hpp:74` | 改 private+friend 会动头文件与 `server.cpp` 构造点，只读；且不影响外部正确性 |
| `bench_rpc.cpp` 注释默认 1e4 vs 实际 2000 | `bench_rpc.cpp:10` vs `:379` | tests 只读；仅注释错误，不影响测量 |
| `registry.hpp:631` 注释「最多 8 个方法」 | `registry.hpp:631` vs 宏支持 12（`:688-711`） | 源码只读；模块文档已按实际 12 描述 |
| Windows `caller_read` 强制 false | `client.cpp:180-184` | 平台既有规避（Windows 本机验证会挂死），改需 Windows 实测环境；文档已注明 |
| 客户端读线程/服务端 worker 可观测性 | — | 无公开指标/日志钩子；属于功能增强，不在本次审查范围 |

### 7.4 复现命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-rpc -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-rpc --target go2cpp_rpc_protocol_test go2cpp_rpc_test \
  go2cpp_rpc_stream_test go2cpp_rpc_cross_test go2cpp_rpc_bench go2cpp_rpc_websocket_test -j
ctest --test-dir .build-t3-rpc -R go2cpp_rpc --output-on-failure
taskset -c 2-9 .build-t3-rpc/go2cpp_rpc_bench            # 全量（1e6 + 1e7）
python3 scripts/scan_public_api.py --max 120             # 全仓 public API 口径
BUILD_DIR=.build-t3-rpc examples/rpc/build_and_run.sh    # 示例 rc=0
```

**工作区改动（`git status` 可证）**：

- `docs/modules/rpc.md`（修正）
- `examples/rpc/rpc_demo.cpp`、`README.md`、`build_and_run.sh`（更新）
- `docs/reports/t3/module/rpc.md`（本报告，新增）

`src/rpc/**`、`include/go2cpp/rpc/**` **未改动**。

---

# 追加审查（2026-11-18，基线 `665539a`，分支 `feat/isolated`）

> 本段为「大任务 4 · 模块 rpc 补 3 节」的追加内容，**不修改**上文已有 7 节。
> `src/rpc/**`、`include/go2cpp/rpc/**` 全程只读；本轮只改本报告、
> `tests/rpc/test_rpc_api_surface.cpp`（新增补测）与 `cmake/Go2CppTests.cmake`
> （注册 `go2cpp_rpc_api_test`，独立 main / 独立 target）。

## 8. 代码正确性缺陷清单
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| D1 ~Client 不等读线程 | P1 | 已修（先前，JoinReader 2s 兜底） | 先前 |
| D7 set_timeout data race | P1 | 已修（先前，atomic 快照） | 先前 |
| D2 AddConnection/Stop 生命周期 | P2 | 已修（connections 锁内 Start；Join 自线程 detach） | 2f5a978 |
| D4 service 裸指针契约 | P2 | 未修（破坏性 API 变更，文档化契约） | — |
| D14 SendSerialized null UB | P2 | 已修（先前，入口防御 + Writer::Bytes） | 先前 |
| D17 tcp_no_delay 死字段 | P2 | 已修（先前，接线到 TcpTransport） | 先前 |
| D3/D5/D6/D8–D13/D15/D16 | P3 | 未修（逐条理由见 §8.6 处置表） | — |


审查范围：`src/rpc/{client,server,protocol,transport,registry,status}.cpp`（3,336 行）
与 `include/go2cpp/rpc/*.hpp`（1,788 行），重点四类：调用生命周期（客户端/服务端析构）、
超时/取消竞态、proto 编解码边界、`tcp_no_delay` 死字段。严重度：P0 崩溃/数据损坏、
P1 契约破坏/UB、P2 功能缺陷/资源风险、P3 边界/一致性。

### 8.1 调用生命周期（客户端/服务端析构）

| # | 级别 | 位置 | 缺陷 | 影响 | 建议修法 |
|---|---|---|---|---|---|
| D1 | **P1** | `src/rpc/client.cpp:1009-1016`（`~Client` 只 Close）、`:190-199`（`~Connection` join/detach）、`:205-206`（读线程持 `shared_ptr`） | `~Client` 不等待读线程退出，`Connection` 由读线程的 `shared_ptr` 续命，析构只保证「已 shutdown」 | 自定义 `Transport` 若未实现「`Close` 唤醒阻塞读」契约，`~Client` 返回后读线程 + fd 仍存活；进程内反复建/删 Client 会累积线程直到该 Transport 读超时。析构语义不是「资源已释放」 | `~Client` 在 Close 后等待连接引用计数归零（或 `Connection` 增加 `Join()`，析构前调用；读线程自我析构分支保留 detach） |
| D2 | **P2** | `src/rpc/server.cpp:788-811`（`AddConnection` 无生命周期锁）、`:343-352`（`Join` 无自我 detach）、`:314-316`（析构只 Close） | `Server::AddConnection` 由**外部线程**（WebSocket 路径）调用时，与 `Stop()` 并发：push 后 `Start()` 在锁外（`:809`），`Stop` 可能已 swap/Close/Join 完返回；随后 `Start` 创建的线程在已 Stop 的连接上运行，最后一个 `shared_ptr` 在该线程释放时 `~ServerConnection`→`Close`，但 `Join` 若被调用会 `join` 自己 | 极端时 `std::system_error`（`Resource deadlock avoided`）或线程泄漏；`Stop` 返回后仍有连接线程在跑，违反「Stop 后无线程」契约 | `AddConnection` 全程持 `m_lifecycle_mutex`（或 Stop 后在锁内二次扫描并 Join）；`ServerConnection::Join` 增加 `get_id()==this_thread::get_id()` 时 detach 的分支（与 `client.cpp:193-197` 同款） |
| D3 | P3 | `include/go2cpp/rpc/server.hpp:74` | `ServerStream` 公开构造接受 `std::shared_ptr<detail::StreamSender>`，把 `detail` 类型暴露到 public 面 | 用户可持有/伪造 sender（纯虚不可构造，实际只能传 nullptr），封装泄漏；框架构造点 `server.cpp:710` 被迫走 public 构造 | 改 private + `friend class ServerConnection`，或提供 `detail::MakeServerStream` 工厂 |
| D4 | P2 | `include/go2cpp/rpc/registry.hpp:520`（`void* service` 裸指针）、`server.hpp:174` 注释 | 注册表只存服务对象裸指针，无生命周期校验 | 用户让服务对象先于 `Server` 析构 → handler 调用 UAF（崩溃/数据损坏），且无任何运行时防护 | 文档已声明契约；工业级可改为 `shared_ptr` 或注册时登记 weak 令牌（API 变更，需评估） |
| D5 | P3 | `src/rpc/server.cpp:138`（`ServerImpl* m_server`）、`:705`（`Process` 用 `m_server->Registry()`） | `ServerConnection` 持有 `ServerImpl` 裸指针 | `Stop()` 先 join 全部连接线程（`:861-866`）后才析构 `ServerImpl`，当前顺序安全；但依赖「Stop 一定被调用」这一不变式（`~ServerImpl` 兜底 `:176`） | 记录不变式；若未来支持「连接脱离 Server 存活」需改 `shared_ptr`/`weak_ptr` |
| D6 | P3 | `include/go2cpp/rpc/client.hpp:303-325`（`PendingCall::Wait` 持 `m_connection` shared_ptr） | `Client` 析构后 `PendingCall` 仍可 `Wait`，得到 `kUnavailable` | 安全（shared_ptr 保活 + 连接已 Close），但语义是「句柄比 Client 活得久返回错误」而非 UB | 文档写明；无需改代码 |

### 8.2 超时 / 取消竞态

| # | 级别 | 位置 | 缺陷 | 影响 | 建议修法 |
|---|---|---|---|---|---|
| D7 | **P1** | `include/go2cpp/rpc/client.hpp:391`（`set_timeout` 普通写）vs 读点 `client.hpp:444`/`:475`/`:1077`、`client.cpp:1052-1057`/`:1097` | 注释承诺「线程安全：仅影响之后发起的调用」，实现是**非原子** `m_options.timeout` 读写，与并发 `Call`/`TryCall`/`Ping`/`OpenStream` 构成 C++ data race（UB） | 32 位平台可能撕裂读到半更新的 64 位毫秒值；形式上是未定义行为；`WaitCall` 每次重新读 `m_options.timeout`，同一调用可能用两个不同超时 | 改 `std::atomic<std::int64_t> m_timeout_ms`，`set_timeout` store + 各读点 load；或调用发起时快照一次并全程传递（更符合「仅影响之后发起的调用」字面语义） |
| D8 | P3 | `src/rpc/client.cpp:445-455`（自读超时复查）、`:466-475`（读线程路径复查）、`:333-347`（`FinishTimedOutCall`）、`:804-814`（`HandleResponse` 置 done） | 超时分支在 `state->mutex` 内复查 `done==false` 后解锁，再调 `FinishTimedOutCall`；响应可能在这条缝隙落地，`FinishTimedOutCall` 只做 `if (!state->done)` 保护 | 极小概率把「已成功的响应」报成 `kDeadlineExceeded`（响应仍被丢弃，不会串线）。P2-05 已修 wait 谓词边界，这是剩余的「复查→摘表」窗口 | `FinishTimedOutCall` 返回 `bool`/`Status`：fence 内若发现 `done` 已置位则返回真实状态；或把「复查 + 摘表 + 置 done」合并到同一 `state->mutex` 临界区 |
| D9 | P3 | `src/rpc/client.cpp:548-553`（`NextStreamFrame` 超时直接返回）、`:834-849`（缓冲超限才自结束 + Cancel）、`client.hpp:163-173`（`StreamState`） | 流 `Next` 超时后不摘 `m_streams`、不发 `Cancel`；用户若不再 `Finish`/`Cancel`，流状态驻留到连接关闭；服务端继续推时客户端持续缓冲 | 内存有界（1024 帧 / 16 MiB 后自结束并发 Cancel），但连接生命周期内不释放；语义上「超时后还能继续读」是设计选择，未文档化 | 文档明确「超时≠取消，流仍可继续读」；或提供 `Next` 超时自动 Cancel 的选项 |
| D10 | P3 | `src/rpc/client.cpp:408-414` | 自读模式抢读权失败时 `m_read_cv.wait_for(..., 200µs)` 轮询 | 多线程同连接等待时周期性空转（N 个等待者最多 5N 次唤醒/ms），正确性有超时兜底；高并发下浪费 CPU | 读者完成一轮后精确 `notify` 下一个等待者（需设计读权队列避免丢唤醒），或把 200 µs 放宽到 1 ms |
| D11 | P3 | `src/rpc/client.cpp:259-266`（`RegisterPending` 先查 closed 再插表）、`:209-215`（`Close` 置位→transport Close→`FailAll`）、`:303-307`（`SendFrame` 再查 closed） | 注册与 `Close/FailAll` 之间存在插表窗口：调用可能错过 `FailAll`，只能靠 `SendFrame` 失败兜底；若 `SendFrame` 读到 closed=false 但写已被 shutdown，则该 state 残留 | 最坏让一次调用等满默认 5 s 才超时（不是永久挂死），且会多写一次 Cancel；属可观测的延迟毛刺 | `RegisterPending` 在 `m_pending_mutex` 内复查 `m_closed`（`Close` 也在同锁内置位），或 `Close` 在 `FailAll` 后再扫一遍表 |
| D12 | P3 | `src/rpc/client.cpp:482-505`（`CancelCall` 先摘表再置状态）、`:775-816`（`HandleResponse` 先摘表再置状态） | 两条路径都「pending 锁 → state 锁」，锁序一致，**无死锁**；先摘表者胜，后者找不到即丢弃 | 语义正确（取消后迟到响应不串线）；`CancelCall` 摘表后 `SendCancel` 在锁外（`:503`），取消帧可能晚于响应到达服务端，无害 | 保留；建议注释明确「先摘表者胜」不变式 |

### 8.3 proto 编解码边界

| # | 级别 | 位置 | 缺陷 | 影响 | 建议修法 |
|---|---|---|---|---|---|
| D13 | P3 | `src/rpc/protocol.cpp:226-234`（`EncodeStreamData` 无 size 上限）、`include/go2cpp/rpc/protocol.hpp:171`（注释称「总是成功，长度上限由帧层保证」） | 编码层不检查 size 与 `max_payload_bytes` 的关系；`Writer::Bytes` 直接 `insert` | 单帧超 4 MiB 时 `FrameCodec::Encode` 失败，`SendStreamData` 返回 false；流式 handler 看到 `Send` 失败（语义正确），但错误原因要靠帧层日志 | 保持现状（分层正确）；建议 `EncodeStreamData` 增加显式上限参数或在注释写明「超限由调用方 `Send` 的 false 表达」 |
| D14 | **P2** | `include/go2cpp/rpc/server.hpp:99`（`SendSerialized(const void*, size_t)`）、`src/rpc/protocol.cpp:232`、`:34-40`（`Writer::Bytes` 的 `bytes + size`） | 公共 API 接受 `data==nullptr && size>0`，未做运行时校验；`Writer::Bytes` 对 nullptr 做 `bytes + size` 指针算术 | UB（不是可预期崩溃）：UBSan 报 `applying non-zero offset to null pointer`；实际可能直接段错误，服务端进程崩溃（DoPatch 输入验证缺口） | `ServerStream::SendSerialized` 入口加 `if (data == nullptr && size != 0) return false;`；`Writer::Bytes` 同样防御 |
| D15 | P3 | `include/go2cpp/rpc/protocol.hpp:97`（`kMaxMethodBytes=128`）vs `include/go2cpp/rpc/registry.hpp:54-56`（名字规则 1..64） | 线上可解码 65–128 字节方法名，但注册规则最多 64 字节，这类请求必然 `NOT_FOUND` | 不构成安全问题（长度有界），但「可解码」与「可注册」范围不一致，诊断时易误判为路由 bug | 把 `kMaxMethodBytes` 对齐到 64，或注册规则放宽到 128（二选一，需兼容性评估） |
| D16 | P3 | `src/rpc/protocol.cpp:281`（`DecodeRequest` 不检查 `method.empty()`）vs `:191`（`EncodeRequest` 拒绝空方法名） | 空方法名可被解码，服务端 `Find("")` 返回 `NOT_FOUND` | 无安全问题（查找失败）；只是对端实现不一致时错误码语义偏「未注册」而非「参数非法」 | 解码侧也拒绝空方法名（`kInvalidArgument` 语义更准），需确认不与旧客户端兼容冲突 |

**协议边界的正面结论**（已逐条实测，见 §9/§10）：`Reader::Varint` 10 字节上限 + 第 10 字节
`>1` 拒绝（`protocol.cpp:67-86`）；`String`/`Slice` 先比 `max`/`Remaining` 再读
（`:88-113`）；四类帧全部做 `AtEnd()` 尾随字节检查（`:305`/`:346`/`:378`/`:410`）；
状态码只接受 0..15（`:133-135`）。

### 8.4 `tcp_no_delay` 死字段

| # | 级别 | 位置 | 缺陷 | 影响 | 建议修法 |
|---|---|---|---|---|---|
| D17 | **P2** | 字段 `include/go2cpp/rpc/client.hpp:136`；`grep -rn tcp_no_delay src/` = **0 命中**；无条件调用 `src/rpc/transport.cpp:67-69`，调用点 `:284`（Connect）、`:306`（`TcpTransport(SocketHandle)`）、`:524`（Accept） | 公共字段承诺「是否对 socket 设置 TCP_NODELAY」，实际 `src/rpc` 完全不读它，三条建链路径都无条件开 NODELAY | 用户设 `false` 无效（Nagle 无法启用）；批量/大包场景想合并小包时无法配置；API 与实现不一致（谎报能力）。默认 `true` 时行为恰好正确，掩盖了缺陷 | 二选一：① 接线——`TcpTransport::Connect(endpoint, timeout, bool no_delay, Status*)` + 构造加参数，`Client` 把 `options.tcp_no_delay` 传下去（服务端可选加同名 `ServerOptions` 字段）；② 删除字段并在 `transport.hpp:30-36` 说明「NODELAY 恒开」。推荐 ①（保留可配置性，改动约 3 处） |

### 8.5 缺陷汇总

| 级别 | 条数 | 编号 |
|---|---|---|
| P0 | 0 | — |
| P1 | 2 | D1（Client 析构线程所有权）、D7（`set_timeout` data race） |
| P2 | 4 | D2（AddConnection/Stop 生命周期）、D4（service 裸指针契约）、D14（`SendSerialized` null UB）、D17（`tcp_no_delay` 死字段） |
| P3 | 11 | D3、D5、D6、D8、D9、D10、D11、D12、D13、D15、D16 |

> 合计 **17 条**（0 + 2 + 4 + 11）。首轮 `src`/`include` 只读，只记录不修；
> 修复建议已给到可落地粒度（改哪个函数、加什么参数/校验）。**本轮（t4-rpcp23）
> 已对其中 4 条落地修复并补测试 + 变异，逐条处置见 §8.6。**

### 8.6 处置结论表

> 编号说明：§8.1 已被「调用生命周期」占用，本节顺延为 §8.6；内容即任务书要求的
> 「§8.1 处置结论表」。基准 `feat/isolated @ c1d56d2`（工作区改动未提交），
> 验证构建目录 `.build-t4-rpcp23`。

| # | 级别 | 处置 | 证据 / 理由 |
|---|---|---|---|
| D1 | P1 | **已修** | `~Client`：`Close()` → `Connection::JoinReader(2000ms)`（`m_reader_exited` + cv 等待，超时 detach 并告警，避免不守唤醒契约的 Transport 挂死析构）；`ReaderLoop` 退出路径置位。测试 `test_rpc_api_surface.cpp` 的 `SlowWakeTransport`（Close 后读线程仍活 150 ms）：修复后 `g_active_readers==0`。变异「删 JoinReader 调用」→ `FAIL: g_active_readers.load() == 0`（182 checks / 1 failure）→ 还原绿。 |
| D2 | P2 | **不修（本轮）** | `AddConnection`/`Stop` 交汇只在 WebSocket 外部线程路径出现，修复要改 `Server` 生命周期锁并为 `ServerConnection::Join` 加自 detach，牵动 Accept 与 WebSocket 两条建链；该竞态需 TSan/压力循环才能稳定复现，本轮无法给出「红/绿」变异证据。列为下一轮专项（建议：`m_lifecycle_mutex` 覆盖 `AddConnection` 全程 + `Join` 判 `get_id()`）。 |
| D3 | P3 | **不修** | 纯封装泄漏（`detail` 类型暴露到 public 面），无可利用后果；改 private + `friend class ServerConnection` 会动 `server.cpp` 构造点与既有用户代码，收益低于改动面。 |
| D4 | P2 | **不修** | service 裸指针契约已在 `registry.hpp:520` 与 `server.hpp:174` 注释声明；改 `shared_ptr`/weak 令牌是破坏性 API 变更，需单独评估，当前属文档化契约缺陷而非实现 bug。 |
| D5 | P3 | **不修** | 不变式成立：`Stop()` 先 join 全部连接线程（`server.cpp:861-866`）再析构 `ServerImpl`，`~ServerImpl` 还有兜底；当前路径无 UAF，仅记录依赖关系。 |
| D6 | P3 | **不修** | 行为安全（`PendingCall::Wait` 持 `shared_ptr` 保活 + 连接已 Close → `kUnavailable`），是「句柄比 Client 活得久返回错误」的文档语义，无 UB。 |
| D7 | P1 | **已修** | `Client` 增 `std::atomic<std::int64_t> m_timeout_ms`；`set_timeout` 原子 store，新增 `DefaultTimeout()` 快照，5 个读点（两个 `WaitCall`、`AsyncCall`、`OpenStreamRaw`、`Ping`）全部改 load，`timeout()` 同步改。语义测试 `test_rpc.cpp:242-272`（set_timeout 5 ms → 超时；恢复 5000 ms → 成功）覆盖；变异「`DefaultTimeout` 恒返回 5000 ms」→ 该用例红。并发无撕裂由 `atomic` 保证（x86-64 上 64 位普通读本身不撕裂，故功能测试无法红，变异取语义等价点）。 |
| D8 | P3 | **不修** | 复查→摘表窗口只影响「已成功响应被报成 kDeadlineExceeded」的错误码归属（响应仍被丢弃、不串线）；合并临界区要重排读线程与等待者的锁序，回归风险高于收益。 |
| D9 | P3 | **不修** | 「Next 超时 ≠ 取消，流仍可继续读」是设计选择，内存有界（1024 帧 / 16 MiB 后自结束并发 Cancel）；应写进 `docs/modules/rpc.md` 而非改代码。 |
| D10 | P3 | **不修** | 200 µs 轮询只在多线程同连接等待时浪费 CPU，正确性有超时兜底；改为精确读权队列需额外设计防丢唤醒，收益不足。 |
| D11 | P3 | **不修** | 注册/Close 窗口最坏让一次调用等满默认 5 s（延迟毛刺，不是挂死）；修复需 `Close` 持 `m_pending_mutex`，与 `FailAll` 存在死锁风险，不值得在本轮引入。 |
| D12 | P3 | **不修** | 语义正确（先摘表者胜，迟到响应丢弃）、锁序一致、无死锁；仅「建议加注释」，不构成代码缺陷。 |
| D13 | P3 | **不修** | 分层正确：编码层不做上限，超限由帧层拒绝并让 `Send` 返回 false，错误语义准确；保持现状。 |
| D14 | P2 | **已修** | `ServerStream::SendSerialized` 入口校验 `data==nullptr && size!=0 → false`；`StreamSenderImpl::SendSerialized` 同样防御；`Writer::Bytes` 对 `nullptr` 直接返回（不再做 `bytes + size` 指针算术）。测试：`UserService::Watch(count<0)` 调 `SendSerialized(nullptr, 8)` 断言被拒、随后仍能正常推 seq=42。变异「删除三处防御」→ 流测试 **SIGSEGV（core dumped）** → 还原绿（1462 checks / 0 failures）。 |
| D15 | P3 | **不修** | `kMaxMethodBytes=128` 与注册规则 1..64 的差异不构成安全问题（长度有界，超长名必然 NOT_FOUND）；对齐任一侧都要评估线上兼容性，留专项。 |
| D16 | P3 | **不修** | 解码侧拒绝空方法名会把错误码从 NOT_FOUND 改成 INVALID_ARGUMENT，属对端可见的语义变更，需确认旧客户端兼容后再改。 |
| D17 | P2 | **已修** | `TcpTransport::Connect(endpoint, timeout, status, bool no_delay = true)`、构造 `TcpTransport(fd, bool no_delay = true)`；`Client` 传 `m_options.tcp_no_delay`；accept 路径恒 `true`（服务端无同名选项）。测试：`getsockopt(TCP_NODELAY)` 默认连接 ==1、`no_delay=false` 连接 ==0。变异「恢复无条件 SetNoDelay」→ `FAIL: no_delay_flag == 0`（182 checks / 1 failure）→ 还原绿。 |

**本轮修复汇总（4 条）**：D1、D7、D14、D17。涉及文件
`include/go2cpp/rpc/{client,transport}.hpp`、`src/rpc/{client,server,protocol,transport}.cpp`、
`tests/rpc/{test_rpc_api_surface,test_rpc_stream,rpc_test_support}`；**未提交**（工作区改动）。
验收：`ctest --test-dir .build-t4-rpcp23 -R rpc --output-on-failure`。
**不修（13 条）**：D2/D3/D4/D5/D6/D8/D9/D10/D11/D12/D13/D15/D16，理由逐条见上表。

---

## 9. public API 100% 覆盖矩阵

### 9.1 口径与汇总

- **扫描对象**：`include/go2cpp/rpc/*.hpp` 的 public 可调用面（public 区段成员函数 +
  文件级自由函数 + 函数模板），**含构造/析构**，**排除**数据成员、宏
  （`GO2CPP_RPC_SERVICE`）、`detail::` 内部类型、以及 `scan_public_api.py` 的已知噪声
  （`constexpr`/`lock`/`m_id`/`m_sender`/`memcpy`/`status`/`size` 等文本误报）。
- **总数**：**122** 个 public 可调用项（`status` 11 + `protocol` 13 + `transport` 27
  + `client` 29 + `server` 21 + `registry` 15 + `websocket_transport` 6）。
- **证据来源**：`tests/rpc/*.cpp` 与 `tests/rpc/*.hpp`（测试支持头里的服务 handler
  也算直接调用点）。简写：`test_api` = `tests/rpc/test_rpc_api_surface.cpp`（本轮新增）。
- **结果**：**直接调用 119 / 122（97.5%）**，**间接覆盖 3 / 122**，**缺失 0**；
  按「直接或间接有证据」口径 **覆盖率 100%**。
- 3 个间接项均为**构造/框架路径**，无法从外部直接实例化（见 9.2 备注）：
  `TcpTransport(SocketHandle)`（由 `TcpListener::Accept` 构造，`transport.cpp:528`）、
  `ServerStream(shared_ptr<detail::StreamSender>)`（框架构造，`server.cpp:710`）、
  `ServerStream::SendSerialized` 的**有效流**分支（由 `server.cpp:877-879` 转发，
  测试覆盖其 null/无效分支与 `Send<T>` 有效分支）。

### 9.2 逐 API 矩阵

#### status.hpp（11）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `StatusCodeName` | `status.hpp:60` | `test_api:77`（0..15 全覆盖非空）、`test_rpc_cross.cpp:411` 邻近 | ✅ |
| `Status::Status()` | `status.hpp:75` | `test_api:55`（`Status::Ok()`）、`test_rpc.cpp:62` | ✅ |
| `Status::Status(StatusCode)` | `status.hpp:84` | `test_api:59`（`Status(StatusCode::kInternal)`） | ✅ |
| `Status::Status(StatusCode,string)` | `status.hpp:91` | `test_api:60`（`kCancelled,"stop"`） | ✅ |
| `Status::ok` | `status.hpp:95` | `test_api:55`；全测试广泛 | ✅ |
| `Status::operator bool` | `status.hpp:98` | `test_api:62`（`CHECK_FALSE(static_cast<bool>(status))`） | ✅ |
| `Status::Clear` | `status.hpp:101` | `test_api:63`；`test_rpc_cross.cpp:310` | ✅ |
| `Status::ToString` | `status.hpp:107` | `test_api:56-61`（OK/带文本/无文本三态） | ✅ |
| `Status::Ok` | `status.hpp:110` | `test_api:55`；`test_rpc_cross.cpp:125` | ✅ |
| `Status::Error` | `status.hpp:113` | `test_api:67` | ✅ |
| `RpcError::RpcError` / `status()` / `what()` | `status.hpp:127/130/继承` | `test_api:71-73`（构造 + code + what 文本） | ✅ |

#### protocol.hpp（13，全部自由函数）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `FrameTypeName` | `protocol.hpp:102` | `test_api:338-344`（7 种帧类型非空） | ✅ |
| `EncodeRequest`（4 参） | `protocol.hpp:144` | `test_api:242-244`（空名/超长/正常）；`test_rpc_cross.cpp:99` | ✅ |
| `EncodeRequest`（trace 5 参） | `protocol.hpp:156` | `test_rpc_protocol.cpp`（trace 往返）；`test_api:266-272`（trace 缺失拒绝） | ✅ |
| `EncodeResponse` | `protocol.hpp:162` | `test_api:286-288`（坏码/超长文本/正常）；`test_rpc_cross.cpp:125` | ✅ |
| `EncodeStreamData` | `protocol.hpp:172` | `test_api:303`；`test_rpc_cross.cpp:134`；`test_rpc_protocol.cpp:317` | ✅ |
| `EncodeStreamEnd` | `protocol.hpp:176` | `test_api:314-315`（坏码拒绝/正常）；`test_rpc_cross.cpp:227` | ✅ |
| `EncodeCancel` | `protocol.hpp:180` | `test_api:324`；`test_rpc_protocol.cpp:343` | ✅ |
| `EncodePing` | `protocol.hpp:183` | `test_api:329`；`test_rpc_protocol.cpp:349` | ✅ |
| `DecodeRequest` | `protocol.hpp:192` | `test_api:251-283`（空/尾随/截断/trace 缺失/flag 位）；`test_rpc.cpp:652` | ✅ |
| `DecodeResponse` | `protocol.hpp:195` | `test_api:294-301`（正常/坏码 16/尾随）；`test_rpc_protocol.cpp:294` | ✅ |
| `DecodeStreamData` | `protocol.hpp:198` | `test_api:307-311`（空 payload 往返/截断）；`test_rpc_protocol.cpp:320` | ✅ |
| `DecodeStreamEnd` | `protocol.hpp:201` | `test_api:319-321`；`test_rpc_protocol.cpp:334` | ✅ |
| `DecodeCallId` | `protocol.hpp:204` | `test_api:327-334`（Cancel/Ping 往返、尾随、空）；`test_rpc_protocol.cpp:346` | ✅ |

#### transport.hpp（27）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Endpoint::Parse` | `transport.hpp:73` | `test_api:86-93`（合法/冒号缺省/无冒号/IPv6 拒绝） | ✅ |
| `Endpoint::ToString` | `transport.hpp:76` | `test_api:94-95`（`":8080"` / `"127.0.0.1:1"`） | ✅ |
| `Transport::~Transport` | `transport.hpp:90` | `test_api:41-48` 栈上 `StubTransport` 析构 | ✅ |
| `Transport::WriteAll` | `transport.hpp:99` | `test_api:45` override + `:355` 真实调用 | ✅ |
| `Transport::Read` | `transport.hpp:108` | `test_api:46` override + `:357` 真实调用 | ✅ |
| `Transport::Close` | `transport.hpp:111` | `test_api:47` override | ✅ |
| `Transport::fd`（默认） | `transport.hpp:117` | `test_api:105`（`kInvalidSocket`） | ✅ |
| `Transport::pollable`（默认） | `transport.hpp:123` | `test_api:104`（false） | ✅ |
| `Transport::WaitReadable`（默认） | `transport.hpp:130` | `test_api:106`（-1） | ✅ |
| `TcpTransport::Connect` | `transport.hpp:148` | `test_api:363`；`test_rpc_cross.cpp:340`；`bench_rpc.cpp:193` | ✅ |
| `TcpTransport::TcpTransport(SocketHandle)` | `transport.hpp:156` | 由 `TcpListener::Accept` 构造（`transport.cpp:528`），测试经 Accept 间接 | 🔶 |
| `TcpTransport::~TcpTransport` | `transport.hpp:158` | `test_api` 作用域/`unique_ptr` 释放 | ✅ |
| `TcpTransport::WriteAll/Read` | `transport.hpp:163/165` | `test_api:352-357`（真实 TCP 环回） | ✅ |
| `TcpTransport::Close` | `transport.hpp:167` | `test_api:373-375`（幂等 + Close 后写失败） | ✅ |
| `TcpTransport::fd/pollable` | `transport.hpp:169/171` | `test_api:367-369` | ✅ |
| `TcpTransport::WaitReadable` | `transport.hpp:173` | `test_api:372`（20 ms 超时返回 0） | ✅ |
| `TcpTransport::closed` | `transport.hpp:176` | `test_api:370`（初值 false）/`:374`（Close 后 true） | ✅ |
| `TcpListener::Bind` | `transport.hpp:195` | `test_api:349`；`test_rpc.cpp:627`；`bench_rpc.cpp:161` | ✅ |
| `TcpListener::~TcpListener` | `transport.hpp:198` | `test_api:349` 的 `unique_ptr` 作用域释放 | ✅ |
| `TcpListener::Accept` | `transport.hpp:208` | `test_api:359-364`（超时 nullptr + status ok / 真实连接） | ✅ |
| `TcpListener::port` | `transport.hpp:211` | `test_api:354`（bind 0 后非 0） | ✅ |
| `TcpListener::fd` | `transport.hpp:214` | `test_api:357`（`IsValidSocket`） | ✅ |
| `TcpListener::valid` | `transport.hpp:217` | `test_api:356` | ✅ |
| `TcpListener::Close` | `transport.hpp:220` | `test_api:381-382`（幂等） | ✅ |
| `SocketErrorStatus` | `transport.hpp:240` | `test_api:97-99`（`ECONNREFUSED` → `kUnavailable` + 文本含 connect） | ✅ |

#### client.hpp（29）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `ClientStream::ClientStream()` | `client.hpp:185` | `test_api:114` | ✅ |
| `ClientStream::id` | `client.hpp:188` | `test_api:115`（0） | ✅ |
| `ClientStream::valid` | `client.hpp:191` | `test_api:114` | ✅ |
| `ClientStream::done` | `client.hpp:194` | `test_api:116` | ✅ |
| `ClientStream::Next<T>` | `client.hpp:206` | `test_api:122-126`（nullptr / 无效流）；`test_rpc_stream.cpp:51`（有效流） | ✅ |
| `ClientStream::Finish` | `client.hpp:239` | `test_api:117`；`test_rpc_stream.cpp:64` | ✅ |
| `ClientStream::Cancel` | `client.hpp:242` | `test_api:118`；`test_rpc_stream.cpp:112` | ✅ |
| `PendingCall::PendingCall()` | `client.hpp:269` | `test_api:128` | ✅ |
| `PendingCall::valid` | `client.hpp:272` | `test_api:129` | ✅ |
| `PendingCall::id` | `client.hpp:275` | `test_api:130` | ✅ |
| `PendingCall::done` | `client.hpp:278` | `test_api:131` | ✅ |
| `PendingCall::Cancel` | `client.hpp:290` | `test_api:132`；`test_rpc.cpp:288` | ✅ |
| `PendingCall::Wait(Result*)` | `client.hpp:303` | `test_api:133-135`；`test_rpc.cpp:263` | ✅ |
| `PendingCall::Wait()`（抛异常） | `client.hpp:328` | `test_api:136-142`（无效句柄抛 `RpcError`） | ✅ |
| `Client::Client(string_view)` | `client.hpp:368` | `test_api:143`；`test_rpc.cpp` 各用例 | ✅ |
| `Client::Client(unique_ptr<Transport>)` | `client.hpp:375` | `test_rpc_websocket.cpp:102`；`test_api:167`（null） | ✅ |
| `Client::~Client` | `client.hpp:377` | 全部栈对象用例 | ✅ |
| `Client::connected` | `client.hpp:382` | `test_api:144`；`test_rpc.cpp:131` | ✅ |
| `Client::last_error` | `client.hpp:385` | `test_api:145` | ✅ |
| `Client::timeout` | `client.hpp:388` | `test_api:146`（默认 5000） | ✅ |
| `Client::set_timeout` | `client.hpp:391` | `test_api:147`；`test_rpc.cpp:242` | ✅ |
| `Client::Close` | `client.hpp:394` | `test_api:148-149`（幂等）；`test_rpc.cpp:702` | ✅ |
| `Client::Call<T>` | `client.hpp:404` | `test_api:163`（未连接抛 `RpcError`）；`bench_rpc.cpp:246` 等 | ✅ |
| `Client::TryCall` | `client.hpp:429` | `test_api:153-155`；`test_rpc.cpp:139` | ✅ |
| `Client::CallStatus` | `client.hpp:464` | `test_api:157`；`test_rpc.cpp:144` | ✅ |
| `Client::AsyncCall` | `client.hpp:486` | `test_api:158-159`；`test_rpc.cpp:261` | ✅ |
| `Client::OpenStream` | `client.hpp:507` | `test_rpc_stream.cpp:44`；`test_rpc.cpp:216`（非流方法拒绝） | ✅ |
| `Client::Ping` | `client.hpp:517` | `test_rpc.cpp:190`；`test_rpc_websocket.cpp:114` | ✅ |

#### server.hpp（21）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `ServerStream::ServerStream()` | `server.hpp:68` | `test_api:137` | ✅ |
| `ServerStream::ServerStream(sender)` | `server.hpp:74` | 框架构造（`server.cpp:710`），测试经流式 handler 间接 | 🔶 |
| `ServerStream::Send<T>` | `server.hpp:84` | `test_api:139`（无效流）；`rpc_test_support.hpp:408`（有效流） | ✅ |
| `ServerStream::SendSerialized` | `server.hpp:99` | `test_api:140`（null 分支）；有效分支由 `server.cpp:877-879` 转发 | 🔶 |
| `ServerStream::Finish` | `server.hpp:106` | `test_api:141`（`kFailedPrecondition`） | ✅ |
| `ServerStream::cancelled` | `server.hpp:109` | `test_api:138` | ✅ |
| `ServerStream::id` | `server.hpp:112` | `test_api:137`（0） | ✅ |
| `ServerStream::valid` | `server.hpp:115` | `test_api:137` | ✅ |
| `Server::Server(ServerOptions)` | `server.hpp:165` | `test_api:226`；各服务端用例 | ✅ |
| `Server::~Server` | `server.hpp:166` | 各用例作用域 | ✅ |
| `Server::Register(Service*)` | `server.hpp:178` | `test_rpc.cpp:321`；`test_rpc_websocket.cpp:44` | ✅ |
| `Server::Register(void*,bindings,count)` | `server.hpp:190` | `test_api:206`（显式 `static_cast<void*>` 强制该重载） | ✅ |
| `Server::Listen(string_view)` | `server.hpp:200` | `test_api:232`（非法地址）；`test_rpc_websocket.cpp:44` | ✅ |
| `Server::Listen(Endpoint)` | `server.hpp:203` | `test_rpc.cpp:328`（传 `Endpoint`） | ✅ |
| `Server::AddConnection` | `server.hpp:210` | `test_api:229`（nullptr）；`test_rpc_websocket.cpp:86` | ✅ |
| `Server::Stop` | `server.hpp:213` | `test_api:230-231`（未监听幂等）；`test_rpc.cpp:372` | ✅ |
| `Server::running` | `server.hpp:216` | `test_api:226`（未监听 false） | ✅ |
| `Server::port` | `server.hpp:219` | `test_api:227`（0）；各用例真实端口 | ✅ |
| `Server::address` | `server.hpp:222` | `test_api:208`（未监听空串） | ✅ |
| `Server::registry` | `server.hpp:225` | `test_api:228`（size 0）/`:207`（Find） | ✅ |

#### registry.hpp（15）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `CallContext::CallContext()` | `registry.hpp:95` | `test_api:207` | ✅ |
| `CallContext::CallContext(id,method,flag)` | `registry.hpp:103` | `test_api:213`；`test_rpc_protocol.cpp:125` | ✅ |
| `CallContext::id` | `registry.hpp:108` | `test_api:214` | ✅ |
| `CallContext::method` | `registry.hpp:111` | `test_api:215` | ✅ |
| `CallContext::cancelled` | `registry.hpp:116` | `test_api:216-218` | ✅ |
| `CallContext::done` | `registry.hpp:121` | `test_api:219` | ✅ |
| `ServiceRegistry::ServiceRegistry()` | `registry.hpp:533` | `test_api:173`；`test_rpc_protocol.cpp:57` | ✅ |
| `ServiceRegistry::AddService<T>` | `registry.hpp:547` | `test_rpc_protocol.cpp:57` | ✅ |
| `ServiceRegistry::AddBindings` | `registry.hpp:570` | `test_api:186-198`（正常/重复/非法名/null/空/冻结） | ✅ |
| `ServiceRegistry::Find` | `registry.hpp:578` | `test_api:177-178`；`test_rpc_protocol.cpp:61` | ✅ |
| `ServiceRegistry::Freeze` | `registry.hpp:581` | `test_api:201`；`test_rpc_protocol.cpp:95` | ✅ |
| `ServiceRegistry::frozen` | `registry.hpp:584` | `test_api:176/202` | ✅ |
| `ServiceRegistry::size` | `registry.hpp:587` | `test_api:174/187` | ✅ |
| `ServiceRegistry::MethodNames` | `registry.hpp:593` | `test_api:190-192`；`test_rpc_protocol.cpp:79` | ✅ |
| `Method<M>` | `registry.hpp:496` | `test_api:180-184`（name/argc/streaming/invoke 四字段） | ✅ |

#### websocket_transport.hpp（6）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `WebSocketTransport::WebSocketTransport` | `websocket_transport.hpp:71` | `test_rpc_websocket.cpp:102`（`std::make_unique<WebSocketTransport>`） | ✅ |
| `WebSocketTransport::WriteAll` | `websocket_transport.hpp:85` | `test_rpc_websocket.cpp` 端到端调用（Client 写请求经此） | ✅ |
| `WebSocketTransport::Read` | `websocket_transport.hpp:121` | 同上（Client 读响应经此） | ✅ |
| `WebSocketTransport::Close` | `websocket_transport.hpp:168` | 同上（Client 析构/关闭） | ✅ |
| `WebSocketTransport::fd` | `websocket_transport.hpp:180` | 同上（pollable 为默认 false，走读线程路径） | ✅ |
| `WebSocketTransport::closed` | `websocket_transport.hpp:189` | 同上（Close 后写快速失败） | ✅ |

> WebSocket 用例条件：`TARGET go2cpp_network AND NOT WIN32`（`cmake/Go2CppRpc.cmake:90-91`），
> 本轮 Linux 构建下 74 checks 全过（§5.1）。Windows 无 network 时该矩阵 6 项标「平台不适用」。

### 9.3 缺失与补测

补测前，以下 public API 在 `tests/rpc` 中**无直接调用证据**（脚本口径 + 人工核对）：

| 缺口 | 补测断言数 | 补测位置 |
|---|---|---|
| `Endpoint::Parse`/`ToString`、`SocketErrorStatus`、`Transport` 三个默认钩子（`fd`/`pollable`/`WaitReadable`） | 20 | `test_api:86-106` |
| `ClientStream`/`PendingCall`/`ServerStream` 默认构造与无效句柄全部分支（`valid`/`id`/`done`/`Finish`/`Cancel`/`Next`/`Wait`/`Send`/`SendSerialized`） | 26 | `test_api:114-142` |
| `Client` 未连接/坏地址/空传输的 `connected`/`last_error`/`timeout`/`set_timeout`/`Close`/`Call`/`TryCall`/`CallStatus`/`AsyncCall` | 18 | `test_api:143-171` |
| `ServiceRegistry` 的 `Find` 未命中、`Freeze` 后拒绝、重复/非法名/null/空数组、`MethodNames` 排序 | 14 | `test_api:173-203` |
| `Server::Register(void*,bindings,count)` 显式重载、`address()`、未监听 `running`/`port`/`registry`/`Stop` 幂等、`AddConnection(nullptr)` | 10 | `test_api:205-233` |
| `CallContext` 默认/带参与取消轮询 | 9 | `test_api:207-219` |
| 协议 13 个自由函数的边界（空/超长/坏码/尾随/截断/trace 缺失/flag 位） | 52 | `test_api:236-344` |
| TCP 生命周期（Bind 0 / Accept 超时 / 真实环回读写 / Close 幂等 / 连接拒绝） | 25 | `test_api:347-386` |

补测文件：`tests/rpc/test_rpc_api_surface.cpp`（纯 ASCII，**独立 `main()`**，
**独立 target `go2cpp_rpc_api_test`**，注册在 `cmake/Go2CppTests.cmake`），
实测 **174 checks / 0 failures**：

```text
$ .build-t3-rpc/go2cpp_rpc_api_test
rpc api surface: 174 checks, 0 failures
```

结论：122 个 public 可调用面，**直接 119 + 间接 3 + 缺失 0 = 100%**。

---

## 10. 安全审计（6 项）

| # | 检查项 | 结论 | 证据（file:line） |
|---|---|---|---|
| 1 | **整数溢出 / 无符号回绕** | **无问题（已加固）** | `Reader::Varint` 最多 10 字节、第 10 字节 `>1` 拒绝（`protocol.cpp:67-86`）；`String`/`Slice` 先比 `max`/`Remaining` 再取（`:88-113`）；`Writer::Varint` 先 `>>=7` 再判（`:26-32`）；`PumpOnce` 的 `remaining_ms` clamp 到 `INT_MAX`（`client.cpp:360-365`）；流缓冲 `buffered_bytes + size` 受 16 MiB / 4 MiB 双上限约束（`client.cpp:834-843`），64 位无回绕；`WorkerLoop` 的 `worker_us<0` 判负后转 `uint64`（`server.cpp:629-637`） |
| 2 | **数组 / 缓冲区越界** | **1 项需修（D14）** | 全部 `Decode*` 经 `Reader` 边界检查；`websocket_transport.hpp:153-155` 的 `memcpy` 长度 `copied=min(available,size)`；`Writer::Bytes` 对 `nullptr+size>0` 做指针算术（`protocol.cpp:34-40`，入口 `server.hpp:99` 未校验）→ D14，P2 |
| 3 | **生命周期（悬垂/ UAF / 双重释放）** | **3 项已记录（D1/D2/D4）** | `Connection` 用 `shared_ptr` 保活，读线程持有一份（`client.cpp:205-206`）；`~Connection` 对自我线程 detach（`:190-199`）；`ServerStream` 的 `StreamSenderImpl` 持 `shared_ptr<ServerConnection>`（`server.cpp:237-241`）→ 无悬垂；`ServerConnection::Join` 无自我 detach（`:343-352`）→ D2；`Client::~Client` 不等线程（`:1009-1016`）→ D1；`ServiceRegistry` 存 `void*` 裸服务指针（`registry.hpp:520`）→ D4 契约风险 |
| 4 | **未定义行为** | **2 项需修（D7/D14）** | `set_timeout` 非原子写与并发读 → data race（`client.hpp:391`）→ D7，P1；`SendSerialized(nullptr,size>0)` 指针算术 UB（`server.hpp:99` + `protocol.cpp:232`）→ D14，P2；`reinterpret_cast<const char*>` 逐字节复制（`protocol.cpp:100`）合法（char 别名）；`RequestMessage`/`ResponseMessage` 字段均有默认值，解码失败时 `out` 未定义但文档已声明（`protocol.hpp:188`）；无未初始化读、无有符号溢出、无 `memcpy` 重叠 |
| 5 | **输入验证（长度/深度/嵌套上限）** | **2 项建议（D15/D17 邻域）** | 已有上限：方法名 128（`protocol.hpp:97`）、错误文本 4096（`:99`）、状态码 0..15（`:133-135`）、帧载荷由 `max_payload_bytes=4 MiB` 限制（`client.hpp:128`/`server.hpp:126`）、流缓冲 1024 帧/16 MiB（`client.hpp:132-134`）、待执行队列 4096（`server.hpp:138`）；**缺失**：`worker_threads`/`max_connections`/`max_pending_requests` 无上限校验（`server.hpp:130-138`，`server.cpp:307`/`:321-324` 直接 `reserve`+建线程，传极大值 → `bad_alloc`/线程耗尽）；`ServerStream::SendSerialized` 无 null 校验（D14） |
| 6 | **错误处理（吞错/断言式终止/泄漏）** | **无问题（已加固）** | handler 异常在 `Process` 内捕获并转 `kInternal`，不会 `std::terminate`（`server.cpp:714-736`）；写失败即 Close 并唤醒全部等待者（`client.cpp:325-330`、`:209-215`）；响应编码失败回 `kResourceExhausted` 且保留 handler 原文（`server.cpp:737-760`）；`EncodeCancel`/`EncodePing` 恒成功、`(void)` 忽略安全（`protocol.cpp:250-261`）；`Accept` 超时返回 nullptr + `status=Ok`（`transport.cpp:512-521`），无吞错；`Stop` 幂等（`server.cpp:847-869`）；`Client` 构造失败不抛（`client.cpp:985-1007`） |

**安全结论**：无 P0；P1 2 项（D7 `set_timeout` data race、D1 析构线程所有权）需在
可写 `src`/`include` 的批次修复；P2 4 项（D2 并发 Stop/AddConnection、D4 服务对象裸指针契约、
D14 `SendSerialized` null UB、D17 `tcp_no_delay` 死字段）。协议编解码层（本轮重点）
边界检查完备：varint 溢出、长度越界、尾随字节、非法状态码全部 fail-closed，实测
`test_api` 52 条协议边界断言全过。

---

## 11. 本轮追加结论

| 项 | 结果 |
|---|---|
| 代码正确性缺陷清单 | **完成**：17 条（P0 0 / P1 2 / P2 4 / P3 11），覆盖调用生命周期、超时/取消竞态、proto 边界、`tcp_no_delay`，每条含 file:line + 影响 + 建议 + P 级 |
| public API 100% 覆盖矩阵 | **完成**：122 个 public 可调用面，直接 119 + 间接 3 + 缺失 0 = **100%**；新增 `tests/rpc/test_rpc_api_surface.cpp`（174 checks / 0 failures，独立 main / 独立 target `go2cpp_rpc_api_test`） |
| 安全审计 | **完成**：6 项逐条给结论；P0 0、P1 2、P2 4；协议边界 fail-closed 已实测 |
| 未做项 | `src`/`include` 只读 → 17 条缺陷**只记录不修**；WebSocket 矩阵在 Windows 无 network 时平台不适用；`ServerStream::SendSerialized` 有效流分支、`TcpTransport(SocketHandle)` 直接构造、`ServerStream(sender)` 构造为间接覆盖（3 项，已注明） |
| 基线 | 开工 `665539a` / `feat/isolated`；审查期间其他并行任务把 HEAD 推进到 `6c88000`，`cmake/Go2CppTests.cmake` 的 RPC 注册块被 `d1cf06d`（network 任务提交）裹挟带入 HEAD（本任务未执行 commit）；`tests/rpc/test_rpc_api_surface.cpp` 仍为 untracked，注册块已加 `NOT EXISTS` 容错，避免干净树配置失败 |
| 本轮改动 | 本报告（+307 行，§8–§11）、`tests/rpc/test_rpc_api_surface.cpp`（新增，174 checks）、`cmake/Go2CppTests.cmake`（注册 + EXISTS 容错，工作区仍有 diff）；`src/rpc/**`、`include/go2cpp/rpc/**` 未改 |

---

# 追加：2026-11-29 九阶段重滚（rpc-roll9）

- 本轮只做阶段 1–4 + ⑤部分；详情见 `docs/reports/t3/module/rpc-roll9.md`。
- 缺口 **4.0 → 2.5**：①分层图、③拷贝次数、⑦18 类+物理下限 已闭（✅）；⑤objdump 有当前 HEAD 指令数但缺改造前对照（🟡）；⑥perf、⑮2 库真跑仍缺（❌）。
- 开发（G2）：`SendFrame`/`SendPayload` 改用 `FrameCodec::EncodeInto` + thread_local wire，每帧少 1 次 `Frame::payload` 整块拷贝；A/B：64 B 1.44×、4 KiB 1.40×、64 KiB 1.30×（CV 0.19–2.15%）。
- 端到端 1e6：p50 **85.1 µs** / p99 178.6 µs / 10,640 次/s（loadavg 2.00，`.build-rpc9`）；cross **2,728,879 checks / 0 failures**。
- 变异：删 `protocol.cpp:308` 尾随字节守卫 → `206 checks, 1 failures` → 还原 `206 checks, 0 failures`。

## rpc 15 项矩阵（仅本行，2026-11-29）

| ① | ② | ③ | ④ | ⑤ | ⑥ | ⑦ | ⑧ | ⑨ | ⑩ | ⑪ | ⑫ | ⑬ | ⑭ | ⑮ | 缺口 |
|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|--:|
| ✅ | ✅ | ✅ | ✅ | 🟡 | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | **2.5** |

## 12. 64 B「1.44×」口径澄清 + syscall 归因（2026-11-30）

### 12.1 口径：1.44× 是 A/B 收益，不是「比 Go 慢」
- `rpc.md:786` 与 `rpc-roll9.md §6.1` 的 1.44× 等于 **B 新路径 / A 旧路径**：旧
  `Frame{payload}` 整块拷贝 + `Codec::Encode` = 0.037 µs/帧；新 `EncodeInto` 直写 thread_local
  wire = 0.026 µs/帧。`bench/rpc/bench_rpc_send.cpp:3-6` 头注释明确「只测编码一帧，不含 socket 写」。
- 方向：**越大越好**（1.44× = 编码快 44%）；`>1.1×` 是收益达标而不是超标。`bench/rpc/` 只有
  `bench_rpc_send.cpp`，**rpc 模块没有 vs Go 的 RPC 基准**，故不存在「rpc 64 B 比 Go 慢 1.44×」的指标。

### 12.2 syscall 归因（`strace -c -f`，2000 次 RPC，`.build-rpc-conc`）
| syscall | calls | 每请求 | 说明 |
|---|---:|---:|---|
| sendto | 4000 | **2** | 客户端 request 1 + 服务端 response 1；每帧 1 次 `Send` |
| recvfrom | 4001 | **2** | 服务端读 request 1 + 客户端读 response 1 |
| poll | 2067 | ~1 | 等可读 |
| futex | 5973 | ~3 | 客户端等完成 + 服务端 worker 唤醒 |

- **写批量已达成**：`SendFrame`（`client.cpp:368-427`）把帧头 + payload + CRC 经 `EncodeInto`
  写进同一 wire，`WriteAll`（`transport.cpp:404-444`）单次 `Send` 整帧，不存在 header/payload 分裂写；
  服务端 `SendPayload`（`server.cpp:392-440`）同构。strace 的 2 sendto/请求 = 请求 + 响应各 1 次，
  已是 loopback 下限。
- objdump（`libgo2cpp_rpc.a`，`objdump -d -C`）：`SendFrame` **555 指令**、`WriteAll` **440 指令**
  （含回退与错误路径；热路径 = EncodeInto + mutex + 1 次 `Send`）。

### 12.3 结论
- 64 B 端到端 p50 85.1 µs（§6.2）的瓶颈是 futex/poll（~3 futex + 1 poll/请求），编码仅
  26 ns/帧（0.03%）；**每请求 syscall 下限 = 2 sendto + 2 recvfrom + futex 唤醒**，已达成。
- 「把 1.44× 压到 ≤1.1×」不适用于本指标（方向相反）；若指端到端 vs Go，本模块无对照基准，**不谎报**。
- 未做（如实）：⑤ 改造前 objdump 同 HEAD 对照（仍 🟡）、⑥ perf（WSL2 无 perf_event）、
  ⑮ gRPC/brpc 真库（仍 ❌）。
