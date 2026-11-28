# WebRTC 等价实现 · 最小端到端 Demo 设计

> 大任务 2 / P0。真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `8c109f3`（T2-1）。
> 产物：`examples/webrtc_min/`（demo）、`tests/webrtc_e2e/`（测试）。目标「先跑通，再逐步替换」。

## 1. 范围与边界

- 两个命令行进程（`--role=offerer|answerer`），在 127.0.0.1 上建立会话，单向传输 1 秒 PCM。
- **复用**：`p2p::Candidate`（host 候选文本格式）、`media::DtlsTransport`（libssl DTLS 1.2 后端）、
  `media::SrtpSession`（AES128_CM_HMAC_SHA1_80）、`media::SrtpReplayWindow`/`SrtpRocState`、
  `media::ParseCompound`/`EncodeNackRtcp`。
- **简化/占位**：ICE 连通性检查（跳过 STUN Binding，TODO T2-2）、SRTCP（RTCP 明文走 UDP，TODO T2-3）、
  GCC（固定码率 + 丢包观测，TODO T2-4）。**DTLS 已不占位**：真实 DTLS 1.2 握手 + RFC 5764
  密钥导出（2026-11-28，T2-1 的 `src/media/dtls_openssl.cpp`）。

## 2. 信令（最小 JSON over TCP，一行一条）

offerer 监听 `127.0.0.1:PORT`；answerer 主动连接。消息只含扁平字符串字段：

```json
{"type":"offer","ufrag":"ab12cd34","pwd":"...","fingerprint":"sha-256 00:11:..."}
{"type":"answer","ufrag":"...","pwd":"...","fingerprint":"sha-256 ..."}
{"type":"candidate","candidate":"cand 1 1 udp 2130706431 127.0.0.1 54321 typ host"}
{"type":"end-of-candidates"}
```

- `candidate` 行由 `p2p::Candidate::ToLine()` 生成、`Candidate::Parse()` 解析，与 P2P 模块文本格式字节一致。
- `ufrag/pwd/fingerprint` 打印用于关联日志；简化版不参与 ICE 认证（TODO(T2-2)）。
- 顺序：offerer 发出 `offer → candidate → end` 后读 3 行；answerer 读到 offer 后发
  `answer → candidate → end` 再读 2 行。全双工、无嵌套，不会死锁。
- DTLS 完成后再交换一行 `{"type":"dtls-ready","key":"<前 8 字节 hex>"}` 作为 barrier：保证
  server 也已完成握手才开媒体，同时让两端对导出的密钥做 `memcmp` 自检（demo-only，
  生产信令只传「是否就绪」、不传密钥材料）。

## 3. ICE（host only）

- 每端 UDP `bind 127.0.0.1:0`，`getsockname` 得到端口 → `Candidate{kHost}`，`ComputeCandidatePriority` 补优先级。
- 交换候选后直接向该五元组收发；**不做** STUN Binding/提名，`[ice] connected` 表示候选已就绪。
- TODO(T2-2)：接入 `p2p::P2PChannel` 做真实检查、角色冲突与迁移。

## 4. 媒体格式

- 8 kHz / 16-bit LE / 单声道 PCM，440 Hz 正弦，幅度 12000；20 ms/帧 = 160 样本 = 320 字节。
- RTP 头手写 12 字节（V=2、PT=96、seq 递增、timestamp += 160、SSRC 固定 0x5EED1234）。
- demo 1 秒 = 50 帧；e2e 测试 10 帧 = 200 ms。
- 接收端逐字节比对 `payload == GenerateSineFrame(index)`，并计算 MSE（期望 0）。

## 5. SRTP 密钥来源（真实 DTLS 1.2 + RFC 5764，2026-11-28）

- **握手**：`media::DtlsTransport`（`src/media/dtls_openssl.cpp`，libssl + memory BIO）在已打通的
  UDP 媒体五元组上跑 DTLS 1.2；offerer = `a=setup:active`（DTLS client）、answerer =
  `a=setup:passive`（server），cipher suite `PSK-AES128-GCM-SHA256`。
- **凭据**：PSK 模式（`DtlsConfig.psk`，RFC 4279/5489）：identity 固定 `go2cpp-webrtc-min`，
  key 取 `--psk` 字符串的原始字节（默认 `go2cpp-webrtc-min-psk-v1`）。握手失败/超时即判失败，
  **不存在**静默回退到 HMAC 派生或全零密钥的路径。
- **导出**：握手完成后 `ExportKeyingMaterial("EXTRACTOR-dtls_srtp", 无 context, 60 字节)`；
  按 RFC 5764 §4.2 切成 client_key(16) → server_key(16) → client_salt(14) → server_salt(14)，
  段长按 `media::SrtpMasterKeyBytes/SaltBytes(profile)` 计算，不硬编码 60。
- **安装**：offerer 发 client_write、收 server_write；answerer 相反，分别装进两个 `SrtpSession`。
- **自检**：两端把导出材料前 8 字节 hex 经 TCP（`dtls-ready` barrier）交换并 `memcmp`，
  不一致直接判失败；`[dtls]` 日志打印 client-key/server-key/client-salt/server-salt 前 8 字节。
  demo 实测两端均为 `4a9075247fb98274…`（逐字节相同）。

## 6. SRTP 数据面

- 发送：`Protect(rtp, roc, seq)` → UDP；接收：`SrtpRocState::EstimateIndex/Commit` + `Unprotect`，
  认证通过后 `SrtpReplayWindow::Accept`，重复/过旧计入 `replay_rejected`。
- 认证失败计入 `srtp_failures`，**不**更新 ROC/窗口（避免伪造序号拖走状态）。
- UDP 载荷按字节分发：DTLS 记录（`content_type ∈ 20..25` 且 `version == 0xFE**`）交给
  `DtlsTransport::Receive`（消化握手后残留重传，不计入 SRTP 失败）；`byte1 >= 200` 视作 RTCP；
  其余视作 SRTP。

## 7. RTCP 反馈（最小）

- **PLI**：12 字节裸块（V=2/FMT=2/PT=205/length=2/sender_ssrc/media_ssrc；FMT=1 是 NACK）。接收端收齐后发一次；
  发送端 `ParseCompound` 识别后打印「已响应（音频用重发最后一帧模拟）」。
- **NACK**：接收端发现 seq 缺口时调 `media::EncodeNackRtcp` 发丢失列表；发送端解析 `NackPacket`
  并从帧缓存重传（seq/timestamp 不变），计入 `retransmits`。
- 简化：RTCP 不走 SRTCP 加密（TODO(T2-3)：复用 `SrtcpSession`）。

## 8. 拥塞控制

- 固定码率 128 kbps（8 kHz × 16 bit），20 ms 定速发送，不做 pacer。
- 丢包观测：`loss_ratio = 缺失帧 / 期望帧`；收到 NACK 后若比率 >10% 打印
  `[cc] degrade target 128000 -> 64000 bps`（仅观测，PCM 采样率不变）。TODO(T2-4)：接 `GccController`。

## 9. 状态打印（demo 每步一行）

`[signal]` → `[ice]` → `[dtls]`（握手开始/完成/密钥 hex/对端 memcmp）→ `[srtp]`（profile 与收发方向）→ `[media]`（sent/received/decoded/MSE）→ `[rtcp]`（PLI/NACK/重传）→ `[cc]`（码率/丢包率）。

## 10. 测试与变异

- `tests/webrtc_e2e/test_min_e2e.cpp`：同进程双线程，各自 TCP 信令 + UDP DTLS/SRTP；
  10 帧全收、逐字节一致、MSE=0，并断言两端 `dtls_connected` / 导出的 key-first8 相同。
- 附加用例：`drop=2` 模拟丢包 → NACK → 重传后仍 10/10（验证反馈环）。
- 变异（红）：answerer `--psk=wrong-psk` → 双方 `dtls handshake timeout after 3000ms`、
  `dtls: connected=0`、0 帧、exit=1。还原（绿）：默认 PSK → demo 50/50、e2e 10/10。
- 当前数字：`ctest -R webrtc` 1/1 passed（3.5 s）；`webrtc_e2e` **38 checks / 0 failures**
  （占位版为 17 checks，新增 DTLS 连接与密钥一致性断言）。
