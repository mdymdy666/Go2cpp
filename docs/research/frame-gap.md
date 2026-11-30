# frame 模块 · 差距矩阵（九阶段 ②）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `cd1dbb3`，2026-11-29。
> 方法：逐行读 `include/go2cpp/frame/frame_codec.hpp`（395 行）、`src/frame/frame_codec.cpp`（411 行）、
> `tests/frame/*`，对照 `docs/research/frame-industry.md` 的三库机制。行号以 HEAD 实测为准。

## 1. 现状一句话

`FrameCodec` 是**有状态、逐帧拷贝**的 length-prefixed 编解码器：12 字节固定头 + 可选 CRC-32/IEEE，
`Feed` 每解一帧就 `payload.assign` 一次（`frame_codec.cpp:359`），`Encode` 每次 `out->clear()+resize`
（`frame_codec.cpp:151`），无任何只读视图/批量/零分配入口。正确性面已较扎实（2,046,242 checks、
P0/P1=0），差距集中在**架构形态**而非功能。

## 2. 差距矩阵（7 项）

| ID | 缺口 | 证据（file:line） | 工业对照 | 严重度 | 本轮处置 |
|---|---|---|---|---|---|
| G-1 | **无零拷贝帧头解析**：帧头校验是私有 `ValidateHeader`，外部拿不到「不看载荷、只解 12 字节头」的入口；上层在环形缓冲上必须先 `Feed`（连带 payload 拷贝）才能拿 type/flags | `frame_codec.cpp:302-341`（private）；`frame_codec.hpp:367`（private 声明） | Redis `processInputBuffer` 先只推进 `qbufpos`；gRPC 先解 9 字节 HTTP/2 头（`chttp2_transport.cc` `parse_chttp2_stream`） | P1 | ✅ 本轮：`ParseFrameHeader`（commit A） |
| G-2 | **无批量解帧 API**：一次 `Feed` 返回 `vector<Frame>`（逐帧载荷副本），无 `FrameView` 批量视图；对 mmap/iovec/大缓冲只能逐帧拷贝 | `frame_codec.cpp:300-365`；`frame_codec.hpp:170-176`（`Frame.payload` 是 `vector`） | gRPC `grpc_byte_buffer_reader_next` 逐 slice 零拷贝；Redis `qbufpos` + `argv` 指针 | P1 | ✅ 本轮：`SplitFrames` + `FrameView`（commit A） |
| G-3 | **编码无零分配路径**：`Encode` 必须传 `std::vector<uint8_t>*`，内部 `clear()+resize()`；每条连接/每帧一次分配，无法写进调用方的固定发送缓冲 | `frame_codec.cpp:128-190`（`:151` resize） | Kafka `writeHeader` 直接写 `ByteBuffer`；Redis `_addReplyToBuffer` 直接写 `c->buf` | P1 | ✅ 本轮：`EncodeInto`（commit B） |
| G-4 | **CRC 覆盖策略不可选**：固定「帧头前 header_len + payload」，扩展帧头越长校验越贵；Kafka 式「只保护业务区」不可配；无 CRC-32C 适配器 | `frame_codec.cpp:346`；`frame_codec.hpp:196-198` | Kafka `DefaultRecordBatch.computeChecksum` 从 `ATTRIBUTES_OFFSET` 起（CRC-32C） | P2 | ⏳ backlog（需 `FrameSpec` 加策略位，破坏 spec 布局，本轮不动） |
| G-5 | **帧头扩展区无语义**：`header_len>12` 编码写 0、解码跳过，无法放 stream_id/trace_id/分片序号 | `frame_codec.cpp:171-175`、`frame_codec.cpp:354`（只读 type/flags） | gRPC 流 ID 在 HTTP/2 头；Kafka 分区/epoch 在批头 | P2 | ⏳ backlog（需定义扩展区 TLV，属协议设计） |
| G-6 | **诊断缺陷未修**：CRC 错误文本 got/want 颠倒（F-4）；length 篡改要等整帧收齐才报（F-1 延迟检测，文档表述过强） | `frame_codec.cpp:345-351`；`frame_codec.hpp:28-29` | — | P3 | ⏳ 本轮只记录（`src` 改动需独立 commit 与变异，时间预算外） |
| G-7 | **三件套②/⑤缺**：无 objdump 指令数、18 类表、≥2 库×5 维、L6 变异红绿（旧矩阵 b-phase 标「④ 混合+变异未做」已被 B5 修复，但无报告级证据） | `docs/reports/t3/b-phase-gap-matrix.md:23`、`:67` | — | P1（验收） | ✅ 本轮：阶段 ⑤ 补齐（报告 §12） |

> 二次滚动（③）见 `docs/research/frame-roll2.md`。
