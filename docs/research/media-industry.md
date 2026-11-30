# media 工业实现调研：WebRTC / FFmpeg / GStreamer（2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`。
> 只读调研：未克隆、未构建第三方库；路径为上游主干（2026-11 可查），URL 为官方源码浏览地址。
> 目的：为 ④ 架构优化与 ⑤ 同口径对照选点，明确「抄什么 / 不抄什么」，不引入第三方依赖。

## 1. WebRTC（Chromium webrtc.googlesource.com）

| 关注点 | 文件:函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|---|
| 包级 jitter | `modules/video_coding/jitter_buffer.cc` `JitterBuffer::InsertPacket` / `NextCompleteFrame` | https://webrtc.googlesource.com/src/+/refs/heads/main/modules/video_coding/jitter_buffer.cc | 帧级「收齐才交付 + 缺包 NACK + 等关键帧」状态机；等待预算按帧而非按包 | 依赖 `VCMPacket`/`FrameBuffer` 的整棵视频管线（本模块包级 API 更薄） |
| 抖动估计 | `modules/video_coding/timing/jitter_estimator.cc` `JitterEstimator::UpdateEstimate` / `CalculateEstimate` | https://webrtc.googlesource.com/src/+/refs/heads/main/modules/video_coding/timing/jitter_estimator.cc | 到达间隔的噪声方差 + 帧间差估计，用「估计值 × 系数 + 帧耗时」给目标延迟 | 卡尔曼全套状态（本模块只用 EWMA + clamp，收益/复杂度不划算） |
| 平滑发送 | `modules/pacing/pacing_controller.cc` `PacingController::ProcessPackets`；`interval_budget.cc` | https://webrtc.googlesource.com/src/+/refs/heads/main/modules/pacing/pacing_controller.cc | 按时间片预算发（预算累积、欠账不滚雪球）；probe 与优先级 | `RtpPacketSender`/`PacketRouter` 抽象层与拥塞反馈耦合 |
| 音频 | `modules/audio_coding/neteq/neteq_impl.cc` `NetEqImpl::InsertPacket` / `GetAudio`；`delay_manager.cc` | https://webrtc.googlesource.com/src/+/refs/heads/main/modules/audio_coding/neteq/neteq_impl.cc | 目标延迟动态调整、丢包隐藏（PLC）与时间拉伸的**分层**：先决定延迟再决定补偿 | 完整 NetEq 的 DSP（Opus 内插/加速）与解码器耦合 |
| RTCP 复合 | `modules/rtp_rtcp/source/rtcp_packet/compound_packet.cc` `CompoundPacket::Append`；`sender_report.cc` | https://webrtc.googlesource.com/src/+/refs/heads/main/modules/rtp_rtcp/source/rtcp_packet/compound_packet.cc | 复合包在**一块连续缓冲**上追加（先算总长再写），减少每块独立分配 | 各 RTCP 类型的 C++ 类层次（本模块用 tagged union/结构体） |
| SRTP | 外部 `third_party/libsrtp`（`srtp_protect` 由上层逐包循环） | https://webrtc.googlesource.com/src/+/refs/heads/main/third_party/libsrtp/ | 上层批量循环 + 每包独立 ROC/重放窗口；会话对象只读共享 | libsrtp 的 C 上下文与策略表（本模块 AES-CTR+HMAC 已自实现） |

## 2. FFmpeg（github.com/FFmpeg/FFmpeg）

| 关注点 | 文件:函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|---|
| H.264 帧解码 | `libavcodec/h264dec.c` `h264_decode_frame`；`h264_slice.c` `decode_slice` | https://github.com/FFmpeg/FFmpeg/blob/master/libavcodec/h264dec.c | NAL 分派顺序（SPS/PPS/IDR/非 IDR）、slice 头解析与「首 slice 定帧边界」 | `AVCodecContext` 巨型状态与错误掩盖策略（本模块显式返回失败） |
| 宏块熵解码 | `libavcodec/h264_cabac.c` `ff_h264_decode_mb_cabac`；`h264_cavlc.c` `ff_h264_decode_mb_cavlc` | https://github.com/FFmpeg/FFmpeg/blob/master/libavcodec/h264_cabac.c | CAVLC 码表与 CABAC 上下文初始化表的**数据组织**（静态表 + 索引） | 整棵 DSP 汇编（x86 手写 asm 与本模块可移植目标冲突） |
| RTP 打包 | `libavformat/rtpdec_h264.c` `h264_handle_packet`；`rtpenc_h264.c` `nal_send` | https://github.com/FFmpeg/FFmpeg/blob/master/libavformat/rtpdec_h264.c | FU-A 起始/结束位与 STAP-A 长度前缀的边界校验；单 NAL 直发阈值 | `AVFormatContext` 的流/时基体系（本模块 RTP 层已独立） |
| MJPEG | `libavcodec/mjpegdec.c` `mjpeg_decode_scan` | https://github.com/FFmpeg/FFmpeg/blob/master/libavcodec/mjpegdec.c | 重启间隔（DRI）与 DC 预测器复位；Huffman 表缺省回退 | 渐进式 JPEG 全流程（本模块只做 baseline） |
| VP8 | `libavcodec/vp8.c` `vp8_decode_frame` | https://github.com/FFmpeg/FFmpeg/blob/master/libavcodec/vp8.c | 分段/量化索引的按帧解析顺序；keyframe 头字段校验 | `VP8Context` 的宏块级线程池（本轮不引入） |

## 3. GStreamer（gitlab.freedesktop.org/gstreamer）

| 关注点 | 文件:函数 | URL | 抄什么 | 不抄什么 |
|---|---|---|---|---|
| RTP jitter buffer | `subprojects/gst-plugins-good/gst/rtpmanager/gstrtpjitterbuffer.c` `gst_rtp_jitter_buffer_chain` / `gst_rtp_jitter_buffer_loop` | https://gitlab.freedesktop.org/gstreamer/gstreamer/-/blob/main/subprojects/gst-plugins-good/gst/rtpmanager/gstrtpjitterbuffer.c | 「期望序号 + 重排窗口 + 定时器」三态；迟到包计数与 loss 统计口径（num_late/num_duplicates） | GObject 属性、pad/task 线程模型（本模块调用方驱动 Pop，无内部线程） |
| RTCP 会话 | `.../rtpmanager/gstrtpsession.c` `gst_rtp_session_chain_recv` | https://gitlab.freedesktop.org/gstreamer/gstreamer/-/blob/main/subprojects/gst-plugins-good/gst/rtpmanager/gstrtpsession.c | 收发共用一条 RTCP 复合包通路；SR/RR 与 NACK 合并发送 | 会话内多 pad 的引用计数管理 |
| SRTP | `.../rtpmanager/gstrtpsrtp.c`（libsrtp 封装） | https://gitlab.freedesktop.org/gstreamer/gstreamer/-/blob/main/subprojects/gst-plugins-good/gst/rtpmanager/gstrtpsrtp.c | 每流独立 policy 与 ROC 维护；错误映射为 GST_FLOW_ERROR 的边界 | libsrtp 策略表与 GstElement 生命周期 |
| 收发组合 | `.../rtpmanager/gstrtpbin.c` | https://gitlab.freedesktop.org/gstreamer/gstreamer/-/blob/main/subprojects/gst-plugins-good/gst/rtpmanager/gstrtpbin.c | 一条 pipeline 内 jitter/RTCP/SRTP 的**组合顺序**（SRTP 解保护在 jitter 之前） | 动态 pad 与自动协商（本模块 signaling 已定死） |

## 4. 对本模块的结论（决定 ④/⑤ 的方向）

1. **jitter 1.873× 的口径问题**：现有对照是「512 槽 naive 环 + 顺序弹出」，它**没有乱序重排/自适应延迟/迟到队列**，属「不同功能」对照。补一个同功能参考实现（期望序号 + 重排窗口 + 迟到计数 + 目标延迟）后再比，才是工业库口径。
2. **SRTP 批量化**：三库都没有 batch API，但都把「会话对象只读共享」写在文档里；本模块 `Protect` 逐包 `EVP_CipherInit_ex` 可改为「一次 init + 批量 update」，这是可测量的架构优化。
3. **RTCP 批量构造**：WebRTC 的 `CompoundPacket` 先算总长再单缓冲追加；本模块 `EncodeCompound` 逐包 `vector` 拼接，可先预留总长一次性写入，减少分配与拷贝。
4. **不引入第三方依赖**：三个库都要求全量构建/许可链，本轮只借鉴结构，不链接。
5. **不抄的部分**：内部线程、GObject/AVCodec 生命周期、x86 汇编、拥塞控制全套；本模块保持「调用方驱动 + 可移植 C++20」。

> 缺口闭项：① 分层图/依赖方向由 `media-gap.md` §1 的分层图补；② 所有权表见 `media-gap.md` §3。
