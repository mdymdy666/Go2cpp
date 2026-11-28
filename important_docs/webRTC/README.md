# WebRTC 源码分析文档（v2）

> 状态：v1（第一遍，三份） · 建档日期：2026-11-12 · 作者：文档 agent（只读源码，未改任何代码）
> 真树：WSL `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
> libwebrtc 基线：`webrtc-sdk/webrtc` 分支 `main`（2026-11-12 通过 `raw.githubusercontent.com` 逐文件 HTTP 200 拉取后引用）
> 写作语言：简体中文；协议字段、函数名、判定名保留英文原文。

---

## 1. 本目录是什么

`important_docs/webRTC/` 是「以 libwebrtc 源码为对照物，盘点本项目（Go2Cpp）实时传输栈真实差距」的文档目录。
它**不是** WebRTC 入门教程，也不是 RFC 翻译；每一段机制都必须落到「libwebrtc 哪个文件哪个函数」与「本项目哪个文件哪一行」。

本轮（v1）只交付三份：

| 文件 | 主题 | 读者要能回答的问题 |
|---|---|---|
| `README.md` | 索引、滚动计划、引用约定 | 这份文档的引用可信吗？下一步写什么？ |
| `01-overview.md` | 端到端数据流九段 + 本项目分层对比 | 一帧画面从采集到渲染经过哪些模块？我们的栈缺哪几段？ |
| `02-ice-stun-turn.md` | ICE/STUN/TURN 全流程 + 本项目 p2p 模块对照 | 我们的「打洞」与 RFC 8445 差在哪一行？ |
| `03-dtls-srtp.md` | DTLS-SRTP 握手、密钥导出、SRTP/SRTCP 保护 + crypto/keystore 对照 | 我们的加密链路能直接用于 WebRTC 吗？不能的话缺什么？ |
| `04-rtp-rtcp-nack-fec.md` | RTP/RTCP 头与扩展、NACK、ULPFEC/FlexFEC、RTX、本项目 fec/channel 对照 | 丢一个包之后，重传与 FEC 各自经过哪些代码？我们还缺哪几层？ |
| `05-jitter-buffer-pacer.md` | jitter buffer、pacer、GCC 闭环、本项目 bwe_gcc/congestion/backoff 对照 | 码率决策从「到达时间」到「发送节奏」的闭环在哪？我们差多少？ |
| `06-sdp-signaling.md` | SDP offer/answer、BUNDLE、ufrag/pwd、fingerprint、setup、mid、trickle ICE + 本项目 signaling/p2p 对照 | 我们的 SDP/信令离「能互通」差哪些字段与状态？ |
| `07-media-pipeline.md` | VideoSource/VideoSink/VideoEncoder 抽象、发送/接收时序 + 本项目 media pipeline 对照 | 采集→编码→打包、接收→解码→渲染，我们缺哪几段接口？ |
| `08-gap-plan.md` | 01–07 差距总表（50 条）+ 依赖 DAG + 最小实现清单 G1–G15 + 里程碑/风险/未核实清单 | 按什么顺序落地？每项的验收命令是什么？ |
| `09-turn-relay-impl.md` | TURN 中继在本项目的最小实现路径：已有能力 26 条、P0 集合 8 条、复用方案与验收 | 中继怎么落地？能复用 tunnel 的什么？ |

---

## 2. 索引

- `01-overview.md`：采集 → 编码 → RTP 打包 → SRTP → ICE 选路 → 接收 → jitter buffer → NACK/FEC → 解码 → 渲染，每段给 libwebrtc 入口与本项目现状。
- `02-ice-stun-turn.md`：候选收集/优先级、checklist、提名、角色冲突、TURN 分配/中继、ICE restart、连接迁移。
- `03-dtls-srtp.md`：DTLS 握手、`use_srtp`、指纹校验、`EXTRACTOR-dtls_srtp` 导出、SRTP/SRTCP 的 GCM、重放窗口、ROC。
- `04-rtp-rtcp-nack-fec.md`：RTP/RTCP 头与扩展（abs-send-time、transport-cc）、Generic NACK（RFC 4585）、ULPFEC（RFC 5109）/FlexFEC（RFC 8627）、RTX（RFC 4588）、FEC 与 NACK 去重。
- `05-jitter-buffer-pacer.md`：`jitter_buffer.cc` 插入/取帧、`frame_buffer2.cc` 解码时机、`paced_sender.cc` 与 `interval_budget.cc`、GCC（`goog_cc_network_control.cc`/`delay_based_bwe.cc`/`trendline_estimator.cc`）。
- `06-sdp-signaling.md`：SDP offer/answer（RFC 3264）、BUNDLE（RFC 8843）、`a=ice-ufrag/pwd`、`a=fingerprint`、`a=setup`、`a=mid`、trickle ICE（RFC 8839），libwebrtc `pc/sdp_offer_answer.cc`/`peer_connection.cc`/`jsep_transport_controller.cc` 入口。
- `07-media-pipeline.md`：`VideoSourceInterface`/`VideoSinkInterface`/`VideoEncoder` 抽象、发送时序（`webrtc_video_engine.cc`/`video_stream_encoder.cc`）与接收时序（`video_receive_stream2.cc`），对照本项目 `media/pipeline.cpp`。
- `08-gap-plan.md`：01–07 差距总表 **50 条（P0 16 / P1 18 / P2 16）**、依赖 DAG、**最小实现清单 G1–G15**（目标/改动文件/可跑验收命令/工作量/依赖）、工业库对照（15 行）、公网联调方式、里程碑与退出标准、风险回滚、未核实 11 项（U1–U11）。
- `09-turn-relay-impl.md`：TURN 中继最小实现路径——已有能力 **26 条**（turn_server 18 / turn_client 8）、最小 P0 集合 **8 条**、复用结论（数据面复用 `turn_server.cpp` 的 poll+每 allocation socket，协议层复用 `stun_message.cpp` 的 method 无关 TLV，服务面抄 tunnel 的鉴权骨架；tunnel 的 RelayPipe 是 TCP 字节流，不能承载 TURN UDP 数据面）、验收与风险、未核实 U12–U18。

后续轮次新增的文件在本节登记，不覆盖上式。

---

## 3. 文档滚动计划

### 3.1 v1（本轮，2026-11-12）

| # | 交付 | 验收标准 |
|---|---|---|
| 1 | `README.md` | 含索引、v1/v2 计划、引用约定、已核验源码清单（逐文件 HTTP 状态） |
| 2 | `01-overview.md` | 九段每段 ≥1 个 libwebrtc「文件:函数:行」+ ≥1 条 RFC 或源码依据；含端到端时序与差距矩阵 |
| 3 | `02-ice-stun-turn.md` | 覆盖收集/优先级/checklist/提名/角色冲突/TURN/restart/迁移八项；每项 libwebrtc 入口 + RFC 章节；本项目逐文件对照到行 |
| 4 | `03-dtls-srtp.md` | 覆盖握手、use_srtp、指纹、密钥导出、SRTP/SRTCP 保护、ROC/重放；本项目 crypto/keystore 对照到行 |

### 3.2 v2（已完成，2026-11-12）

实际交付与 v1 计划不同：jitter buffer + pacer + GCC 合并进 05（原计划拆成 05/06），
NACK/FEC 与 RTP/RTCP 合并进 04。文件名以实际为准：

| # | 文件 | 实际内容 | 状态 |
|---|---|---|---|
| 1 | `04-rtp-rtcp-nack-fec.md`（525 行） | RTP/RTCP 头与扩展、Generic NACK、ULPFEC/FlexFEC、RTX、去重 | ✅ 37 URL 核验（28×200 / 9×404，见 04 §7） |
| 2 | `05-jitter-buffer-pacer.md`（443 行） | jitter buffer、frame_buffer2、paced_sender、GCC 闭环 | ✅ 同上 |

v2 还纠正了 v1 的 3 处 404 路径（`nack_module.cc` → `video_coding/deprecated/nack_module.cc`、
`aimd_rate_control.cc` → AIMD 在 `send_side_bandwidth_estimation.cc:435`）。

### 3.2b v3（已完成，2026-11-12）

| # | 文件 | 内容 | 状态 |
|---|---|---|---|
| 3 | `06-sdp-signaling.md`（443 行） | SDP offer/answer、BUNDLE、ufrag/pwd、fingerprint、setup、mid、trickle ICE、11 行差距矩阵 | ✅ 13 文件核验（12×200；`api/jsep_session_description.cc` 404 → 用 `pc/` 同名文件 + api 头）+ 8 RFC 全 200 |
| 4 | `07-media-pipeline.md`（310 行） | VideoSource/Sink/Encoder 抽象、发送/接收时序、10 行差距矩阵 | ✅ 6 文件全 200 |

v3 关键缺口：① `signaling.cpp:226` 指纹随机占位、p2p 无 ufrag/pwd → STUN 无 MESSAGE-INTEGRITY；
② `signaling.cpp:875` 拒绝 `port=0` → 无法 m-line 拒答；③ `codec.hpp:111` 无帧类型/SetRates，
`pipeline.cpp:208` 只能重建 source+encoder。

### 3.2c v4（已完成 08；09 待写）

| # | 文件 | 内容 | 状态 |
|---|---|---|---|
| 5 | `08-gap-plan.md`（647 行） | 差距总表 50 条（P0 16/P1 18/P2 16）、依赖 DAG、G1–G15 最小清单、里程碑/风险/未核实 11 项 | ✅ 已交付 |
| 6 | `09-turn-relay-impl.md` | TURN 中继在本项目的最小实现路径（复用 tunnel 的 relay 能力） | ⏳ 未开始 |

### 3.3 版本验收门槛（每轮都适用）

1. 每条机制引用必须能点开：libwebrtc 给 `文件:函数:行` + URL；RFC 给章节号 + rfc-editor URL。
2. 本项目现状必须给 `文件:行`，行号以真树当前 HEAD 为准，写完用 `sed -n` 复核一次。
3. 出现「未获取到源码」必须显式标注，并给出替代依据（RFC 或已拉取文件），**禁止编造文件名/函数名**。
4. 每份文档 ≥150 行、含表格、含纯文本时序图、含「本项目差距矩阵」。
5. 不允许出现「大概/应该/可能/推测」描述机制；不确定就写「未验证」并说明缺什么证据。

---

## 4. 引用约定（强制）

### 4.1 libwebrtc 引用格式

正文统一写成：

```text
`p2p/base/p2p_transport_channel.cc::P2PTransportChannel::MaybeStartGathering`（:867）
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc
```

- 行号是**拉取到本地后用 grep/read 得到的真实行号**，不是猜的。
- 可点击版本用 `https://github.com/webrtc-sdk/webrtc/blob/main/<path>#L<line>`。
- 只写「文件:函数」不写行号也可以，但必须同时给 URL；本轮三份文档实际都给了行号。

### 4.2 RFC 引用格式

```text
RFC 8445 §5.1.2.1（Recommended Formula）
https://www.rfc-editor.org/rfc/rfc8445
```

章节号来自拉取到本地的 RFC 纯文本（`rfc8445.txt` 等）中 grep 到的标题行；不引用未核对过的章节。

### 4.3 本项目引用格式

```text
`src/p2p/candidate.cpp:132`（`ComputeCandidatePriority`）
```

本项目引用只写 `文件:行`，不写函数名也可，但行必须能对应到当前 HEAD 的真实内容。

### 4.4 禁止事项

- 禁止「大概/应该/可能/估计」描述机制行为——要么给源码/ RFC，要么标注「未验证」。
- 禁止用博客、二手文章替代源码；本目录只认 libwebrtc 源码、RFC、本项目源码三类证据。
- 禁止把「本项目模块文档的自述」当作代码事实：自述与代码冲突时以代码为准，并在正文指出冲突（v1 已发现 3 处，见 §8）。
- 禁止编造 `media/engine/*srtp*` 之类不存在的路径（本轮核实：该 glob 在 main 分支**不存在**，SRTP 在 `pc/srtp_*.cc`）。

### 4.5 未获取源码的处理

拉取失败（404/网络）时：
1. 在 §6 表格登记路径与失败原因；
2. 正文引用该机制的替代入口（同目录已拉到的文件），并标注「原定入口未获取，改用 X」；
3. 若替代入口也没有，写「未获取到源码，依据 RFC §x.y」并明确这是 RFC 推导而非实现核对。

---

## 5. 已核验的 libwebrtc 源码清单

基线：`webrtc-sdk/webrtc@main`，2026-11-12 逐文件拉取，HTTP 状态列均为 `200`。

### 5.1 P2P / ICE / TURN

| 文件 | 本轮用到的函数（行号） | 验证 URL |
|---|---|---|
| `p2p/base/p2p_transport_channel.cc` | `MaybeStartGathering`(867)、`OnPortReady`(935)、`OnCandidatesReady`(980)、`AddRemoteCandidate`(1236)、`AddConnection`(290)、`MaybeSwitchSelectedConnection`(317)、`SetIceRole`(356)、`PingConnection`(2046)、`OnReadPacket`(2201) | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc` |
| `p2p/base/port.cc` | `ComputeFoundation`(99)、`AddAddress`(252)、`FinishAddingAddress`(324) | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/port.cc` |
| `p2p/base/port_allocator.cc` | 端口分配/`PortAllocatorSession` 生命周期 | `.../p2p/base/port_allocator.cc` |
| `p2p/base/basic_ice_controller.cc` | `FindNextPingableConnection`(124)、`CompareConnectionCandidates`(649)、`PruneConnections`(754)、`GetUseCandidateAttr`(791) | `.../p2p/base/basic_ice_controller.cc` |
| `p2p/base/stun_request.cc` | `StunRequestManager::Send`(55)、`CheckResponse`(114) | `.../p2p/base/stun_request.cc` |
| `p2p/base/stun_port.cc` | Server-reflexive 候选（`STUNPort`） | `.../p2p/base/stun_port.cc` |
| `p2p/base/turn_port.cc` | `OnAllocateSuccess`(863)、`OnAllocateError`(881)、`SendRequest`(1133)、`CreateOrRefreshEntry`(1215)、`TurnCreatePermissionRequest::Prepare`(1645)、`TurnChannelBindRequest::Prepare`(1717) | `.../p2p/base/turn_port.cc` |
| `p2p/base/turn_server.cc` | TURN 服务端 | `.../p2p/base/turn_server.cc` |
| `p2p/base/connection.cc` | `UpdateState`(784)、nomination 记录(593–609)、`Prune`(738) | `.../p2p/base/connection.cc` |
| `p2p/base/ice_transport_internal.h` | `IceRole`/ICE 参数接口 | `.../p2p/base/ice_transport_internal.h` |
| `p2p/base/transport_description.cc` | ICE ufrag/pwd 描述 | `.../p2p/base/transport_description.cc` |

### 5.2 DTLS / SRTP

| 文件 | 本轮用到的函数（行号） | 验证 URL |
|---|---|---|
| `p2p/base/dtls_transport.cc` | `SetRemoteFingerprint`(229)、`ExportKeyingMaterial`(315)、`SetupDtls`(327)、`OnDtlsEvent`(651) | `.../p2p/base/dtls_transport.cc` |
| `pc/dtls_transport.cc` | 构造(27)、`UpdateInformation`(101) | `.../pc/dtls_transport.cc` |
| `pc/dtls_srtp_transport.cc` | `MaybeSetupDtlsSrtp`(134)、`SetupRtpDtlsSrtp`(146)、`ExtractParams`(204)、`SetDtlsTransport`(270) | `.../pc/dtls_srtp_transport.cc` |
| `pc/srtp_transport.cc` | `SetSrtpSendKey`(39)、`ProtectRtp`(376)、`ProtectRtcp`(398)、`UnprotectRtp`(414) | `.../pc/srtp_transport.cc` |
| `pc/srtp_session.cc` | `ProtectRtp`(76)、`UnprotectRtp`(152)、`DoSetKey`(263)、`SetKey`(331) | `.../pc/srtp_session.cc` |
| `rtc_base/ssl_stream_adapter.cc` | `GetSrtpKeyAndSaltLengths`(54)、`IsGcmCryptoSuite`(83)、`ExportKeyingMaterial`(102) | `.../rtc_base/ssl_stream_adapter.cc` |
| `rtc_base/openssl_stream_adapter.cc` | `SetDtlsSrtpCryptoSuites`(462)、`GetDtlsSrtpCryptoSuite`(496)、`SSL_CTX_set_tlsext_use_srtp`(1101) | `.../rtc_base/openssl_stream_adapter.cc` |
| `rtc_base/ssl_identity.cc` / `ssl_certificate.cc` | 本地证书/指纹载体 | `.../rtc_base/ssl_identity.cc` |

### 5.3 媒体链路

| 文件 | 本轮用到的函数（行号） | 验证 URL |
|---|---|---|
| `media/engine/webrtc_video_engine.cc` | `SetVideoSend`(1287)、`OnPacketReceived`(1707)、`SendRtp`(2032) | `.../media/engine/webrtc_video_engine.cc` |
| `video/video_stream_encoder.cc` | `OnFrame`(1234)、`MaybeEncodeVideoFrame`(1484)、`EncodeVideoFrame`(1609) | `.../video/video_stream_encoder.cc` |
| `modules/rtp_rtcp/source/rtp_sender.cc` | `SendToNetwork`(490) | `.../modules/rtp_rtcp/source/rtp_sender.cc` |
| `video/video_receive_stream2.cc` | `Start`(345)、`OnFrame`(559)、`OnCompleteFrame`(630)、`DecodeAndMaybeDispatchEncodedFrame`(806) | `.../video/video_receive_stream2.cc` |
| `modules/video_coding/frame_buffer2.cc` | `NextFrame`(78)、`FindNextFrame`(136)、`InsertFrame`(403)、`UpdateJitterDelay`(613) | `.../modules/video_coding/frame_buffer2.cc` |
| `modules/rtp_rtcp/source/rtcp_receiver.cc` | `HandleNack`(762)、`TriggerCallbacksFromRtcpPacket`(1086) | `.../modules/rtp_rtcp/source/rtcp_receiver.cc` |
| `modules/rtp_rtcp/source/flexfec_sender.cc` | `AddPacketAndGenerateFec`(116) | `.../modules/rtp_rtcp/source/flexfec_sender.cc` |
| `pc/sdp_offer_answer.cc` | DTLS 指纹缺失报错(108)、`kSdpWithoutDtlsFingerprint`(391) | `.../pc/sdp_offer_answer.cc` |

---

## 6. 未获取 / 不存在的路径

| 路径 | 结果 | 处理 |
|---|---|---|
| `media/base/srtp_util.cc` | HTTP 404 | main 分支无此文件；SRTP 参数在 `rtc_base/ssl_stream_adapter.cc` 与 `pc/srtp_session.cc`，已引用后者 |
| `media/base/srtp_util.h` | HTTP 404 | 同上 |
| `pc/srtp_transform.cc` | HTTP 404 | main 分支无此文件；加密入口改引 `pc/srtp_transport.cc` |
| `p2p/base/candidate.cc` | HTTP 404 | Candidate 已拆到 `api/candidate.h` 等；候选优先级改引 `p2p/base/port.cc::Port::AddAddress`(252) 与 `port_allocator.cc` |
| `modules/video_coding/nack_module.cc` | HTTP 404 | 路径迁移；v2 到 `modules/video_coding/nack_requester.cc`、`video/rtp_video_stream_receiver2.cc` 重找，本轮 v1 以 `rtcp_receiver.cc::HandleNack` 作接收侧证据 |
| `modules/rtp_rtcp/source/rtp_receiver_impl.cc` | HTTP 404 | 接收解析入口改引 `media/engine/webrtc_video_engine.cc::OnPacketReceived`(1707) |
| `media/engine/*srtp*`（任务书示例） | 不存在 | 已核实：main 无 `media/engine/*srtp*`；SRTP 在 `pc/srtp_*.cc`，`media/engine/webrtc_voice_engine.cc` 只负责挂载 |

---

## 7. RFC 清单（章节均已在本地纯文本核对标题行）

| RFC | 本轮用到的章节 | 用途 | URL |
|---|---|---|---|
| RFC 8445 | §5.1.1、§5.1.2.1、§5.1.2.2、§5.3、§6.1.1、§6.1.2.2、§6.1.2.3、§6.1.2.6、§7.1.1、§7.1.2、§7.1.3、§7.2.5.1、§7.2.5.3.1、§7.3.1.1、§8.1.1、§9、§11、§14.3 | ICE 全流程 | `https://www.rfc-editor.org/rfc/rfc8445` |
| RFC 8489 | §5、§7、§14.2、§14.5、§14.7 | STUN 消息/属性/完整性/指纹 | `https://www.rfc-editor.org/rfc/rfc8489` |
| RFC 5389 | 全文（已被 8489 取代） | 旧 STUN 基线 | `https://www.rfc-editor.org/rfc/rfc5389` |
| RFC 5766 | §2.3、§2.4、§2.5、§6.1、§7、§8、§9、§10、§11 | TURN（旧版） | `https://www.rfc-editor.org/rfc/rfc5766` |
| RFC 8656 | §3.2、§3.3、§3.5、§6、§7.1、§8、§9、§10、§11、§12、§12.1、§12.5 | TURN（现行） | `https://www.rfc-editor.org/rfc/rfc8656` |
| RFC 5764 | §3、§4.1、§4.1.2、§4.2、§4.3、§5.1 | DTLS-SRTP、use_srtp、密钥导出 | `https://www.rfc-editor.org/rfc/rfc5764` |
| RFC 3711 | §3.3.1、§3.3.2、§3.4、§4.1.1、§4.2.1、§4.3.1、§8.1 | SRTP 索引/ROC/重放/SRTCP | `https://www.rfc-editor.org/rfc/rfc3711` |
| RFC 7714 | §5、§6、§8、§8.1、§8.4、§9、§9.1、§11 | AES-GCM for SRTP/SRTCP | `https://www.rfc-editor.org/rfc/rfc7714` |

---

## 8. 与既有报告的关系：已过时结论纠正

v1 建立时对照了 `docs/reports/2026-11-01-webrtc-survey.md`（410 行）与 `docs/reports/vs-webrtc.md`（660 行）。以下结论已被当前代码推翻，后续文档**不得再引用**：

| 旧结论（出处） | 现状反例（真树当前 HEAD） | 说明 |
|---|---|---|
| 「没有 PSK/X25519/DTLS/SRTP」（survey:16） | `src/bento/net/x25519.cpp:203`（`ScalarMult`）、`src/bento/net/link.cpp:3402/3422`（X25519 握手）、`src/bento/net/crypto.cpp:2292`（`SealFrame`） | PSK/X25519/ChaCha20-Poly1305 已有；仍缺 DTLS/SRTP（见 `03-dtls-srtp.md`） |
| 「没有 ICE/STUN/TURN」（survey:17、:65、:66、:223） | `src/p2p/` 共 16 个文件；`stun_server.cpp:93`、`stun_client.cpp:183`、`candidate.cpp:132`、`p2p_channel.cpp:1625`、`turn_client.cpp:203` | 已有「简化 ICE + 简化 TURN」，但与 RFC 8445/8656 有实质差距（见 `02-ice-stun-turn.md`） |
| 「无完整连通性检查」（vs-webrtc:115） | `src/p2p/p2p_channel.cpp:1625`（`TryDirect` 发 Binding 并等 Success）、`:1524`（`HandleStun`） | 有连通性检查；缺的是角色/提名/MESSAGE-INTEGRITY |
| 「无 jitter buffer」（webrtc-media.md:224） | `src/media/jitter_buffer.cpp:88`（`Push`）、`:175`（`Pop`）、`:302`（`UpdateJitter`） | 已有包级自适应 jitter buffer；与 libwebrtc 的帧级重排不同 |
| 「RTP/RTCP ❌」（vs-webrtc:113） | `src/media/audio.cpp:1930`（`EncodeRtpHeader`）、`:1958`（`AudioRtpPacketizer`） | 音频已有标准 12B RTP 头 + 自定义分片；视频仍走 `VideoChannel` 自研帧 |
| 「无 SDP 信令」（survey:86） | `src/media/signaling.cpp` 1767 行，含 `a=fingerprint`/`a=setup`/`a=ice-ufrag`（`signaling.hpp` 头部示例） | 已有 SDP 子集；指纹是**占位随机值**（`signaling.cpp:228`），不是真实证书指纹 |

> 结论：旧报告的「❌ 全无」应被替换为「有骨架、缺标准合规与互操作」。v1 的差距矩阵按此口径写。

---

## 9. 术语

| 术语 | 含义 |
|---|---|
| candidate | ICE 候选（host/srflx/prflx/relay），见 RFC 8445 §5.1.1 |
| checklist | 候选对检查列表，见 RFC 8445 §6.1.2 |
| nomination | 提名：控制方指定哪一对用于正式传输，见 RFC 8445 §8 |
| srflx / prflx | server-reflexive / peer-reflexive 候选 |
| TURN allocation | 中继分配，见 RFC 8656 §6 |
| DTLS-SRTP | 用 DTLS 握手导出 SRTP 密钥，见 RFC 5764 |
| ROC | rollover counter，SRTP 包索引高位，见 RFC 3711 §3.3.1 |
| jitter buffer | 抖动缓冲，按到达抖动调整交付延迟 |
| 本项目 | 特指真树 `/UserData/CodexWorkSpace/Go2cpp`，不是 E: 旧副本 |

---

## 10. 更新记录

| 日期 | 版本 | 变更 |
|---|---|---|
| 2026-11-12 | v1 | 建档；写入 README + 01/02/03 三份；核验 28 个 libwebrtc 源文件与 8 个 RFC 文本；纠正旧报告 6 条过时结论 |
