# 03 · DTLS-SRTP：握手、密钥导出与 SRTP/SRTCP 保护

> 基线：libwebrtc `webrtc-sdk/webrtc@main`（2026-11-12 拉取，HTTP 200）
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `fa6d826`
> 引用约定见 [`README.md`](./README.md) §4。RFC 章节号来自本地 `rfc5764.txt` / `rfc3711.txt` / `rfc7714.txt` 的标题行核对。

---

## 1. 范围

本文件回答三个问题：

1. WebRTC 用什么握手、导出什么密钥（DTLS-SRTP，RFC 5764）；
2. 密钥怎么用于 RTP/RTCP 保护（SRTP/SRTCP，RFC 3711 + RFC 7714）；
3. 本项目的 `crypto.cpp` / `keystore.cpp` / `x25519.cpp` 现有能力与 WebRTC 要求差在哪一行。

不涉及 ICE（见 [`02-ice-stun-turn.md`](./02-ice-stun-turn.md)）与 RTP 打包（见 [`01-overview.md`](./01-overview.md)）。

标准清单：

| RFC | 主题 | 本地核对章节 |
|---|---|---|
| RFC 5764 | DTLS-SRTP：`use_srtp`、密钥导出、保护范围 | §3、§4.1、§4.1.2、§4.2、§4.3、§5.1 |
| RFC 3711 | SRTP/SRTCP：索引/ROC、重放、AES-CM、HMAC-SHA1、KDF | §3.3.1、§3.3.2、§3.4、§4.1.1、§4.2.1、§4.3.1、§8.1 |
| RFC 7714 | AES-GCM for SRTP/SRTCP | §5、§6、§8、§8.1、§8.4、§9、§9.1、§11 |
| RFC 9147 | DTLS 1.3（libwebrtc 通过 OpenSSL 的版本上限体现） | 未逐节拉取；正文只引用版本号，不引章节 |
| RFC 5705 | TLS exporter（RFC 5764 的密钥导出基础） | 由 RFC 5764 §4.2 引出，未单独拉取 |

---

## 2. 总览：从握手到首包

```text
  浏览器/对端                                    本端
      │  a=setup:actpass                             │
      │  a=fingerprint:sha-256 XX:..                 │
      │                                              │
      │ ──── DTLS ClientHello ──────────────────────►│  （use_srtp 扩展带 profile 列表）
      │ ◄─── ServerHello / Certificate / SKE ────────│  （证书公钥；本端用 a=fingerprint 校验）
      │ ──── ClientKeyExchange / CCS / Finished ────►│
      │ ◄─── CCS / Finished ─────────────────────────│  握手完成，协商出 SRTP profile
      │                                              │
      │        exporter("EXTRACTOR-dtls_srtp")       │  → 2*(key+salt)
      │        client_write_key/server_write_key     │
      │        client_write_salt/server_write_salt   │
      │                                              │
      │        按 DTLS 角色决定 send_key/recv_key     │
      │        SrtpSession::SetKey → libsrtp         │
      │                                              │
      │ ◄══════ SRTP（RTP 负载加密 + 头认证）════════►│
      │ ◄══════ SRTCP（含 E-flag 的 RTCP）══════════►│
```

---

## 3. DTLS 握手

### 3.1 角色（`a=setup`）

**RFC 5764** §3（Overview）与 §4.1：`use_srtp` 是 DTLS 扩展；DTLS 的 client/server 角色由 SDP `a=setup` 协商
（`active`/`passive`/`actpass`），**不是**由 ICE 的 controlling/controlled 决定。

**libwebrtc**：`p2p/base/dtls_transport.cc::DtlsTransport::SetupDtls`（:327）里
`dtls_->SetMode(rtc::SSL_MODE_DTLS)`（:342）、`SetMaxProtocolVersion(ssl_max_version_)`（:343）、`SetServerRole(*dtls_role_)`（:344）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/dtls_transport.cc`

**本项目**：`src/media/signaling.cpp:294`（`IsSetupCompatible`）与 `:500`（`NegotiateAnswerSetup`）只做 SDP 层的
`actpass/active/passive` 合法性判断；**没有**任何代码消费这个角色去启动 DTLS。

### 3.2 证书与指纹校验

**RFC 5764** §4.1：SDP `a=fingerprint` 携带证书指纹；握手完成后必须比对，否则拒绝。
（RFC 8489 §14.7 的 FINGERPRINT 是 STUN 消息完整性，不是证书指纹，二者不可混用。）

**libwebrtc**：
- `DtlsTransport::SetRemoteFingerprint`（:229）保存 `digest_alg` + `digest`，若 `dtls_` 已存在则调
  `dtls_->SetPeerCertificateDigest(...)`（:274）；
- 指纹不匹配时 `set_dtls_state(kFailed)`（:280），但**不**让 `SetRemoteDescription` 失败（`:281-285` 注释）；
- 对端证书链经 `GetRemoteSSLCertChain`（:306）暴露给上层；
- 指纹变化（renegotiation）会重建 DTLS 关联（:290-296）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/dtls_transport.cc`

**本项目**：`src/media/signaling.cpp:226`（`GenerateFingerprint`）生成的是**随机 32 字节的占位指纹**：

```cpp
std::string fingerprint = "sha-256 ";   // :229
std::uniform_int_distribution<int> distribution(0, 255);  // :228
```

即：本项目 SDP 里的 `a=fingerprint` 与任何真实证书无关，**不能用于校验**。这是「不能与浏览器互通」的直接原因之一。

### 3.3 握手消息与超时重传

**RFC 6347**（DTLS 1.2，未拉取正文）与 **RFC 9147**（DTLS 1.3）定义握手；重传由 DTLS 定时器驱动。

**libwebrtc**：`rtc_base/openssl_stream_adapter.cc` 里
`SSL_CTX_new(DTLS_method())`（:1022）、`SSL_CTX_set_min_proto_version(DTLS1_VERSION)`（:1032）、
`DTLSv1_set_initial_timeout_duration`（:882）、`DTLSv1_handle_timeout`（:837）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/rtc_base/openssl_stream_adapter.cc`

**本项目**：无 DTLS 实现，无握手定时器。Bento 的 `Hello/HelloAck` 是自定义两段式握手（`include/go2cpp/bento/net/crypto.hpp:110`），
没有 DTLS 的 cookie、分片、乱序重传、epoch 管理。

### 3.4 DTLS 1.3 的影响

**RFC 9147** 把 DTLS 1.3 的密钥调度改成 TLS 1.3 风格，`use_srtp` 仍在 ClientHello/EncryptedExtensions 中协商。
libwebrtc 通过 `SetMaxProtocolVersion` 控制（`openssl_stream_adapter.cc:1045/1051` 的 `DTLS1_2_VERSION` 分支）。
本项目如需实现，**必须**同时支持 1.2（浏览器兼容面最广）与 1.3。

---

## 4. `use_srtp` 扩展与保护配置

### 4.1 协商

**RFC 5764** §4.1（The use_srtp Extension）：ClientHello 带客户端支持的 protection profile 列表，
ServerHello 选一个；双方必须至少有一个共同 profile，否则握手失败（`no_srtp` 告警）。

**libwebrtc**：
- `rtc_base/openssl_stream_adapter.cc::SetDtlsSrtpCryptoSuites`（:462）把 profile 列表转成 OpenSSL 的 `srtp_ciphers_` 串；
- `SSL_CTX_set_tlsext_use_srtp(ctx, srtp_ciphers_.c_str())`（:1101）真正启用扩展；
- 握手后 `GetDtlsSrtpCryptoSuite`（:496）用 `SSL_get_selected_srtp_profile`（:502）取回选中的 profile。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/rtc_base/openssl_stream_adapter.cc`

### 4.2 保护配置（profile）

**RFC 5764** §4.1.2（SRTP Protection Profiles）：`SRTP_AES128_CM_HMAC_SHA1_80`、`_32`、`SRTP_AEAD_AES_128_GCM`、`SRTP_AEAD_AES_256_GCM`。

**libwebrtc**：`rtc_base/ssl_stream_adapter.cc::GetSrtpKeyAndSaltLengths`（:54）给出每种 profile 的 key/salt 长度：

| profile | key | salt | 依据 |
|---|---|---|---|
| `SRTP_AES128_CM_SHA1_32/80` | 16B | 14B | RFC 5764 §4.1.2（`:58-63` 注释） |
| `SRTP_AEAD_AES_128_GCM` | 16B | 12B | RFC 7714（`:65-69` 注释） |
| `SRTP_AEAD_AES_256_GCM` | 32B | 12B | RFC 7714（`:71-75` 注释） |

`IsGcmCryptoSuite`（:83）判断是否 GCM；名字常量在 `:22-25`。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/rtc_base/ssl_stream_adapter.cc`

**本项目**：无 `use_srtp`，无 profile 概念。`src/media/signaling.cpp` 的 SDP `m=` 行写的是 `UDP/TLS/RTP/SAVPF`（示例见 `signaling.hpp:23`），
但没有任何代码处理 SAVPF 的密钥材料。

---

## 5. 密钥导出

### 5.1 exporter

**RFC 5764** §4.2（Key Derivation）：用 TLS exporter（RFC 5705）导出 `2*(key_len + salt_len)` 字节，
exporter label 是 `"EXTRACTOR-dtls_srtp"`（本地核对 `rfc5764.txt:553`）。

**libwebrtc**：`pc/dtls_srtp_transport.cc::DtlsSrtpTransport::ExtractParams`（:204）：
1. `GetSrtpCryptoSuite` 取 profile（:213）；
2. `GetSrtpKeyAndSaltLengths` 取长度（:223）；
3. `ExportKeyingMaterial(kDtlsSrtpExporterLabel, NULL, 0, false, ...)`（:234）——注释明确 `RFC 5705 exporter using the RFC 5764 parameters`。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/dtls_srtp_transport.cc`

### 5.2 切分顺序

**RFC 5764** §4.2：导出的字节流依次是 client_write_key、server_write_key、client_write_salt、server_write_salt（各按长度）。
libwebrtc 的切分完全对应：`:246-252`（key_len × 2 + salt_len × 2，按 client key → server key → client salt → server salt）。

### 5.3 角色决定 send/recv

**RFC 5764** §4.2：DTLS client 用 client_write_* 发送，server 用 server_write_* 发送。

**libwebrtc**：`ExtractParams` 的 `:254-266`——`GetDtlsRole` 得到 `SSL_SERVER` 时 `send_key = server_write_key`，否则反之。
**本项目**：无。

---

## 6. SRTP / SRTCP 保护

### 6.1 包索引与 ROC

**RFC 3711** §3.3.1（Packet Index Determination, and ROC, s_l Update）：SRTP 索引 = 48 位 `(ROC << 16) | seq`，
接收端按 seq 滑窗与最高 seq 推断 ROC；乱序不能破坏 ROC 推断。

**libwebrtc**：`pc/srtp_session.cc:257-259`：

```cpp
*index = static_cast<int64_t>(rtc::NetworkToHost64(
    srtp_rdbx_get_packet_index(&stream->rtp_rdbx) << 16));
```

索引由 libsrtp 的 `rdbx`（replay database）维护，libwebrtc 只读出来给上层（用于统计/日志）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/srtp_session.cc`

**本项目**：SRTP 侧已实现 48 位索引与 ROC 推断（G8，`src/media/srtp.cpp` 的 `SrtpSession::Protect`，729 行）；重放窗口仍为 64（`srtp.hpp:106` 的 `kSrtpReplayWindowBits`）。Bento 可靠通道仍用 32 位帧序号（`crypto.cpp` 的 `seq`），两套索引互不复用。

### 6.2 加密

**RFC 3711** §4.1.1（AES in Counter Mode）：AES-CM 用 `(key, salt, SSRC, index)` 派生 counter；
**RFC 7714** §8（AES-GCM Processing for SRTP）：GCM 把 RTP 头作为 AAD，加密 payload 并生成 tag；§8.1 定义 IV 形成。

**libwebrtc**：`pc/srtp_session.cc::DoSetKey`（:263）调
`srtp_crypto_policy_set_from_profile_for_rtp/rtcp`（:272-275），由 libsrtp 按 profile 选择 AES-CM 或 AES-GCM；
`pc/srtp_transport.cc::ProtectRtp`（:376）→ `SrtpSession::ProtectRtp`（:76）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/srtp_transport.cc`

**本项目**：Bento 用 **ChaCha20-Poly1305（RFC 8439）**（`src/bento/net/crypto.cpp:2292` 的 `SealFrame`、
`AeadOpen`（:1934）），KDF 是 HChaCha20（`DeriveHandshakeKey`，:1964）。这是**帧级 AEAD**：
它加密的是「Bento 帧」，不是 RTP 包，也不保护 RTP 头/序号/SSRC。

**冲突点**：WebRTC 的 SRTP profile 里**没有 ChaCha20-Poly1305**（RFC 7714 只定义 AES-GCM；RFC 5764 只定义 AES-CM），
所以「把 Bento 的 AEAD 塞进 RTP」不能与浏览器互通。

### 6.3 认证

**RFC 3711** §4.2.1（HMAC-SHA1）：对 RTP 头 + 加密后的 payload 计算 HMAC-SHA1，截断到 80/32 位；
**RFC 7714** §5（Generic AEAD Processing）、§5.3（Handling of AEAD Authentication）：GCM 的 tag 同时承担认证，不再额外 HMAC。

**libwebrtc**：AES-CM profile 走 libsrtp 的 HMAC；GCM profile 走 AEAD tag，`DoSetKey` 的 `:299-301` 明确
「只有非 GCM 才启用 `EXTERNAL_HMAC_SHA1`」。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/srtp_session.cc`

**本项目**：Poly1305 一次性 MAC（`crypto.cpp:205` 起），无 HMAC-SHA1；`ConstantTimeEqual16`（`crypto.hpp:204`）做常量时间比较。

### 6.4 重放窗口

**RFC 3711** §3.3.2（Replay Protection）：接收端维护 64 位（或更大）窗口，仅接受窗口内未收到的 seq。

**libwebrtc**：`pc/srtp_session.cc:291` 显式设置 `policy.window_size = 1024;`（注释 `:290` 说要从 WSH 解析，暂固定 1024），
重放判定由 libsrtp 的 `rdbx` 完成；`policy.allow_repeat_tx = 1;`（:292）允许重传包（NACK 场景）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/srtp_session.cc`

**本项目**：`src/bento/net/crypto.cpp:2044`（`ReplayWindow::Reset`）、`:2064`（`WouldAccept`）、`:2082`（`Accept`），
窗口 **64 位**（`crypto.hpp:246`：`static constexpr std::uint32_t kWindow = 64;`），窗口外拒绝、窗口内位图去重。
**差距**：窗口只有 64，SRTP 典型 1024；且没有「重传包允许」策略（Bento 的重传帧会被判重放丢弃，除非上层另行处理）。

### 6.5 SRTCP

**RFC 3711** §3.4（Secure RTCP）：SRTCP 保护 RTCP 复合包；SRTCP 索引 = 31 位 SRTCP index，最高位是 E（encryption）flag，
E=1 表示 payload 加密、E=0 表示只认证。

**libwebrtc**：`pc/srtp_transport.cc::ProtectRtcp`（:398）→ `SrtpSession::ProtectRtcp`（:122）；SRTCP 的 E-flag 由 libsrtp 维护，
libwebrtc 不直接触碰。RTCP mux 开启时 RTCP 与 RTP 共用一条 DTLS-SRTP 传输（`pc/dtls_srtp_transport.cc:124-127` 的 `IsDtlsWritable`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/dtls_srtp_transport.cc`

**本项目**：RTCP 复合包与 SRTCP 均已实现（G7/G9，`245c6b5`）：`src/media/rtcp_packet.cpp`（598 行）提供 SR/RR/SDES/BYE + NACK/PLI/FIR 解析与 `length % 4` 校验，`src/media/srtcp.cpp`（388 行）提供 SRTCP 保护与 E-flag；当前未接 `transport.cpp` 收发路径。

---

## 7. 关键时序（DTLS-SRTP 建立）

```text
 ICE 已连通（p2p_transport_channel 选出 pair）
        │
        ▼
 DtlsTransport::SetupDtls()                    dtls_transport.cc:327
   ├─ SSLStreamAdapter::Create
   ├─ SetMode(SSL_MODE_DTLS)                   :342
   ├─ SetMaxProtocolVersion                    :343
   └─ SetServerRole(*dtls_role_)               :344
        │
        ▼
 DTLS 握手（ClientHello…Finished）
   ├─ use_srtp 协商 profile                     openssl_stream_adapter.cc:1101 / :496
   └─ 证书指纹比对（a=fingerprint）              p2p/base/dtls_transport.cc:274
        │
        ▼
 DtlsSrtpTransport::MaybeSetupDtlsSrtp()        dtls_srtp_transport.cc:134
   └─ SetupRtpDtlsSrtp()                        :146
        ├─ ExtractParams()                      :204
        │    ├─ GetSrtpCryptoSuite              :213
        │    ├─ GetSrtpKeyAndSaltLengths        :223
        │    └─ ExportKeyingMaterial("EXTRACTOR-dtls_srtp")  :234
        └─ SetRtpParams(send_key, recv_key)     :165
             └─ SrtpSession::SetKey             srtp_session.cc:331
                  └─ DoSetKey → srtp_create     :263 / :310
        │
        ▼
 首包：SrtpTransport::ProtectRtp() → SrtpSession::ProtectRtp()   srtp_transport.cc:376 / srtp_session.cc:76
```

---

## 8. 本项目对照

### 8.1 `src/bento/net/crypto.cpp`（2470 行）

已有：

| 能力 | 入口（行） | 说明 |
|---|---|---|
| ChaCha20 块函数/多路 SIMD | `:121`（`ChaCha20Permute`）、`:172`（`ChaCha20Permute4`） | RFC 8439 §2.3 |
| Poly1305 | `:205`（`Poly1305Ctx`，SIMD 分支另见 `:347`）、`:223`（`Poly1305Init`） | RFC 8439 §2.5 |
| AEAD 封装 | `SealFrame`（:2292）、`OpenFrame`（:2321）、`AeadOpen`（:1934） | 帧级，不是 RTP 包级 |
| HChaCha20 KDF | `DeriveHandshakeKey`（:1964） | 用于握手密钥派生 |
| 重放窗口 | `ReplayWindow`（:2044/:2064/:2082） | 64 位，见 §6.4 |
| CSPRNG | `SecureRandomBytes`（:1754） | `getrandom`/`/dev/urandom` 兜底 |

**本项目已补（G8/G9，`245c6b5` 等）**：AES-CM-128、HMAC-SHA1-80、48 位索引/ROC、SRTCP 保护与 E-flag（`src/media/srtp.cpp` 729 行、`src/media/srtcp.cpp` 388 行）。**仍缺**：AES-GCM、HKDF-SHA256、证书/X.509、DTLS 状态机。
证据：`grep -rni 'aes_gcm\|aes-gcm' src/ include/` **0 命中**；`grep -rni 'hkdf' src/ include/` **0 命中**。

### 8.2 `src/bento/net/x25519.cpp`

RFC 7748 的 X25519 已实现：`ScalarMult`（:203，Montgomery ladder）、`X25519ComputeSharedSecret`（:293，拒绝全零共享密钥）。
**但 WebRTC 的 DTLS 用的是 ECDHE（P-256 或 X25519，取决于 cipher suite）**；X25519 只是其中一个可选曲线，
证书签名仍需 ECDSA/RSA（本仓库无）。

### 8.3 `src/bento/net/keystore.cpp`（648 行）

| 能力 | 入口（行） | 与 WebRTC 的关系 |
|---|---|---|
| 多来源加载（字符串/env/文件） | `:394`/`:398`/`:411` | 只是 PSK 管理，不是 DTLS 证书库 |
| 常量时间比较 | `ConstantTimeEquals`（`keystore.hpp` 声明） | 可用于指纹比较，但指纹来源必须是真实证书 |
| 轮换过渡窗口（默认 5 分钟） | `:535`（`Rotate`） | SRTP 重放/重密钥不靠它；DTLS 重协商也不用它 |
| 只接受 16B/32B | `keystore.hpp:6` 注释 | 与 SRTP 的 key+salt 长度（16+14 / 16+12 / 32+12）不匹配 |

**结论**：`keystore` 是「应用层 PSK 仓库」，不是「DTLS 身份/证书仓库」。要接 WebRTC，需要新增
`SSLIdentity` 等价物（私钥 + 自签证书 + SHA-256 指纹），而不是复用 `keystore`。

### 8.4 `src/bento/net/link.cpp` / `peer_hub.cpp`

- Link 的握手：`link.cpp:3402`（`X25519GeneratePrivateKey`）、`:3422`（`X25519ComputeSharedSecret`）；
- 帧保护：`link.cpp:2378`（`SealFrame`）、`:1838`（`OpenFrame`）；
- PeerHub 同构：`peer_hub.cpp:1886`/`:2053`/`:690`；
- `link.cpp:240` 的 `psk_fingerprint[8]` 是**PSK 选择指纹**（8 字节），不是证书指纹——不要与 `a=fingerprint` 混淆。

### 8.5 `src/media/signaling.cpp` 的占位指纹

见 §3.2。`a=fingerprint` 字段存在，但值是随机数（`:229-237`）；`a=setup` 只做字符串协商（`:294`/`:500`）。
因此**即使将来补上 DTLS，现有 SDP 的指纹也必须替换为真实证书指纹**，否则对端一定校验失败。

### 8.6 已有的 OpenSSL（可复用性）

`src/network/http2/tls_transport.cpp`（784 行）已链接 OpenSSL，使用 `SSL_CTX_new`/`SSL_set_fd`/`X509` 等；
它是 **TLS**（HTTP/2），不是 DTLS，但提供了「在本项目里用 OpenSSL 做握手的工程样本」。
URL 说明：该文件属本项目，路径 `src/network/http2/tls_transport.cpp:152`（`SSL_set_fd` 回退路径）。
**注意**：它依赖系统 OpenSSL 头（`tls_transport.cpp:17-19`），而 libwebrtc 用 BoringSSL；两者 API 接近但
`SSL_CTX_set_tlsext_use_srtp` 的可用性取决于编译选项，需要单独验证。

---

## 9. 差距矩阵

| 机制 | libwebrtc 做法（文件:函数:行） | 本项目现状（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| DTLS 传输 | `dtls_transport.cc::SetupDtls`:327 | 无 | 无 DTLS 库/无状态机 | 用 OpenSSL `DTLS_method()` 建最小客户端/服务端（参考 `http2/tls_transport.cpp` 的 SSL_CTX 用法） |
| 证书与指纹 | `SetRemoteFingerprint`:229 + `SetPeerCertificateDigest`:274 | `signaling.cpp:229` 随机占位 | 无身份、无法校验 | 生成自签 P-256 证书，SHA-256 指纹写入 SDP，握手后用 `X509_digest` 比对 |
| `use_srtp` | `openssl_stream_adapter.cc:1101` + `:496` | 无 | 无 profile 协商 | `SSL_CTX_set_tlsext_use_srtp("SRTP_AES128_CM_SHA1_80:SRTP_AEAD_AES_128_GCM")` |
| 密钥导出 | `dtls_srtp_transport.cc::ExtractParams`:204，`:234` | 无 | 无 `EXTRACTOR-dtls_srtp` | `SSL_export_keying_material(ssl, out, 2*(k+s), "EXTRACTOR-dtls_srtp", NULL, 0, 0)` |
| 密钥安装 | `srtp_session.cc::SetKey`:331 / `DoSetKey`:263 | 无 | 无 SRTP session | 先用 libsrtp2 或自研 AES-CM 建 session |
| SRTP 加密 | `srtp_transport.cc::ProtectRtp`:376 | `srtp.cpp`（729 行，AES-CM-128，G8）；`transport.cpp` 未接线 | 包级 AES-CM 已实现，媒体路径未接 | 接 `transport.cpp` 的 RTP 收发保护点（IV = f(salt, SSRC, index)） |
| SRTP 认证 | libsrtp HMAC-SHA1（AES-CM profile） | `srtp.cpp` 的 HMAC-SHA1-80（G8）；Bento 另有 Poly1305（`crypto.cpp:205`） | 已实现 WebRTC profile；未接媒体路径 | 把 `SrtpSession::Protect` 接到 `transport.cpp` |
| ROC/索引 | `srtp_session.cc:257`（`rdbx` → index） | `srtp.cpp` 已实现 48 位索引/ROC（G8） | 已实现；`transport` 未接线 | 接 `transport.cpp`；用乱序/回绕用例验证 |
| 重放窗口 | `policy.window_size = 1024`（:291） | 64 位（`crypto.hpp:246`） | 窗口小、无重传放行 | 扩到 1024，并对「已认证的重传包」放行（配合 NACK） |
| SRTCP | `ProtectRtcp`:398 + E-flag（libsrtp） | `srtcp.cpp`（388 行，G9）；`rtcp_packet.cpp`（598 行，G7） | 包保护已实现；`transport` 未接线 | 接 `transport.cpp` 的 RTCP 分流（04 §5） |
| AES-GCM | `IsGcmCryptoSuite`:83，key/salt 16/12 或 32/12 | 无 AES | 无 GCM profile | 用 OpenSSL `EVP_aes_128_gcm` 实现 RFC 7714 §8 |
| 密钥管理 | `SSLIdentity`（`ssl_identity.cc`） | `keystore.cpp:394`（PSK 库） | 不是证书库 | 新增 `SSLIdentity` 等价物，不复用 keystore |

---

## 10. 最小复现路径（按依赖排序）

1. **证书 + 指纹**（最小闭环）：生成 P-256 自签证书；`X509_digest(EVP_sha256())` 得指纹；SDP 写入 `a=fingerprint:sha-256 ...`；
   验证：与 `openssl s_client -dtls1_2` 握手并比对指纹。
2. **DTLS 传输**：用 OpenSSL `DTLS_method()` + `SSL_CTX_set_tlsext_use_srtp`；`BIO` 接现有 UDP socket；
   验证：`openssl s_server -dtls1_2 -use_srtp SRTP_AES128_CM_SHA1_80` 能完成握手。
3. **密钥导出**：`SSL_export_keying_material` 取 2*(key+salt)；按 RFC 5764 §4.2 切分；验证：两端导出的 client/server key 交叉相等。
4. **SRTP 保护**：先做 AES-CM-128 + HMAC-SHA1-80（RFC 3711 §4.1.1/§4.2.1/§4.3.1）；
   验证：用 RFC 3711 附录 B 的测试向量（本轮未拉取附录，标注「向量待补」）。
5. **GCM**：加 `SRTP_AEAD_AES_128_GCM`（RFC 7714 §8），验证：与浏览器互通抓包（Chrome 默认优先 GCM）。
6. **SRTCP**：已实现（G9，`srtcp.cpp`）；剩余接线是把 RTCP 复合包接到 `transport.cpp`（见 04 §5）。

---

## 11. 旧结论纠正

| 旧说法（出处） | 现状 | 证据 |
|---|---|---|
| 「没有 PSK/X25519/DTLS/SRTP，全仓库 0 命中」（survey:16） | PSK/X25519/ChaCha20-Poly1305 已有；DTLS 仍无；SRTP 包保护已实现（G8） | `x25519.cpp:203`、`link.cpp:3402`、`crypto.cpp:2292`、`srtp.cpp`；`aes_gcm`/`hkdf` 0 命中 |
| 「加密 ❌」（vs-webrtc:124） | 部分过时 | Bento 帧级 AEAD 已有；媒体面仍明文 |
| 「`a=fingerprint` 只透传」（vs-webrtc:495） | 更准确的说法是「占位随机值」 | `signaling.cpp:229` |
| 「无 TLS 依赖」（隐含） | HTTP/2 已用 OpenSSL | `src/network/http2/tls_transport.cpp:17-19` |

> 仍成立的硬缺口：DTLS 握手、证书/指纹、`use_srtp`、`EXTRACTOR-dtls_srtp`。SRTP/SRTCP 包级保护与 ROC/重放窗口已由 G8/G9 补上（`srtp.cpp`/`srtcp.cpp`），但尚未接 `transport.cpp` 媒体路径；DTLS 未完成前仍无法与浏览器建立可用的媒体通道。

## 12. 第二遍复核记录（2026-11-12）

> 复核基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `fa6d826`（v1 写作时为 `699e96a`）。方式：逐条 `sed -n` 抽样 + `grep` 复跑。
> 统计口径同 01/02：带文件名引用 + 裸 `:NNN` 引用分别计数。

- **核对条数**：45 条引用（7 条带文件名 + 38 条裸 `:NNN`；§8 三张表、§9 矩阵 12 行逐行核对）。libwebrtc 侧行号沿用首轮抓取结果，本轮未重拉源码。
- **修正条数**：8 条事实（10 处文字）。

| # | 位置 | 原文 | 修正后 | 证据 |
|---|---|---|---|---|
| 1 | 头部基线 | HEAD `699e96a` | `fa6d826` | `git log --oneline -1` |
| 2 | §3.2 `:230` | `uniform_int_distribution` 在 `:230` | `:228` | `signaling.cpp:228` 为分布构造，`:230` 是 `for` 循环 |
| 3 | §4.2 | SDP `m=` 示例在 `signaling.hpp:33` | `:23` | `:23` 为 `m=video 9 UDP/TLS/RTP/SAVPF 96`；`:33` 是 `a=setup:actpass` |
| 4 | §8.1 标题 | `crypto.cpp`（2449 行） | 2470 行 | `wc -l src/bento/net/crypto.cpp` = 2470 |
| 5 | §8.1 表 | `ChaCha20Permute` `:120` | `:121` | `:121` 为定义行 |
| 6 | §8.1 表 | `ChaCha20Permute4` `:168` | `:172` | `:172` 为定义行 |
| 7 | §8.1 表 | `Poly1305Ctx` `:200` | `:205`（SIMD 分支另见 `:347`） | `:205` 为 `struct Poly1305Ctx` |
| 8 | §9 矩阵 | Poly1305 引 `crypto.cpp:200` | `crypto.cpp:205` | 同上 |
| 9 | §8.6 | `tls_transport.cpp`（约 700 行） | 784 行 | `wc -l` = 784 |
| 10 | §8.5 | 指纹随机值 `:229-236` | `:229-237` | 循环体 `:230`–`:237`，`:238` 为 `return` |

- **已验证仍成立的核心断言**：
  - 无 SRTP：`grep -rni srtp src/ include/` = 0 命中（§6）。
  - 无 AES-GCM / HKDF：`grep -rni 'aes_gcm\|aes-gcm'` = 0，`grep -rni hkdf` = 0（§8.1）。
  - `dtls` 的 49 处命中全部来自 `signaling.cpp` 的 `DtlsSetup` SDP 字符串协商（`:294`/`:500`），无握手实现（§3.1）。
  - `a=fingerprint` 仍是随机占位：`signaling.cpp:226` `GenerateFingerprint`，`:229` 写 `"sha-256 "` 前缀后填 32 个随机字节。
  - 重放窗口 64 位：`crypto.hpp:246` `kWindow = 64`；`ReplayWindow::Reset/WouldAccept/Accept` 在 `crypto.cpp:2044`/`:2064`/`:2082`。
- **未修正 / 保留原结论**：
  - `crypto.cpp:2292`（`SealFrame`）、`:2321`（`OpenFrame`）、`:1934`（`AeadOpen`）、`:1964`（`DeriveHandshakeKey`）、`:1754`（`SecureRandomBytes`）、`crypto.hpp:204`（`ConstantTimeEqual16`）复核全部仍指向真实定义，未改。
  - `keystore.cpp:394`/`:398`/`:411`/`:535`、`keystore.hpp:6`、`x25519.cpp:203`/`:293`、`link.cpp:3402`/`:3422`/`:2378`/`:1838`/`:240`、`peer_hub.cpp:1886`/`:2053`/`:690`、`tls_transport.cpp:17-19` 复核仍正确，未改。
  - libwebrtc 侧（`srtp_session.cc`、`dtls_srtp_transport.cc`、`ssl_stream_adapter.cc`、`openssl_stream_adapter.cc`）行号本轮未重拉源码核对。
