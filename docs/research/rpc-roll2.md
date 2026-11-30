# rpc 二次滚动（阶段 3）：对阶段 1/2 结论的复核与修正

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `966fc43`（阶段 2 commit `79a602e`）。
> 做法：带着阶段 2 的结论**再读一遍** `src/rpc/{protocol,client,server}.cpp` 与 `src/frame/frame_codec.cpp`，
> 逐条核对「是不是真的缺 / 描述是否过强 / 行号是否还在」。以下只列**被修正**的结论。

| # | 阶段 1/2 原结论 | 复核证据（当前 HEAD） | 修正后结论 |
|---|---|---|---|
| R1 | 「零拷贝只差最后一跳，改用 EncodeInto 即可」 | `FrameCodec::Encode` 内部已委托 `EncodeInto`（`src/frame/frame_codec.cpp:196-198`），两条路径共用同一份字节布局实现 | 本轮省掉的是 `Frame::payload = payload` 这**一跳 vector 整块拷贝**（`client.cpp:374`、`server.cpp:398`），不是「从多次拷贝变零拷贝」。对外表述统一为「少一跳中间拷贝」 |
| R2 | 「解码 args 一次 PutBytes 是缺陷」 | `DecodeRequest` 的 `Reader::Slice` 只给出指针（`protocol.cpp:290-293`），`PutBytes`（`:314-317`）把 args 归到 `reflect::Buffer`；worker 队列异步执行 handler，帧对象在下一轮 `Feed` 就会复用 | 这次拷贝是**生命期契约必需**，不是可优化缺陷；G4 从「差距」降级为「已论证的必需拷贝」，不做 view 化 |
| R3 | 「DecodeStreamData 拷贝 payload」 | `client.cpp` 把流帧放进 `StreamState` 队列跨线程交给 `Next()`（`client.cpp:605-671`），帧已不在栈上 | 同上：跨线程存活必需，G4 描述修正 |
| R4 | 「Client 断线后可懒重连」 | `grep -n "Reconnect\\|EnsureConnected" src/rpc/client.cpp` = 0；失败路径只 `Close()` + `FailAll()`（`client.cpp:400-404`、`:243-251`） | G3 描述成立：**无重连、无池**，一次 `Client` 只对应一条连接 |
| R5 | 「G1 批量写收益 = N 次 syscall → 1 次」 | `rpc.md:212` 实测协议+序列化仅占 RTT 的 0.08%，RTT 主体是服务端唤醒/分派；当前无 strace 证据说明 syscall 占比 | G1 收益改为「待测」：下一轮先 `strace -c` 统计每请求 syscall 数，再决定是否做写队列；不把「N→1」当已证结论 |
| R6 | 「协议开销可忽略，故 G2 不值得做」 | 小 payload（UserId=8 B）下协议 83.6 ns/op；但 `SendFrame` 的拷贝与 payload 大小线性相关，4 MiB 流帧/大参数时是 O(n) 而非 O(1) | G2 仍做：小包收益小、大包收益线性；bench 必须**分档**（64 B / 4 KiB / 64 KiB）报，不许只报小包 |
| R7 | 「`tcp_no_delay` 是差距」 | D17 已于 `c1d56d2` 修复（`rpc.md:534`），`Client` 把 `options.tcp_no_delay` 传给 `TcpTransport::Connect` | 从差距表移除（阶段 2 已未列，此处确认不是漏项） |
| R8 | 「`EncodeInto` 容量按 payload+16 即可」 | 帧头 `kMinHeaderLen`=12 + 校验和 4（`frame_codec.hpp:97,105`）；但 `FrameSpec::header_len` 可扩展到 `kMaxHeaderLen` | 实现按 `payload + 64` 预留，并在 `EncodeInto` 返回 `kInvalidArgument` 时回退旧 `Encode` 路径，避免把 spec 变化写成硬编码假设 |

## 对阶段 4 选型的最终确认

- **做 G2**：改动只在 `SendFrame`/`SendPayload` 两个函数 + 一个内部头，接口零变更，可用现有 2.7M checks 测试兜底。
- **不做 G1/G3**：G1 缺 syscall 占比证据，G3 是 API 级改动；两者写入下一轮计划，不在本轮「假装做了」。
- **验收口径**：`bench/rpc/bench_rpc_send.cpp` 三档 payload × 5 轮中位+CV；`objdump` 前后 `SendFrame` 指令数；rpc 全量测试 0 failures；变异「强制走旧路径」→ 大 payload bench 退化/测试红→还原绿。
