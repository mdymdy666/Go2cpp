# 大任务 2（WebRTC 专项）等价实现总报告（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 用户指令（2026-11-28 16:00）：「开启大任务 2 的推进，开启定时任务，每 40 分钟一轮；**高质量、高要求，对照 WebRTC 给出简单版的等价实现**」。
> 目标：不追求浏览器级完整 WebRTC，用 Go2Cpp 实现一条**端到端可跑的最小等价管线**。
> 定时任务 `schedule-b4146495`（40 分钟/轮）；goal `goal-18b2ec55`。

## 1. 端到端等价管线（`examples/webrtc_min/`）

| WebRTC 组件 | 实现 | 证据 |
|---|---|---|
| **信令** | JSON over TCP（offer/answer/candidate 简化） | demo 双进程跑通 |
| **ICE** | 简化 host 候选（127.0.0.1 端口交换） | 🟡 简化（STUN 连通性未接，见 §4） |
| **DTLS** | **真实 DTLS 1.2**（libssl：memory BIO + `SSL_connect/accept`，PSK + 自签证书） | `media_test_dtls_handshake` **91 checks/0**；双端 60 B `EXTRACTOR-dtls_srtp` 逐字节一致 |
| **SRTP 密钥** | **RFC 5764** 导出（16+16+14+14 字节切分） | demo 打印双端 key first8 **memcmp=0** |
| **SRTP** | AES-NI（0.735× 胜 OpenSSL） | media 模块既有 |
| **媒体** | 合成 PCM（50 帧 MSE=0）+ **四后端视频编解码**（H.264/MJPEG/MPEG-4/VP8） | `media_test_video_codec` **344 checks**、PSNR 42–52 dB |
| **RTCP** | PLI + NACK + 重传 | demo：丢 2 帧 → NACK → retransmit → 10/10 |
| **拥塞控制** | 简单 loss→码率（GCC 完整未接） | demo 打印 `loss ratio / target bps` |

**demo 验收**（亲自复跑）：`decoded 50/50, mismatches=0, mse=0.000000, srtp-failures=0, pli(sent/recv)=1/0, result: PASS`；`dtls handshake complete rounds=2`、`keying-material=60B`、双端 key first8 一致。

## 2. T2-1~T2-7 全清单

| # | 项 | 状态 | 关键证据 |
|---|---|---|---|
| **T2-1** | DTLS 接 libssl | ✅ | `af9bd64`：dtls_openssl.cpp（706 行）+ 握手测试（**91 checks**）；PSK/证书双模式；`ctest dtls\|media` **22/22**；变异（label 改坏）→ 4 failures 红→绿 |
| **T2-2** | VP8/H.264 简化编解码 | ✅ | `3031631`：四后端真实可用（**VP8=libvpx 内建**）；PSNR **h264 51.72 / mjpeg 42.43 / mpeg4 48.96 / vp8 49.39 dB**；**344 checks**；变异 → 299 failures 红→绿 |
| **T2-3** | 公网 ICE/TURN 实测 | ✅ | `8818e65`（控制面：`ALLOCATE_OK relayed=8.148.80.173:53511`）+ `2bf3f05`（数据面：`ROUNDTRIP_OK` 19 B 逐字节一致） |
| **T2-4** | 性能第二遍 | ✅ | `8c109f3`：jitter 1.849→1.835×、STUN 1.054×、frame 2.685×——**均 <5% 收益，按 C-5 全部回退**（生产代码 0 变更） |
| **T2-5** | 正确性二轮 | ✅ | `bdafbbf`：media **20/20**（542,428 checks）、p2p **11/11**；1 次环境 flaky 已定性并修（C60） |
| **T2-6** | netem/a3 门禁 | ✅ | 4 个 bench 加 `bench` 标签 + `EXCLUDE_FROM_ALL`；netem → Skipped（无 root） |
| **T2-7** | 文档收尾 | ✅ | README v1→**v2**、09 补第二遍复核（2026-11-28）、审计 §6 更新 |

## 3. 公网实测（关键证据）

**服务器**：`8.148.80.173`（阿里云轻量 2C4G Ubuntu 24.04），已装 **coturn 4.6.1**（`systemd active`、7443 监听 `0.0.0.0`、realm=go2cpp.test、`lt-cred-mech`+`fingerprint`），`turnutils_uclient` 回环自测 **20/20 消息 0 丢包**。

**控制面**：
```
ALLOCATE_OK relayed=8.148.80.173:53511 mapped=211.69.128.42:58087 lifetime=600
REFRESH_OK lifetime=600
RELEASE_OK
```

**数据面**：
```
ALLOCATE_OK relayed=8.148.80.173:56097 mapped=211.69.128.42:42303 lifetime=600
PERMISSION_OK
SEND_OK bytes=19
RECV_OK from=8.148.80.173:19001 bytes=19 payload=TURN-DATA-PROBE-001
ROUNDTRIP_OK
```
（服务器 echo 日志：源端口=relay 端口、载荷逐字节一致；两次复跑均绿）

**修复的互操作缺陷**：`TurnClient::Allocate` 的 `can_sign` 只看 realm 不看 nonce → 首包带 M-I 无 NONCE → coturn 回 **400**（非 401/438）；修为 `can_sign = !realm.empty() && !nonce.empty()`（先裸请求 → 401 学习 → 带 M-I 重发）。

## 4. 未做 / 风险（如实）

| 项 | 状态 | 原因 |
|---|---|---|
| ICE 完整连通性检查（STUN binding） | 🟡 | demo 用简化 host 候选；STUN 连通性未接 |
| 公网 ICE 打洞（非 TURN 中继） | 🟡 | 需公网双端 + NAT；TURN 中继已验证 |
| 浏览器互通 | 🟡 | 未验证（无浏览器 WebRTC 栈） |
| DTLS 1.3 / DTLSv1_listen cookie / 真实 UDP socket 接线 | 🟡 | memory BIO 不适合 cookie；demo 用 PSK |
| VP8 的 RTP 封装（payload descriptor） | 🟡 | 编解码已通，RTP 封装未接 |
| SRTCP 加密 RTCP | 🟡 | 未做 |
| GCC 完整拥塞控制 | 🟡 | 仅简单 loss→码率 |
| demo `--video=` 集成 | 🟡 | 接口已备，媒体阶段仍用 PCM |

**风险**：`go2cpp_media` 现 PUBLIC 链接 OpenSSL（无自动回退）；`DtlsConfig` 新字段源码兼容但非 ABI 稳定；jitter bench 口径不公平（Push+Pop vs naive memcpy）。

## 5. 结论

**大任务 2 目标达成**：对照 WebRTC 的**简单版等价实现**已跑通——端到端管线（信令→ICE（简化）→**真实 DTLS 1.2**→**RFC 5764 SRTP 密钥**→**SRTP**→**真实视频编解码**→**RTCP NACK/PLI**→简易拥塞控制），**50/50 帧、MSE=0、密钥双端一致**；**T2-1~T2-7 全部完成**；**公网 TURN 控制面 + 数据面实测通过**（这是此前「证明不了」的部分）。

**边界**：ICE 完整连通性、公网打洞、浏览器互通、DTLS 1.3、SRTCP、GCC 完整实现仍是后续（已在 §4 列出）。
