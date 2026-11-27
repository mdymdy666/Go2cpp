# rpc：Go 风格 RPC（服务注册 / 调用 / 流式）

> 状态：现行（2026-11-17 复核，HEAD 5086302）。
> 源码：`include/go2cpp/rpc/*.hpp` + `src/rpc/*.cpp`；
> 测试：`tests/rpc/*.cpp`；构建：`cmake/Go2CppRpc.cmake`；
> 性能报告：`docs/reports/t3/module/rpc.md`（本轮 3–5 轮 `taskset` 数据与审查结论）。
> 目标消费者：需要「进程间方法调用」但不想引入 gRPC/Protobuf 工具链的服务。

## 1. 定位

一句话：**方法名路由 + Reflect 序列化 + 一条 TCP 连接上的同步/异步/流式调用**。

- 服务注册：`server.Register("User", &service)` 一行；方法表由
  `GO2CPP_RPC_SERVICE(UserService, Get, Create, ...)` 宏在服务命名空间内生成；
- 调用：`client.Call<User>("User.Get", id)`（失败抛 `RpcError`）、
  `client.TryCall("User.Get", &user, id)`（返回 `Status`）、
  `client.AsyncCall<User>(...)`（返回 `PendingCall`，可 `Cancel`）；
- 流式：`client.OpenStream("Chat.Watch", request)`，服务端 handler 拿
  `ServerStream*` 逐条 `Send`；
- 超时：默认 5 s，`Client::set_timeout` 可改；超时返回
  `DEADLINE_EXCEEDED` 并自动发 `Cancel` 帧；
- 取消：`PendingCall::Cancel()` 本地立即唤醒（`CANCELLED`），同时通知服务端；
- 多路复用：多个线程可同时用同一个 `Client`，按 `call_id` 分派响应；
- 追踪：请求帧可带 `kFlagTrace`（32 字节分布式 TraceContext），未置位时
  字节流与旧版完全一致（`protocol.hpp:21-24`）。

**不做**（刻意划界）：IDL/代码生成、TLS、压缩、服务发现、负载均衡、跨语言、
deadline 传播、metadata/拦截器。这些需要时应在传输层/业务层另做，而不是把
RPC 内核做成半套 gRPC。

与 Go `net/rpc` 的差异：Go 版只有「每连接一个 goroutine + gob + 同步 handler」；
本实现额外提供流式、超时、取消、单连接多路复用，但同样没有 IDL。

## 2. 目录与构建

```text
include/go2cpp/rpc/
  status.hpp               # StatusCode（对齐 gRPC 16 码）/ Status / RpcError
  registry.hpp             # ServiceRegistry / MethodBinding / GO2CPP_RPC_SERVICE
  protocol.hpp             # 帧类型 + 请求/响应/流帧编解码
  transport.hpp            # Transport 抽象 + TcpTransport / TcpListener
  server.hpp               # Server / ServerStream / CallContext
  client.hpp               # Client / PendingCall / ClientStream
  websocket_transport.hpp  # 可选：net::WebSocket 适配器
  rpc.hpp                  # 聚合头
src/rpc/
  status.cpp registry.cpp protocol.cpp transport.cpp server.cpp client.cpp
tests/rpc/
  rpc_test_support.hpp     # 迷你断言 + 测试服务（UserService 12 个方法）
  test_rpc_protocol.cpp    # 注册表/绑定/协议/畸形输入/10 万随机帧
  test_rpc.cpp             # 端到端：基本/错误/超时/取消/并发/1e6 延迟/断连
  test_rpc_stream.cpp      # 流式：顺序/接收超时/取消/背压/多流/断连
  test_rpc_cross.cpp       # 跨平台字节级 + AF_UNIX 传输 + A2 压力场景
  test_rpc_websocket.cpp   # WebSocket 适配器端到端
  rpc_a2_stress.hpp        # A2 压力场景（被 test_rpc_cross.cpp 引用）
  bench_rpc.cpp            # 协议层 1e7 / 序列化 / TCP echo / 1e6 / 前-后对比
cmake/Go2CppRpc.cmake
```

| 目标 | 类型 | 说明 |
|---|---|---|
| `go2cpp_rpc`（别名 `go2cpp::rpc`） | STATIC | 链 `go2cpp_frame` + `go2cpp_reflect` + `go2cpp_log` + `go2cpp_platform` + Threads（`cmake/Go2CppRpc.cmake`） |
| `go2cpp_rpc_protocol_test` | EXECUTABLE | 无网络，ctest 名同名 |
| `go2cpp_rpc_test` | EXECUTABLE | 端到端（1e6 + 1e5，默认满规模） |
| `go2cpp_rpc_stream_test` | EXECUTABLE | 流式 |
| `go2cpp_rpc_cross_test` | EXECUTABLE | 跨平台字节级/错误域/半包 + A2 压力 |
| `go2cpp_rpc_websocket_test` | EXECUTABLE | 仅 `TARGET go2cpp_network AND NOT WIN32` 时构建（Windows 无 `socketpair`） |
| `go2cpp_rpc_bench` | EXECUTABLE | 性能基准（不注册 ctest，避免拖慢 CI） |

```bash
cmake -S . -B .build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build --target \
  go2cpp_rpc_protocol_test go2cpp_rpc_test go2cpp_rpc_stream_test \
  go2cpp_rpc_cross_test go2cpp_rpc_bench -j
ctest --test-dir .build -R go2cpp_rpc --output-on-failure
./.build/go2cpp_rpc_bench
```

开关：`-DGO2CPP_WITH_RPC=OFF` 关闭模块（默认 ON，`cmake/Go2CppRpc.cmake`）；
`-DGO2CPP_RPC_TESTS=OFF` 只关测试（默认 ON，`:75`），且总开关
`GO2CPP_BUILD_TESTS` 必须为 ON（`:77`）。

测试规模：`RPC_ITERATIONS`（默认 1e6）、`RPC_CONCURRENT_TOTAL`（默认 1e5）、
`RPC_CONCURRENT_CLIENTS`（默认 8）、`RPC_PROTOCOL_ITERS`（默认 1e6）。
基准：`RPC_BENCH_ONLY`（`serialize|protocol|echo|rpc|legacy`）、
`RPC_BENCH_ITERS`、`RPC_BENCH_PROTOCOL_ITERS`、`RPC_BENCH_SERIALIZE_ITERS`、
`RPC_BENCH_ECHO_ITERS`、`RPC_BENCH_LEGACY_ITERS`（默认 2000）。

快速验证示例：`examples/rpc/`（unary + 错误 + 异步取消 + 流式，rc=0）。

## 3. 快速上手

服务定义（普通结构体 + 成员函数，无需继承/注册基类）：

```cpp
struct UserId  { std::int64_t id = 0; };
struct User    { std::int64_t id = 0; std::string name; std::int32_t level = 0; };
struct CreateRequest { std::string name; };

// 字段反射（Go2Cpp Reflect 的字段表）。
template <> struct go2cpp::reflect::FieldList<UserId> { /* GO2CPP_REFLECT_FIELD ... */ };
template <> struct go2cpp::reflect::FieldList<User>   { /* ... */ };
template <> struct go2cpp::reflect::FieldList<CreateRequest> { /* ... */ };

class UserService {
 public:
  User Get(const UserId& id);                                   // 值返回
  Status Create(const CreateRequest& request, User* out);       // out 参数
  Status Remove(const UserId& id);                              // 仅状态
  void Touch(const UserId& id);                                 // 仅动作
  Status Watch(const WatchRequest& request, rpc::ServerStream* stream);  // 流式
  Status Slow(rpc::CallContext& context, const UserId& id);     // 取消上下文
};

// 在 UserService 所在命名空间展开一次（ADL 找到方法表；最多 12 个方法）。
GO2CPP_RPC_SERVICE(UserService, Get, Create, Remove, Touch, Watch, Slow)
```

服务端：

```cpp
rpc::Server server;
UserService service;
server.Register("User", &service);   // 完整方法名 "User.Get"/"User.Create"/...
server.Listen(":8080");              // 后台 accept 线程，立即返回
// ...
server.Stop();                       // 关监听、shutdown 连接、join 全部线程
```

客户端：

```cpp
rpc::Client client("127.0.0.1:8080");

User user = client.Call<User>("User.Get", UserId{42});          // 失败抛 RpcError
Status status = client.TryCall("User.Get", &user, UserId{42});  // 无异常
client.CallStatus("User.Remove", UserId{42});                   // 无返回值

auto pending = client.AsyncCall<User>("User.Get", UserId{7});   // 异步
pending.Cancel();                                               // 取消

auto stream = client.OpenStream("User.Watch", WatchRequest{1000, 0});
ChatMessage message;
rpc::Status stream_status;
while (stream.Next(&message, &stream_status)) { /* ... */ }
// stream_status.ok() == true 表示流正常结束
```

## 4. 协议

帧层复用 `go2cpp::frame::FrameCodec`：magic `"G2RP"`、version 1、12 字节帧头、
CRC-32/IEEE 帧尾、`max_payload` 默认 4 MiB（服务端/客户端必须一致）。
`version` 严格相等、不做协商降级（`protocol.hpp:65-75`）。

| 帧 type | 方向 | 载荷 |
|---|---|---|
| `kRequest=1` | C→S | `call_id(varint)`；`method(string)`；`args_len(varint)`；`args`；可选 32 B trace 尾部 |
| `kResponse=2` | S→C | `call_id`；`status(u8)`；`message(string)`；`result_len`；`result` |
| `kStreamData=3` | S→C | `call_id`；`seq(varint)`；`len`；`payload` |
| `kStreamEnd=4` | S→C | `call_id`；`status(u8)`；`message` |
| `kCancel=5` | C→S | `call_id` |
| `kPing=6` / `kPong=7` | C↔S | `call_id` |

请求帧 `flags`（`protocol.hpp:87-95`）：

- bit0 `kFlagStreaming=0x1`：服务端流式请求；
- bit1 `kFlagTrace=0x2`：载荷尾部追加 32 字节追踪上下文（四段各 8 字节大端）；
- bit2 `kFlagSyncOnly=0x4`：客户端声明「本次调用不可取消」（同步
  `TryCall`/`CallStatus`），服务端可走读线程直通快路径。

`args` 是「每个参数 `varint 长度 + Serialize 字节`」的顺序拼接；服务端按注册
签名逐个拆开并校验「子 Buffer 恰好读完」。状态码 1 字节，取值 0..15
（gRPC 对齐），越界直接判协议错误。方法名上限 128 字节（
`kMaxMethodBytes`）、错误文本上限 4096 字节（`kMaxStatusMessageBytes`）。
不做类型名/ID 的传输：方法名已经承担路由，Reflect 只负责字段编码。
解码严格：长度必须与剩余字节完全相等；畸形帧返回 false，调用方断开连接。

线上开销：一次 `User.Get`（int64 参数 + 3 字段结果）约 **60-80 字节**，
其中帧头 16 字节（12 头 + 4 CRC）。基准实测请求帧 36 B（`UserId` 参数，
`bench_rpc.cpp` 输出）。作为对比，gRPC 单次 unary 在 HTTP/2 + HPACK +
protobuf 下的公开量级是 **150-250 字节**。

## 5. 服务注册与方法绑定

支持的 handler 签名（`MethodBinder` 在编译期展开，运行期无分支，
`registry.hpp:29-44`）：

| 形态 | 示例 | result |
|---|---|---|
| 值返回 | `User Get(const UserId&)` | 返回值的序列化 |
| 输出参数 | `Status Create(const Req&, User* out)` | `out` 的序列化 |
| 仅状态 | `Status Remove(const UserId&)` | 空 |
| 仅动作 | `void Touch(const UserId&)` | 空 |
| 服务端流 | `Status Watch(const Req&, ServerStream*)` | 只发 `StreamData`/`StreamEnd` |
| 取消上下文 | `Status Slow(CallContext&, const Req&)` | 首参收到本次调用的上下文 |

- 输入参数按 `std::decay_t` 存值后反序列化，因此 `const T&` / `T` 形参都可用；
- `const` 成员函数同样支持（`std::invoke`）；
- `CallContext` 只能作为**第一个**形参，不占线上参数；handler 可在长循环里
  轮询 `cancelled()`/`done()`；
- 参数个数上限 255（`MethodBinding::argc` 是 u8）；
- `GO2CPP_RPC_SERVICE` 一次最多注册 **12 个**方法（
  `GO2CPP_RPC_DETAIL_ENTRY_12`，`registry.hpp:688-711`）；
- 方法名规则：服务名/方法名各 `[A-Za-z0-9_.-]{1,64}`，完整名
  `"服务名.方法名"` ≤ 128 字节（`registry.cpp:21-37`、`registry.cpp:184`）；
- `ServiceRegistry::Find` **无锁**（注册完成后只读）；`Listen` 会 `Freeze()`，
  之后注册返回 false——这是刻意的：每次 RPC 都要查表，不能有全局锁。
- 哈希表：开放寻址 + FNV-1a 64，查找无分配；服务名/方法名重复注册被拒绝。

显式注册（不用宏）也支持：

```cpp
server.Register("User", &service, std::array<rpc::MethodBinding, 2>{
    rpc::Method<&UserService::Get>("Get"),
    rpc::Method<&UserService::Create>("Create"),
}.data(), 2);
```

## 6. 客户端

- `Call<Result>(method, args...)`：便捷版，失败抛 `RpcError`；
- `TryCall(method, out, args...)`：无异常，结果写 `out`；
- `CallStatus(method, args...)`：无返回值；
- `AsyncCall<Result>(method, args...)`：返回 `PendingCall<Result>`，
  `Cancel()` 本地立即唤醒并通知服务端，`Wait()` 取结果；
- `OpenStream(method, args...)`：返回 `ClientStream`，
  `Next(&msg, &status)` 逐条取，`Finish()` 等结束，`Cancel()` 取消；
- `Ping()`：一次心跳往返，用于健康检查；
- `set_timeout(ms)`：修改后续调用的默认超时。实现写
  `std::atomic<int64_t> m_timeout_ms`（`client.hpp:543-545`），`DefaultTimeout()`
  读取原子快照（D7）——多线程 `set_timeout`/发起调用不再构成 data race。

### 超时与取消

- 默认超时 `ClientOptions::timeout = 5000 ms`，`set_timeout` 修改后续调用；
- 可 poll 的传输（TCP）默认由**调用线程自己读响应**（`caller_read=true`，
  `client.cpp:178-187`）：省掉「读线程唤醒 + 条件变量唤醒」两次跨线程同步；
  多个等待者用 `m_read_mutex` 抢读权轮转（`client.cpp:408-418`），没有 100 µs
  自旋；非 pollable 传输（WebSocket）回退独立读线程 + 条件变量；
- Windows 上 `caller_read` 强制关闭（`client.cpp:180-184`，已知本机验证会挂死
  的规避），因此 Windows 走独立读线程；
- 超时后：从等待表摘除、发 `Cancel` 帧、返回 `DEADLINE_EXCEEDED`；
  迟到的响应按 `call_id` 找不到等待者，直接丢弃，不会串到下一次调用；
- `Cancel` 语义：本地状态立即置为 `CANCELLED`，服务端尽快停止（流式 handler
  通过 `ServerStream::cancelled()`/`CallContext` 感知）。

### 多路复用

一条连接一把写锁 + `call_id -> CallState` 表。多个线程可以同时 `Call`，写请求
串行、等待并行；响应按 `call_id` 投递给等待者。`call_id` 从 1 递增（u64），
客户端生命周期内不会回绕到冲突。默认（TCP，`caller_read=true`）没有独立读
线程，读权在等待者之间轮转；非 pollable 传输/Windows 才起读线程。

## 7. 服务端

```text
                ┌────────────────────┐
   TCP accept ─▶│ 连接 reader（1 个）│  recv → FrameCodec::Feed → 解析
                │                    │   ├─ 同步快调用：读线程直通（可回退）
                │                    │   ├─ 其他请求：入有界队列 → worker 池
                │                    │   ├─ Cancel：置位取消标志
                │                    │   └─ Ping：立即回 Pong
                └─────────┬──────────┘
                          │ 有界队列（max_pending_requests，默认 4096）
                ┌─────────▼──────────┐
                │ worker 池（默认 4）│  执行 handler；流式 handler 逐条 Send
                └────────────────────┘
```

- 每条连接 `1 + worker_threads` 个线程（默认 5 个）；
- 读线程只做协议层：解码后入队立即回到读循环，慢 handler 与所有可取消调用
  都不在读线程执行；队列满时立刻回 `kResourceExhausted`，不会无限占内存；
- 唯一例外是 `inline_fast_sync_calls`（默认开启）：只对 `kFlagSyncOnly` 的
  同步调用、且连接队列为空、且该方法未被实测为慢时，由读线程直接执行；
  超过 `inline_cost_threshold_us`（默认 100 µs）的方法进入慢方法表，之后
  一律回退 worker（`server.cpp:499-521`）；
- `Stop()` 幂等：关监听 → join accept → shutdown 所有连接 → join 连接线程；
- `ServerOptions` 全量默认值（`server.hpp:124-148`）：
  `max_payload_bytes=4 MiB`、`checksum=true`、`backlog=128`、`accept_poll_ms=20`、
  `max_connections=1024`、`worker_threads=4`、`max_pending_requests=4096`、
  `inline_fast_sync_calls=true`、`inline_cost_threshold_us=100`。

## 8. 传输

`Transport`（`transport.hpp:88-134`）要求 3 个纯虚动作：
`WriteAll` / `Read` / `Close`；另有 3 个可选钩子：`fd()`（默认
`kInvalidSocket`）、`pollable()`（默认 false）、`WaitReadable()`（默认 -1）。
自定义传输只需实现 3 个纯虚；要启用客户端自读路径再覆盖 `pollable()`/
`WaitReadable()`。

- `TcpTransport`：POSIX 与 Windows Winsock **共用同一份实现**
  （`transport.hpp:5`、`src/rpc/transport.cpp`）；连接建立用非阻塞 connect +
  就绪等待超时；`TCP_NODELAY` 在连接与 accept 后**无条件开启**
  （`transport.cpp:65-68`、`:523-524`）；`Close` 只 `shutdown` 不 `close`，
  真正 close 在析构里，避免读线程仍阻塞时 fd 被复用；
- `ClientOptions::tcp_no_delay` 字段目前**没有接线**：`src/rpc` 不读它，
  TcpTransport 始终开启 TCP_NODELAY（`t3` 报告已列为已知问题，模块源码本轮
  只读未改）；
- `WebSocketTransport`：把一条 WebSocket 二进制消息当作一段字节流，内部缓存
  当前消息剩余字节；服务端用 `WebSocket::Accept` 完成握手后
  `server.AddConnection(...)`，客户端 `WebSocket::Connect` 后构造
  `Client(std::unique_ptr<Transport>)`；
  **wss 支持（2026-11-26）**：另提供
  `WebSocketTransport::Connect(socket, "wss://host:port/path", WssOptions{})`——
  `ws://` 与旧路径完全一致；`wss://` 先用 `net::http2::TlsTransport` 做 TLS
  握手（默认校验证书链/主机名，`WssOptions::verify_peer=true`，可给 `ca_file`/
  `ca_path`/`server_name`），再用本地 `socketpair` 把 TLS 字节流桥接给
  `net::WebSocket`（`Socket` 是 final 具体类，无法直接注入 TLS 流）。限制：
  仅 POSIX（Windows 返回 `kUnimplemented`）、只校验服务端证书（无 mTLS）、
  URL 解析有单测（`ParseUrl`）、wss TLS 握手有 E2E（自签 EC）；
  **桥接已单线程化（2026-11-27）**：原 `to_socket`/`to_tls` 双线程并发驱动 `TlsTransport` 属竞态（C38，7/620 偶发），现改为单 `bridge` 线程 `poll` 双端、TLS 读写串行——修复后 200 次串行运行 0 失败；
- 自定义传输：实现 `Transport` 即可（共享内存、Unix socket、TLS 流等）。

### TLS 传输（示例）

RPC 本身**不内置 TLS**（`Server` 只认 `Transport`；审计 Top#7 指出无 TLS、
无认证），但传输层留了扩展点：实现一个 `Transport` 包装即可，不需要改 RPC
核心。可编译示例见 `examples/rpc_tls_transport.cpp`（`g++` 直接构建，见下方
命令）。

套法（示例的 4 步）：

1. 服务端：`TcpListener::Bind` 接到明文 TCP 后先做 `SSL_accept`，再把握手
   后的 `TlsTransport` 交给 `Server::AddConnection(...)`（要求 Server 已
   `Listen`、处于运行态）；
2. 客户端：`TcpTransport::Connect` 后做 `SSL_connect`（`SSL_set1_host` 校验
   证书主机名），再把 `TlsTransport` 交给 `Client(std::unique_ptr<Transport>)`；
3. `Read`/`WriteAll` 映射到 `SSL_read`/`SSL_write`：`SSL_ERROR_ZERO_RETURN`
   返回 0（对端关闭），`SSL_ERROR_SYSCALL`（对端直接断 TCP、没发
   close_notify）也按关闭处理，其余返回 -1 / `kUnavailable`；
4. **`pollable()` 必须返回 false**：TLS 解密后的字节可能已在 SSL 内部缓冲，
   `poll(fd)` 看不到、会漏数据；RPC 因此退回「独立读线程」模型
   （`ClientOptions::caller_read` 只在 `pollable()` 为真时生效）。

证书来源（示例）：运行时用 OpenSSL 生成自签证书（`EVP_EC_gen("P-256")` +
`X509`，CN=localhost，SAN `DNS:localhost,IP:127.0.0.1`），证书 PEM 写入
`mkdtemp` 的临时文件供客户端 `SSL_CTX_load_verify_locations` 做信任根；
私钥只在内存里、不落盘。生产环境应改为 CA 签发 + 客户端配置 CA 包并做轮换；
示例的服务端**不要求客户端证书**。

运行（与 `examples/rpc/README.md` 相同：先构建 `go2cpp_rpc` 静态库）：

```bash
cmake -B .build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=OFF
cmake --build .build --target go2cpp_rpc -j
g++ -std=c++17 -O2 -Iinclude examples/rpc_tls_transport.cpp -o /tmp/rpc_tls_demo \
  -L.build -Wl,-rpath,$PWD/.build \
  -lgo2cpp_rpc -lgo2cpp_frame -lgo2cpp_reflect -lgo2cpp_log \
  -lgo2cpp_platform -lgo2cpp_hash -lssl -lcrypto -lz -ldl -lm -pthread
/tmp/rpc_tls_demo
```

2026-11-26 在 WSL2（OpenSSL 3.0.13）实测输出（端口随机）：

```text
[1] RPC service Echo registered (server control port = 37243, 明文, 不对外)
[2] TLS listener on 127.0.0.1:44645, cert = /tmp/go2cpp_rpc_tls_BM6poZ/cert.pem
[3] client TLS handshake ok: TLSv1.3 / TLS_AES_256_GCM_SHA384, peer verified (CN=localhost)
[4] RPC Echo.Echo -> "tls-echo: hello over tls"
[ok] 1 RPC call over TLS succeeded, service calls = 1
```

局限：

- **无认证**：只有服务端证书；没有客户端证书（mTLS）、没有 token/principal，
  RPC 层仍然不知道「谁在调用」。需要时在 mTLS 的 `SSL_get_peer_certificate`
  之上再做身份映射；
- **线程安全**：RPC 的读线程与 handler 写线程会并发使用同一个 `SSL*`，
  OpenSSL 不承诺单个 SSL 对象跨线程并发安全。生产应把 TLS 收发收敛到单线程
  事件循环，或换用专门的 TLS 栈；
- **无 session 复用 / 0-RTT / 证书轮换**；示例也没有做 ALPN（RPC 不需要）；
- **仅 POSIX**：`mkdtemp`、`timeval` 超时是 Linux 写法；
- `go2cpp/network/http2/tls_transport.hpp` 的 `TlsTransport` 是 **HTTP/2
  客户端专用**（带 ALPN、只有客户端），不能直接当 RPC 服务端复用；可借鉴的
  是它的 `SSL_CTX` 配置与「默认校验证书」的安全默认值。

## 9. 性能

环境：WSL2（Linux 6.x，12 vCPU），`.build-t3-rpc` Release（库 `-O3`、测试
`-O2`），`taskset -c 2-9`。2026-11-17 复核，原始输出见
`docs/reports/t3/module/rpc.md`。

| 指标 | 数值 | 口径 |
|---|---|---|
| 单次调用 p50 / p99 | 101.1 / 221.5 µs | 5 轮 × 20 万次，复用连接，`Call<User>`（含 string 结果） |
| 单次调用均值 / 吞吐 | 114.6 µs / 8749 次/s | 同上，5 轮中位 |
| 并发 1e5 次 | 208611 次/s（479.4 ms，0 失败） | 8 客户端 × 4 线程，每客户端一条连接 |
| 协议层完整路径 | **83.6 ns/op**（5 轮 80.2–86.5） | 1e7 次：请求编码 + CRC32 帧 + 半包重组 + 请求解码 |
| 序列化 + 反序列化 | **33.3 ns/op**（5 轮 32.2–34.5） | 1e7 次，`UserId`（9 B） |
| 网络下限（TCP echo 1B） | 19.7 µs p50（3 轮 18.8–20.8） | 1e4 次，4 次 syscall + 2 次线程唤醒 |
| RPC / 网络下限 | ≈5.1x | 101.1 / 19.7 µs（同一轮次口径） |
| 前：每次新建连接 | 406.7 µs p50 / 1886.7 µs 均值 | 2000 次 |
| 后：连接复用 | 98.6 µs p50 / 91.1 µs 均值 | 2000 次，**20.7x** |

一次完整端到端运行（1e6 次）的分布（`go2cpp_rpc_test` 实测）：

```text
n=1000000 ok=1000000 fail=0 wall=122623.0ms throughput=8155/s
p50=108.9us p90=179.6us p99=234.4us p999=316.1us max=6628.0us mean=122.5us
```

协议层（1e7 次完整线上路径，含 CRC-32 与半包重组）**83.6 ns/op**；
序列化（Serialize + copy + Deserialize）**33.3 ns/op**。两者相对 101 µs 的
RTT 只占约 0.1%，说明瓶颈在 syscall 与线程唤醒，不在协议。

### 物理下限

一次同步调用至少包含：

1. 客户端 1 次 `send`（请求帧）+ 1 次 `recv`（响应帧）；
2. 服务端 1 次 `recv` + 1 次 `send`；
3. 服务端一次跨线程唤醒（读线程 → worker，或 inline 时没有）。

客户端自读路径（`caller_read=true`）已经把「客户端读线程唤醒」去掉，
因此当前 TCP echo（2 次 send + 2 次 recv + 2 次唤醒）与 RPC 的差距
（≈5x）主要来自服务端排队、分派、序列化与一次 worker 唤醒。
协议层 `ns/op` 是纯 CPU 成本（无 syscall），用它说明序列化与帧编解码
不是瓶颈。

### objdump 证据（2026-11-01 历史构建，本轮未复测）

| 函数（Symbol） | 指令数 | call | 栈帧 B | 分配/释放 | 原子/锁 |
|---|---|---|---|---|---|
| `EncodeRequest` | 165 | 9 | 24 | 0 | 0 |
| `DecodeRequest` | 517 | 13 | 88 | 0 | 2 |
| `ServiceRegistry::FindUnlocked` | 59 | 2 | 24 | 0 | 0 |
| `ServiceRegistry::Hash` | 15 | 0 | 0 | 0 | 0 |
| `ServerConnection::Process` | 793 | 50 | 328 | 0 | 9 |
| `Connection::Wait`（客户端） | 255 | 20 | 104 | 0 | 0 |
| `FrameCodec::Encode` | 328 | 11 | 8 | 0 | 1 |
| `FrameCodec::FeedImpl` | 284 | 13 | 88 | 0 | 1 |
| `MethodBinder<&UserService::Get>::Invoke` | 469 | 19 | 392 | 0 | 1 |

- 查找路径无锁、无分配：`Hash` 15 条指令，`FindUnlocked` 59 条、24 B 栈帧；
- 直接 `malloc/free` 调用为 0：热路径的 Buffer/vector 复用容量。

## 10. 测试

| 测试 | 覆盖 |
|---|---|
| `go2cpp_rpc_protocol_test` | 注册表（注册/重名/非法名/冻结/枚举）、5 种 handler 签名、协议往返、trace 尾部、截断/尾随/坏状态码拒绝、10 万随机帧、1e6 协议压测 |
| `go2cpp_rpc_test` | 基本类型/大载荷/错误码、超时与恢复、异步取消、非流式取消传播、有界队列、handler 异常隔离、8 客户端 × 4 线程 1e5 次并发、1e6 次延迟 p50/p99、伪造 call_id、断连 |
| `go2cpp_rpc_stream_test` | 1000 条推流顺序、接收超时后续读、取消传播到服务端、64 帧背压上限、同连接 4 条流、断连唤醒 |
| `go2cpp_rpc_cross_test` | 载荷 golden 字节、帧头布局、半包重组、关闭端口错误域、socket 错误映射、AF_UNIX 读写/EOF、`SocketHandle` 位宽；并运行 A2 压力场景 |
| `go2cpp_rpc_websocket_test` | 真实 WebSocket 握手（socketpair）+ 调用 + 流 + 心跳 + 关闭；另有 ws/wss URL 解析 19 断言与 **wss TLS 握手 E2E**（自签 EC + RPC 调用）——共 **105 checks**（2026-11-27 核对；wss 仅 POSIX） |
| `go2cpp_rpc_bench` | 序列化 1e7、协议层 1e7、TCP echo 下限、RPC 20 万/1e6、前/后对比 |

复现（2026-11-17 实测：4 个 ctest + websocket 全绿）：

```bash
cmake --build .build --target \
  go2cpp_rpc_protocol_test go2cpp_rpc_test go2cpp_rpc_stream_test \
  go2cpp_rpc_cross_test go2cpp_rpc_bench go2cpp_rpc_websocket_test -j
ctest --test-dir .build -R go2cpp_rpc --output-on-failure
./.build/go2cpp_rpc_bench
```

## 11. 边界与已知限制

- **无 IDL**：C++ 签名就是 schema；跨语言/跨版本兼容需要自己约束（例如只用
  追加字段的 Reflect 结构）；
- **同连接的流式 handler 共享 worker 池**：默认 4 个 worker，一条长流会占住
  一个 worker；同连接最多 4 条长流并行，更多需多条连接；
- **慢 handler 不阻塞读线程**：读线程只入队；只有 `inline_fast_sync_calls`
  的快速同步调用在读线程执行，且超过阈值后永久回退；
- **无 TLS**：需要安全传输时在 `Transport` 层套 TLS，或改用 WebSocket over TLS；
- **无压缩**：Reflect 的 RLE 未接入；大载荷建议业务层先压缩；
- **无重连/服务发现/负载均衡**：`Client` 一条连接，断开返回 `UNAVAILABLE`；
- **单进程内测试**：跨机延迟取决于真实网络 RTT，本报告的数值是回环下限；
- **`PendingCall` 只能 `Wait` 一次**（结果 Buffer 被消费）；
- **`ClientOptions::tcp_no_delay` 未接线**（TcpTransport 始终开 TCP_NODELAY）；
- **`Client::set_timeout` 原子性**：D7 已修（`std::atomic<int64_t> m_timeout_ms`，`client.hpp:543-545`）；
- **Windows 上客户端自读路径关闭**（`caller_read` 强制 false），延迟高于 Linux。

## 12. 参考

- Go `net/rpc`：`Register`/`Call`/`gob` 语义；
- gRPC 状态码：`grpc/status.h` 的 16 个 Canonical Error Codes；
- 本仓库 `docs/modules/frame-codec.md`（帧层）与
  `include/go2cpp/reflect/`（序列化层头文件）；
- 本轮审查证据与基准原始输出：`docs/reports/t3/module/rpc.md`。
