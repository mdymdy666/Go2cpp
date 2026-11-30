# frame 模块 · 工业级帧/协议解析调研（九阶段 ①）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E:\CodexWorkspace\Go2Cpp 旧副本），分支 `feat/isolated`，HEAD `cd1dbb3`，2026-11-29。
> **取证边界（如实标注）**：本机 `third_party/` 只有 coost / go1.23.0 / go1.4.3-c-bootstrap / go-reference，
> **无 Redis / Kafka / gRPC 源码副本**；WSL 外网受限，**未逐行阅读** `.c/.java/.cc`。下表函数名/常量名与 URL
> 来自公开仓库，**不编造行号**；「抄什么」只列本模块能落地的机制。

## 1. Redis RESP：`src/networking.c` 的流式命令解析

| 项 | 内容 |
|---|---|
| 文件:函数 | `src/networking.c`：`processInputBuffer`（总入口）→ `processInlineBuffer` / `processMultibulkBuffer`（`*N\r\n$len\r\n` 多 Bulk）；回复侧 `_addReplyToBuffer` / `addReplyBulkCBuffer`；常量 `PROTO_INLINE_MAX_SIZE`（64 KiB）、`PROTO_MBULK_BIG_ARG`（32 KiB）在 `src/server.h`<br>URL: <https://github.com/redis/redis/blob/unstable/src/networking.c> |
| 机制 | ① 读缓冲 `c->querybuf` 累积，解析只推进 `qbufpos` 游标，**不搬移已解析字节**；② 未凑齐 `*N` 时保留游标直接返回（**半包即返回**）；③ 超过 32 KiB 的 bulk 不再复制进 `querybuf`，直接分配对象（**大对象旁路**）；④ inline 命令超过 64 KiB 直接断开（**硬上限拒绝**） |
| 抄什么 | ① 已落地：`Feed` 内部缓冲只留半包尾部、成功时 `consumed==len`（`src/frame/frame_codec.cpp:237-300`）；② **本轮新增**：`SplitFrames` 的游标解析——不搬移输入，只回视图 + `consumed`（对应 `qbufpos`）；③ 大帧旁路：`max_payload` 预检 + `kMaxFrameSize` 64 MiB（`frame_codec.cpp:153-163`、`:321-333`） |
| 不抄什么 | ① inline 文本命令 + 多 Bulk 的**两套解析器**（我们是二进制单一布局）；② 命令表/参数语义（`server.c` `commandTable`）——frame 层不解释载荷；③ 每参数 `sds` 分配（RESP 语义要求，二进制帧不需要） |

## 2. Kafka RecordBatch：61 字节批头 + CRC-32C

| 项 | 内容 |
|---|---|
| 文件:函数 | `clients/src/main/java/org/apache/kafka/common/record/DefaultRecordBatch.java`：`writeHeader` / `readHeader`、`computeChecksum`（`Crc32C`）；常量 `BASE_OFFSET_OFFSET=0`、`BATCH_LENGTH_OFFSET=8`（batchLength 不含自身 12 字节）、`MAGIC_OFFSET=16`、`CRC_OFFSET=17`、`ATTRIBUTES_OFFSET=21`、`RECORDS_COUNT_OFFSET=57`、`RECORD_BATCH_OVERHEAD=61`<br>URL: <https://github.com/apache/kafka/blob/trunk/clients/src/main/java/org/apache/kafka/common/record/DefaultRecordBatch.java> |
| 机制 | ① **CRC 覆盖 attributes 起到批尾**（不覆盖 baseOffset/batchLength/magic/crc）——校验业务字段、不校验长度；② 批内 record 的 offset/length/timestamp 用 varint（zigzag）；③ 一个 batch 多条 record、压缩后整体一次 CRC（**批级校验**）；④ `batchLength` 在 CRC 之外，靠上层 TCP 帧长兜底 |
| 抄什么 | ① 「CRC 只保护业务区」的取舍——我们当前 CRC 覆盖整个帧头含 length（`frame_codec.cpp:346`），能发现长度篡改但扩展帧头越长校验越贵；可作为 `FrameSpec` 可选策略（本轮**未做**，gap G-6）；② 批级一次 CRC + 多帧共享（`SplitFrames` 目前逐帧校验，可扩展 batch 校验）；③ varint 长度（本轮未做） |
| 不抄什么 | ① Java `ByteBuffer`/`MemoryRecords` 多层封装与压缩 codec（frame 层不做压缩）；② 61 字节固定头（我们 12 字节，字段完全不同）；③ 用 CRC-32C 换掉 IEEE 会破坏 RDRL 兼容——只做可选插件，不换默认 |

## 3. gRPC：`core/lib/surface/byte_buffer` 与 HTTP/2 DATA 帧

| 项 | 内容 |
|---|---|
| 文件:函数 | `src/core/lib/surface/byte_buffer.cc`：`grpc_raw_byte_buffer_create`、`grpc_byte_buffer_reader_next`（逐 slice 读出，零拷贝）；`src/core/ext/transport/chttp2/transport/chttp2_transport.cc`：`read_action_locked`、`parse_chttp2_stream`（9 字节 HTTP/2 帧头）；`src/core/ext/transport/chttp2/transport/frame_data.cc`：`chttp2_read_data`；DATA 帧内 5 字节 gRPC 消息头（compressed 1B + length 4B，**大端**）由 data parser 状态机处理<br>URL: <https://github.com/grpc/grpc/blob/master/src/core/lib/surface/byte_buffer.cc>、<https://github.com/grpc/grpc/blob/master/src/core/ext/transport/chttp2/transport/chttp2_transport.cc>、<https://github.com/grpc/grpc/blob/master/src/core/ext/transport/chttp2/transport/frame_data.cc> |
| 机制 | ① `grpc_slice_buffer` 把多个 slice 链接成一条消息（**iovec 聚合**，避免大消息连续拷贝）；② 先解 9 字节 HTTP/2 帧头，DATA 帧内再解 5 字节消息头（**双层半包**：一帧可含多条消息，一条消息也可跨帧）；③ `grpc_byte_buffer_reader_next` 逐 slice 交给上层，不合并 |
| 抄什么 | ① **零拷贝视图 API**：本轮新增 `FrameView{data, frame_bytes, payload, payload_size}` + `SplitFrames`，与 `grpc_byte_buffer_reader_next` 同型；② 帧头解析与载荷分离：`ParseFrameHeader` 只读 12 字节，不复制 payload、不跑 CRC；③ 双层半包：`Feed` 已支持 1 字节切分，`SplitFrames` 由调用方保留尾部 |
| 不抄什么 | ① HTTP/2 多路复用/流控/HPACK（frame 层不做传输语义）；② slice 引用计数（`grpc_slice_ref/unref`）——我们用「调用方缓冲 + 明确生命周期」，比引用计数简单；③ 大端长度（RDRL 全小端，改了不兼容）；④ protobuf 编解码（`byte_buffer` 只是字节容器） |

## 4. 对 frame 的三条结论

1. **共识是「游标 + 视图 + 调用方持缓冲」**：Redis `qbufpos`、gRPC `slice_buffer` 都不在解析时复制 payload；我们 `Feed` 每帧 `payload.assign`（`frame_codec.cpp:359`）是主要差距 → 本轮 `SplitFrames`/`FrameView` 补零拷贝读路径。
2. **CRC 覆盖范围是协议取舍不是对错**：Kafka 的 CRC 不含长度字段（校验区固定从 attributes 起）；我们含 length（长度篡改可发现）。两者都合理，`FrameSpec` 应允许选择（本轮未做，gap G-6）。
3. **12 字节固定头 vs Kafka 61 / gRPC 9+5**：固定偏移解析已是最快形态（`ParseFrameHeader` 只需 4 次 `LoadLe` + 1 次 `memcmp`），不需要 varint；varint 只在 Kafka record 内部这种「小字段多、字节敏感」场景有收益，不适用于连接级帧。
