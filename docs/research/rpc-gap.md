# rpc 差距矩阵（阶段 2，对照 gRPC / brpc / Thrift）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `966fc43`（阶段 1 文档 commit `05b2974`）。
> 口径：机制 × 现状（file:line） × 差距 × 最小实现 × 本轮是否做。行号均在当前 HEAD 复核。

| 编号 | 机制（工业依据） | 现状（file:line） | 差距 | 最小实现 | 本轮 |
|---|---|---|---|---|---|
| **G1** | **写合并/批量 flush**：gRPC 多 stream 一个 `grpc_slice_buffer` 后一次 write（`chttp2_transport.cc:write_action_begin_locked`）；brpc `Socket::Write` 每连接写队列后批量 `writev` | client `SendFrame` 每帧 `m_write_mutex` + `WriteAll` 一次（`client.cpp:396-399`）；server `SendPayload` 同（`server.cpp:416-417`） | N 个响应 = N 次 `send` + N 次锁；高并发小包时 syscall/唤醒占比高 | 每连接发送队列 + flusher（或 `writev` 攒批），`Flush` 显式刷 | **不做**（新增队列/线程，本轮预算不足；列入下一轮） |
| **G2** | **零中间拷贝编码**：Thrift `TBinaryProtocol` 直写 transport（`TBinaryProtocol.h:writeMessageBegin`）；gRPC slice 引用计数 | `SendFrame` 先 `Frame{payload=payload}`（整块拷贝，`client.cpp:371-374`）再 `m_codec.Encode(frame,&wire)`（再拷一次，`client.cpp:389`）；server 同（`server.cpp:395-413`）。`frame::FrameCodec::EncodeInto`（`include/go2cpp/frame/frame_codec.hpp:457-460`）已提供零分配编码，**rpc 未用** | 每帧多 1 次整块 payload 拷贝（大参数/流帧线性放大） | 线程本地 wire（`new[]` 不初始化）+ `EncodeInto`，失败回退旧路径 | **本轮做**（1 项 1 commit） |
| **G3** | **连接池**：brpc `Channel::CallMethod` 从 `SocketPool` 按 endpoint 取连接并做健康检查 | `Client` 只有单条 `m_connection`（`client.hpp:546`），构造时一次 `Connect`；断线后无后台重连 | 无「多 endpoint 池 / 空闲复用 / 健康检查」；一个 Client 只能打一个地址 | `Client` 内 `map<endpoint, shared_ptr<Connection>>` + 取用/归还/探活 | **不做**（API 与生命周期改动大，需单独设计） |
| **G4** | **解码零拷贝**：gRPC `grpc_slice` 持有帧字节，反序列化直接读 slice | `DecodeRequest` 先用 `Reader::Slice` 定位（`protocol.cpp:290-293`），随后 `out->args.PutBytes(args,size)` 拷进 `reflect::Buffer`（`protocol.cpp:314-317`）；`DecodeStreamData` 同样 `assign`（`protocol.cpp:386-389`） | args/流帧各 1 次整块拷贝；改成 view 需要帧生命期 ≥ handler 执行期 | 让 `RequestMessage` 持 `ByteView` + 服务端保证帧在此次 dispatch 期间有效 | **不做**（跨线程/复用帧的生命期风险高，先记录契约） |
| **G5** | **头部压缩**：gRPC HPACK 动态表（`hpack_encoder.cc:HpackEncoder::Encode`） | 每请求完整 `method` 字符串 + varint 长度（`protocol.cpp:199-201`） | 无连接级方法字典 | 连接建立时交换 method 字典，后续用索引 | **不抄**（方法名普遍 <32 B，字典协议收益 <1%，且升版本成本高） |
| **G6** | **调用上下文**：brpc `Controller` 集中超时/重试/取消/协议 | `CallContext`（`registry.hpp:92-120`）含 deadline/取消；客户端 `CallState`+`AsyncCall`+`Cancel`；超时/断连/取消均有状态码 | 无自动重试（brpc/ gRPC 有 retry policy） | 在 `ClientOptions` 加 `max_attempts` + 幂等方法白名单 | **不抄**（重试语义要业务声明幂等，当前显式由用户重试更安全） |
| **G7** | **流控**：gRPC per-stream window update | 服务端有界队列 `max_pending_requests`（`server.hpp:124-148`）；客户端流缓冲 1024 帧 / 16 MiB 后自结束并 Cancel（`client.cpp:834-849`） | 无窗口更新/对端信用；慢消费者靠「缓冲满→取消」 | 加 `WINDOW_UPDATE` 式信用帧 | **不抄**（有界缓冲 + 取消已防内存膨胀；改协议需升版本） |
| **G8** | **显式 flush**：Thrift `TTransport::flush` / `TBufferedTransport::flush` | `WriteAll` 承担全量写语义，但无「攒批后 flush」的公开点（`transport.hpp:99`） | 无批量边界，调用方无法控制延迟/吞吐权衡 | 同 G1 | **不做**（与 G1 合并为下一轮写队列） |

## 补充：非差距项（避免误判）

| 项 | 现状 | 结论 |
|---|---|---|
| 连接复用（非池） | `Client` 复用单连接，2026-11-17 实测复用加速 20.7×（`docs/reports/t3/module/rpc.md:200`） | 已具备；与 G3 的「多 endpoint 池」不同 |
| 服务端快速路径 | `inline_fast_sync` 让 `kFlagSyncOnly` 同步调用在读线程直通（`server.cpp:570`） | 已减少一次 worker 唤醒，不等于写批量 |
| 协议编解码开销 | 协议 83.6 ns/op、序列化 33.3 ns/op，占 RTT 101 µs 的 0.08%（`rpc.md:212`） | 瓶颈在 syscall/唤醒，故 G1 > G2 收益顺序；G2 仍值得做（大 payload 线性） |
| 跨平台 | `TcpTransport` POSIX/Winsock 同一实现（`transport.cpp`），`test_rpc_cross` 2.7M checks | 无差距 |

## 本轮开发选型（G2）与验收

- **改动面**：`src/rpc/client.cpp`、`src/rpc/server.cpp`、新增 `src/rpc/send_buffer.hpp`；接口不变。
- **预期**：每帧少 1 次 `payload` 整块拷贝；`EncodeInto` 只做一次 CRC + 一次写 wire。
- **验证**：`bench/rpc/bench_rpc_send.cpp` 对比 A（Frame+Encode）/B（EncodeInto），64 B/4 KiB/64 KiB × 5 轮中位 + CV；objdump 前后 `SendFrame`/`SendPayload` 指令数；全量 rpc 测试 0 failures；变异改坏 `EncodeInto` 调用→测试红→还原绿。
- **风险**：`EncodeInto` 容量计算错误会返回失败；实现带旧路径回退，且容量按 `payload+64`（帧头 12 + CRC 4 + 余量）预留。
