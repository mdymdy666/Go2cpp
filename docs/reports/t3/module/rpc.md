# T3 模块审查：rpc（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated` / `5086302`（工作区另有他人 untracked 文件 `.dsh_tmp_p2c/`、`tests/bench/*`、`tests/network/http_loadgen.go`，与本模块无关、未触碰）
- **审查时间**：2026-11-17 18:44–19:10（Asia/Shanghai）
- **构建**：`.build-t3-rpc`（`cmake -B .build-t3-rpc -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`），42 个目标
  全部构建成功（rc=0）
- **只读范围**：`src/rpc/**`、`include/go2cpp/rpc/**`（`git status` 可证未改动）
- **写入范围**：本报告、`docs/modules/rpc.md`、`examples/rpc/`（`rpc_demo.cpp` /
  `README.md` / `build_and_run.sh`）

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
