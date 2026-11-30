# RPC 工业实现源码调研（gRPC / brpc / Thrift）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `966fc43`。
> 目的：为 rpc 模块阶段 1 提供「抄结构、不抄细节」的依据；只读外部源码，未改 `src/rpc/**`。

## 1. gRPC（C++，HTTP/2 + protobuf）

| 文件:函数 | 关键机制 | URL |
|---|---|---|
| `src/core/lib/surface/call.cc`：`grpc_call_start_batch` / `Call::PerformOps` | 一次调用把 `send_initial_metadata`、`send_message`、`send_status_from_server` 打成**一个 op batch** 提交给传输层；调用方一次加锁、一次跨层调用，而不是每个 op 一次 | https://github.com/grpc/grpc/blob/master/src/core/lib/surface/call.cc |
| `src/core/ext/transport/chttp2/transport/chttp2_transport.cc`：`grpc_chttp2_perform_read`、`write_action_begin_locked`、`grpc_chttp2_end_write` | 读侧按 HTTP/2 帧边界解析；写侧把多个 stream 的 DATA/HEADERS 追加到 `grpc_slice_buffer`，**一次 flush 一次 write** | https://github.com/grpc/grpc/blob/master/src/core/ext/transport/chttp2/transport/chttp2_transport.cc |
| `src/core/ext/transport/chttp2/transport/writing.cc`：`grpc_chttp2_end_write` | 写合并的实际落点：遍历 `writing_streams`，批量提交 | https://github.com/grpc/grpc/blob/master/src/core/ext/transport/chttp2/transport/writing.cc |
| `src/core/ext/transport/chttp2/transport/hpack_encoder.cc`：`HpackEncoder::Encode` | HPACK 动态表跨请求复用头部编码；slice 引用计数避免 payload 拷贝 | https://github.com/grpc/grpc/blob/master/src/core/ext/transport/chttp2/transport/hpack_encoder.cc |

**抄什么**：① op batch（一次调用只一次提交/唤醒）；② 每 transport 一个写缓冲 + 多 stream 合并 flush；③ 引用计数 slice（我们对应 `std::shared_ptr`/`ByteView`，不复制 payload）。
**不抄什么**：HPACK 静态表/动态表状态机（我们方法名短、无 HTTP/2 头压缩收益）；C ABI 与 `grpc_error` 回调链；HTTP/2 流控窗口（当前 RPC 用 1024 帧/16 MiB 有界缓冲已够）。

## 2. brpc（C++，bthread + 多协议）

| 文件:函数 | 关键机制 | URL |
|---|---|---|
| `src/brpc/controller.cpp`：`Controller::IssueRPC` / `Controller::OnVersionedRpcReturned` | 一次 RPC 的上下文（超时、重试、取消、协议）集中在 `Controller`；失败路径统一在这里归并 | https://github.com/apache/brpc/blob/master/src/brpc/controller.cpp |
| `src/brpc/channel.cpp`：`Channel::CallMethod` | 按 endpoint 从 **SocketPool** 取连接，复用与健康检查在这里 | https://github.com/apache/brpc/blob/master/src/brpc/channel.cpp |
| `src/brpc/socket.cpp`：`Socket::Write` | 每 Socket 一个 **写队列**：多个请求先入队，由专属写线程/`bthread` 批量 `writev`，避免每请求一次 syscall 与锁竞争 | https://github.com/apache/brpc/blob/master/src/brpc/socket.cpp |
| `src/brpc/input_messenger.cpp`：`InputMessenger::ProcessNewMessage` | 读侧按协议 handler 分发，半包/粘包由 messenger 统一处理 | https://github.com/apache/brpc/blob/master/src/brpc/input_messenger.cpp |

**抄什么**：① 每连接写队列 + 批量 flush（把 N 次 `write` 合成 1 次 `writev`）；② 按 endpoint 的连接池与健康检查；③ `Controller` 式调用上下文（我们已有 `CallContext`，只差池化）。
**不抄什么**：bthread M:N 调度（项目已有 fiber/concurrency 层，不重复引入）；protobuf 强绑定与命名服务/负载均衡（rpc 模块保持 header-only 协议无关）。

## 3. Apache Thrift（C++）

| 文件:函数 | 关键机制 | URL |
|---|---|---|
| `lib/cpp/src/thrift/transport/TTransport.h`：`TTransport::read/write/flush` | 传输抽象只有 read/write/flush 三个动作；**flush 显式暴露缓冲边界** | https://github.com/apache/thrift/blob/master/lib/cpp/src/thrift/transport/TTransport.h |
| `lib/cpp/src/thrift/transport/TSocket.cpp`：`TSocket::read` / `TSocket::write` | 循环处理 EINTR / 部分写，直到全部字节写出；错误码转 `TTransportException` | https://github.com/apache/thrift/blob/master/lib/cpp/src/thrift/transport/TSocket.cpp |
| `lib/cpp/src/thrift/transport/TBufferTransports.cpp`：`TBufferedTransport::flush`、`TFramedTransport::write` | 缓冲传输攒满或显式 flush 才 write；帧化传输在载荷前写 4 字节长度，一帧一次写 | https://github.com/apache/thrift/blob/master/lib/cpp/src/thrift/transport/TBufferTransports.cpp |
| `lib/cpp/src/thrift/protocol/TBinaryProtocol.h`：`TBinaryProtocolT::writeMessageBegin` | 协议直接写 transport，不经过中间 `vector`，减少一次整块拷贝 | https://github.com/apache/thrift/blob/master/lib/cpp/src/thrift/protocol/TBinaryProtocol.h |

**抄什么**：① `flush` 作为一等操作（我们对应「批量提交」的 flush 点）；② 协议直写 transport（对应本轮 `EncodeInto` 直写 wire）；③ 帧化传输（已有 `frame::FrameCodec`，结构一致）。
**不抄什么**：异常驱动的错误处理（项目统一 `Status`/`Result`）；同步阻塞 + 每连接一线程模型；`TProtocol` 每字段虚调用（我们 reflect 模板在编译期展开）。

## 4. 对本模块的三条结论

1. **写路径合并是最大结构差距**：gRPC/brpc 都是「每连接写缓冲 + 批量 flush」，我们是「每帧一次 `WriteAll` + `m_write_mutex`」。
2. **零拷贝只差最后一跳**：`frame::FrameCodec::EncodeInto` 已提供零分配编码，但 `src/rpc/{client,server}.cpp` 仍走 `Frame{payload 拷贝} → Encode(vector)`，每帧多一次整块拷贝。
3. **连接复用已有、池化没有**：`Client` 复用单连接（实测 20.7×），但没有 brpc `SocketPool` 式的多 endpoint 池与健康检查。
