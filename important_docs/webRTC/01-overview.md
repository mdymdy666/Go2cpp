# 01 · WebRTC 端到端数据流与本项目分层对比

> 基线：libwebrtc `webrtc-sdk/webrtc@main`（2026-11-12 逐文件拉取，HTTP 200）
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `fa6d826`
> 引用约定见 [`README.md`](./README.md) §4：每条机制给「文件:函数:行 + URL」或 RFC 章节；本项目给 `文件:行`。

---

## 1. 一张图：一帧画面从采集到渲染

```text
[发送端]
  VideoSource（相机/桌面）
        │  I420 / BGRA
        ▼
  VideoStreamEncoder ──► VideoEncoder（VP8/VP9/H264/AV1）
        │  EncodedImage（带 RTP timestamp、帧类型）
        ▼
  RTPSender ──► RtpPacketToSend（12B RTP 头 + 扩展 + payload）
        │  按 MTU 分片（H.264 FU-A / VP8 partition）
        ▼
  SrtpTransport ──► SrtpSession（AES-CM/AES-GCM，加密+认证）
        │
        ▼
  P2PTransportChannel ──► ICE 选定候选对（host/srflx/relay）
        │
        ▼
  网络（UDP / TURN 中继）

[接收端]
  网络 ──► P2PTransportChannel（连通性检查 + 候选对切换）
        │
        ▼
  SrtpTransport（解密 + 重放窗口）
        │
        ▼
  RtpVideoStreamReceiver ──► 按 SSRC/seq 组帧
        │
        ▼
  FrameBuffer（帧级 jitter buffer：参考帧完整性 + 解码顺序）
        │
        ├──► NACK/FEC 请求（RTCP NACK / FlexFEC）
        ▼
  VideoDecoder（解码）
        │
        ▼
  VideoSink（渲染 / 编码后回调）
```

本项目的对应链路（同一张图的「我们的版本」）：

```text
[X11/合成采集] src/media/capture_x11.cpp / capture_synthetic.cpp
        │ BGRA
        ▼
[delta-i420 无损差分] src/media/codec.cpp:455（H.264 后端未启用，ffmpeg_codec.cpp:35 返回 nullptr）
        │ MediaHeader + payload
        ▼
[Bento VideoChannel 1200B 分片] src/media/transport.cpp（UdpVideoSender）
        │ 16B 帧头（含 4B conn_id）+ flags + SACK/ACK
        ▼
[明文 UDP] （无 SRTP）
        │
        ▼
[p2p 打洞/中继] src/p2p/p2p_channel.cpp:1625 / :1770
        │
        ▼
[Bento 重组] src/media/transport.cpp:203（UdpVideoReceiver::Pump）
        │
        ▼
[JitterBuffer 包级重排] src/media/jitter_buffer.cpp:88 / :175
        │
        ▼
[delta-i420 解码] src/media/codec.cpp:277
        │
        ▼
[SDL/无头渲染] src/media/render.cpp:278 / :302
```

---

## 2. 九段逐段拆解

### 2.1 采集（Capture）

**libwebrtc 入口**
`media/engine/webrtc_video_engine.cc::WebRtcVideoChannel::SetVideoSend`（:1287）把 `VideoSource` 挂到发送流；
采集实现位于 `video/capture/` 与 `modules/video_capture/`（本轮未拉取，标注：**未获取到源码，依据 engine 挂载点与 API 声明**）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/media/engine/webrtc_video_engine.cc`
**标准**：采集本身无 RFC；色彩空间用 I420（YCbCr 4:2:0），RTP 侧的时钟由 `VideoStreamEncoder` 打 90 kHz 时间戳。

**本项目现状**
- X11 抓屏：`src/media/capture_x11.cpp`（415 行，XShm 整屏 + 区域）。
- 合成源：`src/media/capture_synthetic.cpp:1`（149 行，测试用）。
- 无摄像头路径（WSL2 无 `/dev/video*`），无 DRM/DMABUF。

**差距**：无设备枚举/热插拔；无「采集参数变更 → 编码器重建」的解耦；分辨率上限受 WSL2 `rmem_max` 约束（`pipeline.hpp:59` 注释写明 512×384 关键帧会超预算）。

---

### 2.2 编码（Encode）

**libwebrtc 入口**
`video/video_stream_encoder.cc::VideoStreamEncoder::OnFrame`（:1234）→ `MaybeEncodeVideoFrame`（:1484）→ `EncodeVideoFrame`（:1609）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_stream_encoder.cc`
**标准**：VP8 = RFC 6386；H.264 负载格式 = RFC 6184；VP9 = RFC 9628（旧草案为 VP9 payload spec）。本轮只核对了 H.264/VP8 的 RTP 打包点，未拉取编码器实现。

**本项目现状**
- `src/media/codec.cpp:132`（`RawI420Encoder::Encode`）、`:188`（`RawBgraEncoder::Encode`）、`src/media/codec_delta.cpp:491`（`CreateDeltaEncoder`，工厂入口 `codec.cpp:455`）：全部是**无损/差分**编码，不是变换编码。
- H.264：`src/media/ffmpeg_codec.cpp:35` 的 `CreateH264Encoder` 直接 `return nullptr`，即 **H.264 后端存在但禁用**；上层 `codec.cpp:448` 的工厂按 `CodecKind` 回退到 `kDeltaI420`。
- 无码率控制、无关键帧请求（PLI/FIR）接口、无 simd 编码器。

**差距**：编码器不是 WebRTC 可互操作码流；`EncodedImage` 级别的帧信息（帧类型、时间戳、qp）没有抽象。

---

### 2.3 RTP 打包（Packetization）

**libwebrtc 入口**
`modules/rtp_rtcp/source/rtp_sender.cc::RTPSender::SendToNetwork`（:490）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtp_sender.cc`
**标准**：RFC 3550（RTP 头：V/P/X/CC、M、PT、sequence、timestamp、SSRC）；分片规则在 codec-specific 的 packetizer 中（H.264 = RFC 6184 §5.8 FU-A）。

**本项目现状**
- 音频：`src/media/audio.cpp:1930`（`EncodeRtpHeader`，标准 12B 头）、`:1958`（`AudioRtpPacketizer`）。**但**每个 RTP 负载前有 4B 自定义分片头 `[u16 frag_index][u16 frag_total]`（`audio.hpp:424` 注释），不是 Opus/RTP 标准打包。
- 视频：无 RTP。视频走 Bento `VideoChannel` 分片（`src/media/transport.cpp` 的 `UdpVideoSender`），线上格式是 16B 帧头（ver/type/chan/flags/conn_id/seq/dep_seq，`kFrameHeaderBytes = 16`，见 `include/go2cpp/bento/net/protocol.hpp:6`/`:107`）。
- 无 RTP 扩展（abs-send-time / transport-cc / MID/RID），无 CSRC/CC 处理（`audio.cpp` 的解码只接受 `P=X=CC=0`）。

**差距**：视频要接 WebRTC 必须新增 RFC 3550 打包 + RFC 6184/VP8 分片；音频的 4B 私有分片头要去掉。

---

### 2.4 SRTP（媒体加密）

**libwebrtc 入口**
`pc/srtp_transport.cc::SrtpTransport::ProtectRtp`（:376）→ `pc/srtp_session.cc::SrtpSession::ProtectRtp`（:76）→ `DoSetKey`（:263）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/srtp_transport.cc`
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/srtp_session.cc`
**标准**：RFC 3711（SRTP/SRTCP）、RFC 7714（AES-GCM）、RFC 5764（DTLS-SRTP 密钥导出）。详见 [`03-dtls-srtp.md`](./03-dtls-srtp.md)。

**本项目现状**
- SRTP/SRTCP 包保护已实现（G8/G9：`src/media/srtp.cpp` 729 行、`src/media/srtcp.cpp` 388 行），`grep -rni 'srtp' src/media/*.cpp` 现为 19 命中；SDP 里的 `a=fingerprint` 仍是占位字段，DTLS 握手未实现。
- 媒体面长期明文：`src/media/transport.cpp` 直接 `sendto`。
- Bento 的 Link/PeerHub 有 ChaCha20-Poly1305（`src/bento/net/crypto.cpp:2292`），但那是**帧级 AEAD**，不保护 RTP 头/序号，也不兼容 SRTP。

**差距**：SRTP 的「包索引/ROC/重放窗口/SRTCP E-flag」已由 G8/G9 实现（`srtp.cpp`/`srtcp.cpp`）；剩余差距是 DTLS 密钥导出与 `transport.cpp` 接线（见 03）。

---

### 2.5 ICE 选路（Transport）

**libwebrtc 入口**
`p2p/base/p2p_transport_channel.cc::P2PTransportChannel::MaybeStartGathering`（:867）→ `OnPortReady`（:935）→ `OnCandidatesReady`（:980）→ `PingConnection`（:2046）→ `OnReadPacket`（:2201）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc`
**标准**：RFC 8445（ICE）、RFC 8489（STUN）、RFC 8656（TURN）。详见 [`02-ice-stun-turn.md`](./02-ice-stun-turn.md)。

**本项目现状**
- `src/p2p/p2p_channel.cpp:341`（`CollectLocalCandidatesLocked`）：host/srflx/relay 三类。
- `:1625`（`TryDirect`）：轮转发 STUN Binding，收到 Success 或 Request 即 `Establish`。
- `:1524`（`HandleStun`）：连接后回应检查、更新候选对可写状态。
- `:1215`（`EvaluateSwitchover`）：候选对热切换（`src/p2p/ice_pair.cpp:341`）。

**差距**：无角色/提名/MESSAGE-INTEGRITY/peer-reflexive 发现；TURN 是自定义协议（`src/p2p/relay_protocol.hpp:6` 自述「不是 RFC 5766 TURN」）。

---

### 2.6 接收（Receive path）

**libwebrtc 入口**
`media/engine/webrtc_video_engine.cc::WebRtcVideoChannel::OnPacketReceived`（:1707）→ `video/video_receive_stream2.cc::OnCompleteFrame`（:630）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/media/engine/webrtc_video_engine.cc`
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_receive_stream2.cc`

**本项目现状**
- 收包：`src/media/transport.cpp:203`（`UdpVideoReceiver::Pump`，解析 Bento 帧、按 `frame_id` 重组）。
- 上层泵：`src/media/pipeline.cpp:316`（`MediaReceiver::Pump`）。
- 没有 SSRC/PT 分发，因为线上没有 RTP；`frame_id` 就是自研帧序号。

**差距**：要接 WebRTC 必须有 RTP 解包（SSRC/seq/timestamp/PT）与 RTCP 复合包解析。

---

### 2.7 jitter buffer

**libwebrtc 入口**
`modules/video_coding/frame_buffer2.cc::FrameBuffer::InsertFrame`（:403）、`NextFrame`（:78）、`FindNextFrame`（:136）、`UpdateJitterDelay`（:613）；
调度在 `video/video_receive_stream2.cc:713`（`frame_buffer_->NextFrame`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/video_coding/frame_buffer2.cc`
**标准**：RFC 3550 §6.4.1 的 interarrival jitter 估计是抖动度量的基础；帧级重排是 libwebrtc 自有算法（参考帧依赖，无 RFC）。

**本项目现状**
- `src/media/jitter_buffer.cpp:88`（`Push`）、`:175`（`Pop`）、`:302`（`UpdateJitter`，按 RFC 3550 的到达间隔抖动）、`:335`（`UpdateDepth`，按抖动自适应深度）。
- 语义是**包级重排**（按 seq 环形数组），不是帧级参考帧重排；关键帧 115KB 时上层先切块（`pipeline.hpp:29` 注释）。

**差距**：没有「帧完整性/参考链」概念；没有解码顺序（DTS）与渲染时间（RTP timestamp → 播放时钟）的分离。

---

### 2.8 NACK / FEC（丢包恢复）

**libwebrtc 入口**
接收侧 NACK 解析：`modules/rtp_rtcp/source/rtcp_receiver.cc::RTCPReceiver::HandleNack`（:762），随后 `TriggerCallbacksFromRtcpPacket`（:1086）里调 `OnReceivedNack`（:1102）；
发送侧 FEC：`modules/rtp_rtcp/source/flexfec_sender.cc::FlexfecSender::AddPacketAndGenerateFec`（:116）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/rtcp_receiver.cc`
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/rtp_rtcp/source/flexfec_sender.cc`
**标准**：RFC 4585（RTCP 反馈/NACK）、RFC 8627（FlexFEC）、RFC 5109（ULPFEC）。

**本项目现状**
- Bento 的 SACK：`include/go2cpp/bento/net/protocol.hpp:23`（`ack_seq` + `ack_bits`，窗口 32；多块 SACK 扩展见 :41–46）。
- p2p 层回 ACK：`src/p2p/p2p_channel.cpp:671`（`BuildFrameInto` 生成 ACK 帧）。
- FEC：`src/bento/net/fec.cpp`（GF(256) Reed-Solomon + XOR，`FecKind::kReedSolomon` 见 :165）。
- NACK/RTX 媒体面原语已实现（G5，`8858f76`）：`include/go2cpp/media/rtx.hpp`（459 行）的 `NackGenerator`/`RtxCache`/`MakeRtxPacket`，但未接发送路径。

**差距**：SACK 是「可靠传输」语义，WebRTC 要的是「选择性重传 + 不阻塞后续帧」；重传包要带原 seq 并用 RTX SSRC。

---

### 2.9 解码与渲染（Decode / Render）

**libwebrtc 入口**
`video/video_receive_stream2.cc::DecodeAndMaybeDispatchEncodedFrame`（:806）→ `OnFrame`（:559）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_receive_stream2.cc`

**本项目现状**
- `src/media/codec.cpp:277`（`RawI420Decoder::Decode`）、`:316`（`RawBgraDecoder::Decode`）。
- 渲染：`src/media/render.cpp:278`（`CreateSdlRenderer`）、`:302`（`CreateHeadlessRenderer`）；无 GPU 纹理上传，SDL 纹理路径见 `:239`（`SDL_CreateTexture`）。

**差距**：无「解码后回调/编码后回调」双出口（libwebrtc 的 `VideoSinkInterface` 与 encoded-frame callback）；渲染是 CPU 拷贝。

---

## 3. 端到端时序（单帧，文本）

```text
发送端                                     接收端
  │ capture(frame)                            │
  │ encode() ──► EncodedImage                 │
  │ packetize() ──► RTP packets               │
  │ protect() ──► SRTP packets                │
  │ ICE pair 已选定，sendto() ───────────────►│ recvfrom()
  │                                           │ unprotect()（重放窗口/ROC）
  │                                           │ rtp 重组（seq/SSRC）
  │                                           │ frame_buffer.InsertFrame()
  │                                           │   ├─ 缺包 ──► RTCP NACK ──┐
  │                                           │   └─ FEC 可恢复 ──► 直接恢复 │
  │◄──────────────────────────────────────────┼── NACK ───────────────────┘
  │ 重传（RTX）──────────────────────────────►│
  │                                           │ frame_buffer.NextFrame()
  │                                           │ decode() ──► VideoFrame
  │                                           │ render()
```

本项目的实际时序差异：第 3 步之后没有 `protect()`；第 5 步之后没有 RTP 重组，改为 Bento 帧重组；缺包恢复走 SACK/ACK（`p2p_channel.cpp:671`）而不是 RTCP NACK。

---

## 4. 本项目分层 vs libwebrtc 分层

| 层 | libwebrtc 模块 | 本项目模块（真树） | 对齐度 | 关键差异 |
|---|---|---|---|---|
| 采集 | `video/capture/`、`modules/video_capture/` | `src/media/capture_x11.cpp`、`capture_synthetic.cpp` | 部分 | 无设备抽象/热插拔 |
| 编码 | `video/video_stream_encoder.cc`、`api/video_codecs/` | `src/media/codec.cpp`、`ffmpeg_codec.cpp`（禁用） | 低 | 无损差分 vs 有损变换 |
| RTP 打包 | `modules/rtp_rtcp/source/rtp_sender.cc` | `src/media/audio.cpp:1930`（仅音频）；视频无 | 低 | 视频无 RTP |
| 加密 | `pc/srtp_transport.cc`、`pc/dtls_srtp_transport.cc` | SRTP/SRTCP 包保护已实现（G8/G9，`srtp.cpp`/`srtcp.cpp`），媒体路径未接线；Bento 有帧级 AEAD（`crypto.cpp:2292`） | 低 | RTP 头/序号仍未受保护 |
| 选路 | `p2p/base/p2p_transport_channel.cc` | `src/p2p/p2p_channel.cpp` | 中 | 简化 ICE，无角色/提名 |
| 中继 | `p2p/base/turn_port.cc`、`pc/` | `src/p2p/turn_client.cpp` + 自研 G2TR | 低 | 无鉴权/权限/ChannelData |
| 接收 | `media/engine/webrtc_video_engine.cc`、`video_receive_stream2.cc` | `src/media/transport.cpp:203`、`pipeline.cpp:316` | 低 | 无 RTP/RTCP |
| jitter buffer | `modules/video_coding/frame_buffer2.cc` | `src/media/jitter_buffer.cpp` | 中 | 包级 vs 帧级 |
| 丢包恢复 | `rtcp_receiver.cc`、`flexfec_sender.cc` | `bento/net/fec.cpp` + SACK；NACK/RTX 原语见 `media/rtx.hpp`（G5） | 中 | NACK/RTX 已实现、发送路径未接线 |
| 解码/渲染 | `video_receive_stream2.cc`、`VideoSinkInterface` | `codec.cpp:277`、`render.cpp:278` | 低 | 无解码后回调抽象 |
| 信令 | `pc/sdp_offer_answer.cc` | `src/media/signaling.cpp`（SDP 子集） | 中 | 指纹是占位值 |
| 隧道 | 无对应（WebRTC 用 ICE/TURN） | `src/tunnel/`（`MuxSession`/`MuxStream`，TCP 控制连接多路复用） | 独立方案 | 与 ICE 并行存在的第三条路：TCP 隧道用于 UDP 被封场景 |

> `src/tunnel/` 的定位：公网 VPS 上的 `TunnelServer` + NAT 后的 `TunnelClient`，一条 TCP 控制连接上多路复用 `stream_id`（`include/go2cpp/tunnel/protocol.hpp:6`）。它解决「UDP 完全被封」的问题，与 ICE/TURN 不冲突，但**不提供** WebRTC 的候选协商语义。

---

## 5. 本项目差距矩阵

| 机制 | libwebrtc 做法（文件:函数:行） | 本项目现状（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| 采集抽象 | `webrtc_video_engine.cc::SetVideoSend`:1287 | `capture_x11.cpp`（无 `VideoSource` 抽象） | 无设备生命周期/参数协商 | 加 `VideoSource` 接口 + 一个 X11 实现即可复用现有抓屏 |
| 视频 RTP 打包 | `rtp_sender.cc::SendToNetwork`:490 | 无（`transport.cpp` 的 Bento 帧） | 不能与浏览器互通 | 先实现 RFC 3550 固定头 + H.264 FU-A（RFC 6184 §5.8），用 `tests/media` 的抓包对比 |
| SRTP | `srtp_session.cc::ProtectRtp`:76 | `srtp.cpp`（729 行，AES-CM + HMAC-SHA1，G8）；`transport.cpp` 未接线（仍明文） | 媒体可被窃听/篡改 | 接 `transport.cpp` 的 RTP 收发保护点；密钥导出见 03 |
| ICE 角色/提名 | `basic_ice_controller.cc::GetUseCandidateAttr`:791 | 无（`p2p_channel.cpp:1625` 收到即采用） | 双方同时发检查时存在选错对的情形 | 加 ICE-CONTROLLED/CONTROLLING 属性 + tie-breaker（RFC 8445 §7.1.3） |
| TURN 标准 | `turn_port.cc::OnAllocateSuccess`:863 | `relay_protocol.hpp:6` 自定义 G2TR | 不能接 coturn | 按 RFC 8656 §6/§9/§12 实现 Allocate/CreatePermission/ChannelBind |
| jitter buffer 帧级 | `frame_buffer2.cc::InsertFrame`:403 | `jitter_buffer.cpp:88` 包级 | 参考帧缺失时无法跳帧解码 | 在 `jitter_buffer` 上加「帧边界 + 参考链」元数据 |
| NACK/RTX | `rtcp_receiver.cc::HandleNack`:762 | `rtx.hpp` 的 `NackGenerator`/`RtxCache`（G5，`8858f76`），未接发送路径；SACK 在 `protocol.hpp:23` | 丢包仍只能靠 FEC 或整帧重传 | 把 `NackGenerator::OnPacket` 接到 pump tick，再接发送侧重传 |
| 解码后回调 | `video_receive_stream2.cc::OnFrame`:559 | `render.cpp:278` 直接渲染 | 无法做「先解码后分发」的多 sink | 在 `pipeline.cpp` 抽 `FrameSink` 接口 |

---

## 6. 旧报告过时结论（本文件复核）

| 旧说法 | 复核结果 | 证据 |
|---|---|---|
| 「无 jitter buffer」（`docs/modules/webrtc-media.md:224`） | 已过时 | `src/media/jitter_buffer.cpp:88/:175/:302` |
| 「无 ICE/STUN/TURN」（`docs/reports/2026-11-01-webrtc-survey.md:65-66`） | 已过时 | `src/p2p/` 15 个文件；`p2p_channel.cpp:1625`、`turn_client.cpp:203` |
| 「RTP/RTCP ❌」（`docs/reports/vs-webrtc.md:113`） | 部分过时 | 音频有标准 RTP 头（`audio.cpp:1930`）；视频仍无 |
| 「加密 ❌」（`vs-webrtc.md:124`） | 部分过时 | Bento 帧级 AEAD 已有（`crypto.cpp:2292`）；SRTP/SRTCP 包保护亦已实现（`srtp.cpp`/`srtcp.cpp`），媒体路径未接线 |

---

## 7. 下一步

- 协议细节见 [`02-ice-stun-turn.md`](./02-ice-stun-turn.md) 与 [`03-dtls-srtp.md`](./03-dtls-srtp.md)。
- v2 将补 `04-rtp-rtcp.md`（RTP 头/扩展/RTCP 反馈）与 `05-jitter-nack-fec.md`（帧级重排与 NACK 取舍），计划见 [`README.md`](./README.md) §3.2。

## 12. 第二遍复核记录（2026-11-12）

> 复核基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `fa6d826`（v1 写作时为 `699e96a`；`8245b8d..fa6d826` 间 `src/p2p`、`src/media`、`src/bento/net/crypto.cpp`、`keystore.cpp` 均无 diff，行号差异来自首轮取行误差而非代码改动）。方式：逐条 `sed -n` 抽样 + `grep` 复跑。
> 统计口径：文档内带文件名的 `file:line` 引用（27 条）与裸行号 `:NNN` 引用（19 条）分开计数；02/03 的条数同此口径，数字均为复核起点（修改前）的统计。

- **核对条数**：46 条引用（27 条带文件名 + 19 条裸 `:NNN`）。本项目引用全部实际比对；libwebrtc 侧行号沿用首轮抓取结果，本轮未重拉源码。
- **修正条数**：6 条事实（6 处文字）。
- **回滚 2 处误判**：`audio.hpp:424`、`pipeline.hpp:29` 首轮判为错行，复核后原文正确（424 是 `@details 分片头 [u16 frag_index][u16 frag_total]`；29 是「关键帧可达 115KB」），已恢复原文。

| # | 位置 | 原文 | 修正后 | 证据 |
|---|---|---|---|---|
| 1 | 头部基线 | HEAD `699e96a` | HEAD `fa6d826` | `git log --oneline -1` |
| 2 | `:60`、`:126` | 12B 帧头（magic/version/type/flags/length…） | 16B 帧头（ver/type/chan/flags/conn_id/seq/dep_seq） | `protocol.hpp:107` `kFrameHeaderBytes = 16`；`conn_id` 为 P2 新增 4B 字段 |
| 3 | `:126` | 帧头引用 `protocol.hpp:13` | `protocol.hpp:6`/`:107` | `:13` 是 flags 字段说明行，不是帧头定义 |
| 4 | `:142` | 「`grep -rni 'srtp'` 命中全部在 signaling.cpp」 | 「0 命中」 | `grep -rni srtp src/ include/` 计数 0 |
| 5 | `:226` | SDL 纹理路径 `:123` | `:239`（`SDL_CreateTexture`） | `render.cpp:123` 是 `SDL_CreateRenderer` |
| 6 | `:298` | `src/p2p/` 16 个文件 | 15 个 | `ls src/p2p` 计数 15 |

- **第二遍复核结果（保留与推翻分列）**：
  - §2.9、§5「无解码后回调/编码后回调双出口」保留：`MediaReceiver::OnEncodedFrame`（`pipeline.cpp:355`）是私有成员，`sfu.hpp:105` 的 `SfuFragmentSink` 是分片级转发回调，二者都不等于 libwebrtc `VideoSinkInterface` 那样的公开解码后分发接口。
  - 「视频无 RTP」仍成立；「无 SRTP」「无 RTCP NACK」已被 G5/G7/G8/G9 推翻：`src/media/srtp.cpp`（729 行）、`srtcp.cpp`（388 行）、`rtcp_packet.cpp`（598 行）、`rtx.cpp` 均有实现，只是 `transport.cpp` 未接线，运行时媒体仍走明文/Bento 帧。
  - 采集「无设备枚举/热插拔」「无摄像头路径」未变（`src/media` 仍只有 `capture_x11`/`capture_synthetic`）。
