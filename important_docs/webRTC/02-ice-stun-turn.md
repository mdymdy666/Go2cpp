# 02 · ICE / STUN / TURN：完整流程与 libwebrtc 源码对照

> 基线：libwebrtc `webrtc-sdk/webrtc@main`（2026-11-12 拉取，HTTP 200）
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `fa6d826`
> 引用约定见 [`README.md`](./README.md) §4。RFC 章节号来自本地 `rfc8445.txt` / `rfc8489.txt` / `rfc8656.txt` 的标题行核对。

---

## 1. 范围

本文件只谈「连通性」：怎么拿到候选、怎么排优先级、怎么检查、怎么提名、怎么中继、怎么重启、怎么迁移。
媒体加密（DTLS/SRTP）见 [`03-dtls-srtp.md`](./03-dtls-srtp.md)；端到端总图见 [`01-overview.md`](./01-overview.md)。

涉及的标准：

| RFC | 作用 | 本地核对方式 |
|---|---|---|
| RFC 8445 | ICE：收集、检查、提名、角色冲突、重启 | 标题行 §2.1–§14.3 全部核对 |
| RFC 8489 | STUN 消息结构、属性、MESSAGE-INTEGRITY、FINGERPRINT | §5/§7/§14.2/§14.5/§14.7 |
| RFC 5389 | 旧版 STUN（已被 8489 取代，历史兼容） | 全文 |
| RFC 5766 | TURN 旧版（Allocate/Refresh/Permission/Channel） | §2.3/§2.4/§2.5/§6.1/§7/§8/§9/§10/§11 |
| RFC 8656 | TURN 现行版（同上，语义更明确） | §3.2/§3.3/§3.5/§6/§7.1/§8/§9/§10/§11/§12 |

---

## 2. ICE 状态机总览

```text
                 ┌──────────────┐
                 │   New        │
                 └──────┬───────┘
                        │ MaybeStartGathering（有 ufrag/pwd）
                        ▼
                 ┌──────────────┐   host/srflx/relay 候选
                 │  Gathering   │──────────────┐
                 └──────┬───────┘              │
                        │ 候选交换（SDP/trickle）│
                        ▼                      ▼
                 ┌──────────────┐      ┌────────────────┐
                 │  Checking    │◄─────│ remote cands   │
                 └──────┬───────┘      └────────────────┘
                        │ connectivity checks（STUN）
                        │ 成功 → pair Succeeded
                        ▼
        ┌───────────────┴────────────────┐
        │ controlling: nomination         │ controlled: 等 USE-CANDIDATE
        │ （USE-CANDIDATE / nomination）  │
        └───────────────┬────────────────┘
                        ▼
                 ┌──────────────┐
                 │  Connected   │── keepalive / consent
                 └──────┬───────┘
                        │ 网络变化/候选对失效
                        ▼
                 ┌──────────────┐
                 │  Failed /    │── ICE restart（新 ufrag/pwd）
                 │  Disconnected│
                 └──────────────┘
```

libwebrtc 侧的分层：`PortAllocator` 产生 `Port`（host/srflx/relay），`Port` 产生 `Candidate`，`P2PTransportChannel` 把
`Candidate` 两两组合成 `Connection`，`IceController` 负责选/剪/提名，`StunRequestManager` 负责发和重传。
`p2p/base/p2p_transport_channel.cc`：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc`
`p2p/base/basic_ice_controller.cc`：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/basic_ice_controller.cc`

---

## 3. 候选收集（Gathering）

### 3.1 host 候选

**libwebrtc**：`p2p/base/port.cc::Port::AddAddress`（:252）→ `FinishAddingAddress`（:324）→ `SignalCandidateReady`。
地址枚举在 `BasicPortAllocatorSession`（`port_allocator.cc`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/port.cc`

**RFC 8445** §5.1.1（Gathering Candidates）、§5.1.1.1（Host Candidates）：每个启用地址一个 host 候选，端口来自实际 socket。

**本项目**：`src/p2p/p2p_channel.cpp:351`（`if (m_config.gather_host_candidates)`）枚举本机单播地址，同一 socket 多条候选；
带 `gather_loopback_candidates`（`:151`）与 `max_local_candidates`（`:159`）限制（`p2p_channel.hpp:151`/`:159`）。

### 3.2 server-reflexive（srflx）

**libwebrtc**：`p2p/base/stun_port.cc`（`STUNPort` 的 Binding 事务）→ `Port::AddAddress` 以 `STUN_PORT_TYPE` 加入。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/stun_port.cc`

**RFC 8445** §5.1.1.2（Server-Reflexive and Relayed Candidates）；映射地址由 RFC 8489 §14.2（XOR-MAPPED-ADDRESS）返回。

**本项目**：`src/p2p/p2p_channel.cpp:385`（`client.Binding(...)`）→ `:391`（`candidate.type = CandidateType::kSrflx`）。
注意 `:393` 的 base 赋值：`local.valid() && !local.IsUnspecified() ? local : *mapped`——当本地是通配绑定时把**映射地址**当 base，
与 RFC 8445 的 base 语义（本地发送地址）不一致；这是 02 发现的可执行缺陷（见 §13）。

### 3.3 relay（TURN）

**libwebrtc**：`p2p/base/turn_port.cc::TurnPort::OnAllocateSuccess`（:863）→ `AddAddress(... RELAY_PORT_TYPE ...)`；
失败在 `OnAllocateError`（:881）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/turn_port.cc`

**RFC 8656** §3.2（Allocations）、§6（Allocations）、§7.1（Sending an Allocate Request）；RFC 5766 §6.1（旧版）。
Relay 候选的 base 是**候选自身**（libwebrtc 注释 `:869`：`For relayed candidate, Base is the candidate itself.`）。

**本项目**：`src/p2p/p2p_channel.cpp:400`（`if (m_config.enable_relay && m_config.turn_server.valid())`）→ `:405`（`kRelay`）。
中继协议是自研 G2TR，不是 TURN：`src/p2p/relay_protocol.hpp:6` 明确写「这是**自定义协议**，不是 RFC 5766 TURN」，
去掉鉴权、TLV 属性、ChannelData，换 16B 固定头。**结论：本项目 relay 候选不能与 coturn/浏览器互通。**

### 3.4 foundation 与去重

**libwebrtc**：`Port::ComputeFoundation(type, protocol, relay_protocol, base_address)`（:99）用 `type + base IP + protocol + relay_protocol` 拼串后取 `CRC32`。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/port.cc`

**RFC 8445** §5.1.1.3（Computing Foundations）：同一 type+base+protocol 的候选共享 foundation。
§5.1.3（Eliminating Redundant Candidates）：transport address 与 base 都相同的候选冗余，保留高优先级。

**本项目**：`src/p2p/candidate.cpp:224`（`MakeFoundation`）用 FNV-1a 64 取低 32 位转十六进制，输入是 `type + base.ToString()`；
**没有去重步骤**——`CollectLocalCandidatesLocked` 只按 `max_local_candidates` 截断，不去掉 transport address 相同的冗余候选。

---

## 4. 候选优先级

### 4.1 类型偏好

**RFC 8445** §5.1.2.2：host=126、prflx=110、srflx=100、relay=0（推荐值，本地核对 `rfc8445.txt:1259-1261`）。

**libwebrtc**：类型偏好在 `Port::AddAddress` 的 `type_preference` 参数传入，实际取值由 `PortAllocator` 定义
（`p2p/base/port_allocator.cc`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/port_allocator.cc`

**本项目**：`src/p2p/candidate.cpp:118`（`CandidateTypePreference`）返回 126/110/100/0，与 RFC 推荐值一致。

### 4.2 候选优先级公式

**RFC 8445** §5.1.2.1（Recommended Formula）：

```text
priority = (2^24) * type_pref + (2^8) * local_pref + (256 - component_id)
```

**libwebrtc**：`Port::AddAddress`（:271）调 `c.GetPriority(type_preference, network_preference, relay_preference)`；
`network_preference` 来自 `Network::preference()`，`relay_preference` 只对 relay 生效。

**本项目**：`src/p2p/candidate.cpp:132`（`ComputeCandidatePriority`）实现同一公式：

```cpp
return (CandidateTypePreference(type) << 24U) | (clamped_local << 8U) | component_term;
```

`component_term = 256 - max(component,1)`，local_pref 截断到 16 位。**与 RFC 一致**。
赋值的 local_pref 是「收集顺序倒序」：`p2p_channel.cpp:417` 用 `65535 - min(index,255)`，即先收集的 host 得分更高。

### 4.3 候选对优先级（pair priority）

**RFC 8445** §6.1.2.3：

```text
pair priority = 2^32 * MIN(G,D) + 2 * MAX(G,D) + (G > D ? 1 : 0)
```

G = controlling 方候选优先级，D = controlled 方候选优先级（本地核对 `rfc8445.txt:1694`）。

**libwebrtc**：`basic_ice_controller.cc::CompareConnectionCandidates`（:649）比较 `Connection` 的优先级；
`Connection::priority()` 由 `Connection` 构造时按 pair 公式算出（`p2p/base/connection.cc`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/basic_ice_controller.cc`

**本项目**：**没有 pair priority**。`p2p_channel.cpp:521`（`SortEndpointsByRemotePriority`）只按**远端候选自身的 priority** 降序排列，
完全没有 G/D 的 2^32/2 系数与 tie-break 位。这是「本项目差距矩阵」里优先级一项的核心证据。

---

## 5. Checklist（候选对列表）

**RFC 8445** §6.1.2（Forming the Checklists）、§6.1.2.1（Checklist State）、§6.1.2.2（Forming Candidate Pairs）、
§6.1.2.4（Pruning the Pairs）、§6.1.2.5（Removing Lower-Priority Pairs）、§6.1.2.6（Computing Candidate Pair States）。

**libwebrtc**：`BasicIceController` 持有 `connections_`（所有 pair）+ `unpinged_connections_`/`pinged_connections_`；
选下一个要 ping 的对在 `FindNextPingableConnection`（:124），规则：selected 优先 → weak 时每个网络一个 → 最早未 ping → 未 ping 的。
剪枝在 `PruneConnections`（:754），用 `CompareConnectionCandidates`（:649）比较。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/basic_ice_controller.cc`

**本项目**：`src/p2p/ice_pair.cpp:72`（`IcePairController::AddPair`）登记 `(local, remote)` 对；
`:226`（`DueProbeTargets`）按 `next_probe_ns` 选出本轮要探测的目标；失败对按 backoff 降频（`ice_pair.cpp:233`）。
**缺**：没有 checklist 的 Frozen/Waiting/In-Progress/Succeeded/Failed 完整状态机（只有 `IcePairState` 四态，定义见 `include/go2cpp/p2p/ice_pair.hpp:52`），
没有「lower-priority pair 剪枝」，也没有 pair priority 排序（见 §4.3）。

---

## 6. 连通性检查（Connectivity Checks / STUN）

### 6.1 请求必须带什么

**RFC 8445** §7.1.1（PRIORITY）、§7.1.2（USE-CANDIDATE）、§7.1.3（ICE-CONTROLLED and ICE-CONTROLLING）；
**RFC 8489** §14.5（MESSAGE-INTEGRITY）、§14.6（MESSAGE-INTEGRITY-SHA256）。
USERNAME 格式：`remote_ufrag:local_ufrag`（RFC 8445 §7.2.2）。

**libwebrtc**：`Connection::Ping` 构造 `StunMessage`（`p2p/base/connection.cc`），`StunRequestManager::Send`（`p2p/base/stun_request.cc:55`）发出；
`CheckResponse`（:114）按 transaction id 匹配。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/stun_request.cc`

**本项目**：`src/p2p/p2p_channel.cpp:1770`（`SendCheckDirect`）调 `BuildBindingRequestWire`；
该函数在 `src/p2p/stun_message.cpp:619` 只写 **SOFTWARE** 一个属性：

```text
total = kStunHeaderSize + 4 + kSoftwarePadded
```

**没有** USERNAME、MESSAGE-INTEGRITY、PRIORITY、ICE-CONTROLLED/ICE-CONTROLLING、USE-CANDIDATE。
这是「不是标准 ICE」的最直接证据（只差这一行就能看出来）。同时意味着检查包可被伪造，安全性靠 `p2p_channel.cpp:169`
（`LooksLikeStun`）与 `:178`（`ContainsEndpoint` 来源过滤）兜底，不是 RFC 8445 §7.2.5.2.1 的对称性校验。

### 6.2 响应与对称性

**RFC 8445** §7.2.5.2.1（Non-Symmetric Transport Addresses）：收到 Request 的源地址必须等于发请求的目标地址，否则丢弃。

**libwebrtc**：`P2PTransportChannel::OnReadPacket`（:2201）先按 `Connection` 查找，再交给 `Connection::OnReadPacket`。

**本项目**：`src/p2p/p2p_channel.cpp:1658`（Request 分支）先 `ContainsEndpoint(targets, source)` 再回 Success；
`:1677`（Success 分支）只校验 `pending.Contains(transaction_id)`，**不校验源地址**——
`HandleStun`（:1524）在 ICE 活跃时按 `m_ice.IsKnownPair(source)` 过滤。语义接近但不等价：Success 的源可以是任意地址。

### 6.3 重传与 RTO

**RFC 8445** §14.3（RTO）：RTO = max(500ms, Ta * N)，N 随重传次数增长；§11（Keepalives）。

**libwebrtc**：`StunRequest` 有 `OnSent`/`OnTimeout` 与退避重传（`p2p/base/stun_request.cc`；
`StunRequest::Send` 由 manager 调度），`P2PTransportChannel::check_receiving_interval`（:861）控制接收超时。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/stun_request.cc`

**本项目**：`src/p2p/p2p_channel.cpp:1638`（`TryDirect` 的 `next_check = now + interval`）是**固定间隔重发整轮**，
没有 per-transaction 的 RTO/退避/最大重传次数。`connectivity_checks_sent` 只统计发送量。

---

## 7. 提名（Nomination）

**RFC 8445** §8（Concluding ICE Processing）、§8.1.1（Nominating Pairs）：controlling 方对选中的 pair 在检查请求里带 USE-CANDIDATE；
controlled 方收到后把该 pair 标为 nominated。

**libwebrtc**：
- `P2PTransportChannel::PingConnection`（:2046）：只有 `ICEROLE_CONTROLLING` 才设置 `use_candidate_attr` 或 `nomination`；
- `BasicIceController::GetUseCandidateAttr`（:791）：REGULAR（TODO 未实现，恒 false）、AGGRESSIVE（带）、SEMI_AGGRESSIVE（按 selected/更优判断）；
- `Connection::UpdateState`（`p2p/base/connection.cc:784`）与 nomination 记录（`:593`–`:609`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc`
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/basic_ice_controller.cc`

**本项目**：**没有提名**。`TryDirect`（`p2p_channel.cpp:1625`）收到第一个 Success 或第一个 Request 就直接 `Establish(source, false)`，
等价于「永远是 aggressive、永远不等确认」。`docs/modules/p2p-nat-traversal.md:524` 自述「没有 controlling/controlled 角色与 nomination」，与代码一致。
后果：双方同时探测到不同路径时，会各自锁到不同 pair（一方 A→B，另一方 B→A），且没有第二轮回合纠正。

---

## 8. 角色冲突（Role Conflict）

**RFC 8445** §6.1.1（Determining Role）、§7.3.1.1（Detecting and Repairing Role Conflicts）：
双方都 CONTROLLING 或都 CONTROLLED 时，比较 tie-breaker，较大者为 CONTROLLING；冲突方回 487（Role Conflict）。

**libwebrtc**：`P2PTransportChannel::SetIceRole`（:356）向下传给每个 `Port`；`SetIceTiebreaker`（:376）；
`P2PTransportChannel::OnReadPacket` 的 `:2229`（`ICEROLE_CONTROLLED` 时按接收路径切换）与 `:1754`/`:1846`/`:2050`（CONTROLLING 分支）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc`

**本项目**：`grep -rn 'IceControlled\|IceControlling\|RoleConflict\|tie_breaker' src/p2p include/go2cpp/p2p` **0 命中**；
`P2PConfig`（`p2p_channel.hpp:123` 起）没有 role/tie-breaker 字段。**完全缺失**。

---

## 9. TURN：分配与中继

### 9.1 Allocate

**RFC 8656** §3.2、§6、§7.1；RFC 5766 §6.1。长期凭据：401 + REALM/NONCE，后续请求带 MESSAGE-INTEGRITY。

**libwebrtc**：`TurnPort::SendRequest`（:1133）→ `TurnAllocateRequest`；成功 `OnAllocateSuccess`（:863）；
错误 `OnAllocateError`（:881）；分配状态机还包含 `STATE_READY`/`STATE_RECEIVEONLY`（`:865`、`:908`）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/turn_port.cc`

**本项目**：`src/p2p/turn_client.cpp:203`（`RelayClient::Allocate`）发 `kAllocateRequest`；
`:242`（`Refresh`）续租；续租间隔由 `p2p_channel.cpp:250`（`RelayRefreshInterval`，lifetime/3，下限 100ms）决定。
**没有** 401/438 挑战、REALM/NONCE、MESSAGE-INTEGRITY（`turn_client.cpp` 只用 STUN 属性常量，没有 HMAC 调用）。

### 9.2 Permission / ChannelBind

**RFC 8656** §3.3（Permissions）、§3.5（Channels）、§9（Permissions）、§10（CreatePermission）、§12（Channels）、§12.1（ChannelBind）。
**libwebrtc**：`TurnPort::CreateOrRefreshEntry`（:1215）→ `TurnCreatePermissionRequest::Prepare`（:1645）→ `TurnChannelBindRequest::Prepare`（:1717）；
`TurnEntry::SendCreatePermissionRequest`（:1793）/`SendChannelBindRequest`（:1799）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/turn_port.cc`

**本项目**：`src/p2p/relay_protocol.hpp:59` 的消息类型只有 Allocate/Refresh/Release/SendIndication/DataIndication/Error 共 9 种；
**没有** CreatePermission、ChannelBind、ChannelData。中继数据走 `kSendIndication`/`kDataIndication`（`turn_client.cpp:298`/`:335`），
即「每包带端点头的 indirection」，没有 channel number 的 4B 头优化。

### 9.3 中继数据面

**RFC 8656** §11（Send and Data Methods）、§12.5（ChannelData Message）。
**libwebrtc**：`TurnPort` 的 `TurnEntry` 在 ChannelBind 成功后用 channel id 收发（`p2p/base/turn_port.cc` 的 `TurnEntry`），
`TurnPort::HandleDataIndication` 处理 Data indication。

**本项目**：`src/p2p/turn_client.cpp:298`（`RelayClient::SendTo`）与 `:335`（`RecvFrom`）；
`src/p2p/relay_protocol.cpp` 的 16B 头 + body（family/port/address 编码见 `relay_protocol.hpp:24`）。

---

## 10. ICE restart

**RFC 8445** §9（ICE Restarts）：新 ufrag/pwd、generation 递增、旧候选对作废、重新收集与检查。

**libwebrtc**：`P2PTransportChannel::MaybeStartGathering`（:867）——若 `allocator_sessions_` 为空或
`IceCredentialsChanged(...)`（新 ufrag/pwd），则停旧 session、建新 session、重新 `OnCandidatesReady`；
`:886`–`:898` 还记录 `IceRestartState`（CONNECTED/CONNECTING/DISCONNECTED）。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc`

**本项目**：**没有 ICE restart**。`P2PConfig`（`p2p_channel.hpp:123`）没有 `ice_ufrag`/`ice_pwd` 字段；
`RebindLocalSocket`（`p2p_channel.cpp:854`）只换本地 socket 并重采集候选，`SessionId`/状态保持不变（`:910` 注释），
语义是「换出口」而不是「重启 ICE」。要 restart 只能销毁 `P2PChannel` 重建。

---

## 11. 连接迁移与 keepalive

**RFC 8445** §11（Keepalives）：默认 15s 发送 STUN Binding indication/request 维持 NAT 映射；
§12（Data Handling）：收到数据可触发 controlled 方切换（libwebrtc `:2227`–`:2232`）。

**libwebrtc**：
- `P2PTransportChannel::MaybeSwitchSelectedConnection`（:317/:326）——按 `IceControllerEvent` 切 selected；
- `Connection::UpdateState`（:784）——按 `write_state`/`receiving` 更新 pair；
- `P2PTransportChannel::OnReadPacket`（:2201）——controlled 方收到数据后触发切换。
URL：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/p2p_transport_channel.cc`

**本项目**：
- keepalive：`src/p2p/p2p_channel.cpp:1327`（`MaybeSendKeepalive`），间隔 `keepalive_interval{15000}`（`p2p_channel.hpp:145`），
  RTT 由 keepalive 往返测量（`P2PStats::rtt_ms`，`p2p_channel.hpp:115`）；
- 迁移：`p2p_channel.cpp:1215`（`EvaluateSwitchover`）→ `ice_pair.cpp:341`（`EvaluateLocked`）：
  当前对超时未收包 → 找 `BestWritableLocked` → 冷却期防抖 → 切换但**不改 P2PState/序列号**（`:1229` 注释）；
- 本端换出口：`p2p_channel.cpp:854`（`RebindLocalSocket`），限制「同地址族、仅直连态」。

---

## 12. 本项目逐文件对照

| 文件 | 已有能力 | 缺什么 | 证据行 |
|---|---|---|---|
| `src/p2p/stun_message.cpp` | STUN 编解码、XOR-MAPPED、ERROR-CODE、FINGERPRINT 常量 | MESSAGE-INTEGRITY 计算、USERNAME 校验、PRIORITY 属性 | `:619`（只写 SOFTWARE） |
| `src/p2p/stun_client.cpp` | Exchange/Binding、NAT 类型检测（RFC 3489 四测试） | 事务重传/RTO、鉴权、CHANGE-REQUEST 之外的 RFC 5780 测试 | `:183`、`:295`、`:323` 注释 |
| `src/p2p/stun_server.cpp` | 4 socket、CHANGE-REQUEST、OTHER-ADDRESS（RFC 5780 行为发现） | 鉴权、TLS、配额 | `:93`、`:255` |
| `src/p2p/candidate.cpp` | 四类型、RFC 公式、序列化/解析 | 冗余去重、pair priority、mDNS 混淆 | `:118`、`:132`、`:244` |
| `src/p2p/p2p_channel.cpp` | 收集、直连优先、70/30 预算、检查、热切换、rebind | 角色/提名/完整性/restart/pair priority | `:341`、`:521`、`:1625`、`:1215`、`:854` |
| `src/p2p/transport.cpp` | UDP 收发、地址枚举、recv buffer | 无（这是正确的底层） | `:71`、`:307` |
| `src/p2p/turn_client.cpp` | 自研中继 Allocate/Refresh/Send/Recv | 标准 TURN（鉴权/权限/Channel） | `:203`、`:242`、`:298` |
| `src/p2p/relay_protocol.hpp` | 16B 头、紧凑 body、零拷贝视图 | 标准 TURN 线格式 | `:6`（自述非 RFC 5766） |
| `src/p2p/ice_pair.cpp` | pair 表、可写/收包、切换冷却、回切 | checklist 状态机、pair priority | `:72`、`:226`、`:341` |

---

## 13. 差距矩阵

| 机制 | libwebrtc 做法 | 本项目现状（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| host 候选 | `port.cc::AddAddress`:252 | `p2p_channel.cpp:351` | 无接口/网卡事件；只有启动时枚举 | 先加 `NetworkChange` 回调，重跑 `CollectLocalCandidatesLocked` |
| srflx 候选 | `stun_port.cc` + `AddAddress` | `p2p_channel.cpp:385` | base 语义错（`:393` 用 mapped 兜底） | 修 base：通配绑定时用 `EnumerateLocalAddresses` 的首个地址 |
| relay 候选 | `turn_port.cc::OnAllocateSuccess`:863 | `p2p_channel.cpp:400`（G2TR） | 不能接 coturn | 按 RFC 8656 §6 实现标准 Allocate（见 §14） |
| foundation | `port.cc::ComputeFoundation`:99（CRC32） | `candidate.cpp:224`（FNV-1a） | 算法不同但语义等价；无去重 | 加 §5.1.3 的冗余消除 |
| 候选优先级 | `AddAddress`:271 + `GetPriority` | `candidate.cpp:132` | 公式一致 | 无 |
| pair priority | `connection.cc` + `CompareConnectionCandidates`:649 | `p2p_channel.cpp:521`（只按远端 priority） | 缺 G/D 公式与 tie-break | 按 RFC 8445 §6.1.2.3 实现 `PairPriority(G,D)` |
| checklist | `FindNextPingableConnection`:124 / `PruneConnections`:754 | `ice_pair.cpp:226`（DueProbeTargets） | 无剪枝/无完整状态机 | 先加 pair 排序，再加「低优先级对冻结」 |
| 检查请求属性 | `connection.cc::Ping`（USERNAME/M-I/PRIORITY/USE-CANDIDATE） | `stun_message.cpp:619`（仅 SOFTWARE） | 无认证/无优先级/无提名 | 先加 MESSAGE-INTEGRITY（HMAC-SHA1，需 ufrag/pwd） |
| 事务重传 | `stun_request.cc::Send`/`CheckResponse`:55/:114 | `p2p_channel.cpp:1638`（固定间隔整轮） | 无 RTO 退避/无最大次数 | 给 `PendingChecks` 加 per-id 的 deadline 与重传计数 |
| 提名 | `GetUseCandidateAttr`:791 + `PingConnection`:2046 | 无（收到即 Establish，`:1625`） | 双方会锁不同对（无提名时） | 加 ICE-CONTROLLED/CONTROLLING + tie-breaker |
| 角色冲突 | `SetIceRole`:356 / `SetIceTiebreaker`:376 | 无（0 命中） | 冲突时无 487 修复 | 同上，一起做 |
| TURN 权限 | `turn_port.cc::CreateOrRefreshEntry`:1215 | 无 | 任何人可向 relay 地址发包 | 实现 CreatePermission（RFC 8656 §9） |
| ICE restart | `MaybeStartGathering`:867（credentials 变化） | 无（只有 `RebindLocalSocket`:854） | 不能滚动换凭据 | 在 `P2PConfig` 加 ufrag/pwd，`Connect` 时比对旧值触发重建 |
| 迁移 | `MaybeSwitchSelectedConnection`:317 | `p2p_channel.cpp:1215` + `ice_pair.cpp:341` | 已有防抖/回切；缺 consent（RFC 7675） | 加「收到数据才确认可写」的 consent 计时器 |

---

## 14. 最小复现路径（按依赖排序）

1. **先补 ufrag/pwd 与 MESSAGE-INTEGRITY**：`P2PConfig` 加两字段，`BuildBindingRequestWire` 增 USERNAME + MESSAGE-INTEGRITY（HMAC-SHA1，RFC 8489 §14.5），
   验证：用 `tests/` 里现有 STUN 消息测试断言属性顺序与长度。
2. **再加角色与 tie-breaker**：在请求里加 ICE-CONTROLLED/ICE-CONTROLLING（RFC 8445 §7.1.3），冲突时回 487；验证：两个 `P2PChannel` 都设 CONTROLLING，断言一方转为 CONTROLLED。
3. **再加提名**：controlling 方对 selected pair 带 USE-CANDIDATE；验证：抓包看到检查包带 0x0025 属性，且双方 `SelectedPairRemote()` 一致。
4. **pair priority**：实现 §6.1.2.3 公式并替换 `SortEndpointsByRemotePriority`；验证：构造 (G,D) 四组边界值单测。
5. **标准 TURN**：按 RFC 8656 §6/§9/§12 实现 Allocate（含 401 挑战）→ CreatePermission → ChannelBind；验证：与 coturn 互通抓包。
6. **ICE restart**：credentials 变化时停旧 pair、清 `PendingChecks`、重收集；验证：restart 后 `SwitchGeneration` 递增且数据不中断超过 1 个 RTT。

---

## 15. 旧结论纠正

| 旧说法（出处） | 现状 | 证据 |
|---|---|---|
| 「无 ICE/STUN/TURN」（survey:17、:65、:66、:223） | 有简化实现 | `src/p2p/` 15 文件；`p2p_channel.cpp:1625`、`turn_client.cpp:203` |
| 「无完整连通性检查」（vs-webrtc:115） | 有检查，但无认证/提名 | `p2p_channel.cpp:1625`、`stun_message.cpp:619` |
| 「只有 UDP 直连 + token 配对表」（survey:18） | 已有 srflx/relay 候选与中继 | `p2p_channel.cpp:385`、`:400` |
| 「单路径，对端换网即断」（p2p-nat-traversal.md §6.7） | 已有候选对热切换 | `p2p_channel.cpp:1215`、`ice_pair.cpp:341` |

> 仍成立的缺口：角色/提名/MESSAGE-INTEGRITY/标准 TURN/ICE restart —— 这五项是「能与浏览器/coturn 互通」的硬门槛。

## 16. 第二遍复核记录（2026-11-12）

> 复核基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `fa6d826`（v1 写作时为 `699e96a`）。方式：逐条 `sed -n` 抽样 + `grep` 复跑。
> 编号说明：模板要求写作「12.」，但本文件既有 §12 为「本项目逐文件对照」，重号会造成两节同名序号，故顺延为 §16。
> 统计口径同 01：带文件名引用 + 裸 `:NNN` 引用分别计数。

- **核对条数**：82 条引用（16 条带文件名 + 66 条裸 `:NNN`；§12 逐文件表 9 行、§13 差距矩阵 15 行全部逐格核对）。libwebrtc 侧行号沿用首轮结果。
- **修正条数**：12 条事实（13 处文字）。
- **回滚一处误判**：§11 的 `:1229` 首轮判为「应在 1228」是误读——`// step3: 状态保持 kConnected` 正是 `:1229`，已恢复原文。

| # | 位置 | 原文 | 修正后 | 证据 |
|---|---|---|---|---|
| 1 | 头部基线 | HEAD `699e96a` | `fa6d826` | `git log --oneline -1` |
| 2 | §3.2 `:395` | base 赋值在 `:395` | `:393` | `p2p_channel.cpp:393` 为 `candidate.base = local.valid() && ... ? local : *mapped` |
| 3 | §4.2 `:415` | local_pref 在 `:415` | `:417` | `:417` 为 `65535U - std::min<std::size_t>(index, 255U)` |
| 4 | §6.3 `:1628` | `next_check = now + interval` 在 `:1628` | `:1638` | `:1628` 是 `next_check = started` 的初始化，`:1638` 才是 `next_check = now + interval` |
| 5 | §13 表 `:1628` | 同上 | `:1638` | 同上 |
| 6 | §5 | `IcePairState` 四态在 `ice_pair.cpp:25` | `include/go2cpp/p2p/ice_pair.hpp:52` | `ice_pair.cpp:25` 是 `IcePairStateName` 函数 |
| 7 | §10 `:907` | 注释在 `:907` | `:910` | `:910` 为「保持 kConnected，不发布 Gather 中间态」 |
| 8 | §8 `hpp:121` | `P2PConfig` 起于 `p2p_channel.hpp:121` | `:123` | `:123` 为 `struct P2PConfig {` |
| 9 | §10 `hpp:121` | 同上 | `:123` | 同上 |
| 10 | §11 `hpp:116` | `rtt_ms` 在 `:116` | `:115` | `:115` 为 `double rtt_ms = 0.0;` |
| 11 | §3.1 `hpp:159` | `gather_loopback`+`max_local` 都在 `:159` | `:151`/`:159` | `:151` 为 `gather_loopback_candidates`，`:159` 为 `max_local_candidates` |
| 12 | §9.3 `hpp:27` | 端点编码在 `relay_protocol.hpp:27` | `:24` | `:24` 为 `family(1) + port(2) + address(4/16)` |
| 13 | §15 | `src/p2p/` 16 文件 | 15 个 | `ls src/p2p` 计数 15 |

- **已验证仍成立的核心断言**：
  - 角色/提名/tie-breaker 完全缺失：`grep -rn 'IceControlled\|IceControlling\|RoleConflict\|tie_breaker' src/p2p include/go2cpp/p2p` = 0 命中（§8、§13）。
  - 检查请求只带 SOFTWARE：`stun_message.cpp:619` `BuildBindingRequestWire` 只调一次 `WriteAttribute(... kStunAttributeSoftware ...)`（§6.1）。
  - 无 MESSAGE-INTEGRITY 实现：`src/p2p` 中 `hmac` 只出现在 `relay_protocol.hpp:28`、`stun_message.hpp:15` 的注释。
  - 无 ICE restart：`P2PConfig`（`:123`）无 ufrag/pwd 字段（§10）。
  - 无 pair priority：`SortEndpointsByRemotePriority`（`p2p_channel.cpp:1609`）仍只按远端自身 priority 排序（§4.3）。
- **未修正 / 保留原结论**：
  - §13「缺 consent（RFC 7675）」保留：`consent` 仅在 `p2p_channel.cpp:1541` 注释出现，无计时器实现；`ice_pair.cpp:291` 的 `no_receive_timeout` 是接收超时判定，不是 consent freshness。
  - §5 的 `ice_pair.cpp:233` 保留：`:233` 正是 `if (record.state == IcePairState::kFailed && !record.writable)` 的 backoff 判断行。
