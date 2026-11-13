# 04 · RTP/RTCP 头、扩展、NACK 与 FEC

> 基线：libwebrtc `webrtc-sdk/webrtc` 分支 `main`（2026-11-12 逐文件 `raw.githubusercontent.com` 拉取，HTTP 状态逐条记录于 §7）
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `47b4adc`（项目行号采集于 `d3631b9`；`d3631b9..47b4adc` 只改动 `docs/` 与 `tests/bento/test_link_server.cpp`，未触及本文引用的任何 `src/`/`include/` 文件）
> 引用约定沿用 [`README.md`](./README.md) §4：libwebrtc 给「文件:函数:行 + URL」，本项目给 `文件:行`（行号已用 `grep -n` 复核）。
> 本章只讲**媒体面**的封装/反馈/恢复；ICE 见 [`02-ice-stun-turn.md`](./02-ice-stun-turn.md)，SRTP 见 [`03-dtls-srtp.md`](./03-dtls-srtp.md)，pacing/GCC 见 [`05-jitter-buffer-pacer.md`](./05-jitter-buffer-pacer.md)。

---

## 0. 本章结论速览

| 问题 | 结论 | 证据 |
|---|---|---|
| RTP 头在哪解析 | `RtpPacket::ParseBuffer`，不是 `rtp_receiver_impl.cc`（该文件在 main 分支 **404**） | `modules/rtp_rtcp/source/rtp_packet.cc:447` |
| abs-send-time / transport-cc 在哪注册 | `rtp_header_extensions.cc` 的扩展类型 + `rtp_packet_received.cc::GetHeader` 读出 | `rtp_header_extensions.cc:46/260/286`、`rtp_packet_received.cc:38` |
| NACK 报文怎么编码 | RFC 4585 §6.2.1 的 PID+BLP，`rtcp::Nack` 负责 | `modules/rtp_rtcp/source/rtcp_packet/nack.cc:54/86/127` |
| 重传何时发下一次 NACK | 由 **RTT** 决定（默认 100ms），并有指数退避与 10 次上限 | `modules/video_coding/deprecated/nack_module.cc:28/29/301-310` |
| FEC 的核心算法 | `ForwardErrorCorrection::EncodeFec` / `RecoverPacket` / `DecodeFec` | `modules/rtp_rtcp/source/forward_error_correction.cc:109/644/759` |
| 本项目有什么 | GF(256) Cauchy-RS + XOR FEC（`fec.cpp`）在**可靠通道**里；音频有标准 12B RTP 头（G15 后负载无私有分片头） | `src/bento/net/fec.cpp:175/208`、`channel.cpp:2035`、`src/media/audio.cpp:1930` |
| 本项目已补（G5） | RFC 4585 NACK 编解码 + RFC 4588 RTX 封装/缓存/生成器（媒体面原语，尚未接发送路径） | `include/go2cpp/media/rtx.hpp:14/16/19-22`、`tests/media/test_rtx.cpp` |
| 本项目已补（G13） | 帧级重排：按 timestamp 组帧、参考链、render_time（`FrameJitterBuffer`） | `include/go2cpp/media/jitter_buffer.hpp:488`、`src/media/jitter_buffer.cpp:389` |
| 本项目缺什么 | RTCP 复合包/SRTCP 原语已实现（G7/G9，`rtcp_packet.cpp` 598 行 / `srtcp.cpp` 388 行，`245c6b5`），但未接发送路径；NACK/RTX 原语未接发送路径；视频无 RTP（仍走 Bento 12B 帧头）；FEC 不保护视频流 | 见 §5 |

---

## 1. RTP 头与扩展

### 1.1 固定头：解析入口是 `rtp_packet.cc`，不是 `rtp_receiver_impl.cc`

libwebrtc 的 `RtpPacket` 是头 + 载荷的**视图**：构造时指向外部缓冲，`ParseBuffer` 只解析不拷贝。

```text
modules/rtp_rtcp/source/rtp_packet.cc
  RtpPacket::Parse(:78)            // 模板/转发，校验最小长度后走 ParseBuffer
  RtpPacket::ParseBuffer(:447)     // 真正解析：V/P/X/CC/PT/SEQ/TS/SSRC + 扩展 + CSRC
  RtpPacket::AllocatePayload(:390) // 解析后定位载荷起点（扩展长度 + padding）
  RtpPacket::SetMarker(:130) / SetSequenceNumber(:145)   // 发送侧改写
```

`RtpPacket::ParseBuffer`（:447）：
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtp_packet.cc>

**RFC 依据**：RFC 3550 §5.1（RTP Fixed Header Fields，12 字节最小头）、§5.3.1（header extension）。
<https://www.rfc-editor.org/rfc/rfc3550>

固定头 12B 的字段与 libwebrtc 的访问器一一对应：

| RFC 3550 字段 | 位宽 | `RtpPacket` 访问器 | 本项目对应（音频） |
|---|---|---|---|
| V | 2 | 构造期固定 2 | `src/media/audio.cpp:1930` 写 `kVersion<<6` |
| P | 1 | `padding_size()` | `RtpPacketView` 已解析 P（`rtp_packet.hpp:64`，G1）；`DecodeRtpHeader:1938` 仍要求 P=0 |
| X | 1 | `has_extension()` | `RtpPacketView` 已解析 X（`rtp_packet.hpp`，G1）；音频解码仍要求 X=0 |
| CC | 4 | `Csrcs()` | `RtpPacketView` 已解析 CC（`rtp_packet.hpp:66`，G1）；音频解码仍要求 CC=0 |
| M | 1 | `Marker()` | `audio.cpp:1931` 的 marker 位 |
| PT | 7 | `PayloadType()` | `audio.cpp:1931` |
| sequence | 16 | `SequenceNumber()` | `audio.cpp:1932` |
| timestamp | 32 | `Timestamp()` | `audio.cpp:1934` |
| SSRC | 32 | `Ssrc()` | `audio.cpp:1935` |

> 本项目 `audio.cpp::DecodeRtpHeader`（:1938）在 `(data[0] & 0x3F) != 0` 时直接返回 false（见 :1946-1949 注释「只支持 P=0/X=0/CC=0」）。这不是笔误，而是**协议子集**：它没有扩展解析能力，所以拒收一切带扩展的包。

### 1.2 扩展：abs-send-time 与 transport-cc

libwebrtc 的扩展是「ID → 解析器」注册表，ID 由 SDP `a=extmap` 协商，代码里只认类型。

| 扩展 | URI（RFC） | 代码位置 | 语义 |
|---|---|---|---|
| `AbsoluteSendTime` | `http://www.webrtc.org/experiments/rtp-hdrext/abs-send-time` | `rtp_header_extensions.cc:42`（`kId`）、`:46`（`Parse`） | 24-bit，单位 1/2^18 s 的绝对发送时刻，GCC 的发送时间戳来源之一 |
| `TransmissionOffset` | `urn:ietf:params:rtp-hdrext:toffset` | `rtp_header_extensions.cc:260`（`kId`） | 24-bit，相对 TS 的发送偏移（音频常用） |
| `TransportSequenceNumber` / `V2` | `http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01` | `rtp_header_extensions.cc:286`（`kId`） | 16-bit 传输层序号；`V2` 额外带回 `feedback_request` |
| `AbsoluteCaptureTime` | `.../abs-capture-time` | `rtp_header_extensions.cc:121`（`ValueSize`） | 采集时刻，用于 A/V 同步 |

`RtpPacketReceived::GetHeader`（:38）把上述扩展一次性读出到 `RTPHeader::extension`：

```text
modules/rtp_rtcp/source/rtp_packet_received.cc
  :38  RtpPacketReceived::GetHeader(RTPHeader* header)
  :52  header->extension.hasTransmissionTimeOffset = GetExtension<TransmissionOffset>(...)
  :55  header->extension.hasAbsoluteSendTime     = GetExtension<AbsoluteSendTime>(...)
  :59  header->extension.hasTransportSequenceNumber =
  :60      GetExtension<TransportSequenceNumberV2>(&seq, &feedback_request) ||
  :63      GetExtension<TransportSequenceNumber>(&seq)
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtp_packet_received.cc>

**RFC 依据**：RFC 8285（A General Mechanism for RTP Header Extensions，取代 RFC 5285）定义 one-byte/two-byte 扩展头；abs-send-time 本身是 WebRTC 私有 URI，无 RFC，但格式在 `rtp_header_extensions.cc::AbsoluteSendTime::Parse`（:46）里写死为 24-bit 大端。

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|V=2|P|X|  CC   |M|     PT      |       sequence number         |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                           timestamp                           |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|           synchronization source (SSRC) identifier            |
+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+
|            contributing source (CSRC) identifiers             |
|                             ....                              |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|      defined by profile       |           length              |  <- 仅 X=1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                        header extension                       |
|                             ....                              |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

### 1.3 收包入口链（纠正任务书中的路径假设）

任务书给的是 `modules/rtp_rtcp/source/rtp_receiver_impl.cc::OnReceivedPayloadData`。**该文件在本镜像 main 分支不存在（HTTP 404，`m150_release` 也 404）**。真实的接收链是：

```text
video/rtp_video_stream_receiver.cc
  :692  RtpVideoStreamReceiver::OnRtpPacket(const RtpPacketReceived& packet)
            │  SSRC/PT 过滤、扩展读取、RTX 去封装
            ▼
  :503  RtpVideoStreamReceiver::OnReceivedPayloadData(...)
            │  按 codec depacketizer 组帧（VP8/H264/AV1…）
            ▼
        RtpVideoStreamReceiver::OnCompleteFrame  → FrameBuffer::InsertFrame
  :320  nack_module_ = std::make_unique<DEPRECATED_NackModule>(...)
  :589-594  packet->times_nacked = nack_module_->OnReceivedPacket(...)
  :963  nack_module_->UpdateRtt(max_rtt_ms)    // RTCP RR 里的 RTT 回流给 NACK 模块
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/rtp_video_stream_receiver.cc>

观察点：`OnReceivedPacket`（:594）在**每个 RTP 包**上被调用，说明 NACK 检测发生在解包阶段而非组帧完成后；`UpdateRtt`（:963）把 RTCP 测得的 RTT 喂给 NACK 模块，形成 §2.4 的调度参数。

### 1.4 RTCP 复合包：收与发

RTCP 在 libwebrtc 是「一个模块、两个方向、一张 builder 表」。

```text
[收]
modules/rtp_rtcp/source/rtp_rtcp_impl.cc
  :227  ModuleRtpRtcpImpl::IncomingRtcpPacket(const uint8_t* rtcp_packet, size_t size)
            ▼
modules/rtp_rtcp/source/rtcp_receiver.cc
  :428  RTCPReceiver::ParseCompoundPacket(...)         // 循环解析每个 RTCP 块
  :493-497  switch: rtcp::Pli::kFeedbackMessageType -> HandlePli(:916)
                    rtcp::Fir::kFeedbackMessageType -> HandleFir(:1015)
  :762  RTCPReceiver::HandleNack(...)                  // 只记录，不在接收线程重传
  :1086 RTCPReceiver::TriggerCallbacksFromRtcpPacket(...)  // 汇总后回调 Observer
```

```text
[发]
modules/rtp_rtcp/source/rtcp_sender.cc
  :649  RTCPSender::SendRTCP(const FeedbackState&, absl::optional<PacketType>)
  :758  RTCPSender::PrepareReport(...)                 // 决定本次带哪些块
  :185  builders_[kRtcpNack]  = &RTCPSender::BuildNACK      (:592)
  :178  builders_[kRtcpPli]   = &RTCPSender::BuildPLI       (:481)
  :179  builders_[kRtcpFir]   = &RTCPSender::BuildFIR       (:490)
  :180  builders_[kRtcpRemb]  = &RTCPSender::BuildREMB      (:501)
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtcp_receiver.cc>
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtcp_sender.cc>

**RFC 依据**：RTCP 报文格式 RFC 3550 §6.4（SR/RR/SDES/BYE）、§6.3.2（发送间隔）；反馈消息 RFC 4585 §6；传输层拥塞反馈 RFC 8888（TWCC）。

关键设计：`HandleNack`（:762）**不直接重传**，它把请求塞进 `PacketInformation`，由 `TriggerCallbacksFromRtcpPacket`（:1086）统一回调到 `RTPSender::OnReceivedNack`。这样「接收 RTCP」与「发送媒体」解耦，避免 RTCP 处理线程直接持有发送队列锁。

---

## 2. NACK（RFC 4585 Generic NACK）

### 2.1 报文格式

Generic NACK：PT=205（RTPFB），FMT=1，FCI 为 `PID + BLP` 对。

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|V=2|P| FMT=1   |   PT=205      |          length               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                  SSRC of packet sender                        |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                  SSRC of media source                         |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|            PID (packet id)    |             BLP               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

libwebrtc 的编解码：

| 行为 | 位置 | 说明 |
|---|---|---|
| 解析 | `rtcp_packet/nack.cc:54`（`Nack::Parse`） | 校验 FMT=1、FCI 长度 %4==0 |
| 生成 | `rtcp_packet/nack.cc:86`（`Nack::Create`） | 写 `PID/BLP` 序列 |
| 填列表 | `rtcp_packet/nack.cc:127`（`SetPacketIds`） | 对每个 seq 生成一个 FCI |

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtcp_packet/nack.cc>

**RFC 依据**：RFC 4585 §6.2.1（Generic NACK），`BLP` 是 16 位位图，bit i 表示 `PID+i+1` 也丢失；连续丢失 >17 时必须拆成多个 FCI（libwebrtc 由 `SetPacketIds` 的逐项写入隐式实现）。

### 2.2 接收侧：谁决定 NACK、何时发

`DEPRECATED_NackModule` 是 libwebrtc 的接收侧 NACK 状态机（名字带 DEPRECATED 是因为被 `NackRequester` 逐步替换，但 main 分支仍用它）。

```text
modules/video_coding/deprecated/nack_module.cc
  :110  OnReceivedPacket(seq_num, is_keyframe, rtt_ms, ...)   // 每包记录，乱序→入 nack_list_
  :212  Process()                                              // 定时器：取批次 + SendNack
  :283  AddToNackList(...)                                     // 缺失区间逐 seq 建 NackInfo
  :295  GetNackBatch(...)                                      // 核心调度：两种触发条件
  :195  UpdateRtt(rtt_ms)                                      // 由 RR 的 RTT 驱动
  :186  ClearUpTo(seq_num)                                     // 关键帧/连续解码后清列表
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/video_coding/deprecated/nack_module.cc>

关键常量（同文件）：

| 常量 | 行 | 值 | 作用 |
|---|---|---|---|
| `kDefaultRttMs` | :28 | 100 | RTT 未更新时的默认重发间隔 |
| `kMaxNackRetries` | :29 | 10 | 同一 seq 最多请求 10 次，之后从列表移除（:327-331） |
| `kProcessIntervalMs` | :31 | `1000 / kProcessFrequency` | Process 的调度周期 |

**两种触发条件**（`GetNackBatch`，:295-335）：

1. `nack_on_seq_num_passed`（:316-318）：**后面某个包已经到了**（`AheadOrAt(newest_seq_num_, send_at_seq_num)`），且该 seq 还没被请求过（`sent_at_time == -1`）。
   这是"顺序推断丢失"——不需要等 RTT，乱序窗口一过就发 NACK。
2. `nack_on_rtt_passed`（:312-313）：`now - sent_at_time >= resend_delay`，用于**重发**同一请求。

`resend_delay` 的递推（:301-310）：

```text
resend_delay = rtt_ms_
if backoff_settings:
    resend_delay = max(resend_delay, min_retry_interval)
    if retries > 1:
        resend_delay = max(resend_delay,
                           min(rtt_ms_, max_rtt) * base^(retries-1))
```

这就是「重传队列与 RTT 的关系」的源码事实：**NACK 的最小重问间隔 = 一个 RTT**；重试次数增加后按指数退避放大，上限受 `max_rtt` 钳制。

### 2.3 发送侧：从 NACK 到重传包

```text
modules/rtp_rtcp/source/rtp_rtcp_impl.cc
  :641  ModuleRtpRtcpImpl::SendNack(...)          // 接收侧把 batch 交给本端发送模块（作为 Observer 回调）
            ▼
modules/rtp_rtcp/source/rtp_sender.cc
  :359  RTPSender::OnReceivedNack(nack_sequence_numbers)
  :292  RTPSender::ReSendPacket(packet_id)         // 找历史 + 重发
            ▼
modules/rtp_rtcp/source/rtp_packet_history.cc
  :93   SetStorePacketsStatus(mode, number_to_store)  // 开启历史缓存
  :122  PutRtpPacket(...)                             // 发送时入历史
  :171  GetPacketAndSetSendTime(...)                  // 按 seq 取出并更新发送时刻
            ▼
modules/rtp_rtcp/source/rtp_sender.cc
  :490  SendToNetwork(std::move(packet))
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtp_sender.cc>
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtp_packet_history.cc>

RTX（RFC 4588）：重传包不占用原 SSRC 的序号空间，而是走独立 SSRC + `OSN`（original sequence number）头。

```text
modules/rtp_rtcp/source/rtp_sender.cc
  :269  RTPSender::SetRtxStatus(int mode)          // 0=关闭，1=RTX
```

**RFC 依据**：RFC 4588（RTP Retransmission Payload Format），重传流的载荷 = 2B OSN + 原始 RTP 包；接收侧按 OSN 还原。

**本项目实现位置（G5）**：`include/go2cpp/media/rtx.hpp` 已实现 RFC 4585 §6.2.1 的
`EncodeNack`/`ParseNack`、RFC 4588 §3/§4 的 `MakeRtxPacket`/`EncodeRtxPacket`/
`ParseRtxPacket`、发送端 `RtxCache::OnNack` 与接收端 `NackGenerator::OnPacket`
（每 RTT 最多请求一次、`max_retries = 10`）；测试在 `tests/media/test_rtx.cpp`。
边界：只做**单个** RTCP NACK 包与 RTX 封装，复合包解析在 G7、RTX 的 SDP `apt=`
协商在 G12；`NackGenerator` 只回答「本轮请求哪些 seq」，发送动作由调用方 pump 完成。

### 2.4 时序：一次 NACK 往返

```text
接收端                                       发送端
  │ seq=101 缺失（seq=100,102 已到）
  │ OnReceivedPacket(102)  -> newest=102
  │ GetNackBatch: 102 已 ahead of 101 -> 立即 NACK(101)
  │ ──── RTCP NACK(PID=101) ─────────────────►│
  │                                           │ OnReceivedNack([101])
  │                                           │ RtpPacketHistory::GetPacketAndSetSendTime(101)
  │                                           │ SendToNetwork(重传包, RTX SSRC)
  │ ◄──── RTX(OSN=101) ───────────────────────│
  │ 若 RTT 内未收到：retries++ 后按 resend_delay 再请求
  │ retries >= kMaxNackRetries(10) -> 放弃并移出列表
```

---

## 3. FEC：ULPFEC（RFC 5109）与 FlexFEC（RFC 8627）

### 3.1 保护包与恢复矩阵

libwebrtc 的 FEC 统一抽象在 `ForwardErrorCorrection`：编码把 k 个媒体包当 k 个数据列，生成 m 个校验包；解码用收到的任意 k 个（数据/校验）包解线性方程。

```text
           数据包 D0..D(k-1)                校验包 P0..P(m-1)
  编码：  [ I_k ]            × 生成矩阵 G = [ G_parity ]
  解码：  缺失 e 个数据列时，用收到的校验行 + 已知数据列解 e×e 子矩阵
```

```text
modules/rtp_rtcp/source/forward_error_correction.cc
  :109  ForwardErrorCorrection::EncodeFec(media_packets, ...)     // 生成校验包
  :644  ForwardErrorCorrection::RecoverPacket(fec_packet, out)    // 用单个校验包尝试恢复
  :678    ... if (!RecoverPacket(**fec_packet_it, ...))           // 多校验包批量恢复
  :759  ForwardErrorCorrection::DecodeFec(received_packet, ...)   // 收包入口：先尝试恢复再登记
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/forward_error_correction.cc>

恢复能力：k 数据 + m 校验 ⇒ 任意 **≤ m** 个包丢失可恢复（与本项目 Cauchy-RS 的 `missing_count() <= parity_shards` 判据同构，见 §4）。

### 3.2 ULPFEC（RFC 5109）

ULPFEC 复用**媒体 SSRC**，用 RED（RFC 2198）封装把一个或多个原始包塞进一个 RED 包，FEC 包的 PT 由 SDP 协商（`a=rtpmap:<pt> ulpfec/90000`）。

```text
发送侧：
modules/rtp_rtcp/source/ulpfec_generator.cc
  :110  UlpfecGenerator::AddPacketAndGenerateFec(const RtpPacketToSend& packet)
  :200  UlpfecGenerator::GetFecPackets()
  :217-233  red_packet 构造：SetPayloadType(red_payload_type_)、set_is_red(true)、
            set_fec_protect_packet(false)、set_allow_retransmission(false)

接收侧：
modules/rtp_rtcp/source/ulpfec_receiver_impl.cc
  :78   UlpfecReceiverImpl::AddReceivedRedPacket(...)   // RED 解封装 + 交给 DecodeFec
  :157  UlpfecReceiverImpl::ProcessReceivedFec()        // 尝试恢复，把恢复出的包回调上层
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/ulpfec_generator.cc>
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/ulpfec_receiver_impl.cc>

**RFC 依据**：RFC 5109 §4（FEC packet format：SN base / length recovery / E / PT recovery / mask / TS recovery）、§7（protection 的 mask 与恢复流程）、§9（与 RED 的关系）。

ULPFEC 的 FEC header（RFC 5109 §4.2，12B）：

| 字段 | 位宽 | 语义 |
|---|---|---|
| SN base | 16 | 被保护包的基准序号 |
| length recovery | 16 | 载荷长度的 XOR 校验 |
| E | 1 | 是否使用扩展（retransmission 等） |
| PT recovery | 7 | 载荷类型恢复 |
| mask | 24 | 哪些包被保护 |
| TS recovery | 32 | 时间戳恢复（可选） |

### 3.3 FlexFEC（RFC 8627）

FlexFEC 与 ULPFEC 的关键差别：**独立 SSRC + 独立 PT**，保护关系在 FEC header 的 `base_seq + packet_mask` 里显式写出，因此可以跨帧、跨码流保护，且不污染媒体 SSRC 的序号空间。

```text
发送侧：
modules/rtp_rtcp/source/flexfec_sender.cc
  :116  FlexfecSender::AddPacketAndGenerateFec(const RtpPacketToSend& packet)
        // 累积媒体包 -> EncodeFec -> 组装 FlexFEC 包（独立 SSRC）

接收侧：
modules/rtp_rtcp/source/flexfec_receiver.cc
  :32   FlexfecReceiver::FlexfecReceiver(...)      // 绑定 protected_media_ssrc 与 fec_ssrc
  :76   ProcessReceivedPacket(*received_packet);   // 入口：区分媒体包 / FEC 包
  :145  FlexfecReceiver::ProcessReceivedPacket(...)
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/flexfec_sender.cc>
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/flexfec_receiver.cc>

**RFC 依据**：RFC 8627（Flexible FEC）§4（FEC header：base sequence number、packet mask、SSRC 分离）、§5（protection 与 retransmission 的交互）。

保护矩阵的两种掩码形态（对应 libwebrtc 的两张表）：

| 表 | 文件 | 用途 |
|---|---|---|
| 随机表 | `modules/rtp_rtcp/source/fec_private_tables_random.cc`（660 行） | 随机丢包下的最优掩码 |
| 突发表 | `modules/rtp_rtcp/source/fec_private_tables_bursty.cc` | 突发丢包下的掩码（按 burst 长度选表） |

libwebrtc 的 `fec_private_tables_random.cc` 与 `fec_private_tables_bursty.cc` 是**查表**实现：k/m 确定后直接查预计算的 mask，避免运行期解矩阵，这与本项目「运行时构造 Cauchy 矩阵再求逆」是两条不同路线（见 §4.2）。

### 3.4 FEC 与 NACK 的互补

| 维度 | NACK（RFC 4585/4588） | FEC（RFC 5109/8627） |
|---|---|---|
| 恢复时延 | ≥ 1 RTT | ≈ 0（同组包到齐即可） |
| 带宽开销 | 只有真丢时才付出（重传包） | 恒定付出（保护率 m/(k+m)） |
| 适用场景 | 低丢包、RTT 小、突发可等 | 高丢包、RTT 大、实时性硬 |
| 实现位置 | `nack_module.cc` + `rtp_sender.cc` | `ulpfec_generator/receiver`、`flexfec_sender/receiver` |
| 互相干扰 | FEC 已恢复的包被 NackModule 跳过（`recovered_list_`，`nack_module.cc:284-285`） | FEC 恢复后交付，减少 NACK 触发 |

libwebrtc 用 `FecController` 动态决定保护率（本轮未拉取 `media/engine/fec_controller*`，标注：**未获取，依据 `ulpfec_generator.cc` 的 `params_` 接口与 SDP 协商**）。可确认的是：**FEC 的使能是每条视频流独立的**，NACK 与 FEC 同时开启时由接收侧 `recovered_list_` 去重。

---

## 4. 本项目对照（真树行号基线 `d3631b9`）

### 4.1 已有什么

**(a) 音频 RTP 头（标准 12B，无扩展；G15 后无私有分片头）**

```text
src/media/audio.cpp:1930   EncodeRtpHeader   // V=2, M, PT, seq, ts, ssrc
src/media/audio.cpp:1938   DecodeRtpHeader   // 拒绝 P/X/CC != 0（:1946-1949 注释）
src/media/audio.cpp:2015   AudioRtpPacketizer::Packetize
include/go2cpp/media/audio.hpp:421  kAudioFragmentHeaderBytes = 4（仅旧格式兼容读取）
include/go2cpp/media/audio.hpp:427  kAudioLegacyPayloadType = 111（旧格式 PT）
include/go2cpp/media/audio.hpp:431  kAudioStandardPayloadType = 96（新格式默认）
```

结论：新发送路径的负载即编码数据（PT=96、M 位标末片），旧 PT=111 的
`[u16 frag_index][u16 frag_total]` 仅用于解析历史包；解码器仍拒绝扩展——
即「标准 RTP 头 + 标准负载，但扩展与时间戳口径仍不是浏览器口径」。

**(b) 可靠通道的 SACK + 重传**

```text
include/go2cpp/bento/net/protocol.hpp:24   ACK 段 8B（ack_seq u32 + ack_bits u32，窗口 32）
include/go2cpp/bento/net/protocol.hpp:43   SACK 多块扩展（nblocks + 16×4B 块）
include/go2cpp/bento/net/protocol.hpp:65   到达时间表（seq_offset + delta_ms，供 GCC 使用）
include/go2cpp/bento/net/protocol.hpp:225  kFlagRetransmit = 0x04（注释写明「仅用于观测」）
src/bento/net/channel.cpp:823              ReliableChannel::TryFastRetransmit
src/bento/net/channel.cpp:995-1014         PTO 兜底补发（kPtoRetransmitBatch）
```

结论：这是**可靠传输**语义（SACK 驱动、整帧/整消息重传），不是 RTP 的「选择性重传 + 不阻塞后续帧」。

**(c) FEC：GF(256) Cauchy-RS + XOR，已接入可靠通道**

```text
src/bento/net/fec.cpp:175   FecEncoder::FecEncoder       // k/m 形状校验（:55 ValidShape）
src/bento/net/fec.cpp:185   FecEncoder::MaxPayloadFor
src/bento/net/fec.cpp:208   FecEncoder::Encode           // Cauchy 系数（:48）+ XOR 快路径
src/bento/net/fec.cpp:259   FecDecoder::FecDecoder
src/bento/net/fec.cpp:307   FecDecoder::missing_count
src/bento/net/fec.cpp:328   FecDecoder::Reset
src/bento/net/fec.cpp:341   FecDecoder::Recover      // 解 e×e 子矩阵，失败返回 false
src/bento/net/channel.cpp:2035  FecEncoder::MaxPayloadFor(kMaxFramePayload, kFecHeaderBytes, data_shards)
src/bento/net/channel.cpp:2044  FecEncoder encoder(m_config.fec.kind, data_shards, parity_shards)
src/bento/net/channel.cpp:2101  if (!m_config.fec_adaptive || now_ms < m_fec_next_sample_ms)  // 自适应采样
src/bento/net/channel.cpp:2306  FecDecoder decoder(static_cast<FecKind>(group.kind), ...)
```

`fec_adaptive` 是真实存在的配置项（`include/go2cpp/bento/net/channel.hpp:361`），由 `channel.cpp:309-314` 从环境变量 `BENTO_ADAPTIVE_FEC` 解析、`channel.cpp:2101` 按采样周期决定是否发 FEC 组；**不是**「若存在」的猜测项。

**(d) 交付速率/丢包估计**

```text
src/bento/net/bandwidth.cpp:78   BandwidthEstimator::OnAck
src/bento/net/bandwidth.cpp:84   BandwidthEstimator::OnLoss
src/bento/net/bandwidth.cpp:91   BandwidthEstimator::delivery_rate_bps
```

这是滑动窗口 max-filter 的**交付速率**估计（Google BWE 里的 receiver-side 那一半），不是 GCC 的趋势线。

**(e) 帧级重排（G13，详见 05 §1.5）**

```text
include/go2cpp/media/jitter_buffer.hpp:488  class FrameJitterBuffer
include/go2cpp/media/jitter_buffer.hpp:502  Push（按 timestamp 归帧、marker 定帧尾）
include/go2cpp/media/jitter_buffer.hpp:509  Pop（依赖满足 + now >= render_time）
src/media/jitter_buffer.cpp:389             FrameJitterBuffer 实现段
tests/media/test_jitter_buffer.cpp:749      帧级交付/缺参考帧/超时跳帧用例
```

结论：RTP 包级（不是 8KB 块级）的帧重排已落地，含 `FrameJitterBuffer` 的参考链与
`render_time`；但 `pipeline` 的接收路径仍用包级 `JitterBuffer`，`FrameJitterBuffer`
目前只有测试接线（`tests/media/test_frame.cpp:190`、`test_jitter_buffer.cpp:760`），
这是 G13 的剩余接线项，不是算法缺失。

### 4.2 缺什么（逐项给证据）

| 缺口 | 证据 | 后果 |
|---|---|---|
| **RTCP 复合包（G7）已落地** | `245c6b5` 新增 `rtcp_packet.cpp`（598 行）与 `srtcp.cpp`（388 行）：SR/RR/SDES/BYE + NACK/PLI/FIR 分派、length %4 校验、SRTCP E-flag；本文基线 HEAD（`47b4adc`）时尚未落地 | 复合包与 SRTCP 包保护原语已可用；`transport.cpp` 仍未接线，NACK/TWCC 报文原语未接发送路径 |
| **NACK/RTX 原语已有、未接线** | `include/go2cpp/media/rtx.hpp` 的 `NackGenerator`/`RtxCache`/`MakeRtxPacket`；但 `src/` 内无发送路径调用（只有 `tests/media/test_rtx.cpp`），且无 SDP `apt=` | 丢包仍无法按 seq 请求；原语是「库 + 单测」状态 |
| **视频无 RTP** | `src/media/transport.cpp:160`（`UdpVideoSender::SendFrame`）、`:203`（`UdpVideoReceiver::Pump`）走 Bento 12B 帧头 + `frame_id` | 与浏览器/RFC 3550 不互通 |
| **FEC 不保护视频流** | FEC 只在 `ReliableChannel`（`channel.cpp:2035/2306`）；视频走 `UdpVideoSender`（`transport.cpp:160`） | 视频路径没有任何前向纠错 |
| **FEC 组跨帧、按块而非按包** | `channel.cpp:2035` 的 `kMaxFramePayload` 是帧级分片；`pipeline.cpp:8` 注释「整帧切 8KB 块 → JitterBuffer.Push」 | 无法表达 RFC 5109 的「按 RTP seq 掩码保护」语义 |
| **音频路径仍不解析扩展** | `audio.cpp:1938` 解码拒绝 X=1；`RtpPacketView`（`rtp_packet.hpp:52`）与 `twcc.hpp` 已能只读解析/读写扩展 | 扩展原语已有，媒体收发路径未接 |
| **扩展协商缺失** | `signaling.cpp:1218` 忽略 `a=extmap` | 即使加了扩展头也没有 ID 映射来源 |

> 注意区分：本项目的 `CongestionController`（`congestion.cpp:289`，含 Pacer/BBR/Reno）是**可靠通道**的拥塞控制，与视频码率的 GCC 是两套东西（见 [`05-jitter-buffer-pacer.md`](./05-jitter-buffer-pacer.md)）。

---

## 5. 本项目差距矩阵

| 机制 | libwebrtc（文件:函数:行） | 本项目（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| RTP 固定头解析 | `rtp_packet.cc::ParseBuffer`:447 | `audio.cpp:1938`（音频接收仍拒扩展）；`rtp_packet.hpp:52` 的 `RtpPacketView` 已提供只读解析（G1） | 视频 RTP 仍未接 | 用 `RtpPacketView` 接 `UdpVideoReceiver`，先用 1000 条真实 RTP 抓包验证 |
| 扩展 abs-send-time | `rtp_header_extensions.cc:46/42` | 无 | GCC 缺发送时刻来源 | 在上面的 `RtpPacket` 上加 one-byte 扩展解析（RFC 8285 §4.3），先支持 abs-send-time 一种 |
| 扩展 transport-cc | `rtp_header_extensions.cc:286` | `include/go2cpp/media/twcc.hpp` 的 `ParseTwccExtension`/`WriteTwccExtension` | 头扩展已实现，发送路径未接线 | 在 RTP 打包时写 transport-wide 序号，接收侧用 `TwccFeedbackBuilder` 生成反馈 |
| RTCP 复合包解析 | `rtcp_receiver.cc::ParseCompoundPacket`:428 | `rtcp_packet.cpp`（G7，`245c6b5`）；`transport.cpp` 未接线 | 解析器已实现，收发路径未接线 | 把 `ParseCompoundPacket` 接到 `transport.cpp` 的 PT 分流；用 RFC 5761 的示例包做单测 |
| Generic NACK 报文 | `rtcp_packet/nack.cc:54/86` | `include/go2cpp/media/rtx.hpp` 的 `EncodeNack`/`ParseNack`/`NackGenerator` | 原语已实现，未接发送路径与复合包 | 把 `NackGenerator::OnPacket` 接到接收线程，并用 `G7` 的复合包解析分派 |
| NACK 调度（RTT 驱动） | `nack_module.cc:295-335`、`kDefaultRttMs`:28 | `NackGenerator`（`rtx.hpp`）已实现 RTT 限速 + 10 次上限 | 调度原语已实现，未接发送路径 | 把 `NackGenerator::OnPacket` 接到接收线程的 pump tick，先只服务视频帧 |
| 重传历史队列 | `rtp_packet_history.cc:122/171` | `RtxCache`（`rtx.hpp`）已实现按 seq 的媒体历史 | 已有按 seq 缓存，未接发送路径 | 把 `RtxCache::OnNack` 接到发送循环 |
| RTX 封装 | `rtp_sender.cc:269`（`SetRtxStatus`） | `rtx.hpp` 的 `RtxCache`/`MakeRtxPacket`/`EncodeRtxPacket` | 已实现独立 SSRC + OSN，缺 SDP `apt=` 与发送路径接线 | 把 `RtxCache::OnNack` 接到发送循环，并在 signaling 输出 `a=rtpmap:<pt> rtx/90000` + `apt=` |
| ULPFEC 生成 | `ulpfec_generator.cc:110/200` | `fec.cpp:208`（Cauchy-RS，语义不同） | 无 RED 封装、无 FEC header | 复用 `fec.cpp` 的 GF(256) 运算，实现 RFC 5109 §4.2 的 12B FEC header |
| FlexFEC | `flexfec_sender.cc:116`、`flexfec_receiver.cc:145` | 无 | 无独立 SSRC 保护流 | 在 `fec.cpp` 外包一层 FlexFEC header（base_seq + mask），保护流用独立端口/SSRC |
| FEC 与 NACK 去重 | `nack_module.cc:284-285`（`recovered_list_`） | 无（两套机制未并存） | 同时开启会重复请求 | 在 `channel.cpp:2306` 解码成功处登记已恢复 seq，NACK 生成前查表跳过 |
| 自适应保护率 | `fec_adaptive` 在 libwebrtc 是 `FecController`（未拉取） | `channel.cpp:2101`（已有采样式自适应） | 本项目按丢包采样调比例，但对视频流未生效 | 把 `channel.cpp:2101` 的采样逻辑移到 `transport.cpp` 的视频发送路径 |

---

## 6. RFC 依据

| RFC | 章节 | 用途 | URL |
|---|---|---|---|
| RFC 3550 | §5.1、§5.3.1、§6.3.2、§6.4、§6.4.1 | RTP 固定头、扩展、RTCP 间隔、SR/RR | <https://www.rfc-editor.org/rfc/rfc3550> |
| RFC 8285 | §4.2、§4.3 | one-byte/two-byte header extension（取代 RFC 5285） | <https://www.rfc-editor.org/rfc/rfc8285> |
| RFC 4585 | §6.2.1、§6.2.2 | Generic NACK / PLI / FIR 的 FCI 格式 | <https://www.rfc-editor.org/rfc/rfc4585> |
| RFC 4588 | §3、§4 | RTX：重传流格式与 OSN | <https://www.rfc-editor.org/rfc/rfc4588> |
| RFC 5109 | §4.2、§7、§9 | ULPFEC 头、保护与恢复、RED 关系 | <https://www.rfc-editor.org/rfc/rfc5109> |
| RFC 8627 | §4、§5 | FlexFEC：独立 SSRC、base_seq + mask | <https://www.rfc-editor.org/rfc/rfc8627> |
| RFC 8888 | §3、§4 | TWCC 反馈报文格式（transport-cc 的 RTCP 侧） | <https://www.rfc-editor.org/rfc/rfc8888> |

---

## 7. 未获取 / 404 清单（本轮逐 URL 实测）

| 路径（main 分支） | HTTP | 处理 |
|---|---|---|
| `modules/rtp_rtcp/source/rtp_receiver_impl.cc` | 404（m150_release 也 404） | 该文件已不存在；接收解析改引 `video/rtp_video_stream_receiver.cc:692/503` + `rtp_packet_received.cc:38` |
| `modules/rtp_rtcp/source/rtp_receiver_video.cc` | 404 | 同上，codec depacketizer 在 `video_rtp_depacketizer_*.cc`（本轮未拉取） |
| `modules/rtp_rtcp/source/rtp_receiver.cc` | 404 | 同上 |
| `modules/video_coding/nack_module.cc` | 404 | 真实路径是 `modules/video_coding/deprecated/nack_module.cc`（352 行，200） |
| `modules/video_coding/nack_requester.cc` | 404 | 该类在本镜像不存在；NACK 调度仍由 `DEPRECATED_NackModule` 承担 |
| `modules/rtp_rtcp/source/ulpfec_receiver.cc` | 404 | 真实路径 `ulpfec_receiver_impl.cc`（220 行，200） |
| `modules/pacing/task_queue_pacer.cc` | 404 | 真实路径 `task_queue_paced_sender.cc`（见 05 章） |
| `media/engine/fec_controller*` | 未请求 | 标注为「未获取」；FEC 保护率策略依据 RFC 5109 §7 与本项目 `channel.cpp:2101` 的经验值 |

> main 分支是较旧的镜像快照（`rtp_rtcp_impl.cc` 存在、`aimd_rate_control.cc` 不存在）；`m150_release` 分支文件布局不同（`rtp_rtcp_impl.cc` 404、`rtp_rtcp_impl2.cc` 857 行）。本章统一引用 **main**，与 v1 的行号基线一致。

---

## 8. 复核记录

| 项 | 方法 | 结果 |
|---|---|---|
| libwebrtc 文件存在性 | 逐 URL `urllib` GET，记录状态码与行数 | 37 个 URL 中 28 个 200、9 个 404（见 §7） |
| libwebrtc 行号 | 下载到本地后 `grep -n` 匹配函数签名 | 所有引用行号均为本地文件真实行号 |
| 本项目行号 | `grep -n` + `sed -n` 交叉复核 | `EncodeRtpHeader`=1930、`MaxPayloadFor`=185、`kFlagRetransmit`=225 等已逐条对过 |
| `web_fetch` 可用性 | 直接调用 `web_fetch` 拉 `interval_budget.cc` | 失败（`TypeError: fetch failed`）；改用 Windows 侧 Python `urllib` 拉取，HTTP 200/404 逐条记录 |

> 说明：本轮环境 `web_fetch` 不可用（DNS/代理失败），但源码拉取改由 Windows 侧 Python 完成，**每个引用都对应一次真实 HTTP 200**；文中的 404 同样是实测结果，非猜测。


---

## 13. 第二遍复核记录（2026-11-12）

- **复核基线**：真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `85b7d73`。文件头记录的采集基线是 `d3631b9`/`47b4adc`；`git diff --stat d3631b9..85b7d73 -- src/media src/bento/net include/go2cpp/media include/go2cpp/bento/net` 只有 `src/bento/net/link.cpp`（8 行增删），本文引用的 `fec.cpp`、`channel.cpp`、`audio.cpp`、`transport.cpp`、`bandwidth.cpp` **零改动**，行号因此稳定。
- **核对 36 条**：28 条唯一 `文件:行` + 8 条同文件简写 `:NNN`，逐条 `sed -n '<行>p'` 比对（`fec.cpp` 48/55/175/185/208/259/307/328/341、`channel.cpp` 823/995/2035/2044/2101/2306、`audio.cpp` 1930/1938/1946-1949/1965、`transport.cpp` 160/203、`bandwidth.cpp` 78/84/91、`protocol.hpp` 24/43/65/225、`channel.hpp` 361、`audio.hpp` 404/424、`congestion.cpp` 289、`pipeline.cpp` 8）。
- **修正 3 条**：
  1. §4 标题把「行号基线 `d3631b9`」写成「真树 HEAD `d3631b9`」，与文件头「HEAD `47b4adc`」自相矛盾 → 改为「行号基线」。
  2. §4.1(c) 的 `fec_adaptive`「由 `channel.cpp:313` 从文本解析」不准确 → 实为环境变量 `BENTO_ADAPTIVE_FEC`，`getenv` 在 `channel.cpp:311`，赋值在 `:313`（整段 `:309-314`）。
  3. §4.2「无 RTCP」的证据「`grep -rni rtcp` 仅命中 `signaling.cpp:1218`」不成立 → 实测 2 处注释命中：`src/media/signaling.cpp:8`（文件头说明忽略 `a=rtcp-mux`）与 `:1218`；「无 RTCP 报文」的结论不变。
- **结论不变**：§0/§4.2 的「无 RTCP、无 NACK/RTX、视频无 RTP、FEC 不保护视频」在 `85b7d73` 上仍成立——`grep -rni rtcp` 只命中注释、`grep -rni nack` 无 NACK 报文（只有 mqtt `CONNACK` 与 `OnAck`）、`src/media/transport.cpp:160` 仍是 12B 帧头 + `frame_id` 路径、`FecEncoder`/`FecDecoder` 仍只出现在 `src/bento/net/channel.cpp`（:2035/:2044/:2306）。
- **未修正 / 未核实**：§1–§3、§5、§7 的 libwebrtc 引用（`rtp_packet.cc:447`、`rtp_header_extensions.cc:46/260/286`、`nack_module.cc:28/29/295-335`、`forward_error_correction.cc:109/644/759`、37 个 URL 的 200/404 清单）本轮未重拉外部仓库，按「未核实」保留；这些是外部镜像行号，不影响本项目结论。
- **证据**：`grep -rni rtcp src/ include/`（2 行，均在 `signaling.cpp`）、`grep -n 'BENTO_ADAPTIVE_FEC' src/bento/net/channel.cpp`（:309/:311/:313）、`sed -n '2035p;2044p;2101p;2306p' src/bento/net/channel.cpp`（FEC 四处调用逐行命中）。
