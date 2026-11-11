# 06 · SDP 信令、BUNDLE 与 Trickle ICE

> 基线：libwebrtc `webrtc-sdk/webrtc@main`；本章新拉取 13 个源文件 + 8 份 RFC 文本，均为 2026-11-12 现场 `urllib` 拉取，HTTP 状态见 §8。
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `e61272e`；本项目行号用 `grep -n` / `sed -n` 现场核对。
> 引用约定沿用 [`README.md`](./README.md) §4：libwebrtc 给 `文件::函数`（行号）+ URL；本项目给 `文件:行`；RFC 给章节号 + rfc-editor URL。
> 本章只回答三件事：**SDP 怎么生成/校验、BUNDLE 怎么把多路媒体压到一条 transport、trickle 候选怎么从信令进入 ICE**；媒体收发时序留给 [`07-media-pipeline.md`](./07-media-pipeline.md)。

---

## 1. SDP 文本模型：会话级行 + 媒体级行

SDP 是「会话级行（`v/o/s/t`）在前、媒体级行（`m/c/a`）按 `m=` 分段」的文本协议
（RFC 8866 §5；`m=` 见 §5.14，属性 `a=` 见 §5.13）。
一条 offer 至少包含：`v=0`、`o=`（会话 id + 版本）、`s=`、`t=0 0`，然后每个媒体段一个 `m=`，
每段内用 `a=mid`、`a=rtpmap/fmtp`、方向属性、ICE 属性、DTLS 属性描述这一路媒体。

本项目把 SDP 子集直接映射成两个结构（`include/go2cpp/media/signaling.hpp`）：

| SDP 行 | 本项目字段 | 定义位置 |
|---|---|---|
| `v=0` / `o=` | `SessionDescription::session_id`、`session_version`、`origin_address` | `signaling.hpp`（`SessionDescription`） |
| `s=` / `t=0 0` | `session_name`（`t=` 固定输出） | `src/media/signaling.cpp:916`（`SessionDescription::ToSdp` 定义） |
| `a=group:BUNDLE` | `SessionDescription::bundle_mids` | `signaling.cpp:924`（输出）、`:1098`（解析） |
| `m=` | `MediaDescription::kind/port/protocol` | `signaling.cpp:827`（输出）、`:1049`（解析） |
| `a=mid` | `MediaDescription::mid` | `signaling.cpp:839`（输出）、`:1109`（解析） |
| `a=rtpmap` / `a=fmtp` | `RtpCodec` | `signaling.cpp:843`、`:1152`（解析） |
| `a=sendrecv/...` | `MediaDescription::direction` | `signaling.cpp:849`、`:1113` |
| `a=ice-ufrag` / `a=ice-pwd` | `ice_ufrag` / `ice_pwd` | `signaling.cpp:850-851`、`:1117-1123` |
| `a=candidate` / `a=end-of-candidates` | `candidates` / `end_of_candidates` | `signaling.cpp:860-864`、`:1195`、`:1214` |
| `a=fingerprint` | `MediaDescription::fingerprint` | `signaling.cpp:853-855`、`:1125` |
| `a=setup` | `DtlsSetup setup` | `signaling.cpp:856`、`:1128` |
| `a=msid` | `MediaDescription::msid` | `signaling.cpp:857`、`:1135` |

文本外观在 `include/go2cpp/media/signaling.hpp:18-40` 有一段完整示例（`a=ice-options:trickle`、`a=setup:actpass`、
`a=fingerprint:sha-256 AA:BB:...`）。

**解析器的容错策略**（`src/media/signaling.cpp:998` 起 `SessionDescription::ParseSdp`）：
未知会话行（`b=/i=/k=`）直接跳过（`:1095`），媒体段外的未知属性忽略，
`a=rtcp-mux`、`a=extmap`、`a=ice-options` 等一律忽略（`:1218` 注释）。这是「能读浏览器 SDP 但不理解其语义」的
子集策略——读得进来，不代表按 RFC 处理。

---

## 2. offer/answer：RFC 3264 的硬规则与本项目状态机

### 2.1 RFC 3264 的要求（本章实际引用的章节）

| 规则 | RFC 3264 章节 | 内容 |
|---|---|---|
| offer 里每个 `m=` 给出一种媒体 + 一组可接受格式 | §5、§5.1 | 单播流：`m=` 行 + `a=` 属性 + 候选地址 |
| answer 的 `m=` **数量与顺序必须与 offer 一致** | §6、§6.1 | 不能增删或重排；拒绝某路只能把该路 `m=` 的端口置 0 |
| answer 的每个 `m=` 只能选 offer 中出现过的格式 | §6.1 | 方向取交集（sendonly ↔ recvonly） |
| 修改会话要递增 `o=` 的版本号 | §8 | 新增/删除/修改媒体流 |
| 拒绝媒体流用 `m=... 0 ...` | §8.2 | port=0 表示该流被拒绝 |

### 2.2 libwebrtc 的入口链（真实拉取核验）

```text
PeerConnection::CreateOffer                       pc/peer_connection.cc:1317
  └─ SdpOfferAnswerHandler::CreateOffer           pc/sdp_offer_answer.cc:1107   （operations_chain 串行化）
       └─ DoCreateOffer                           pc/sdp_offer_answer.cc:1988
            ├─ ValidateOfferAnswerOptions         :2018
            ├─ GetOptionsForOffer                 :2038
            └─ webrtc_session_desc_factory_->CreateOffer  :2039
                 └─ MediaSessionDescriptionFactory::CreateOffer  pc/media_session.cc:1493
PeerConnection::SetLocalDescription               pc/peer_connection.cc:1329
  └─ SdpOfferAnswerHandler::SetLocalDescription   pc/sdp_offer_answer.cc:1209  （stable 时隐式 DoCreateOffer）
       └─ DoSetLocalDescription → ApplyLocalDescription  :1265
PeerConnection::SetRemoteDescription              pc/peer_connection.cc:1355
  └─ SdpOfferAnswerHandler::SetRemoteDescription  pc/sdp_offer_answer.cc:1490
       └─ DoSetRemoteDescription                  :2128
            ├─ FillInMissingRemoteMids            :2181（定义 :3442）
            ├─ GetBundleGroupsByMid               :2184（定义 :171）
            ├─ ValidateSessionDescription         :2185
            └─ ApplyRemoteDescription             :2200（定义 :1555）
PeerConnection::CreateAnswer                      pc/peer_connection.cc:1323
  └─ SdpOfferAnswerHandler::CreateAnswer          pc/sdp_offer_answer.cc:2042
       └─ DoCreateAnswer                          :2073
```

URL（逐条可点开）：

```text
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/sdp_offer_answer.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/peer_connection.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/media_session.cc
```

关键点：

- **串行化**：`CreateOffer` 不在调用线程直接执行，而是把闭包塞进 `operations_chain_`（`:1114`），
  保证 offer/answer/SLD/SRD 不会重入；本项目 `SignalingSession` 靠状态枚举串行（单线程模型，
  `signaling.hpp` 文件头「线程模型：单线程」）。
- **隐式 offer/answer**：`SetLocalDescription`（不带描述）在 `kStable` 时先 `DoCreateOffer`（`:1236-1246`），
  在 `kHaveRemoteOffer` 时先 `DoCreateAnswer`（`:1247-1255`）。本项目没有「隐式创建」，
  `CreateOffer` 必须显式调用且只允许 `kIdle`（`signaling.cpp:1462`）。
- **rollback**：Unified Plan 下 `DoSetRemoteDescription` 支持 `kRollback` 类型（`:2162`）与
  `enable_implicit_rollback` 的隐式回滚（`:2155`）。本项目状态机没有 rollback 状态与接口
  （`signaling.hpp` 的 `SignalingState` 只有 idle/offering/answering/connected/failed/closed）。

### 2.3 本项目 offer/answer 的真实执行路径

```text
SignalingSession::CreateOffer            src/media/signaling.cpp:1456
  └─ Impl::BuildOffer                    :1366
       ├─ FillSession                    填充 o=/s=（session_version 恒 1）
       ├─ ApplyCredentials                :1348（ufrag/pwd/fingerprint/setup + 本地候选）
       └─ bundle_mids.push_back(mid)     :1372（每个 m= 都进 BUNDLE）
  └─ SessionDescription::Validate        SessionDescription::Validate
SignalingSession::SetRemoteOffer         :1476（仅 answerer、仅 kIdle）
  └─ MergeRemoteCandidates               :1418（从 SDP 的 a=candidate 收集）
SignalingSession::CreateAnswer           :1497
  └─ Impl::BuildAnswer                   :1378（按 remote->media 的顺序逐段生成）
       ├─ 方向反转                       ReverseDirection
       ├─ 编解码取交集                   同 payload_type + encoding_name
       └─ ApplyCredentials                :1348
SignalingSession::SetRemoteAnswer        :1520
  ├─ media.size() 必须相等               :1537
  ├─ mid 必须逐段相等                    :1545
  ├─ IsDirectionCompatible               :1548（定义 :460）
  └─ IsSetupCompatible                   :1552（定义 :294）
```

**RFC 3264 对齐情况**：

- `m=` 数量/顺序/`mid` 一致：满足（`:1537-1545`），但这是「严格相等」而不是「允许 port=0 拒绝」。
- 拒绝媒体流：**不满足**。`MediaDescription::Validate` 把 `port == 0` 判为非法（`signaling.cpp:875`），
  因此本项目既不能生成也不能接受 `m=video 0 ...` 的拒答；对端要拒绝视频只能整通失败。
- 修改会话（re-offer）：**不满足**。`CreateOffer` 只在 `kIdle` 可用（`:1462`），`FillSession` 恒写
  `session_version = 1`（`signaling.cpp:1343`），没有任何递增逻辑；libwebrtc 的 `JsepSessionDescription`
  把 `session_id` / `session_version` 当成员保存（`pc/jsep_session_description.cc:204` `Initialize`），
  由 SDP 序列化层负责版本语义。
- 方向交集：满足（`IsDirectionCompatible`，`signaling.cpp:460`）。

---

## 3. BUNDLE：RFC 8843 的多路复用语义

### 3.1 机制

BUNDLE 把多路 `m=` 压到**同一条 transport** 上（RFC 8843 §5 定义 `a=group:BUNDLE` 扩展）：

1. offer 里 `a=group:BUNDLE 0 1 2` 列出要复用的 `mid`；组内第一个 `m=` 是 **BUNDLE-tagged**（tagged m= section），
   由它承载 ICE/DTLS 参数与候选（RFC 8843 §7.2.1）。
2. 其余 `m=` 可以带 `a=bundle-only`，表示「只为协商存在，不单独建 transport」（§6）。
3. answer 只保留组内被接受的 `m=`；被拒绝的置 port=0（§7.3.3）。
4. 因为共用一条 transport，RTP/RTCP 必须 mux（§9.3），ICE 凭据与 DTLS 指纹只在首段出现
   （§10、§11）。

### 3.2 libwebrtc 的实现（三条关键证据）

**证据 A：BUNDLE 组校验**。`JsepTransportController::ValidateAndMaybeUpdateBundleGroups`
（`pc/jsep_transport_controller.cc:644`）检查：同一 `mid` 不能出现在两个 BUNDLE 组、组内不能重复、
新组的首段必须与旧组兼容。

**证据 B：只为组内首段建 transport**。`ApplyDescription_n`（`:528`）遍历 `contents()` 时：

```cpp
// :554-564
for (const cricket::ContentInfo& content_info : description->contents()) {
  // Don't create transports for rejected m-lines and bundled m-lines.
  if (content_info.rejected ||
      !bundles_.IsFirstMidInGroup(content_info.name)) {
    continue;
  }
  error = MaybeCreateJsepTransport(local, content_info, *description);
```

`MaybeCreateJsepTransport`（`:972`）为这个首段创建 `IceTransport` + `DtlsTransport` +
`DtlsSrtpTransport`（`:988-1022`），`rtcp_mux_policy` 决定是否额外建 RTCP transport（`:1001`）。
非首段的 `m=` 走 `HandleBundledContent`（`:827`，调用点 `:583-591`），把它的 transport 指向组内首段的 transport。

**证据 C：凭据/指纹只在首段必需**。`sdp_offer_answer.cc` 的校验函数（`:370-400`）：

```cpp
// :370-375
if (bundle && mid != *(bundle->FirstContentName())) {
  // This isn't the first media section in the BUNDLE group, so it's not
  // required to have crypto attributes...
  continue;
}
// :385-392
if (dtls_enabled) {
  if (!tinfo->description.identity_fingerprint) {
    return RTCError(RTCErrorType::INVALID_PARAMETER, kSdpWithoutDtlsFingerprint);
  }
}
```

同文件 `:404-409` 还有 `VerifyIceUfragPwdPresent`（BUNDLE 组只有首段需要 ufrag/pwd）。

URL：

```text
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/jsep_transport_controller.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/sdp_offer_answer.cc
```

### 3.3 本项目的 BUNDLE 实现

- 输出：`BuildOffer` / `BuildAnswer` 把**每一个** `mid` 都塞进 `bundle_mids`（`signaling.cpp:1372`、`:1412`），
  等于「无条件全量 bundle」，没有「哪些段参与 bundle」的决策，也没有 `a=bundle-only` 输出。
- 解析：只识别 `a=group:BUNDLE`（`:1098`），把 mid 列表存进 `bundle_mids`；不校验重复、不校验与 `m=` 的对应关系
  （`SessionDescription::Validate` 只检查「BUNDLE 引用的 mid 存在」，`:958-962`）。
- answer：`SetRemoteAnswer` 不检查 answer 的 `a=group:BUNDLE` 是否与 offer 一致，也不检查组内顺序
  （只查 `media.size()`/`mid`/方向/`setup`，`:1537-1552`）。
- 候选复制：因为共用 transport，本项目把本地候选复制到**每一条** `m=` 行（`:1421` 注释与 `AddCandidateToDescription`），
  这与浏览器行为兼容，但掩盖了「组内只有首段该带 ICE 参数」的语义。
- 凭据复制：`ApplyCredentials`（`:1348`）给每条 `m=` 都写同一组 ufrag/pwd 与 fingerprint，
  所以**每条** `m=` 都「看起来」是 BUNDLE-tagged；对端若按 RFC 8843 §7.3 只读首段，仍能工作，但本项目自己
  无法区分「首段」与「成员段」。

结论：本项目实现的是「BUNDLE 的文本外观」，不是「BUNDLE 的 transport 语义」——因为本项目根本没有
per-m-line 的 transport 对象（媒体只有一条 `VideoChannel`）。

---

## 4. ICE 与 DTLS 属性：`a=ice-ufrag/pwd`、`a=fingerprint`、`a=setup`、`a=mid`

### 4.1 `a=ice-ufrag` / `a=ice-pwd`

- **规范**：RFC 8839 §4.2.1.3（Username and Password）规定 ufrag 至少 4 字符、pwd 至少 22 字符，
  且 ufrag/pwd 属于「data stream」的 ICE 参数，随 SDP 的 `m=` 段携带。RFC 8843 §10 补充：BUNDLE 组内
  只有首段的 ICE 参数有效。
- **libwebrtc**：`JsepSessionDescription::AddCandidate`（`pc/jsep_session_description.cc:230`）在收到候选时，
  若候选没有 username/password，就从该 `m=` 的 `TransportInfo` 里取 `ice_ufrag` / `ice_pwd` 回填
  （`:248-254`）——说明 ICE 凭据在 libwebrtc 里是「SDP → TransportInfo → Candidate → ICE」这条链上的数据。
- **本项目**：`MediaDescription::Validate` 校验长度 4..256 / 22..256（`signaling.cpp:900-906`），
  生成时用 `GenerateUfrag()`（8 字符）/ `GeneratePwd()`（24 字符）（`:218` / `:222`）。
  **但凭据止步于 SDP**：`src/p2p/` 的 `P2PConfig` 没有 ufrag/pwd 字段（`grep -n 'ufrag\|pwd' include/go2cpp/p2p/*.hpp` 无命中），
  `src/p2p/stun_client.cpp` 也不构造 `USERNAME` 属性（grep 无命中）。也就是说：
  **本项目 SDP 里的 ufrag/pwd 是「写给别人看的」，自己的 STUN Binding 检查不用它**。

### 4.2 `a=fingerprint`

- **规范**：RFC 8122 §5（Fingerprint Attribute）定义 `a=fingerprint:<hash-func> <fingerprint>`，
  §5.1 允许一个媒体段带多个指纹；DTLS-SRTP 场景下指纹用于绑定自签证书（RFC 5763 §5）。
- **libwebrtc**：DTLS 开启时，远端描述缺指纹直接拒绝：`sdp_offer_answer.cc:385-392`
  返回 `kSdpWithoutDtlsFingerprint`（错误串定义在 `:108`）。这是**安全边界**：没有指纹就不建立 DTLS。
- **本项目**：`GenerateFingerprint`（`signaling.cpp:226`）用 `std::mt19937` 随机生成 32 字节，
  拼成 `sha-256 AA:BB:...` 的**占位值**，与任何证书无关；`ApplyCredentials` 把它写进每条 `m=`（`:1351`）。
  解析侧只做字符串保存（`:1125-1127`），没有「指纹 ↔ 证书」校验。结论：
  **本项目能生成/解析指纹文本，但没有 DTLS 证书可绑定，指纹是装饰性的**（与 `03-dtls-srtp.md` 的结论一致）。

### 4.3 `a=setup`

- **规范**：RFC 5763 §5 规定 offer 用 `a=setup:actpass`，answer 回 `active` 或 `passive`；
  `actpass` 表示「我两者皆可，由你决定」。
- **libwebrtc**：`JsepTransportController::DetermineIceRole`（`pc/jsep_transport_controller.cc:1059`）根据
  SDP 的 `a=setup` 与本地角色决定 ICE 控制/受控角色；`SetIceRole_n`（`:1051`）写进 ICE transport。
  本文件 `:86-88` 在 `SetLocalDescription` 时也按 `a=setup` 设置角色。
- **本项目**：`IsSetupCompatible`（`signaling.cpp:294`）实现 actpass/active/passive 的合法组合；
  `NegotiateAnswerSetup`（`:500`）在 answer 侧选角色。`SetRemoteAnswer` 用 `IsSetupCompatible` 拒绝不合法组合（`:1552`）。
  这些是**纯文本规则**，没有与 ICE 角色/DTLS 栈联动——本项目没有 DTLS 栈（见 03）。

### 4.4 `a=mid`

- **规范**：RFC 5888 §4 定义 `a=mid:<token>`，§6 规定 `mid` 在会话内唯一，§9.1 规定 answer 必须回显 offer 的 `mid`。
- **本项目**：`MediaDescription::mid` 默认 `"0"`，`SessionDescription::Validate` 检查 mid 非空、不重复
  （`signaling.cpp:871`、`:951`）。answer 生成时直接复制 remote 的 `mid`（`BuildAnswer`，`:1384` 一带），
  符合 §9.1；但没有 RFC 8843 §7.3.2「把某段移出 BUNDLE 组」的表达能力。

---

## 5. Trickle ICE：候选如何从信令进入 ICE

### 5.1 机制（RFC 8839）

- **§4.2**（Generic Procedures）：ICE 参数（ufrag/pwd）与候选都可以放在 SDP 里，也可以后续单独发；
  `a=ice-options:trickle` 表示本端支持 trickle。
- **§4.3**（Initial Offer/Answer Exchange）：offer 可先不含候选，候选随后用 `a=candidate` 逐条发送；
  发完用 `a=end-of-candidates` 收尾。
- **§4.4**（Subsequent Offer/Answer）：ICE restart 用新的 ufrag/pwd，并在 SDP 里重新协商。

### 5.2 libwebrtc 的实现

```text
PeerConnection::AddIceCandidate                     pc/peer_connection.cc:1540 / :1546
  └─ SdpOfferAnswerHandler::AddIceCandidate         pc/sdp_offer_answer.cc:2287 / :2343
       └─ JsepSessionDescription::AddCandidate      pc/jsep_session_description.cc:230
            ├─ GetMediasectionIndex（按 sdp_mid 定位）:235
            ├─ 回填 username/password                :248-254
            └─ 去重后加入 candidate_collection_      :260-267
JsepTransportController::AddRemoteCandidates        pc/jsep_transport_controller.cc:285
  └─ jsep_transport->AddRemoteCandidates            :296
       └─ IceTransportInternal::AddRemoteCandidate  p2p/base/ice_transport_internal.h:267
```

`IceTransportInternal` 暴露的 trickle 接口（`p2p/base/ice_transport_internal.h`）：

| 接口 | 行号 | 作用 |
|---|---|---|
| `SetRemoteIceParameters` | :257 | 远端 ufrag/pwd（SDP 或 trickle 先到） |
| `AddRemoteCandidate` | :267 | 单条远端候选 |
| `RemoveRemoteCandidate` / `RemoveAllRemoteCandidates` | :269 / :271 | 候选撤销 |
| `gathering_state()` | :273 | `IceGatheringState`（new/gathering/complete） |
| `SignalCandidateGathered` | :290-294 | 本地候选逐条上报（trickle 发送侧） |
| `SignalGatheringState` | :290 | gathering 状态变化 |

URL：

```text
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/jsep_session_description.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/jsep_transport_controller.cc
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/ice_transport_internal.h
https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/ice_transport.cc
```

补一条：`pc/ice_transport.cc` 只有 36 行，内容是 `IceTransportWithPointer` 的
`internal()` / `Clear()`（`:26` / `:31`）——真正的候选汇总与 gathering 状态在
`p2p/base/p2p_transport_channel.cc`（v1 已核验，见 02 章），`pc/ice_transport.cc` 只是
「给上层一个安全的 ICE transport 句柄」的薄封装。这也是任务书里「trickle ICE 在 pc/ice_transport.cc」的准确落点：
**句柄在 pc/，机制在 p2p/**。

### 5.3 本项目的 trickle 实现与断点

```text
SignalingMessage::ToText                  src/media/signaling.cpp:1247（"g2p-signal/1 <type>\n<body>"）
SignalingMessage::Parse                   :1267
  ├─ kCandidate  → IceCandidate::Parse    :1295
  └─ kEndOfCandidates / kBye              无正文
SignalingSession::AddLocalCandidate       :1564
  └─ AddCandidateToDescription            :306（本地描述存在时同步追加 a=candidate）
SignalingSession::AddRemoteCandidate      :1588（要求已有 remote 描述）
  └─ remote_candidates.push_back          :1610
SignalingSession::OnIceConnected          :1627（ICE 选对后由 p2p 侧回调）
```

**断点（真实缺口）**：

1. `a=ice-options:trickle` 是**无条件输出**的常量（`signaling.cpp:852`），配置里的
   `SignalingConfig::trickle`（`signaling.hpp:360`）从未被读取——死字段。
2. `SignalingSession` 只收集候选（`local_candidates` / `remote_candidates`），**不把候选交给 p2p**：
   p2p 的 `P2PChannel::AddRemoteCandidate`（`src/p2p/p2p_channel.cpp:422`）由调用方另行手动喂；
   `OnIceConnected`（`:1627`）等的是 p2p 的回调，而不是「候选 → ICE 检查」的自动衔接。
3. 候选没有 `sdp_mid` / `sdp_m-line-index` 字段（`IceCandidate` 结构只有类型/地址/优先级），
   所以 `JsepSessionDescription::AddCandidate` 里的「按 mid 定位媒体段」（`pc/jsep_session_description.cc:234`）
   在本项目无法实现——多路媒体时候选归属会丢失。

---

## 6. 本项目差距矩阵

| 机制 | libwebrtc 做法（文件:函数:行） | 本项目现状（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| offer/answer 串行化 | `operations_chain_` 串行（`sdp_offer_answer.cc:1114`） | `SignalingSession` 状态枚举 + 单线程（`signaling.hpp` 文件头） | 无异步/无 rollback/无隐式 offer | 给 `SignalingSession` 加 `Rollback()` + 状态回退，先用现有 `tests/media` 的 offer/answer 用例驱动 |
| m-line 拒绝（port=0） | `content_info.rejected` 跳过建 transport（`jsep_transport_controller.cc:556`） | `MediaDescription::Validate` 把 port=0 判非法（`signaling.cpp:875`） | 不能拒答单路视频；对端只能整通失败 | 允许 port=0 并让 `SetRemoteAnswer` 接受「被拒」段 |
| re-offer / 版本递增 | `JsepSessionDescription` 保存 session_version（`jsep_session_description.cc:204`） | `FillSession` 恒写 version=1（`signaling.cpp:1343`） | 会话修改无法表达 | 加 `session_version++` 与 `CreateOffer` 的 `kConnected` 分支 |
| BUNDLE 组语义 | `ValidateAndMaybeUpdateBundleGroups`（`jsep_transport_controller.cc:644`）+ `HandleBundledContent`（`:827`） | 全量 bundle（`signaling.cpp:1372`），不校验组（`:1545` 只查 mid 顺序） | 无 `bundle-only`、无组内首段/成员段区分 | 引入 `bundle_mids` 生成策略 + answer 校验组一致性 |
| BUNDLE 首段凭据唯一 | `VerifyIceUfragPwdPresent`（`sdp_offer_answer.cc:407`） | 每条 m= 都写 ufrag/pwd（`signaling.cpp:1349-1350`） | 冗余但可互通；自身无法区分首段 | 与上一条一起改：只在首段输出 ufrag/pwd |
| DTLS 指纹校验 | 缺指纹直接拒绝（`sdp_offer_answer.cc:385-392`，错误串 `:108`） | 随机占位指纹（`signaling.cpp:226`、写入 `:1351`） | 指纹不绑定证书，无法防中间人 | 先接证书/指纹（依赖 03 的 DTLS 栈） |
| `a=setup` 协商 | `DetermineIceRole`（`jsep_transport_controller.cc:1059`） | 纯文本规则（`signaling.cpp:294`、`:500`） | 不驱动 ICE 角色 | 把协商结果传给 p2p 的 ICE 角色字段 |
| ICE 凭据落地 | SDP → TransportInfo → Candidate（`jsep_session_description.cc:248-254`） | ufrag/pwd 止步于 SDP；p2p 无字段 | STUN Binding 无 MESSAGE-INTEGRITY | 在 `P2PConfig` 加 ufrag/pwd，`stun_message` 加 HMAC-SHA1（`stun_message.hpp:65` 已说明「只保留不校验」） |
| trickle 候选归属 | `GetMediasectionIndex` 按 mid 定位（`jsep_session_description.cc:235`） | `IceCandidate` 无 mid 字段 | 多路媒体候选串段 | 给 `IceCandidate` 加 `sdp_mid`，信令消息带 mid |
| trickle 开关 | `a=ice-options:trickle` 由配置决定 | 常量输出（`signaling.cpp:852`），配置字段未用（`signaling.hpp:360`） | 配置不生效（死字段） | `MediaDescription::ToSdp` 读 config 的 trickle 标志 |

---

## 7. 纯文本时序：一次带 trickle 的协商

```text
offerer                                             answerer
  │ CreateOffer()                                      │
  │  BuildOffer: m=video + ufrag/pwd + fingerprint     │
  │             + a=group:BUNDLE 0 + a=setup:actpass   │
  │ ── SDP(offer) ───────────────────────────────────► │ SetRemoteOffer()
  │                                                     │  Validate（mid/方向/setup）
  │                                                     │ CreateAnswer()
  │                                                     │  BuildAnswer: 反向方向 + setup=active
  │ ◄────────────────────────── SDP(answer) ─────────── │
  │ SetRemoteAnswer()（校验数量/mid/方向/setup）         │
  │                                                     │
  │ 本地候选逐条：                                       │
  │ ── g2p-signal/1 candidate + a=candidate ──────────► │ AddRemoteCandidate()
  │ ── g2p-signal/1 end-of-candidates ────────────────► │ EndOfRemoteCandidates()
  │                                                     │
  │ ⚠ 本项目到此为止：候选留在 SignalingSession，         │
  │   不进 p2p 的 ICE 检查（P2PConfig 无 ufrag/pwd）     │
  │                                                     │
  │ p2p 选对成功后：OnIceConnected(local, remote)        │
  │ ◄────────────── 状态 connected ──────────────────── │
```

与 libwebrtc 的差别在倒数第二段：libwebrtc 的 `AddRemoteCandidate` 直接落进
`candidate_collection_`（`jsep_session_description.cc:260`），再经 `JsepTransportController::AddRemoteCandidates`
（`jsep_transport_controller.cc:285`）进 `IceTransportInternal::AddRemoteCandidate`（`ice_transport_internal.h:267`）；
本项目的 `AddRemoteCandidate` 只是 `std::vector` 追加（`signaling.cpp:1610`），没有下游。

---

## 8. 核验清单（URL → HTTP 状态）

| # | URL | 状态 | 本章用途 |
|---|---|---|---|
| 1 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/sdp_offer_answer.cc` | 200 | offer/answer 主流程、指纹/凭据校验 |
| 2 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/sdp_offer_answer.h` | 200 | 类声明 |
| 3 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/peer_connection.cc` | 200 | 公共 API 入口行号 |
| 4 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/jsep_transport_controller.cc` | 200 | BUNDLE、ICE 角色、候选注入 |
| 5 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/jsep_session_description.cc` | 200 | 候选集合、ufrag/pwd 回填、mid 定位 |
| 6 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/jsep_session_description.h` | 200 | `SessionDescriptionInterface` |
| 7 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/session_description.cc` | 200 | `SessionDescription`/`ContentInfo` |
| 8 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/media_session.cc` | 200 | `MediaSessionDescriptionFactory::CreateOffer`(:1493)/`CreateAnswer`(:1628) |
| 9 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/ice_transport.cc` | 200 | ICE transport 句柄（36 行） |
| 10 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/ice_transport_internal.h` | 200 | trickle/ICE 参数接口 |
| 11 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/jsep_ice_candidate.cc` | 200 | `JsepIceCandidate` |
| 12 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/api/jsep.h` | 200 | `SessionDescriptionInterface`/`IceCandidateInterface` |
| 13 | `https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/pc/sdp_utils.cc` | 200 | 描述克隆辅助 |

RFC（本地纯文本已 grep 章节标题）：

| RFC | 章节 | 状态 | URL |
|---|---|---|---|
| RFC 8866（SDP） | §5.2、§5.13、§5.14 | 200 | `https://www.rfc-editor.org/rfc/rfc8866` |
| RFC 3264（offer/answer） | §5、§5.1、§6、§6.1、§8、§8.2 | 200 | `https://www.rfc-editor.org/rfc/rfc3264` |
| RFC 8843（BUNDLE） | §5、§6、§7.2、§7.3、§9.3、§10、§11 | 200 | `https://www.rfc-editor.org/rfc/rfc8843` |
| RFC 8839（ICE SDP） | §4.2、§4.2.1.3、§4.3、§4.4 | 200 | `https://www.rfc-editor.org/rfc/rfc8839` |
| RFC 5763（DTLS-SRTP SDP） | §5、§6.7.1 | 200 | `https://www.rfc-editor.org/rfc/rfc5763` |
| RFC 5888（mid/group） | §4、§6、§9.1 | 200 | `https://www.rfc-editor.org/rfc/rfc5888` |
| RFC 8122（fingerprint） | §5、§5.1 | 200 | `https://www.rfc-editor.org/rfc/rfc8122` |
| RFC 4572（旧 fingerprint） | §5 | 200 | `https://www.rfc-editor.org/rfc/rfc4572` |

---

## 9. 404 清单

| 路径 | 结果 | 处理 |
|---|---|---|
| `api/jsep_session_description.cc` | **404** | 任务书给出的入口在 main 分支不存在；改用 `api/jsep_session_description.h`（200，接口声明）+ `pc/jsep_session_description.cc`（200，实现）。正文引用后者 |
| `pc/jsep_session_description.h` | 404 | 同上，头文件在 `api/` 下 |
| `media/engine/*sdp*` | 不存在 | 未尝试；SDP 生成在 `pc/media_session.cc`，不在 media/engine |

> 说明：`api/jsep_session_description.cc` 的 404 是**路径迁移**，不是「没有实现」——
> `JsepSessionDescription` 的实现落在 `pc/jsep_session_description.cc`（359 行）。

---

## 10. 一句话结论

本项目 `src/media/signaling.cpp` 是一个**语法完整的 SDP 子集**：能生成/解析 offer/answer、`m=`、`a=mid`、
`a=ice-ufrag/pwd`、`a=fingerprint`、`a=setup`、BUNDLE 组、候选行，并有状态机与候选去重；
但它与 libwebrtc 的差距在**语义层**：指纹是随机占位、BUNDLE 只是文本标签、没有 port=0 拒答、
没有 re-offer/rollback、ICE 凭据不进入 p2p/STUN。下一章 [`07-media-pipeline.md`](./07-media-pipeline.md)
从「媒体数据本身」继续对照。


---

## 13. 第二遍复核记录（2026-11-12）

- **复核基线**：真树 HEAD `85b7d73`（文件头记录 `e61272e`）。`git diff --stat e61272e..85b7d73` 只改 `CMakeLists.txt`、`docs/`、`tests/bento/`、`include/go2cpp/platform/socket_compat.hpp`、`src/bento/net/link.cpp`，`src/media/signaling.cpp` 与 `include/go2cpp/media/signaling.hpp` **零改动**。
- **核对 58 条**：33 条唯一 `文件:行` + 25 条同文件简写 `:NNN`，覆盖 `signaling.cpp`（226/294/306/460/500/218/222/916/917/924/827/839/843/849/850-851/853-855/856/857/860-864/875/900-906/951/958-962/998/1049/1095/1109/1113/1117-1123/1125/1128/1135/1152/1195/1214/1247/1267/1295/1343/1348-1351/1372/1378/1412/1418/1456/1462/1476/1497/1520/1537-1552/1564/1588/1610/1627）、`signaling.hpp`（18-40/299-306/360）、`p2p_channel.cpp:422`、`stun_message.hpp:65`。
- **修正 8 条（行号错位）**：
  1. §1 表 `signaling.cpp:917`（`ToSdp`）→ 定义在 `:916`（`:917` 是函数体首行 `std::ostringstream out;`）。
  2. §1 表候选输出 `:859-864` → `:860-864`（`:859` 是 `a=msid` 分支的右括号）。
  3. §1「`SessionDescription::ParseSdp`（`src/media/signaling.cpp:999` 起）」→ 定义在 `:998`。
  4. §1「未知会话行（`b=/i=/k=`）直接跳过（`:1106` 之前的分支）」→ 跳过点在 `:1095`。
  5. §5.3 `kCandidate → IceCandidate::Parse :1293` → 调用在 `:1295`（`:1293` 是 `case` 分支结尾）。
  6. §2.3 链路图与 §6 矩阵的「`bundle_mids.push_back` :1371」→ `:1372`（`:1371` 是 `ApplyCredentials` 调用，两处同源）。
  7. §6 矩阵「每条 `m=` 都写 ufrag/pwd（`signaling.cpp:1351`）」→ `:1349-1350`（`:1351` 写的是 `fingerprint`）。
- **未修正 / 未核实**：§2.2、§3.2、§4.1、§4.2、§5.2 的 libwebrtc 行号（`pc/sdp_offer_answer.cc:1107/1209/1490/2128/385-392` 等 13 个文件）本轮未重拉；§9 的 404 结论未复核。
- **结论不变（仍成立）**：`a=ice-options:trickle` 仍是常量输出（`signaling.cpp:852`），`SignalingConfig::trickle`（`signaling.hpp:360`）仍无读取点（`grep -rn trickle src/ include/` 仅 3 处：输出、示例注释、字段声明）；`P2PConfig` 仍无 ufrag/pwd 字段；`SignalingState` 仍只有 6 态、无 rollback（`signaling.hpp:299-306`）。
- **证据**：`sed -n '916,924p;1095p;1295p;1348,1372p' src/media/signaling.cpp`、`grep -rn 'trickle' src/ include/`（3 行）、`grep -n -A8 'enum class SignalingState' include/go2cpp/media/signaling.hpp`。
