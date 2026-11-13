# 08 · 差距汇总与最小实现计划（v4 收口）

> 真树：WSL `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 本文写作时 HEAD：`905965d`（`docs(longrun): L10 …`）。01–03 采集于 `699e96a`，04/05 于 `d3631b9`，06/07 于 `e61272e`。
> 行号有效性：本轮执行 `git diff --stat 699e96a..HEAD -- src include`，只动了
> `include/go2cpp/json/parser.hpp`、`include/go2cpp/json/view.hpp`、`include/go2cpp/platform/socket_compat.hpp`、
> `src/bento/net/link.cpp`、`src/bento/net/ws_server.cpp` 五个文件；**未触及本文引用的 p2p / media / bento(fec,crypto,channel,congestion,bwe_gcc) 文件**，
> 因此 02–07 的项目行号继续有效。`link.cpp` 有 16 行改动，03 §8.4 对它的行号引用统一降级为「待核实 U4」，本文不引用其行号。
> 本文只写文档：不改代码、不构建、不 commit。
>
> **完成状态（2026-11-13 回填）**：G1–G15 已多数落地（G5 `8858f76`、G7+G9 `245c6b5`、G8 `d9ae709`、G15 `94c74fa` 等）。本文是计划快照：§1 矩阵仅就地回填 S8/R5 两行，其余「无/未实现」行是写作时（HEAD `905965d`）状态，引用前请按 `git log` 与 `docs/longrun/` 复核。

---

## 0. 本文件怎么用

### 0.1 三段式结构

| 段 | 章节 | 回答的问题 |
|---|---|---|
| 盘点 | §1 总表 + §2 依赖 DAG | 七个能力域各差什么？谁阻塞谁？ |
| 计划 | §3 最小实现清单（G1–G15） | 先做哪 15 件事？每件的文件、验收、工作量、依赖 |
| 落地 | §4 工业库对照 + §5 公网 tunnel 联调 + §6 里程碑 + §7 风险 | 照谁写？在哪验证？怎么分批交付？ |

### 0.2 证据分级（本文强制）

| 级别 | 定义 | 在本文中的写法 |
|---|---|---|
| **A** | 01–07 已给出、且本轮在真树 `grep -n` / `sed -n` 复核过的 `file:line` | 直接引用 |
| **B** | 01–07 已给出、本轮未逐行复核；但所在文件不在 `699e96a..HEAD` 的改动清单内 | 引用并标「B」 |
| **C** | 本轮无法核实的源码事实（未拉取、网络失败、权限不足） | 只写「待核实 U#」，**不写猜的文件名/函数名/行号** |

**硬规则**：§1 总表的「本项目现状」列只允许 A/B 级事实；C 级全部进 §8 的未核实清单。
工业库对照中的 QUIC 生态属于 C 级（本轮 `web_fetch` 失败、WSL `curl` 连不上 `raw.githubusercontent.com`），
因此只写**机制名**，不写 QUIC 的文件/函数/行号。

### 0.3 本轮行号复核记录（A 级证据的来源）

| 文件 | 复核到的行（`grep -n` 实测） |
|---|---|
| `src/media/signaling.cpp` | `GenerateUfrag`=218、`GeneratePwd`=222、`GenerateFingerprint`=226、`IsSetupCompatible`=294、`NegotiateAnswerSetup`=500、`a=ice-options:trickle`=852、`port==0` 判非法=874、`session_version=1`=1343、`bundle_mids.push_back`=1372、`ApplyCredentials` 内 ufrag/pwd=1323/1326、fingerprint=1329 |
| `src/p2p/stun_message.cpp` | `BuildBindingRequestWire`=619（函数体只写 SOFTWARE，`total = kStunHeaderSize + 4 + kSoftwarePadded`） |
| `include/go2cpp/p2p/stun_message.hpp` | `kStunAttributeUsername`=64、`kStunAttributeMessageIntegrity`=66（注释「只保留，不校验」） |
| `include/go2cpp/p2p/p2p_channel.hpp` | `P2PConfig`=123、`stun_servers`=127、`turn_server`=129、`check_interval`=137、`keepalive_interval`=145 |
| `src/p2p/p2p_channel.cpp` | `CollectLocalCandidatesLocked`=341、`Binding`=385、`base` 兜底=393、`SortEndpointsByRemotePriority` 调用=521、`RebindLocalSocket`=854、`EvaluateSwitchover`=1215、`MaybeSendKeepalive`=1327、`TryDirect`=1625、`SendCheckDirect`=1770、`SortEndpointsByRemotePriority` 定义=1609 |
| `src/p2p/candidate.cpp` | `ComputeCandidatePriority`=132、`MakeFoundation`=224 |
| `src/p2p/ice_pair.cpp` | `AddPair`=72、`DueProbeTargets`=226、`EvaluateLocked`=341 |
| `src/p2p/turn_client.cpp` | `Allocate`=203、`Refresh`=242、`SendTo`=298、`RecvFrom`=335 |
| `src/p2p/relay_protocol.hpp` | 文件头 :6 自述「这是**自定义协议**，不是 RFC 5766 TURN」 |
| `src/bento/net/crypto.cpp` | `AeadOpen`=1934、`WouldAccept`=2064、`Accept`=2082、`SealFrame`=2292 |
| `include/go2cpp/bento/net/crypto.hpp` | `kWindow = 64`=246 |
| `src/bento/net/channel.cpp` | `fec_adaptive` 解析=313、`TryFastRetransmit` 调用=817、定义=823、`FecEncoder::MaxPayloadFor`=2035、自适应采样=2101、`FecDecoder`=2306 |
| `include/go2cpp/bento/net/protocol.hpp` | SACK（`ack_seq`+`ack_bits` 窗口 32）=24/41/61、到达时间表=65、`kFlagRetransmit`=225 |
| `src/bento/net/bwe_gcc.cpp` | `Decrease`=417、`Increase`=429、`OnPacketFeedback`=475、`TargetBitrate`=505 |
| `src/bento/net/congestion.cpp` | `Pacer::Configure`=222、`SetRate`=230、`Refill`=252、`Consume`=270、`CanSend`=419、`RenoOnLoss`=722 |
| `src/media/jitter_buffer.cpp` | `Push`=88、`Pop`=175、`PopInternal`=183、`UpdateJitter`=302、`UpdateDepth`=335、`PushLate`=353 |
| `src/media/pipeline.cpp` | `SendNext`=145、`RebuildForLevel`=208、`MediaReceiver::Pump`=316、`PushToJitter`=393、`DecodeAndPresent`=367、`Present` 调用=386、`OnJitterChunk`=453 |
| `src/media/codec.hpp` | `class VideoEncoder`=99、`Encode`=111、`class VideoDecoder`=136、`Decode`=148 |
| `src/media/capture.hpp` | `class VideoSource`=40、`Capture`=51 |
| `src/media/frame.hpp` | `struct VideoFrame`=66、`frame_id`=72、`capture_ns`=73（**无** `rtp_timestamp`） |
| `src/media/transport.cpp` | `UdpVideoSender::SendFrame`=160、`UdpVideoReceiver::Pump`=203 |
| `src/media/audio.cpp` | `EncodeRtpHeader`=1930、`DecodeRtpHeader`=1938 |
| `src/media/render.cpp` | `CreateSdlRenderer`=278、`CreateHeadlessRenderer`=302 |

### 0.4 测试与构建命令（本文所有验收的统一前缀）

```bash
# 配置（README §四；媒体面需要 GO2CPP_WITH_MEDIA=ON，p2p 需要 GO2CPP_WITH_P2P=ON）
cmake -S . -B .build-bento-wsl -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MCP=ON -DMCP_BUILD_TESTS=ON \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_P2P=ON \
      -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_BUILD_OS_MONITOR_TESTS=OFF
cmake --build .build-bento-wsl --parallel
ctest --test-dir .build-bento-wsl -N | grep -E 'media_|p2p_test_'   # 先确认目标已注册

# 单项验收的通用形式
ctest --test-dir .build-bento-wsl -R '<name>' --output-on-failure
```

> 若 `ctest -N` 里没有 `media_*` / `p2p_test_*`，说明该构建目录没开 `GO2CPP_WITH_MEDIA`/`GO2CPP_WITH_P2P`；
> 本文的验收命令都以「目标已注册」为前提，**不把 0 tests 当成通过**。

---

## 1. 差距总表（50 条）

### 1.1 等级定义

| 等级 | 定义（按「能否与浏览器/coturn 建立一条可用媒体通道」判） | 数量 |
|---|---|---|
| **P0** | 缺失则**完全无法互通**，或是安全边界（明文/伪造检查包） | 16 |
| **P1** | 能通，但**不可靠/不可运维**：丢包不恢复、码率不闭环、扩展不可用、重放窗口不足 | 18 |
| **P2** | 体验与工程完备性：BUNDLE 语义、re-offer、多 sink、渲染线程、probe/padding | 16 |

### 1.2 按能力域统计

| 能力域 | P0 | P1 | P2 | 合计 |
|---|---:|---:|---:|---:|
| ICE / STUN / TURN | 4 | 4 | 2 | 10 |
| DTLS / SRTP | 6 | 3 | 0 | 9 |
| RTP / RTCP | 3 | 2 | 0 | 5 |
| NACK / FEC | 0 | 3 | 3 | 6 |
| jitter / pacer / GCC | 1 | 3 | 5 | 9 |
| SDP / 信令 | 2 | 1 | 3 | 6 |
| 媒体流水线 | 0 | 2 | 3 | 5 |
| **合计** | **16** | **18** | **16** | **50** |

### 1.3 总表

> 列说明：ID 前缀 = 能力域；「依据」= 01–07 的章节（本文所有「现状」都能在该章节找到同一 `file:line`）。

| ID | 域 | 机制 | 本项目现状（file:line，A/B 级） | 等级 | 依赖 | 依据 |
|---|---|---|---|---|---|---|
| I1 | ICE | host/srflx 收集与 base 语义 | `p2p_channel.cpp:341`（收集）、`:385`（Binding）、`:393`（base 用 mapped 兜底） | P1 | — | 02 §3.1/§3.2/§13 |
| I2 | ICE | foundation 去重（RFC 8445 §5.1.3） | `candidate.cpp:224`（FNV-1a）；`p2p_channel.cpp:341` 无去重 | P2 | I1 | 02 §3.4/§13 |
| I3 | ICE | pair priority（§6.1.2.3） | `p2p_channel.cpp:521`（调用）、`:1609`（定义，只按远端 priority） | P1 | I7 | 02 §4.3/§13 |
| I4 | ICE | checklist 状态机/剪枝 | `ice_pair.cpp:72`（AddPair）、`:226`（DueProbeTargets；四态、无剪枝） | P1 | I3 | 02 §5/§13 |
| I5 | ICE | 检查请求属性（USERNAME/M-I/PRIORITY/USE-CANDIDATE） | `stun_message.cpp:619`（只写 SOFTWARE）；`stun_message.hpp:64-66`（常量只保留） | **P0** | — | 02 §6.1/§13 |
| I6 | ICE | 事务 RTO/重传 | `p2p_channel.cpp:1628`（固定间隔整轮，无 per-id 退避） | P1 | I5 | 02 §6.3/§13 |
| I7 | ICE | 角色冲突/tie-breaker/487 | `p2p_channel.hpp:123`（P2PConfig 无 role/tie_breaker；02 §8 grep 0 命中） | **P0** | I5 | 02 §8/§13 |
| I8 | ICE | 提名（USE-CANDIDATE） | `p2p_channel.cpp:1625`（收到第一个 Success/Request 即 Establish） | **P0** | I5,I7 | 02 §7/§13 |
| I9 | ICE | 标准 TURN（Allocate/权限/ChannelBind） | `relay_protocol.hpp:6`（自述非 TURN）；`turn_client.cpp:203/298/335` | **P0** | I5 | 02 §9/§13 |
| I10 | ICE | ICE restart | `p2p_channel.cpp:854`（只换 socket，不动凭据/generation） | P2 | I7 | 02 §10/§13 |
| S1 | DTLS/SRTP | 证书与真实指纹 | `signaling.cpp:226`（随机占位）、`:1329`（写入每条 m=） | **P0** | — | 03 §3.2/§9 |
| S2 | DTLS/SRTP | DTLS 握手 | 无（03 §3.3；`crypto.cpp:2292` 是帧级 AEAD，不是 DTLS） | **P0** | S1 | 03 §3.3/§9 |
| S3 | DTLS/SRTP | `use_srtp` profile 协商 | 无（03 §4） | **P0** | S2 | 03 §4/§9 |
| S4 | DTLS/SRTP | `EXTRACTOR-dtls_srtp` 密钥导出 | 无（03 §5） | **P0** | S3 | 03 §5/§9 |
| S5 | DTLS/SRTP | SRTP AES-CM + HMAC-SHA1 | `crypto.cpp:2292`（ChaCha20-Poly1305 帧级，WebRTC profile 不含） | **P0** | S4 | 03 §6.2/§6.3/§9 |
| S6 | DTLS/SRTP | ROC / 48 位包索引 | 无（03 §6.1；项目只有 32 位帧序号） | **P0** | S5 | 03 §6.1/§9 |
| S7 | DTLS/SRTP | 重放窗口 | `crypto.hpp:246`（`kWindow = 64`；SRTP 典型 1024） | P1 | S5 | 03 §6.4/§9 |
| S8 | DTLS/SRTP | SRTCP E-flag | 已实现（G9，`245c6b5`；`srtcp.cpp` 388 行，03 §6.5）；`transport` 未接线 | P1 | R4,S5 | 03 §6.5/§9 |
| S9 | DTLS/SRTP | AES-GCM profile | 无（03 §6.2；`grep aes_gcm` 0 命中） | P1 | S5 | 03 §6.2/§9 |
| R1 | RTP/RTCP | RTP 视图/解析 | `audio.cpp:1938`（仅音频，且拒绝 P/X/CC≠0） | **P0** | — | 04 §1.1/§4.2 |
| R2 | RTP/RTCP | 视频 RTP 打包/分片 | `transport.cpp:160/203`（Bento 12B 帧头 + `frame_id`） | **P0** | R1 | 04 §1.1/§4.2 |
| R3 | RTP/RTCP | 头扩展（abs-send-time/transport-cc） | `signaling.cpp:1218`（忽略 `a=extmap`）；04 §4.2 | P1 | R1 | 04 §1.2/§4.2 |
| R4 | RTP/RTCP | RTCP 复合包 | 无（`grep rtcp` 仅 `signaling.cpp:1218` 注释） | **P0** | R1 | 04 §1.4/§4.2 |
| R5 | RTP/RTCP | 音频 4B 私有分片头 | 已去（G15，`94c74fa`）：默认标准 RTP 不再写；`AudioRtpPacketizer` 的 `kLegacyFragment` 仅供兼容旧对端模拟（`audio.hpp:464`） | P1 | R2 | 04 §4.1(a) |
| N1 | NACK/FEC | Generic NACK 编解码 | 无（04 §4.2） | P1 | R4 | 04 §2.1/§4.2 |
| N2 | NACK/FEC | 重传历史队列 | `channel.cpp:823`（可靠通道 `TryFastRetransmit`，非按 seq 的媒体历史） | P1 | N1 | 04 §2.3/§4.2 |
| N3 | NACK/FEC | RTT 驱动的 NACK 调度 | 无（04 §2.2；默认 100ms、10 次上限的机制不存在） | P1 | N1,N2 | 04 §2.2/§4.2 |
| N4 | NACK/FEC | RTX 独立 SSRC | 无（04 §4.2） | P2 | N1,N2 | 04 §2.3/§4.2 |
| N5 | NACK/FEC | FEC 保护视频流 | `channel.cpp:2035/2101`（FEC 只在 `ReliableChannel`） | P2 | R2 | 04 §3/§4.2 |
| N6 | NACK/FEC | FEC/NACK 去重 | 无（04 §3.4 的 `recovered_list_` 对应物不存在） | P2 | N1,N5 | 04 §3.4/§4.2 |
| J1 | jitter/pacer/GCC | 帧级重排/参考链 | `jitter_buffer.cpp:88/175`（包级环形数组，按 seq） | P1 | R2 | 05 §1.4/§4 |
| J2 | jitter/pacer/GCC | render_time 调度 | `jitter_buffer.cpp:175`（Pop 只按 seq，无 render_ts） | P2 | J1 | 05 §1.2/§4 |
| J3 | jitter/pacer/GCC | RTT 抖动过滤 | `congestion.cpp:439`（RtoMs 用 min_rtt 兜底，无独立滤波） | P2 | R4 | 05 §1.3/§4 |
| P1 | jitter/pacer/GCC | Pacer 时间预算/欠债 | `congestion.cpp:222/252/270`（字节 token bucket，无 NextSendTime） | P1 | — | 05 §2.4/§4 |
| P2 | jitter/pacer/GCC | probe cluster | 无（05 §4） | P2 | P1 | 05 §2.1/§4 |
| P3 | jitter/pacer/GCC | padding 生成 | 无（05 §4） | P2 | P1 | 05 §2.1/§4 |
| C1 | jitter/pacer/GCC | GCC 接线 | `bwe_gcc.cpp:475/505`（仅单测 `tests/net/test_bwe_gcc.cpp:23`，发送路径零调用） | **P0** | R3,P1 | 05 §3.4/§4 |
| C2 | jitter/pacer/GCC | TWCC 反馈 | `protocol.hpp:65`（私有「到达时间表」，不是 TWCC） | P1 | R4,C1 | 05 §2.3/§4 |
| C3 | jitter/pacer/GCC | 丢包兜底降速 | `congestion.cpp:722`（RenoOnLoss 仅可靠通道） | P2 | C1 | 05 §3.3/§4 |
| D1 | SDP/信令 | port=0 拒答 | `signaling.cpp:874`（`port == 0` 判非法） | P1 | — | 06 §2.2/§6 |
| D2 | SDP/信令 | re-offer/版本递增 | `signaling.cpp:1343`（`session_version = 1` 恒定） | P2 | D1 | 06 §2.2/§6 |
| D3 | SDP/信令 | BUNDLE 组语义 | `signaling.cpp:1372`（每个 mid 都进 BUNDLE） | P2 | D2 | 06 §3.3/§6 |
| D4 | SDP/信令 | ICE 凭据落地到 p2p | `signaling.cpp:1323/1326`（生成）+ `p2p_channel.hpp:123`（P2PConfig 无字段） | **P0** | I5 | 06 §4.1/§6 |
| D5 | SDP/信令 | trickle 候选归属 mid | `signaling.cpp:1293`（`IceCandidate::Parse`，结构无 `sdp_mid`） | P2 | D4 | 06 §5.3/§6 |
| D6 | SDP/信令 | 指纹绑定证书 | `signaling.cpp:1329`（写入占位值） | **P0** | S1 | 06 §4.2/§6 |
| M1 | 媒体流水线 | Source/Sink 抽象 | `capture.hpp:40/51`（只有 `Capture`，无 sink/wants） | P2 | — | 07 §1/§5 |
| M2 | 媒体流水线 | 编码帧类型/SetRates | `codec.hpp:111`（`Encode` 无帧类型、无 `SetRates`） | P1 | R2 | 07 §1/§5 |
| M3 | 媒体流水线 | 多 sink 分发 | `pipeline.cpp:386`（直接 `m_renderer->Present`） | P2 | M1 | 07 §3.2/§5 |
| M4 | 媒体流水线 | 渲染独立线程 | `pipeline.cpp:386`（pump 线程同步 Present） | P2 | M3 | 07 §3.2/§5 |
| M5 | 媒体流水线 | 帧容器 RTP 时间戳 | `frame.hpp:66/72/73`（只有 `frame_id`/`capture_ns`，无 rtp ts/rotation） | P1 | R1 | 07 §1/§5 |

### 1.4 读表要点

1. **P0 不是「加密最重要」**：16 个 P0 里 6 个在 DTLS/SRTP、4 个在 ICE、3 个在 RTP、1 个在 GCC、2 个在 SDP。
   任何一条缺失都让「浏览器能连上并看到画面」不成立，**没有单点捷径**。
2. **有骨架、缺合规**：I1/I2/I3 说明本项目 ICE 的候选层大体可用（公式与 RFC 一致），
   缺的是「认证 + 角色 + 提名 + pair 排序」这四个语义层；这四层都在 `p2p_channel` 内部，不需要换架构。
3. **两套传输不能混用**：`crypto.cpp` 的 ChaCha20-Poly1305 帧级 AEAD、`channel.cpp` 的 SACK/FEC、
   `congestion.cpp` 的 BBR/Reno 都是**可靠通道**的资产；WebRTC 要的是 SRTP/NACK-RTX/GCC。
   本文所有清单项都遵守「新路径加开关、旧路径不动」。

---

## 2. 依赖 DAG

```text
零依赖入口（可并行开工）：G1 RTP 视图 / G2 证书+指纹 / G3 ICE 凭据 / G4 SDP 语义

G1 ─┬─► G5 视频 RTP 打包 ──► G13 帧级 jitter
    ├─► G7 RTCP 复合包 + SRTCP ─┬─► G9 NACK + 历史 + 调度 ──► G12 RTX
    │                            └─► G14 GCC + TWCC + Pacer
    ├─► G15 音频去 4B 分片头
    └─► G14（读头扩展；G7 与 G1 两条输入都到 G14）

G2 ──► G6 DTLS + use_srtp ──► G8 密钥导出 + SRTP

G3 ─┬─► G10 角色 + 提名 + pair priority + checklist
    └─► G11 标准 TURN

G4 独立（只改 SDP 文本层）
```

**关键路径**：

| 路径 | 项 | 估算 |
|---|---|---|
| 加密主线 | G2 → G6 → G8 | M + L + L = **25 人日** |
| 媒体主线 | G1 → G5 → G13 | S + L + M = **17 人日**（G13 还等 G7） |
| ICE 主线 | G3 → G10 | M + M = **10 人日** |
| 恢复主线 | G1 → G7 → G9 → G12 | S + M + M + S = **16 人日** |

**并行建议**：3 人时，A 做 G1→G5/G13，B 做 G2→G6→G8，C 做 G3→G10 与 G4/G15；
G7/G9/G12/G14 在 A/B 空档插入。关键路径仍是加密主线（25 人日），所以**G2 必须第一天开工**。

---

## 3. 最小实现清单（G1–G15）

> 统一约定：
> - 「改动文件」只列新增/修改的**源码与 CMake**，不动 `docs/` 之外的文档；
> - 每项都要求「旧路径保留 + 新路径开关」，开关名在各项给出；
> - 验收命令基于 §0.4 的 `.build-bento-wsl`；新增测试目标需在对应 `cmake/Go2Cpp*.cmake` 注册；
> - 工作量为**单人估算**（S ≤ 2 人日、M 3–5 人日、L 7–10 人日），不含联调与返工。

### 3.1 清单速览

| 编号 | 目标 | 覆盖总表 ID | 依赖 | 工作量 |
|---|---|---|---|---|
| G1 | RTP 视图与音频兼容层 | R1 | — | S |
| G2 | 证书 + SHA-256 指纹 | S1,D6 | — | M |
| G3 | ufrag/pwd + MESSAGE-INTEGRITY + srflx base + RTO | I1,I5,I6,D4 | — | M |
| G4 | SDP 语义补齐（port=0/re-offer/BUNDLE/trickle mid） | D1,D2,D3,D5 | — | M |
| G5 | 视频 RTP 打包 + 头扩展 + 帧类型/时间戳 | R2,R3,M2,M5 | G1 | L |
| G6 | DTLS 传输 + use_srtp | S2,S3 | G2 | L |
| G7 | RTCP 复合包 + SRTCP | R4,S8 | G1 | M |
| G8 | 密钥导出 + SRTP（AES-CM/HMAC/ROC/重放/GCM） | S4,S5,S6,S7,S9 | G6 | L |
| G9 | NACK 编解码 + 重传历史 + RTT 调度 | N1,N2,N3 | G7 | M |
| G10 | 角色 + 提名 + pair priority + checklist | I3,I4,I7,I8 | G3 | M |
| G11 | 标准 TURN（Allocate/权限/ChannelBind） | I9 | G3 | L |
| G12 | RTX | N4 | G9 | S |
| G13 | 帧级 jitter/参考链/render_time | J1,J2 | G5 | M |
| G14 | GCC 接线 + TWCC + Pacer 预算 | C1,C2,C3,P1 | G7,G1 | M |
| G15 | 音频去 4B 私有分片头 | R5 | G1 | S |

**覆盖统计**：40 / 50 条。P0 **16/16 全覆盖**；P1 **18/18 全覆盖**；P2 覆盖 6 条（N4、J2、D2、D3、D5、C3）。
剩余 10 条 P2 进 §3 的 P2 backlog（I2、I10、N5、N6、J3、P2、P3、M1、M3、M4）。

---

### G1 · RTP 视图与音频兼容层（R1）

| 字段 | 内容 |
|---|---|
| **目标** | 新增 `RtpPacketView`：零拷贝解析 12B 固定头（V/P/X/CC/M/PT/seq/ts/ssrc）+ 扩展偏移 + payload 偏移；`DecodeRtpHeader` 改为基于它，旧 API 保持 |
| **改动文件** | 新增 `include/go2cpp/media/rtp_packet.hpp`、`src/media/rtp_packet.cpp`；改 `src/media/audio.cpp:1938`（转调）；改 `cmake/Go2CppMedia.cmake`（加源 + 测试目标） |
| **验收** | ① `ctest --test-dir .build-bento-wsl -R media_rtp_packet --output-on-failure`（新增）通过；② 断言：对 12 字节最小头返回 `payload_offset=12`；对 X=1 的包返回扩展长度且不越界；③ 随机 1000 条包「构造→解析→字段回读」全等；④ `ctest -R media_audio` 不回归 |
| **工作量 / 依赖** | S（约 2 人日）/ 无 |
| **依据** | 04 §1.1、04 §4.1(a)、01 §2.3 |
| **工业库对照** | libwebrtc `modules/rtp_rtcp/source/rtp_packet.cc::RtpPacket::ParseBuffer`:447；QUIC 生态「packet header parsing」**待核实 U1** |
| **不可照搬** | libwebrtc 的 `RtpPacket` 与 `RtpHeaderExtensionMap`、`RtpPacketToSend` 强绑定；本项目尚无 `a=extmap` 协商（R3），先做只读视图，不做发送侧改写 API |

### G2 · 证书 + SHA-256 指纹（S1、D6）

| 字段 | 内容 |
|---|---|
| **目标** | 用 OpenSSL 生成 P-256 自签证书（进程内 `EVP_PKEY`+`X509`），`X509_digest(EVP_sha256())` 得 32B 指纹；`GenerateFingerprint()` 不再随机，改为读当前身份证书；SDP 写入真实值 |
| **改动文件** | 新增 `include/go2cpp/media/dtls_identity.hpp`、`src/media/dtls_identity.cpp`；改 `src/media/signaling.cpp:226`（生成逻辑）、`:1329`（写入）；`cmake/Go2CppMedia.cmake` 链接 OpenSSL |
| **验收** | ① `ctest -R media_signaling` 通过；② 断言 SDP 的 `a=fingerprint:sha-256 AA:..` 与 `openssl x509 -in /tmp/id.pem -noout -fingerprint -sha256` 输出逐字节相等；③ 同一进程连续生成 100 次 SDP，指纹稳定（同一证书）；④ 证书/私钥落盘文件的权限为 0600（测试断言） |
| **工作量 / 依赖** | M（3–5 人日）/ 无 |
| **依据** | 03 §3.2、03 §8.6（HTTP/2 已有 OpenSSL 工程样本）、06 §4.2 |
| **工业库对照** | libwebrtc `p2p/base/dtls_transport.cc::SetRemoteFingerprint`:229 + `SetPeerCertificateDigest`:274；QUIC 生态「TLS 证书指纹」**待核实 U1** |
| **不可照搬** | libwebrtc 用 BoringSSL 的 `SSLIdentity` 管理私钥/证书链；本项目用系统 OpenSSL（`src/network/http2/tls_transport.cpp:17-19`），**不能**把 `keystore.cpp`（PSK 库，03 §8.3）当证书库复用 |

### G3 · ufrag/pwd + MESSAGE-INTEGRITY + srflx base + RTO（I1、I5、I6、D4）

| 字段 | 内容 |
|---|---|
| **目标** | ① `P2PConfig` 增 `ice_ufrag`/`ice_pwd`（由 SDP 注入）；② `BuildBindingRequestWire` 增 USERNAME（`remote_ufrag:local_ufrag`）+ MESSAGE-INTEGRITY（HMAC-SHA1，RFC 8489 §14.5）+ PRIORITY；③ 修 srflx 的 base（通配绑定时用首个本地地址，不用 mapped）；④ `PendingChecks` 加 per-transaction deadline/重传计数（RTO=max(500ms,Ta*N)） |
| **改动文件** | `include/go2cpp/p2p/p2p_channel.hpp:123`（字段）、`src/p2p/stun_message.cpp:619`（属性）、`src/p2p/stun_message.hpp:64-66`（校验/生成）、`src/p2p/p2p_channel.cpp:385/393/1628`（base + RTO）；`cmake/Go2CppP2P.cmake` 如新增 hmac 源 |
| **验收** | ① `ctest -R p2p_test_stun` 通过；② 断言请求属性顺序与长度：`USERNAME(0x0006)` → `PRIORITY` → `ICE-CONTROLLED`/`ICE-CONTROLLING` → `USE-CANDIDATE`（0x0025）→ `MESSAGE-INTEGRITY(0x0008)` → `FINGERPRINT`，且 M-I 覆盖它之前的全部属性（RFC 8489 §14.5：「M-I 之前的长度」）；③ 用固定 key+transaction 的已知 HMAC-SHA1 结果做单测（自算向量，不依赖外部文件）；④ 两个 `P2PChannel` 互发检查包，断言对端校验失败时丢弃（错误 key 场景） |
| **工作量 / 依赖** | M（3–5 人日）/ 无（但 D4 需与 G4 的 SDP 字段对齐） |
| **依据** | 02 §6.1/§6.3/§13、06 §4.1、`stun_message.hpp:65` 注释 |
| **工业库对照** | libwebrtc `p2p/base/stun_request.cc::StunRequestManager::Send`:55、`connection.cc::Ping`；QUIC 生态「packet protection / header protection」**待核实 U1** |
| **不可照搬** | libwebrtc 的 `StunRequest` 是「一个请求一个对象 + TaskQueue 定时器」；本项目 `PendingChecks` 是 map，**先加字段不换容器**，否则会牵动 `TryDirect` 的重发循环（`p2p_channel.cpp:1625`） |

### G4 · SDP 语义补齐（D1、D2、D3、D5）

| 字段 | 内容 |
|---|---|
| **目标** | ① 允许并生成 `m=... 0 ...`（拒答单路），`SetRemoteAnswer` 接受被拒段；② re-offer 时 `session_version++`，`CreateOffer` 允许 `kConnected`；③ BUNDLE 只在首段写 ufrag/pwd/fingerprint，成员段可省略；④ `IceCandidate` 增 `sdp_mid`，信令消息带 mid |
| **改动文件** | `src/media/signaling.cpp:874`（port=0 合法）、`:1343`（version）、`:1372`（bundle 生成策略）、`:1293`（candidate 解析）；`include/go2cpp/media/signaling.hpp`（`IceCandidate` 字段、`SignalingState`） |
| **验收** | ① `ctest -R media_signaling` 通过；② 新增断言：`SessionDescription` 能解析并回写 `m=video 0 UDP/TLS/RTP/SAVPF 96`；③ offer→answer 中 BUNDLE 组首段之外不出现 `a=ice-ufrag`；④ 连续两次 `CreateOffer` 的 `o=` 版本号 1→2；⑤ 带 `sdp_mid` 的 candidate 经 `SignalingMessage` 往返后 mid 不丢 |
| **工作量 / 依赖** | M（3–5 人日）/ 无 |
| **依据** | 06 §2.2/§3.3/§5.3/§6、RFC 3264 §8.2、RFC 8843 §7.3 |
| **工业库对照** | libwebrtc `pc/jsep_transport_controller.cc::ApplyDescription_n`:528/556（rejected 跳过）、`pc/sdp_offer_answer.cc:370-409`；QUIC 生态「stream multiplexing」**待核实 U1** |
| **不可照搬** | 本项目只有一条 `VideoChannel`，没有 per-m-line transport；BUNDLE 只能做**文本语义**，不能照搬 `MaybeCreateJsepTransport` 的 per-content transport 结构 |

### G5 · 视频 RTP 打包 + 头扩展 + 帧类型/时间戳（R2、R3、M2、M5）

| 字段 | 内容 |
|---|---|
| **目标** | ① 新增 `VideoRtpPacketizer`：把 `MediaHeader` 负载打成 RFC 3550 固定头 + 自有 delta 分片（首包 marker=false、末包 marker=true、seq 连续）；② 加 one-byte 头扩展（RFC 8285）先支持 abs-send-time；③ `VideoEncoder::Encode` 增帧类型入参，`MediaHeader` 增 90kHz RTP timestamp |
| **改动文件** | 新增 `include/go2cpp/media/rtp_packetizer.hpp`、`src/media/rtp_packetizer.cpp`；改 `src/media/transport.cpp:160`（发送路径，开关 `rtp_video=true`）；`include/go2cpp/media/codec.hpp:111`；`include/go2cpp/media/frame.hpp:66`（加 `rtp_timestamp`/`frame_type`） |
| **验收** | ① `ctest -R media_transport` 通过；② 115KB 关键帧 → 分片数 > 96（1200B/片）、seq 从 N 连续到 N+k、首包 marker=0、末包 marker=1；③ 抓包/hex dump 断言 12B 头字段（V=2、PT、SSRC）；④ 打开 abs-send-time 后扩展 ID 与 `a=extmap` 一致；⑤ 关闭开关时旧 Bento 路径字节级不变 |
| **工作量 / 依赖** | L（7–10 人日）/ G1 |
| **依据** | 04 §1.1/§1.2/§4.2、07 §1/§5、`ffmpeg_codec.cpp:35`（H.264 后端禁用） |
| **工业库对照** | libwebrtc `modules/rtp_rtcp/source/rtp_sender.cc::SendToNetwork`:490、`video/video_stream_encoder.cc::EncodeVideoFrame`:1609；QUIC 生态「packetization」**待核实 U1** |
| **不可照搬** | ① libwebrtc 的 `RtpPacketToSend` 依赖 pacing 队列与扩展 map，本项目 `UdpVideoSender` 保留；② H.264 FU-A（RFC 6184 §5.8）**本轮不做**，因为 `ffmpeg_codec.cpp:35` 的 H.264 后端直接返回 nullptr，先做自有 delta 负载的私有 PT（不可与浏览器互通，仅打通管线） |

### G6 · DTLS 传输 + use_srtp（S2、S3）

| 字段 | 内容 |
|---|---|
| **目标** | OpenSSL `DTLS_method()` 建客户端/服务端，`SSL_CTX_set_tlsext_use_srtp("SRTP_AES128_CM_SHA1_80:SRTP_AEAD_AES_128_GCM")`；BIO 挂现有 UDP socket；证书/指纹用 G2 |
| **改动文件** | 新增 `include/go2cpp/media/dtls_transport.hpp`、`src/media/dtls_transport.cpp`；改 `src/p2p/transport.cpp`（暴露 fd/BIO 适配，不改 `DatagramTransport` 接口）；`cmake/Go2CppMedia.cmake` |
| **验收** | ① 本机 `openssl s_server -dtls1_2 -use_srtp SRTP_AES128_CM_SHA1_80 -cert id.pem -key id.key` 与 `dtls_transport` 握手成功；② 断言 `SSL_get_selected_srtp_profile` 返回协商 profile；③ 指纹不匹配时握手后状态为 failed（不是静默成功）；④ `ctest -R media_signaling` 不回归 |
| **工作量 / 依赖** | L（7–10 人日）/ G2 |
| **依据** | 03 §3.3/§4/§9、03 §8.6、README §4.5（`web_fetch` 不可用时的替代证据） |
| **工业库对照** | libwebrtc `p2p/base/dtls_transport.cc::SetupDtls`:327、`rtc_base/openssl_stream_adapter.cc:1101`；QUIC 生态「TLS 1.3 handshake + packet protection」**待核实 U1** |
| **不可照搬** | libwebrtc 的 `DtlsTransport` 内含 `IceTransportInternal*`、与 ICE 同线程；本项目先做独立 DTLS transport，ICE 只提供已选中的 UDP socket，**不复制其线程/所有权模型**；另 `SSL_CTX_set_tlsext_use_srtp` 的可用性依赖 OpenSSL 编译选项（**待核实 U3**） |

### G7 · RTCP 复合包 + SRTCP（R4、S8）

| 字段 | 内容 |
|---|---|
| **目标** | 最小 RTCP 解析：SR/RR/SDES/BYE + 反馈块（NACK/PLI/FIR）分派，长度 %4 校验；SRTCP 先实现「解析 + E-flag 读取」，加密在 G8 |
| **改动文件** | 新增 `include/go2cpp/media/rtcp_packet.hpp`、`src/media/rtcp_packet.cpp`；改 `src/media/transport.cpp:203`（按 PT 分流 RTP/RTCP）；`cmake/Go2CppMedia.cmake` |
| **验收** | ① `ctest -R media_rtcp`（新增）通过；② 用 RFC 5761 的示例复合包（04 §5 指定）解析出 2 个块，断言 `length % 4 == 0`；③ 非法长度返回错误而不是越界；④ `ctest -R media_transport` 不回归 |
| **工作量 / 依赖** | M（3–5 人日）/ G1 |
| **依据** | 04 §1.4/§4.2、RFC 3550 §6.4 |
| **工业库对照** | libwebrtc `modules/rtp_rtcp/source/rtcp_receiver.cc::ParseCompoundPacket`:428、`rtcp_sender.cc::SendRTCP`:649；QUIC 生态「ACK frame」**待核实 U1** |
| **不可照搬** | libwebrtc 的 `RTCPReceiver` 与 `ModuleRtpRtcpImpl`/`RtpRtcpObserver` 强绑定，接收线程直接回调发送模块；本项目先做**纯函数解析器**，分派留给 `transport` 的 pump，避免引入第二套线程 |

### G8 · 密钥导出 + SRTP（S4、S5、S6、S7、S9）

| 字段 | 内容 |
|---|---|
| **目标** | ① `SSL_export_keying_material("EXTRACTOR-dtls_srtp")` 取 `2*(key+salt)`，按 RFC 5764 §4.2 切分 client/server key+salt；② SRTP AES-CM-128 + HMAC-SHA1-80；③ 48 位索引与 ROC 推断；④ 重放窗口 1024 且允许已认证重传；⑤ AES-GCM profile（可选第二阶段） |
| **改动文件** | 新增 `include/go2cpp/media/srtp_session.hpp`、`src/media/srtp_session.cpp`；改 `src/media/transport.cpp`（收发保护点）；`cmake/Go2CppMedia.cmake` 链接 OpenSSL `libcrypto` |
| **验收** | ① 加密→解密往返 10^6 包无差异；② seq 65535→0 时 ROC 递增 1，乱序包不破坏索引；③ 重放同包被拒，但「NACK 重传的已认证包」被放行；④ 两端导出的 client/server key 交叉相等（测试断言）；⑤ RFC 3711 附录 B 向量（**待核实 U9**）在拿到后作为额外用例 |
| **工作量 / 依赖** | L（7–10 人日）/ G6 |
| **依据** | 03 §5/§6.1/§6.2/§6.3/§6.4/§9、RFC 3711 §3.3.1/§4.2.1、RFC 7714 §8 |
| **工业库对照** | libwebrtc `pc/srtp_session.cc::DoSetKey`:263 / `ProtectRtp`:76、`pc/srtp_transport.cc::ProtectRtp`:376、`policy.window_size = 1024`（`:291`）；QUIC 生态「AEAD packet protection」**待核实 U1** |
| **不可照搬** | libsrtp 的 `srtp_rdbx`/`srtp_crypto_policy_set_*` 是库内部状态；本项目若自研 ROC/窗口，**不能**把自研索引塞进 libsrtp 再读回（03 §6.1 的 `rdbx` 是唯一真源）；先只做 AES-CM，GCM 作为可选 profile |

### G9 · NACK 编解码 + 重传历史 + RTT 调度（N1、N2、N3）

| 字段 | 内容 |
|---|---|
| **目标** | ① RFC 4585 §6.2.1 的 PID+BLP 编解码（连续丢失 >17 拆多个 FCI）；② `PacketHistory{seq→(payload,tx_time)}` 环形缓存（容量=2×RTT 包数）；③ 重问间隔 = max(RTT, 100ms)，指数退避，10 次上限；④ FEC 已恢复的 seq 跳过 |
| **改动文件** | 新增 `include/go2cpp/media/nack.hpp`、`src/media/nack.cpp`；改 `src/media/transport.cpp`（发送缓存 + 接收侧缺包检测）；`cmake/Go2CppMedia.cmake` |
| **验收** | ① `ctest -R media_nack`（新增）通过；② 构造 seq=101 缺失、100/102 已到 → 生成 NACK(PID=101, BLP 对应位)；③ 连续缺失 20 个 → 至少 2 个 FCI；④ 1000 包回放，历史命中率 ≥99%；⑤ 同一 seq 第 11 次不再请求 |
| **工作量 / 依赖** | M（3–5 人日）/ G7 |
| **依据** | 04 §2.1/§2.2/§2.3/§4.2 |
| **工业库对照** | libwebrtc `rtcp_packet/nack.cc:54/86`、`modules/video_coding/deprecated/nack_module.cc:295-335`、`rtp_packet_history.cc:122/171`；QUIC 生态「loss detection（packet/time threshold）」**待核实 U1** |
| **不可照搬** | `DEPRECATED_NackModule` 依赖 `Clock`/`TaskQueue` 与 `RtpVideoStreamReceiver` 的每包回调；本项目用现有 pump tick（`pipeline.cpp:316`），**不引入 TaskQueue**，重问调度放在 `transport` 的 `OnTimer` |

### G10 · 角色 + 提名 + pair priority + checklist（I3、I4、I7、I8）

| 字段 | 内容 |
|---|---|
| **目标** | ① `P2PConfig` 增 `ice_role`（controlling/controlled）与 `tie_breaker`（64-bit）；② 检查请求带 ICE-CONTROLLED/ICE-CONTROLLING，冲突回 487 并按 tie-breaker 修复；③ pair priority 用 RFC 8445 §6.1.2.3 公式替换 `SortEndpointsByRemotePriority`；④ controlling 方对 selected pair 带 USE-CANDIDATE；⑤ checklist 四态扩展为 Frozen/Waiting/In-Progress/Succeeded/Failed 并加低优先级剪枝 |
| **改动文件** | `include/go2cpp/p2p/p2p_channel.hpp:123`（role/tie_breaker）；`src/p2p/p2p_channel.cpp:521/1609`（排序）、`ice_pair.cpp:72`（状态机）；`src/p2p/stun_message.cpp`（属性） |
| **验收** | ① `ctest -R p2p_test_stun`、`p2p_test_ice_switchover` 通过；② 两个 `P2PChannel` 都设 CONTROLLING → 一个转 CONTROLLED（02 §14 第 2 条）；③ pair priority 四组边界值（G=D、G>D、D>G、0）单测；④ 抓包断言 selected pair 的检查包带 `0x0025`（USE-CANDIDATE）；⑤ 双方 `SelectedPairRemote()` 一致（02 §14 第 3 条） |
| **工作量 / 依赖** | M（3–5 人日）/ G3 |
| **依据** | 02 §4.3/§5/§7/§8/§13、RFC 8445 §6.1.2.3/§7.1.3/§8.1.1 |
| **工业库对照** | libwebrtc `basic_ice_controller.cc::GetUseCandidateAttr`:791、`CompareConnectionCandidates`:649、`PruneConnections`:754、`P2PTransportChannel::PingConnection`:2046；QUIC 生态「connection migration / path validation」**待核实 U1** |
| **不可照搬** | libwebrtc 的 REGULAR nomination 在 `GetUseCandidateAttr` 里是 **TODO 未实现**（02 §7），不能照抄「REGULAR 可用」的假设；本项目先实现 aggressive（带 USE-CANDIDATE）即可，semi-aggressive 留 P2 |
| **属性取舍（实现现状）** | **不做 ROLE-CONFLICT（0x802B）**：该 type 已被既有的 RESPONSE-ORIGIN 占用（`include/go2cpp/p2p/stun_message.hpp:21-24`、`kStunAttributeResponseOrigin = 0x802BU`），同一 type 不能复用；冲突修复按 RFC 8445 §7.3.1.1 用 **487（Role Conflict）错误响应**完成——`src/p2p/p2p_channel.cpp:1677` 写 487，`src/p2p/ice_pair.cpp:349` 的 `IcePairController::OnPeerRole` 裁决切换方向。 |

### G11 · 标准 TURN（I9）

| 字段 | 内容 |
|---|---|
| **目标** | 按 RFC 8656 实现 Allocate（含 401 + REALM/NONCE + MESSAGE-INTEGRITY）、CreatePermission、ChannelBind、ChannelData；旧 G2TR（`relay_protocol.*`）保留为 fallback，按配置二选一 |
| **改动文件** | 新增 `include/go2cpp/p2p/turn_rfc.hpp`、`src/p2p/turn_rfc.cpp`；改 `src/p2p/turn_client.cpp:203/242/298/335`（按协议分派）；`cmake/Go2CppP2P.cmake` |
| **验收** | ① `ctest -R p2p_test_relay_refresh` 保旧行为；② 与 coturn 互通：Allocate 成功、CreatePermission 后 Send/Data 往返（需 coturn，**待核实 U2**）；③ 抓包断言 401 挑战后重发带 M-I；④ ChannelBind 成功后数据走 4B ChannelData 头（而非 SendIndication） |
| **工作量 / 依赖** | L（7–10 人日）/ G3 |
| **依据** | 02 §9/§13、03 §4（`relay_protocol.hpp:6` 自述非 TURN）、RFC 8656 §6/§9/§10/§12 |
| **工业库对照** | libwebrtc `p2p/base/turn_port.cc::OnAllocateSuccess`:863、`OnAllocateError`:881、`CreateOrRefreshEntry`:1215、`TurnCreatePermissionRequest::Prepare`:1645、`TurnChannelBindRequest::Prepare`:1717；QUIC 生态无 TURN 对应物 |
| **不可照搬** | ① G2TR 的 16B 固定头与 TURN 的 TLV 属性不兼容，**不能混在一条 allocation 里**；② libwebrtc `TurnPort` 与 `PortAllocator`/`Port` 生命周期绑定，本项目先做独立 client，候选收集仍由 `p2p_channel.cpp:400` 调用 |

### G12 · RTX（N4）

| 字段 | 内容 |
|---|---|
| **目标** | 重传包走独立 SSRC + PT，载荷 = 2B OSN + 原 RTP 包；原媒体 SSRC 的 seq 空间不被污染；SDP 输出 `a=rtpmap:<pt> rtx/90000` + `a=fmtp:<pt> apt=<orig>` |
| **改动文件** | `src/media/nack.cpp`（RTX 封装）、`src/media/transport.cpp`（独立 SSRC/端口）、`src/media/signaling.cpp`（rtx 行） |
| **验收** | ① 抓包断言重传包 SSRC ≠ 媒体 SSRC，OSN=原 seq；② 接收侧按 OSN 还原后与原包字节相等；③ SDP 的 rtx `apt=` 指向正确 PT；④ 关闭 RTX 时行为回落到「同 SSRC 重传」 |
| **工作量 / 依赖** | S（2 人日）/ G9 |
| **依据** | 04 §2.3/§4.2、RFC 4588 §3/§4 |
| **工业库对照** | libwebrtc `rtp_sender.cc::SetRtxStatus`:269；QUIC 生态无 RTX（QUIC 用重传帧 + 连接级序号） |
| **不可照搬** | RTX 的 SDP 协商（`apt=`）必须与 G4 的 m= 行一起输出；单独加 RTX 而不加 SDP 会让对端把 RTX 包当未知 PT 丢弃 |

### G13 · 帧级 jitter/参考链/render_time（J1、J2）

| 字段 | 内容 |
|---|---|
| **目标** | 在现有 `JitterBuffer` 上加 `frame_id → {keyframe, deps[], render_ts}` 元数据：缺参考帧时等待，超过 deadline 跳帧；`Pop` 改为「依赖满足 + now >= render_ts」才出队 |
| **改动文件** | `include/go2cpp/media/jitter_buffer.hpp`、`src/media/jitter_buffer.cpp:88/175`、`src/media/pipeline.cpp:393/453`（块头带上帧元数据） |
| **验收** | ① `ctest -R media_jitter_buffer` 通过；② 3 帧 GOP（I-P-P）丢中间 P：等待 1 个 deadline 后跳帧，不输出坏参考链；③ 无丢包时输出顺序与时间戳不变；④ `ctest -R media_e2e` 不回归 |
| **工作量 / 依赖** | M（3–5 人日）/ G5 |
| **依据** | 05 §1.4/§4、07 §3.2 |
| **工业库对照** | libwebrtc `modules/video_coding/frame_buffer2.cc::InsertFrame`:403、`NextFrame`:78、`FindNextFrame`:136；QUIC 生态「stream reassembly」**待核实 U1** |
| **不可照搬** | libwebrtc 的参考链来自 codec 的 `FrameReference`（VP8/H264 的参考帧信息）；本项目 delta-I420 只有「关键帧/差分」两态（`codec.cpp:455` 工厂），先做两态依赖，**不要**伪造多参考帧 |

### G14 · GCC 接线 + TWCC + Pacer 预算（C1、C2、C3、P1）

| 字段 | 内容 |
|---|---|
| **目标** | ① `BweGcc::OnPacketFeedback` 接入发送路径；② `TargetBitrate()` 喂 `Pacer::SetRate`；③ `protocol.hpp:65` 的 `(seq,delta)` 映射成 `(send_ms,arrival_ms)`；④ Pacer 改 `IntervalBudget` 语义（允许欠债、`NextSendTime`）；⑤ 丢包率 >10% 时乘 0.85 兜底 |
| **改动文件** | `src/bento/net/channel.cpp`（发送循环，加开关 `gcc=true`）；`include/go2cpp/bento/net/protocol.hpp`（反馈字段）；`src/media/transport.cpp`（视频发送路径接 GCC）；`src/bento/net/congestion.cpp`（Pacer 预算，保留旧 token bucket 作为 fallback） |
| **验收** | ① `ctest -R bento_bwe_gcc` 通过；② 回放 1000 条轨迹（05 §4 建议），断言 `TargetBitrate()` 在 2 个数量级内收敛且不振荡；③ 手动注入 10% 丢包，断言 target 下降 ≥15%；④ 开关关闭时旧 pacing 行为字节级不变 |
| **工作量 / 依赖** | M（3–5 人日）/ G7、G1 |
| **依据** | 05 §2.3/§2.4/§3.4/§4 |
| **工业库对照** | libwebrtc `goog_cc_network_control.cc::MaybeTriggerOnNetworkChanged`:615、`pacing_controller.cc::ProcessPackets`:400、`interval_budget.cc:38/49`；QUIC 生态「congestion control（NewReno/CUBIC/BBR，RFC 9002）」**待核实 U1** |
| **不可照搬** | libwebrtc 的 `NetworkControlUpdate` 同时含 `target_rate`/`pacing_rate`/`padding_rate`/probe 结果；本项目先只接 `target_rate`，probe/padding 留 backlog（P2/P3），**不要**一次把 pacer 换成完整 `PacingController` |
| **线格式（实现现状）** | TWCC 按 **draft-holmer-rmcat-transport-wide-cc-extensions-01** 实现：PT=205、FMT=15（`include/go2cpp/media/twcc.hpp:64-67` 的 `kTwccRtcpPayloadType`/`kTwccRtcpFeedbackFormat`），反馈为 `base sequence + status count + reference time + chunks + recv deltas`。**与 RFC 8888 最终版 CCFB 不兼容**：RFC 8888 同为 PT=205，但用 FMT=11、2 字节/包的 metric block（`twcc.hpp:18-27` 已显式标注差异），两者不能互解析；实际实现走 `twcc.hpp` 的 TWCC 头扩展/反馈，不经过 `protocol.hpp:65` 的私有到达时间表。 |

### G15 · 音频去 4B 私有分片头（R5）

| 字段 | 内容 |
|---|---|
| **目标** | 去掉 `audio.hpp:424` 的 `[u16 frag_index][u16 frag_total]`，改用 RTP 标准分片/单包（取决于音频编码帧大小）；旧格式可读但新发送不再写 |
| **改动文件** | `src/media/audio.cpp:1930/1958`、`include/go2cpp/media/audio.hpp:424`（保留常量做兼容读取） |
| **验收** | ① `ctest -R media_audio` 通过；② 抓包断言 RTP payload 首字节不是旧分片头（用已知编码器输出比对）；③ 旧格式包仍可解码（向后兼容用例）；④ 超过单包上限的大音频帧分片后能重组 |
| **工作量 / 依赖** | S（2 人日）/ G1 |
| **依据** | 04 §4.1(a)、`audio.hpp:424` |
| **工业库对照** | libwebrtc 音频打包器本轮**未拉取**（待核实 U1），04 §4.1 只核对了 `audio.cpp:1930` 的标准 12B 头；QUIC 生态无音频打包对应物 |
| **不可照搬** | 不能顺手把音频编码器换成 Opus：本项目音频编码格式**待核实 U10**，先只改封装，不改编码 |

### P2 backlog（10 条，不阻塞互通）

| ID | 机制 | 为什么可以后置 | 触发条件 |
|---|---|---|---|
| I2 | foundation/候选去重 | 冗余候选只浪费检查包，不影响连通 | 候选数 >16 或检查包超预算时 |
| I10 | ICE restart | 现有「重建 P2PChannel」可临时替代 | 需要滚动换凭据/换网不重连时 |
| N5 | FEC 接视频 | NACK 先覆盖低丢包场景 | 丢包 >10% 或 RTT >200ms |
| N6 | FEC/NACK 去重 | 两者未并存，暂无重复请求 | N5/G9 同开时 |
| J3 | RTT 抖动过滤 | 现有 min_rtt 兜底可用 | 弱网抖动导致目标延迟抖 |
| P2 | probe cluster | 被动升码率可用，只是慢 | 需要快速探高带宽时 |
| P3 | padding 生成 | 低码率下 BWE 样本少，但可用 | 码率 <300kbps 时 |
| M1 | Source/Sink 抽象 | 单源单 sink 可用 | 需要多路采集/预览时 |
| M3 | 多 sink 分发 | 录制/转发需求未出现 | 需要一帧多消费时 |
| M4 | 渲染独立线程 | pump 同步 Present 在 30fps 下可接受 | 渲染阻塞收包（延迟 >50ms）时 |

---

## 4. 工业库对照（逐项）

> **证据口径**：libwebrtc 列是 01–07 已核验的 `file:function:line`（A 级）；
> QUIC 生态列是 **C 级**（本轮 `web_fetch` 失败、WSL `curl` 连不上 GitHub，见 §8 U1），
> 只写机制名，**不写文件/函数/行号**，避免编造。

| 项 | libwebrtc（A 级） | QUIC 生态对照（C 级，待核实 U1） | 不可照搬的点 |
|---|---|---|---|
| G1 | `rtp_packet.cc::RtpPacket::ParseBuffer`:447 | packet header parsing | `RtpPacket` 绑定扩展 map / `RtpPacketToSend`；本项目先只读 |
| G2 | `dtls_transport.cc::SetRemoteFingerprint`:229、`SetPeerCertificateDigest`:274 | TLS 证书与指纹校验 | BoringSSL `SSLIdentity` vs OpenSSL `X509` 生命周期；keystore 不是证书库 |
| G3 | `stun_request.cc::Send`:55、`connection.cc::Ping` | packet/header protection | `StunRequest` 对象 + TaskQueue 定时器；本项目 `PendingChecks` map 不换 |
| G4 | `jsep_transport_controller.cc:528/556/644`、`sdp_offer_answer.cc:370-409` | stream multiplexing（QUIC stream vs BUNDLE m-line） | 本项目无 per-m-line transport，BUNDLE 只做文本语义 |
| G5 | `rtp_sender.cc::SendToNetwork`:490、`video_stream_encoder.cc::EncodeVideoFrame`:1609 | packetization / frame packing | `RtpPacketToSend` + pacing 队列；H.264 FU-A 暂缓（`ffmpeg_codec.cpp:35`） |
| G6 | `dtls_transport.cc::SetupDtls`:327、`openssl_stream_adapter.cc:1101` | TLS 1.3 handshake | DTLS 与 ICE 同线程/所有权模型；先做独立 transport |
| G7 | `rtcp_receiver.cc::ParseCompoundPacket`:428、`rtcp_sender.cc::SendRTCP`:649 | ACK frame | `RTCPReceiver` 与 `ModuleRtpRtcpImpl` 强绑定；先做纯函数解析 |
| G8 | `srtp_session.cc::DoSetKey`:263、`ProtectRtp`:76、`srtp_transport.cc::ProtectRtp`:376 | AEAD packet protection | libsrtp `rdbx`/`srtp_crypto_policy_set_*` 是唯一真源，不能自研索引再塞回 |
| G9 | `nack.cc:54/86`、`nack_module.cc:295-335`、`rtp_packet_history.cc:122/171` | loss detection（packet/time threshold） | `DEPRECATED_NackModule` 依赖 TaskQueue/Clock；本项目用 pump tick |
| G10 | `basic_ice_controller.cc::GetUseCandidateAttr`:791、`CompareConnectionCandidates`:649、`PruneConnections`:754 | connection migration / path validation | REGULAR nomination 在 libwebrtc 是 TODO；先 aggressive |
| G11 | `turn_port.cc::OnAllocateSuccess`:863、`CreateOrRefreshEntry`:1215、`TurnCreatePermissionRequest::Prepare`:1645 | 无 TURN 对应物 | G2TR 16B 头不能与 TURN TLV 混用；双栈并存 |
| G12 | `rtp_sender.cc::SetRtxStatus`:269 | 无 RTX（QUIC 用连接级重传） | RTX 必须配 SDP `apt=`，否则对端丢弃 |
| G13 | `frame_buffer2.cc::InsertFrame`:403、`NextFrame`:78 | stream reassembly（按 offset，非参考链） | 参考链来自 codec；本项目只有两态，不伪造多参考帧 |
| G14 | `goog_cc_network_control.cc:615`、`pacing_controller.cc:400`、`interval_budget.cc:38/49` | congestion control（NewReno/CUBIC/BBR，RFC 9002） | `NetworkControlUpdate` 含 probe/padding 全套；先只接 target_rate |
| G15 | `audio.cpp:1930`（本项目，不是 libwebrtc）；libwebrtc 音频打包**未拉取** | 无对应物 | 不能顺手换 Opus（音频编码格式待核实 U10） |

### 4.1 三条横向结论

1. **libwebrtc 的可复用的是「状态机与公式」，不是「对象图」**：候选优先级、pair priority、NACK 的 RTT 退避、GCC 的三段式都能一行一行抄；
   但 `Port`/`Connection`/`DtlsTransport`/`RtpRtcp` 的对象所有权与线程模型是 libwebrtc 自己的，本项目照抄会推翻现有 `p2p_channel`/`pipeline`。
2. **QUIC 只能借「思路」**：QUIC 的丢包检测、ACK 帧、连接迁移、AEAD 保护都是**单连接、流复用**语义；
   WebRTC 是**多候选对、SSRC 多流、RTCP 反馈**语义。QUIC 没有 NACK/RTX/FEC/TURN，`不可照搬` 是结构性的，不是细节。
3. **本项目已有的可靠通道资产（SACK/FEC/BBR）不能直接搬到媒体面**：它们假设「有 ACK、可重传、追求吞吐」，
   而媒体面假设「无 ACK（只有 RTCP 反馈）、可丢帧、追求低延迟」——05 §3.4 的分界线必须保留。

---

## 5. 与公网环境（82.157.147.127:7443/8443 tunnel）的联调

### 5.1 端点能力（A 级事实）

| 端点 | 协议/用途 | 能力 | 证据 |
|---|---|---|---|
| `82.157.147.127:7443` | tunnel 控制端口，自定义 `TUNL` over **TCP** | 承载 `HELLO/OPEN/DATA/CLOSE` 等控制帧；**不转发 UDP** | `include/go2cpp/tunnel/protocol.hpp:1-40`、`docs/longrun/50-public-endpoints.md:13` |
| `82.157.147.127:8443` | tunnel 公网 **HTTP** 前端 + 状态页 | 路径前缀路由；路径模式强制 `Connection: close`；子域名模式可 keep-alive | `include/go2cpp/tunnel/server.hpp:1-30`、`src/tunnel/server.cpp:221` |
| 鉴权 | token `MyShop2026` | 缺 token → `server requires --token` | `scripts/shop/start-all.sh:19`、`docs/longrun/50-public-endpoints.md:17` |
| WebSocket | **不支持** | `src/tunnel` / `include/go2cpp/tunnel` 中 `Upgrade`/`websocket`/`101` 0 命中 | 本轮 `grep -rn` 实测 |

**关键限制**：`docs/longrun/50-public-endpoints.md:65` 明确写「8443 是 tunnel 的 HTTP 前端，**不是通用反向代理**；
WebRTC 的 UDP 中继需要另起服务」。因此 tunnel **不能**替代 ICE/TURN，也不能承载 DTLS/SRTP 的 UDP 媒体面。

### 5.2 可验证矩阵

| 项 | tunnel 能验证 | 验证方式 | 不能验证 |
|---|---|---|---|
| G1 | **间接** | 把 RTP 抓包/hex 样本放公网端点，拉回本地跑 `media_rtp_packet` 解析；只证明样本完整 | 实时收包 |
| G2 | **可**（信令面） | SDP 经 8443 往返，断言 `a=fingerprint` 长度/格式；证书本身本地 `openssl` 校验 | DTLS 握手 |
| G3 | 不可 | — | STUN 是 UDP；除非 VPS 另起 `stun_server`（U2） |
| G4 | **可**（文本面） | offer/answer/port=0/trickle candidate 经 HTTP POST 往返，断言字段 | 媒体协商后的实际传输 |
| G5 | 不可 | — | 视频 RTP over UDP |
| G6 | 不可 | — | DTLS over UDP |
| G7 | 不可 | — | RTCP 实时往返 |
| G8 | 不可 | — | SRTP 保护 |
| G9 | 不可 | — | NACK 往返时延 |
| G10 | 不可 | — | ICE 检查/提名 |
| G11 | 不可 | — | TURN 的 UDP 中继（tunnel 不是 TURN） |
| G12 | 不可 | — | RTX 实时重传 |
| G13 | **间接** | jitter 轨迹 JSON 经 8443 上传/下载，本地回放 | 实时抖动 |
| G14 | **间接** | 1000 条 TWCC 轨迹经 8443 往返，本地回放 | 实时 GCC 闭环 |
| G15 | **间接** | 音频 RTP dump 经 8443 往返，本地解码比对 | 实时音频 |

**可直接用 tunnel 验证的只有 G2/G4 的「信令/文本面」**；其余要么是间接（离线向量），要么完全不可（UDP 媒体面）。

### 5.3 联调脚本（可直接跑，注意清场）

```bash
# 0) 前置：本机 HTTP 服务 + tunnel-client（50-public-endpoints.md §2 已实测通过）
python3 -m http.server 18081 --bind 127.0.0.1 &
SUB="l$(date +%H%M%S)"
.build-bento-wsl/tunnel-client \
  --server 82.157.147.127:7443 --local 18081 --subdomain "$SUB" --token MyShop2026 &
sleep 2
curl -sS -o /dev/null -w '%{http_code}\n' "http://82.157.147.127:8443/$SUB/"

# 1) G2/G4：SDP 文本经公网往返。注意：步骤 0 的静态 server 不支持 POST，
#    这里需要一个支持 POST 的本机 signaling mock（15 行 Python handler 即可，本文不实现）；
#    若只用静态 server，则把 offer.sdp 放进 18081 根目录、用 GET 取回，只验证文本完整性。
curl -sS -X POST --data-binary @/tmp/offer.sdp \
  "http://82.157.147.127:8443/$SUB/sdp/offer" -o /tmp/answer.sdp
grep -c '^a=fingerprint:sha-256 ' /tmp/answer.sdp    # 期望 1（BUNDLE 首段）
grep -c '^m=video 0 ' /tmp/answer.sdp               # 拒答场景期望 1

# 2) G1/G13/G14/G15：离线向量往返（同样需要 POST mock；只验证公网文件完整性）
curl -sS -X POST --data-binary @/tmp/rtp_samples.bin \
  "http://82.157.147.127:8443/$SUB/vectors/rtp" -o /tmp/rtp_samples.roundtrip.bin
cmp /tmp/rtp_samples.bin /tmp/rtp_samples.roundtrip.bin

# 3) 媒体面：留在本地 loopback（tunnel 不承载 UDP）
ctest --test-dir .build-bento-wsl -R 'media_e2e|media_transport|p2p_test_p2p' --output-on-failure

# 4) 清场（50-public-endpoints.md:68）
pkill -f 'tunnel-client --server 82.157.147.127'
pkill -f 'http.server 18081'
ss -ltn | grep -E '18081|7443' || true
```

### 5.4 若要真实验证 ICE/TURN（需要额外条件）

| 步骤 | 命令/动作 | 前置 |
|---|---|---|
| 1 | 在 VPS 起 `stun_server`（`src/p2p/stun_server.cpp`）监听 3478/udp | VPS shell 权限（U2） |
| 2 | 在 VPS 起 `turn_server`（`src/p2p/turn_server.cpp`）或 coturn，监听 3478/udp + relay 端口段 | U2 + 安全组放行（U11） |
| 3 | 本机 `P2PConfig.stun_servers = {82.157.147.127:3478}`、`turn_server = {82.157.147.127:3478}`（`p2p_channel.hpp:127/129`） | 步骤 1/2 |
| 4 | `ctest -R p2p_test_stun`；抓包看 srflx 候选来自 VPS 的 XOR-MAPPED-ADDRESS | 步骤 3 |
| 5 | `ctest -R p2p_test_relay_refresh`；抓包看 TURN Allocate/Refresh | 步骤 2 |

> 上述步骤**未在本文执行**，VPS 权限与 UDP 端口均**待核实 U2/U11**；在拿到权限前，§5.2 的「不可」项只能用本地 loopback/模拟 NAT（`tests/p2p/mock_nat.hpp`）验证。

---

## 6. 里程碑与退出标准

| 里程碑 | 内容 | 退出标准（可跑） |
|---|---|---|
| **M0 前置** | 确认构建开关与测试注册；确认 OpenSSL `use_srtp` 可用（U3） | `ctest -N \| grep -E 'media_\|p2p_test_'` 非空；`openssl version` 记录；编译探针通过 |
| **M1 P0 媒体面** | G1、G5、G7、G15 | `ctest -R 'media_rtp_packet\|media_transport\|media_rtcp\|media_audio'` 全过；115KB 帧分片断言通过 |
| **M2 P0 加密面** | G2、G6、G8 | `openssl s_server -dtls1_2 -use_srtp ...` 握手成功；10^6 包 SRTP 往返；指纹与证书相等 |
| **M3 P0 ICE 面** | G3、G10 | `ctest -R 'p2p_test_stun\|p2p_test_ice_switchover'` 全过；角色冲突/提名断言通过 |
| **M4 P0 中继** | G11 | coturn 互通（U2）；Allocate/CreatePermission/ChannelData 抓包断言 |
| **M5 P1** | G9、G12、G13、G14、G4 | `ctest -R 'media_nack\|media_jitter_buffer\|bento_bwe_gcc\|media_signaling'` 全过；丢包场景 NACK 触发率/恢复率达标 |
| **M6 收口** | 全量回归 | `ctest --test-dir .build-bento-wsl --output-on-failure` 无**新增**失败（与 M0 基线对比，逐项记录） |

**里程碑排序理由**：M1/M2/M3 是三条独立的关键路径，可并行；M4 依赖 M3 的 G3；M5 依赖 M1/M2 的产物。
M6 必须与 M0 的 `ctest` 结果逐项 diff，禁止用「全绿」掩盖原本就失败的用例。

---

## 7. 风险与回滚

| 风险 | 触发 | 缓解 | 回滚 |
|---|---|---|---|
| 新路径污染旧路径 | G5/G14 动 `transport.cpp`/`channel.cpp` | 全部加配置开关，默认 `false`；旧分支保留 | 关开关即回旧行为 |
| OpenSSL 版本不支持 `use_srtp`（U3） | G6 编译/链接失败 | M0 先做编译探针；必要时自带 `libsrtp2`（03 §10 备选） | 保留 G8 的纯算法实现，DTLS 后置 |
| DTLS/SRTP 与明文 p2p 共存冲突 | 同一 socket 同时收明文/密文 | 按端口或首字节分流；开关控制 | 关 SRTP 回明文，ICE 不受影响 |
| GCC 接线后延迟变差 | G14 的 pacing 改动 | 先只接 `target_rate`，保留 token bucket fallback；用 `media_e2e` 延迟/吞吐对比 | 关 `gcc` 开关 |
| RTX 与 SDP 不同步 | G12 单独上线 | 验收强制「SDP rtx apt 与包一致」 | 关 RTX 回同 SSRC 重传 |
| 测试目标未注册导致「0 tests 通过」 | M0 未检查 | 每项验收前先 `ctest -N \| grep <name>` | 重配 `-DGO2CPP_WITH_MEDIA=ON` 等 |
| 行号漂移 | 后续 HEAD 改动 p2p/media | 本文行号基线已注明；改代码后跑 `git diff --stat` 重核 | 以新 HEAD 的 `grep -n` 为准，更新 01–08 |

**回滚总原则**：本文 15 项全部是「新增文件 + 开关 + 旧路径保留」，没有一项要求删除或重写现有模块；
任何一项失败都可以只关开关，不影响其余项。

---

## 8. 未核实清单（11 项）

| # | 事项 | 影响 | 当前证据 | 核实方式 |
|---|---|---|---|---|
| **U1** | QUIC 生态的 `file:function` 对照 | §4 的 QUIC 列 | `web_fetch` 报 `TypeError: fetch failed`；WSL `curl` 连 `raw.githubusercontent.com:443` 失败（`curl: (7)`） | 在可访问 GitHub 的环境拉 quiche/google-quiche 的 recovery/connection 源文件，补 `文件:函数:行` |
| **U2** | VPS 上另起 STUN/TURN 的权限与部署方式 | G11、G3 的公网验证、§5.4 | 50-public-endpoints.md:61 只写「需在 VPS 上再起 STUN/TURN 或复用 tunnel」，未确认权限 | `ssh` 到 VPS 检查 `ss -lunp`、systemd/容器；确认能否监听 3478/udp |
| **U3** | OpenSSL `SSL_CTX_set_tlsext_use_srtp` 在本项目编译选项下可用 | G6 | 03 §8.6 明确写「可用性取决于编译选项，需要单独验证」 | 写 10 行编译探针，检查 `OPENSSL_NO_SRTP` 与函数符号 |
| **U4** | `link.cpp` 的行号（03 §8.4 的 `:3402/:3422/:2378/:1838`） | 03 §8.4、本文不引用 | `699e96a..HEAD` 改了 `link.cpp` 16 行 | `git diff 699e96a..HEAD -- src/bento/net/link.cpp` 后重 `grep -n` |
| **U5** | `video/capture/`、`video/adaptation/` 的 libwebrtc 实现 | M1/M2 对照 | 07 §7 已标「未拉取」 | 拉取后补「采集/适配」的 file:function |
| **U6** | `media/engine/fec_controller*`（自适应保护率） | N5 | 04 §3.4/§7 已标「未获取」 | 拉取后补保护率策略对照 |
| **U7** | `probe_controller.cc` 的具体行号 | P2 | 05 §6 记为「200 已下载，未引用行号」 | 本地 `grep -n` 后补 |
| **U8** | `video_receive_stream2.cc:713` 的 `frame_buffer_->NextFrame` 调用点 | J2 | 05 §6 标「未复核」 | 重拉该文件 `grep -n` |
| **U9** | RFC 3711 附录 B 的 SRTP 测试向量 | G8 | 03 §10 标「向量待补」 | 拉 `rfc3711.txt` 附录 B，抄成单测 |
| **U10** | 本项目音频编码格式（是否 Opus）与 4B 分片头去除的兼容性 | G15 | 04 §4.1 只核对 RTP 头，未核对编码器 | 读 `src/media/audio.cpp` 的编码器路径与 `audio.hpp` 的 `CodecKind` |
| **U11** | VPS 安全组是否放行 UDP 3478 与 relay 端口段 | G11、§5.4 | 未确认 | 云控制台/`nft list ruleset` 检查 |

> 统计：上表共 **11 项**（U1–U11）。这些均为 C 级事实，不进入 §1 总表。

---

## 9. 追溯索引（01–07 → 本文条目）

| 文档章节 | 覆盖的总表条目 |
|---|---|
| 01 §5（端到端差距矩阵） | I5、I8、R2、S5、J1、N1、M3 |
| 02 §13（ICE 差距矩阵） | I1–I10 |
| 03 §9（DTLS/SRTP 差距矩阵） | S1–S9 |
| 04 §5（RTP/RTCP/NACK/FEC 差距矩阵） | R1–R5、N1–N6 |
| 05 §4（jitter/pacer/GCC 差距矩阵） | J1–J3、P1–P3、C1–C3 |
| 06 §6（SDP/信令差距矩阵） | D1–D6 |
| 07 §5（媒体流水线差距矩阵） | M1–M5 |
| README §3.2c（v4 计划） | 本文 + 计划中的 `09-turn-relay-impl.md` |

---

## 10. 交付自检

| 检查项 | 要求 | 本文状态 |
|---|---|---|
| 行数 | ≥250 行 | 647 行（本轮 `wc -l` 实测） |
| 总表条目 | 覆盖七域，含现状/等级/依赖 | 50 条，7 域 |
| 清单项 | 10–15 项，含目标/文件/验收/工作量/依赖 | 15 项（G1–G15） |
| P0 覆盖 | 16/16 | ✅（G1/G2/G3/G5/G6/G7/G8/G10/G11/G14） |
| 工业库对照 | 每项 libwebrtc file:function + 不可照搬 | ✅；QUIC 标 U1 |
| 公网联调 | 指出哪些项可直接验证 | ✅ §5.2 |
| 新代码事实 | 禁止未验证 | 总表全部 A/B；C 级只在 §8 |
| 只改本文档 | `git status --short` 只出现本文件 | 交付时执行 |

---

## 11. 更新记录

| 日期 | 版本 | 变更 |
|---|---|---|
| 2026-11-12 | v4 | 汇总 01–07 差距矩阵（50 条）；给出 15 项按依赖排序的最小实现清单；补工业库对照（libwebrtc A 级 / QUIC C 级）；给出 82.157.147.127:7443/8443 tunnel 的可验证矩阵与联调脚本；列 11 项待核实 |

> 下一份：`09-turn-relay-impl.md`（README §3.2c 计划）——TURN 中继的最小实现路径，
> 本文 G11 已给依赖与验收，09 应展开「Allocate 状态机 / 权限表 / ChannelData 编码」的逐函数实现与抓包对照。
