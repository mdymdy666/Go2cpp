# 07 · 媒体流水线：采集/编码/渲染抽象与视频时序

> 基线：libwebrtc `webrtc-sdk/webrtc@main`；本章新拉取 6 个源文件（`video_source_interface.h`、`video_encoder.h`、
> `video_decoder.h`、`video_sink_interface.h`、`webrtc_video_engine.cc/.h`、`video_stream_encoder.cc`、`video_receive_stream2.cc`），
> 2026-11-12 现场 `urllib` 拉取，状态见 §6。
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `e61272e`；行号用 `grep -n`/`sed -n` 现场核对。
> 引用约定见 [`README.md`](./README.md) §4。协议打包（RTP/RTCP）与加密（SRTP）分别在 04/03 章，本章只讲**帧怎么流动**。

---

## 1. 三层抽象：Source / Sink / Encoder-Decoder

libwebrtc 的视频链路是**三个接口 + 一个数据结构**拼起来的：

| 抽象 | 头文件 | 关键方法（行号） | 语义 |
|---|---|---|---|
| `rtc::VideoSourceInterface<VideoFrame>` | `api/video/video_source_interface.h:91` | `AddOrUpdateSink(sink, wants)`(:95)、`RemoveSink(sink)`(:99) | 采集源只负责「把帧推给 sink」；`wants` 是下游对分辨率/帧率的请求 |
| `rtc::VideoSinkInterface<VideoFrame>` | `api/video/video_sink_interface.h:19` | `OnFrame(frame)`(:23) | 任何能收帧的组件（编码器、渲染器、转发器） |
| `VideoEncoder` | `api/video_codecs/video_encoder.h:82` | `RegisterEncodeCompleteCallback`(:380)、`Encode`(:399)、`SetRates`(:405)、`SetFecControllerOverride`(:345) | 编码器把 `VideoFrame` 变成 `EncodedImage`，通过**回调**交回 |
| `EncodedImageCallback` | 同文件 :40 | `OnEncodedImage(image, codec_specific_info)`(:75) | 编码完成出口，带 `frame_id`(:59) 与 `drop_next_frame`(:62) |
| `VideoDecoder` | `api/video_codecs/video_decoder.h` | `InitDecode`(:59)、`Decode(input, missing_frames, render_time_ms)`(:62)、`RegisterDecodeCompleteCallback` | 解码器输入 `EncodedImage`，输出 `VideoFrame` |

`VideoSinkWants`（`api/video/video_source_interface.h:25`）是整套自适应的契约，字段直接决定采集源的行为：

| 字段 | 行号 | 含义 |
|---|---|---|
| `rotation_applied` | :40 | 源是否已经应用旋转（否则 sink 自己转） |
| `black_frames` | :43 | 只要黑帧（暂停/隐私） |
| `max_pixel_count` | :46 | 最大像素数（硬上限） |
| `target_pixel_count` | :52 | 期望像素数（软目标，恢复时用） |
| `max_framerate_fps` | :54 | 最大帧率 |
| `resolution_alignment` | :61 | 宽高对齐（I420 需偶数） |
| `resolutions` | :82 | sink 实际消费的分辨率集合（simulcast/SVC 用） |

**关键设计**：`Source` 不知道编码器存在，只看到「sink + wants」；`VideoStreamEncoder` 既是
`VideoSinkInterface`（收源帧），又通过自己的 `SetSink`（`video/video_stream_encoder.cc:790`）把编码后的
`EncodedImage` 交给下游（`EncodedImageCallback`）。这样采集/编码/打包可以各自换实现。

本项目对应物（`include/go2cpp/media/`）：

| libwebrtc 抽象 | 本项目对应 | 行号 | 差异 |
|---|---|---|---|
| `VideoSourceInterface` | `go2cpp::media::VideoSource` | `capture.hpp:40` | 只有 `Capture(VideoFrame*)`(:51)、`width/height/name/available`；**没有 sink 注册、没有 `VideoSinkWants`** |
| `VideoSinkInterface` | 无 | — | 没有「收帧者」抽象；渲染器只有 `Present(frame)`（`render.hpp:44`） |
| `VideoEncoder` | `go2cpp::media::VideoEncoder` | `codec.hpp:99` | `Encode(frame, vector<uint8_t>*)`(:111) 返回 bool，输出「32B MediaHeader + 负载」；无帧类型参数、无 `SetRates`、无编码完成回调 |
| `VideoDecoder` | `go2cpp::media::VideoDecoder` | `codec.hpp:136` | `Decode(data, bytes, VideoFrame*)`(:148)；输入是整帧字节而非 `EncodedImage` |
| `VideoFrame` | `go2cpp::media::VideoFrame` | `frame.hpp`（`struct VideoFrame`） | 有 `frame_id`/`capture_ns`/`borrowed`（零拷贝）；**没有 RTP timestamp / ntp_time_ms / rotation / update_rect** |

---

## 2. 发送流水线：capture → adapt → encode → packetize → send

### 2.1 libwebrtc 时序（真实行号）

```text
[应用] 把 VideoSource 挂到 send stream
WebRtcVideoChannel::SetVideoSend                 media/engine/webrtc_video_engine.cc:1287
  └─ WebRtcVideoSendStream::SetVideoSend         :2144
       ├─ 屏幕共享/选项变化 → ReconfigureEncoder :2165
       ├─ 旧 source 解绑：stream_->SetSource(nullptr, DISABLED)  :2169-2171
       └─ 新 source 绑定：stream_->SetSource(source_, GetDegradationPreference())  :2174-2176

[采集源] 每帧调用 sink->OnFrame(frame)            api/video/video_source_interface.h:95-99
  │  （sink 注册时带 VideoSinkWants：max_pixel_count/max_framerate_fps…）
  ▼
VideoStreamEncoder::OnFrame                      video/video_stream_encoder.cc:1234
  ├─ 时间戳规整：ntp_time_ms → RTP timestamp（90kHz）  :1259-1262
  ├─ 同一/更旧时间戳丢帧                              :1264-1276
  └─ 投递 encoder_queue_（跨线程）                    :1289-1334
       └─ 若队列里已有更新的帧 → 丢弃本帧（encoder blocked） :1302-1320
  ▼
VideoStreamEncoder::MaybeEncodeVideoFrame        :1484
  ├─ 分辨率变化 → pending_encoder_reconfiguration_  :1489-1502
  ├─ 周期性 SetRates（每 kParameterUpdateIntervalMs） :1521-1535
  ├─ DropDueToSize（帧太大，目标码率装不下）          :1546-1561
  ├─ EncoderPaused（网络断/码率 0）                   :1564-1580
  └─ FrameDropper 按帧率丢帧                          :1584-1591
  ▼
VideoStreamEncoder::EncodeVideoFrame             :1609
  ├─ 裁剪/缩放（crop_width_/crop_height_）            :1659-1706
  └─ encoder_->Encode(out_frame, &next_frame_types_)  :1737
  ▼
VideoEncoder::Encode（具体编码器实现，VP8/VP9/H264/AV1）
  └─ 编码完成 → EncodedImageCallback::OnEncodedImage  api/video_codecs/video_encoder.h:75
  ▼
VideoStreamEncoder::OnEncodedImage               video/video_stream_encoder.cc:1828
  ├─ 填 timing/QP/内容类型                            :1836-1867
  └─ sink_->OnEncodedImage(...)                       :1915
  ▼
下游 RTP 打包（见 04 章：rtp_sender.cc::SendToNetwork:490）
```

URL：

```text
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video/video_source_interface.h
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video_codecs/video_encoder.h
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_stream_encoder.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/media/engine/webrtc_video_engine.cc
```

三个容易忽略的细节：

1. **采集端不直接适配**。`SetSource` 传的是 `DegradationPreference`（`webrtc_video_engine.cc:2175`），
   真正把「降分辨率/降帧率」翻译成 `VideoSinkWants` 的是 source 与 sink 之间的适配层
   （`video/adaptation/`，本轮未拉取，标注：**未获取到源码**）。编码器只负责把自己的 wants 告诉 source。
2. **丢帧发生在三处**：`OnFrame` 的「同时间戳」（`:1264`）、`encoder_queue_` 的「有更新帧」（`:1302`）、
   `MaybeEncodeVideoFrame` 的 `DropDueToSize`/`FrameDropper`（`:1546`/`:1591`）。丢帧计数分别记
   `OnFrameDropped(DropReason::kEncoderQueue)`（`:1316`）与 `kCongestionWindow`（`:1310`）。
3. **强制关键帧**走 `SendKeyFrame`（`:1774`）：把 `next_frame_types_` 全部置 `kVideoFrameKey`（`:1787-1788`），
   下一次 `Encode` 就产出关键帧；对应接收侧 PLI/FIR（04 章）。

### 2.2 本项目时序（真实行号）

```text
MediaSender::SendNext                            src/media/pipeline.cpp:145
  ├─ m_source->Capture(m_capture.get())          :149（X11/Synthetic 采集）
  ├─ frame_id = ++m_frame_id；capture_ns = NowNs()  :154-155
  ├─ 降级帧率门控：ShouldDeliverFrame → 不编码不发送  :157（degradation.cpp:322）
  ├─ 关键帧策略：每 keyframe_interval 帧 ForceKeyframe  :169
  ├─ 重连/切档后 ForceKeyframe                    :171-173
  ├─ m_encoder->Encode(*m_capture, &m_encoded)   :175
  │    └─ 输出 = 32B MediaHeader + 负载（codec.cpp:132 / codec_delta.cpp:187）
  ├─ key = m_encoded[6] != 0（MediaHeader.keyframe 字节）  :181
  └─ m_transport->SendFrame(frame_id, key, data, size)     :182
       └─ UdpVideoSender::SendFrame              src/media/transport.cpp:160
            └─ bento::VideoChannel::SendFrame（1200B 分片，见 01/04 章）
```

对应的采集实现：

| 源 | 创建 | 采集函数 | 备注 |
|---|---|---|---|
| X11 | `CreateX11Capture`（`capture_x11.cpp:44`，另一分支 `:405`） | `X11CaptureImpl::Capture`（`capture_x11.cpp:149`） | XShm/XGetImage；BGRA；可选零拷贝 `borrowed`（`capture.hpp` 文件头） |
| 合成 | `SyntheticCapture`（`capture_synthetic.cpp:89`） | `SyntheticCapture::Capture`（`:94`） | 四种图案，确定性，供无头测试 |

与 libwebrtc 的结构差异：本项目 `Encode` 的输入输出都在同一次调用里完成（同步），
没有「编码完成回调」，也没有 `SetRates`——码率/分辨率变化只能靠 `RebuildForLevel`
（`pipeline.cpp:208`）**重建 source + encoder**（`:225-240`），而不是像 libwebrtc 那样
`ReconfigureEncoder`（`:1519`）后继续用同一 `VideoStreamEncoder`。

---

## 3. 接收流水线：receive → jitter → decode → render

### 3.1 libwebrtc 时序

```text
WebRtcVideoChannel::OnPacketReceived             media/engine/webrtc_video_engine.cc:1707
  └─ call_->Receiver()->DeliverPacket(VIDEO, ...) :1718-1720
       └─ RTP 解包/组帧（04 章：rtp_video_stream_receiver2.cc）
  ▼
VideoReceiveStream2::OnCompleteFrame             video/video_receive_stream2.cc:630
  ├─ 播放延迟（playout_delay）更新                  :641-650
  └─ frame_buffer_->InsertFrame(std::move(frame))  :652
  ▼
[解码线程] VideoReceiveStream2::StartNextDecode   :710
  └─ frame_buffer_->NextFrame(...)                :713
       └─ 回调 HandleEncodedFrame                 :737
            └─ DecodeAndMaybeDispatchEncodedFrame :806
                 ├─ 编码后帧出口（MediaRecorder） :813-834、:847-862
                 └─ video_receiver_.Decode(frame_ptr)  :836
  ▼
VideoReceiveStream2::OnFrame（解码输出）          :559
  ├─ 同步/RTP 时间戳统计                            :560-578
  ├─ source_tracker_.OnFrameDelivered              :580
  └─ config_.renderer->OnFrame(video_frame)        :581
       └─ WebRtcVideoReceiveStream::OnFrame        :3087
            └─ sink_->OnFrame(frame)               :3103
```

URL：

```text
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_receive_stream2.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video/video_sink_interface.h
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video_codecs/video_decoder.h
```

要点：

- **jitter buffer 是帧级的**：`frame_buffer2` 按「参考帧完整性 + 解码顺序」重排，不是按 RTP 序号重排；
  `NextFrame` 超时（`kTimeout`）会触发 `HandleFrameBufferTimeout`（`:727-731`）。细节见 05 章。
- **解码与渲染解耦**：`DecodeAndMaybeDispatchEncodedFrame` 只负责解码；渲染走 `OnFrame` 回调（`:581`），
  所以同一个解码输出可以同时给多个 sink（`VideoSinkInterface`）。
- **关键帧请求**：`HandleKeyFrameGeneration`（`:867`）在缺关键帧时反复 `RequestKeyFrame`（`:891`），
  内部发 PLI/FIR（04 章）。

### 3.2 本项目时序

```text
MediaReceiver::Pump                              src/media/pipeline.cpp:316
  ├─ m_transport->Pump(timeout, 128)             :320
  │    └─ UdpVideoReceiver::Pump                 src/media/transport.cpp:203
  │         ├─ endpoint.Recv（UDP 收包）          :210
  │         ├─ bento::ParseFrame（帧头校验）       :216-222
  │         └─ channel->OnFrame（1200B 分片重组）  :226
  │              └─ 回调 MediaReceiver::OnEncodedFrame  pipeline.cpp:355
  │                   ├─ 有 jitter → PushToJitter(:393) + DrainJitter(:433)
  │                   └─ 无 jitter → DecodeAndPresent(:367)
  ├─ DrainJitter(NowNs())（若启用）               :322-324
  └─ m_transport->OnTimer(NowMs())                :325

MediaReceiver::DecodeAndPresent                  :367
  ├─ m_decoder->Decode(data, bytes, &m_last_frame)  :371
  ├─ 降级帧率门控 ShouldDeliverFrame                :375-376
  ├─ 延迟统计（now - capture_ns）                   :382-386
  └─ m_renderer->Present(m_last_frame)             :386
       ├─ HeadlessRenderer::Present                src/media/render.cpp:63
       └─ SdlRenderer::Present                     src/media/render.cpp:138
```

jitter 路径的细节（`pipeline.cpp`）：

- `PushToJitter`（`:393`）把整帧按 `jitter_chunk_bytes` 切成小块，每块带 12B 块头
  （frame_id/chunk/total），`JitterBuffer::Push`（`jitter_buffer.cpp:88`）按 seq 入队；
- `DrainJitter`（`:433`）调 `JitterBuffer::Pop`（`jitter_buffer.cpp:175`）按序取块，
  `OnJitterChunk`（`:453`）拼回整帧后 `DecodeAndPresent`；
- `OnJitterGap`（`:506`）处理空洞（超时跳帧）。

与 libwebrtc 的结构差异：本项目的 jitter buffer 是**包级重排**（按 seq 的环形数组），
libwebrtc 是**帧级重排**（参考帧依赖）。关键帧 115KB 时要先切成小块才能进单包上限 64KB，
这也是「包级」语义的直接后果（`pipeline.hpp:29` 注释写明）。

---

## 4. 自适应/降级：VideoSinkWants vs DegradationController

| 维度 | libwebrtc | 本项目 |
|---|---|---|
| 触发信号 | 编码器/带宽估计 → `VideoSinkWants`（`video_source_interface.h:25`） | 外部 `NetworkSample` → `DegradationController::Update`（`degradation.cpp:159`） |
| 表达方式 | 像素上限 `max_pixel_count`(:46)、帧率上限 `max_framerate_fps`(:54)、目标像素 `target_pixel_count`(:52) | 离散档位（`QualityLevel`）→ `target_width()/target_height()`；`ShouldDeliverFrame` 做帧率门控（`:322`） |
| 生效方式 | source 内部缩放/跳帧，编码器不重建 | `RebuildForLevel`（`pipeline.cpp:208`）重建 source + encoder（`:225-240`） |
| 恢复 | `target_pixel_count` 逐步回升 | `OnReconnected`（`degradation.cpp:291`）+ 滞回参数 |
| 网络依据 | GCC/transport-cc（05 章） | `NetworkSample`（带宽/丢包/RTT），由调用方喂入 |

一个细节：本项目 `MediaReceiver` 也复用了 `DegradationController::ShouldDeliverFrame`
（`pipeline.cpp:376`），但它只做**渲染帧率门控**，解码照常（保持参考链），
这与 libwebrtc「解码后按 sink wants 丢帧」的位置不同。

---

## 5. 本项目差距矩阵

| 机制 | libwebrtc 做法（文件:函数:行） | 本项目现状（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| 采集抽象 | `VideoSourceInterface::AddOrUpdateSink`（`video_source_interface.h:95`） | `VideoSource::Capture`（`capture.hpp:51`），无 sink/wants | 采集端无法被下游反压（分辨率/帧率请求到不了源） | 给 `VideoSource` 加 `AddSink(VideoSink*, VideoSinkWants)`，先让 `MediaSender` 用 wants 驱动 `RebuildForLevel` |
| 帧容器 | `webrtc::VideoFrame`（timestamp/ntp/rotation/update_rect） | `go2cpp::media::VideoFrame`（`frame.hpp`，只有 frame_id/capture_ns） | 没有 RTP 时间戳/旋转/脏区；无法直接接 RTP 打包 | 在 `VideoFrame` 加 `rtp_timestamp`/`rotation`，或在 `MediaHeader` 里补 90kHz 时间戳 |
| 编码接口 | `VideoEncoder::Encode(frame, frame_types)`（`video_encoder.h:399`） | `VideoEncoder::Encode(frame, vector*)`（`codec.hpp:111`） | 无帧类型列表（关键帧只能靠 ForceKeyframe 状态）、无编码完成回调 | 先把 `Encode` 拆成「提交帧 + 回调输出」，再补 `VideoFrameType` |
| 码率控制 | `SetRates(RateControlParameters)`（`video_encoder.h:405`） | 无接口；只有档位重建（`pipeline.cpp:208`） | 编码器不响应带宽变化，只能整档重建（丢参考链） | 给 `VideoEncoder` 加 `SetBitrate(bps, fps)`，delta 编码器先实现「丢帧/降帧率」 |
| 编码器重配置 | `ReconfigureEncoder`（`video_stream_encoder.cc:1519`） | `RebuildForLevel` 重建 source+encoder（`pipeline.cpp:208-240`） | 重建期间必然丢帧、强制关键帧 | 让 delta 编码器支持原地改尺寸，不再重建 |
| 帧丢弃决策 | `DropDueToSize`(:1546)/`FrameDropper`(:1591)/`EncoderPaused`(:1564) | `ShouldDeliverFrame`（`degradation.cpp:322`）只按档位跳帧 | 没有「帧太大/编码器阻塞/网络暂停」三类丢帧 | 在 `SendNext` 里加「编码耗时 > 帧间隔则跳帧」 |
| 帧级 jitter | `frame_buffer2::InsertFrame`(:403)/`NextFrame`(:78)（01 章已核验） | 包级 `JitterBuffer::Push`(:88)/`Pop`(:175) | 缺参考帧时无法跳帧解码，只能整帧丢弃 | 在 jitter 之上加「帧完整性 + 参考链」元数据 |
| 解码输出分发 | `DecodedImageCallback` + 多 `VideoSinkInterface`（`video_sink_interface.h:19`） | 直接 `renderer->Present`（`pipeline.cpp:386`） | 无法一帧多消费（录制/预览/转发） | 抽 `FrameSink` 接口，`MediaReceiver` 持 `vector<FrameSink*>` |
| 渲染时机 | 解码线程回调 `renderer->OnFrame`（`video_receive_stream2.cc:581`） | pump 线程同步 `Present`（`pipeline.cpp:386`） | 渲染阻塞收包；无独立渲染线程 | 把 `Present` 移到独立线程 + 有界队列 |
| 调用方示例 | `examples/` + `peerconnection` 客户端 | `examples/media_e2e/media_e2e_demo.cpp:814/:1114`、`tests/media/test_e2e.cpp:79` | **`app/` 下没有任何媒体管线用法**（app 是 bilibili/douyin/ws_bench） | 若要 app 接入，复用 `examples/media_e2e` 的 `MediaSender/MediaReceiver` 装配代码 |

> 关于 `app/`：任务书假设「app/ 的用法」，实测 `grep -rn 'MediaSender|MediaReceiver' app/` **无命中**；
> `app/bilibili`、`app/douyin`、`app/ws_bench` 与媒体栈无关。真实调用方是
> `examples/media_e2e/media_e2e_demo.cpp`（:814 创建 receiver、:820 创建 sender、:1114 第二处场景）
> 与 `tests/media/test_e2e.cpp`（:79/:84）、`tests/media/test_media_e2e_jitter.cpp`（:89/:96）。

---

## 6. 核验清单（URL → HTTP 状态）

| # | URL | 状态 | 本章用途 |
|---|---|---|---|
| 1 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video/video_source_interface.h` | 200 | `VideoSourceInterface`(:91)/`VideoSinkWants`(:25) |
| 2 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video/video_sink_interface.h` | 200 | `VideoSinkInterface`(:19)/`OnFrame`(:23) |
| 3 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video_codecs/video_encoder.h` | 200 | `VideoEncoder`(:82)/`Encode`(:399)/`SetRates`(:405) |
| 4 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/video_codecs/video_decoder.h` | 200 | `VideoDecoder::Decode`(:62) |
| 5 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_stream_encoder.cc` | 200 | 发送侧时序（:1234/:1484/:1609/:1737/:1828） |
| 6 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/video/video_receive_stream2.cc` | 200 | 接收侧时序（:559/:630/:710/:806/:836） |
| 7 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/media/engine/webrtc_video_engine.cc` | 200 | `SetVideoSend`(:1287/:2144)、`SetSink`(:1599)、`OnFrame`(:3087) |
| 8 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/media/engine/webrtc_video_engine.h` | 200 | 类声明 |
| 9 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/video_coding/frame_buffer2.cc` | 200（01 章已核验） | 帧级 jitter 对照（:403/:78） |

规范依据（本章引用的格式/时钟规则）：

| 规范 | 章节 | 用途 | URL |
|---|---|---|---|
| RFC 3550 | §5.1 | RTP 时间戳与 90kHz 时钟 | `https://www.rfc-editor.org/rfc/rfc3550` |
| RFC 6184 | §5.8 | H.264 分片（FU-A）——04 章已核验 | `https://www.rfc-editor.org/rfc/rfc6184` |
| RFC 6386 | 全文 | VP8 位流与关键帧 | `https://www.rfc-editor.org/rfc/rfc6386` |
| RFC 8866 | §5.14 | `m=` 媒体描述（06 章已核验） | `https://www.rfc-editor.org/rfc/rfc8866` |

---

## 7. 404 清单

| 路径 | 结果 | 处理 |
|---|---|---|
| `api/video/video_source.h` | 未尝试 | 采集实现在 `video/capture/`、`modules/video_capture/`，本轮未拉取；正文标注「未获取到源码，依据 engine 挂载点与接口声明」 |
| `video/adaptation/*` | 未拉取 | `VideoSinkWants` 的适配算法（`VideoAdapter`/`AdaptedVideoTrackSource`）未核验；正文只写「适配层把 wants 翻译成源行为」，不写具体算法 |
| `media/engine/*sdp*` | 不存在 | 06 章已登记；与本章无关 |

> 说明：本章所有「libwebrtc 行为」的断言都落在已拉取文件的 `文件:行` 上；
> 采集/适配层的内部实现（`video/capture/`、`video/adaptation/`）**未拉取**，正文没有对其做机制断言。

---

## 8. 一句话结论

libwebrtc 的视频链路是「Source 推帧 → Encoder 收帧 → 回调交 EncodedImage → RTP 打包」的**异步回调链**，
自适应通过 `VideoSinkWants` 从下游反压到采集源；本项目是「`MediaSender::SendNext` 一次调用完成
采集→编码→分片发送」的**同步泵**，自适应靠 `DegradationController` 的离散档位 + 重建 source/encoder。
两者在「单帧能不能过去」上等价，但在「带宽变化时怎么少丢帧、少重建、少阻塞」上差距最大的是：
**没有帧类型接口、没有 SetRates、没有多 sink、没有帧级 jitter**——这四条也是 `08-gap-plan.md`（README §3.2b 计划中）
应当排在最前面的实现项。


---

## 13. 第二遍复核记录（2026-11-12）

- **复核基线**：真树 HEAD `85b7d73`（文件头记录 `e61272e`）；`src/media/pipeline.cpp`、`codec.cpp`、`transport.cpp`、`jitter_buffer.cpp`、`capture_*.cpp` 与 `include/go2cpp/media/*.hpp` 自 `e61272e` 起零改动。
- **核对 60 条**：40 条唯一 `文件:行` + 20 条同文件简写 `:NNN`，覆盖 `pipeline.cpp`（8/145/149/154-155/157/169/171-173/175/181/182/208/225-240/316/320/322-325/355/360/367/371/375-376/382-386/393/433/453/506）、`transport.cpp`（160/203）、`jitter_buffer.cpp`（88/175）、`codec.cpp:132`、`codec_delta.cpp:187`、`capture.hpp`（40/51）、`codec.hpp`（99/111/136/148）、`frame.hpp:66-75`、`render.hpp:44`、`render.cpp`（63/138）、`capture_x11.cpp`（44/405/149）、`capture_synthetic.cpp`（89/94）、`degradation.cpp`（159/291/322）、`pipeline.hpp:29`、`examples/media_e2e/media_e2e_demo.cpp`（814/820/1114）、`tests/media/test_e2e.cpp`（79/84）。
- **修正 1 条**：§1 表「`Capture(VideoFrame*)`(:52)」→ `:51`（`:52` 是声明后的空行，声明在 `include/go2cpp/media/capture.hpp:51`）。
- **未修正 / 未核实**：§2.1、§3.1 的 libwebrtc 行号（`video_stream_encoder.cc:1234/1484/1609/1737/1828`、`video_receive_stream2.cc:630/710/806/836`、`webrtc_video_engine.cc:1287/2144/3087` 等 9 个文件）本轮未重拉；`video/capture/`、`video/adaptation/` 仍标注未获取。
- **结论不变（仍成立）**：`app/` 下无媒体管线用法（`grep -rn 'MediaSender\|MediaReceiver' app/` 0 行，`grep -rn 'go2cpp/media' app/` 0 行）；编码器无 `SetRates`（`grep -rn 'SetRates' include/go2cpp/media/` 0 行）；jitter 仍为块/包级（`jitter_buffer.cpp:88/175`），无参考帧依赖表。
- **证据**：`sed -n '40,52p' include/go2cpp/media/capture.hpp`（声明在 51）、`grep -rn 'MediaSender\|MediaReceiver' app/`（0 行）、`grep -rn 'SetRates' include/go2cpp/media/`（0 行）。
