# 候选对热切换（连接迁移）

> 文件：`include/go2cpp/p2p/ice_pair.hpp`、`src/p2p/ice_pair.cpp`、
> `include/go2cpp/p2p/p2p_channel.hpp`、`src/p2p/p2p_channel.cpp`
> 测试：`tests/p2p/test_ice_switchover.cpp`
> 目标：**网络切换（WiFi→4G、NAT 重绑定、端口映射过期）时换底层路径，而不是断连重连**。
> 覆盖两条腿：**对端地址变**（候选对热切换，§1–§7）与**本端地址变**（本地 socket
> 重建，§9）。

---

## 1. 一句话契约

连接建立后，`P2PChannel` 会持续探测所有候选对；当**当前选定对**超过
`no_receive_timeout` 没有收到**任何**包时，切到**优先级最高的可写对**：

- `state()` 仍是 `kConnected`，**不经过** `kConnecting`/`kFailed`；
- `SessionId()` **不变**（上层 mux / WebSocket / RPC 流感知不到迁移）；
- `Send()` / `Recv()` 签名与语义不变，只换 `PeerEndpoint()`；
- 发送序列号**不重置**（对端不会看到假缺口）。

换句话说：**热切换改变的是「发给谁」，不是「有没有连接」**。

**本地 socket 重建**（`P2PChannel::RebindLocalSocket()`，§9）是同一目标的另一条腿：
上面这套机制换的是「发给谁」，它换的是「本端从哪个地址发」。WiFi→4G 本端 IP 变了
以后旧 socket 绑在已经失效的地址上，只有重建 socket 才能继续发——契约同样要求
`SessionId()` / 状态 / 发送序列号不变。

---

## 2. 能力与状态

### 2.1 两个状态（对齐 WebRTC 的 `Connection::writable()` / `receiving()`）

| 状态 | 判定 | 含义 | 用途 |
|------|------|------|------|
| `writable` | 该对**曾收到过**成功的 STUN 检查响应，或收到对端的检查请求（收到请求即证明双向可达，回 Success 后成立） | 发出的包能到达对端 | 有资格被选为切换目标 |
| `receiving` | 最近 `no_receive_timeout` 内收到过该对的**任意**包（数据/keepalive/STUN） | 对端的包还能回来 | 判定「当前对已死」 |

`receiving` 的起点取 `max(最近收包时刻, 被选定时刻)`：刚切过去的新对还没有收包
样本，用「被选定时刻」兜底一个宽限期，否则它会立刻被判死、来回切换。

### 2.2 切换判定（`IcePairController::Evaluate`）

| # | 条件 | 结论 |
|---|------|------|
| 1 | 功能关闭 / 没有选定对 | `kNone` |
| 2 | 当前对 `receiving == true` | `kNone`（默认不回切） |
| 3 | 当前对 `receiving == true` 且允许回切、存在「可写 + 在收包 + 优先级**严格更高**」的旧对、冷却期已过 | `kSwitchBack` |
| 4 | 当前对收包超时，且**没有**可写备用对 | `kNoCandidate`（保持当前对，**不断链**） |
| 5 | 当前对收包超时，有可写备用对，但冷却期未过 | `kCooldownBlocked`（选定对**不**改变） |
| 6 | 当前对收包超时，有可写备用对，冷却期已过 | `kSwitch`（切到优先级最高的可写对） |

「最优可写对」按组合优先级 `2^32×MIN + 2×MAX + (G>D)`（RFC 8445 §6.1.2.3）取最大，
同优先级取更近收过包的那条。**不要求目标对已经 `receiving`**：网络刚切过去时它
只可能「可写」，强迫它先收到包才允许切换等于永远不切。

### 2.3 可观测点

| API | 语义 |
|-----|------|
| `SessionId()` | 会话 ID：**热切换不变**，只有新建 `P2PChannel` 才变 |
| `SwitchGeneration()` | 切换代数：每次真正换选定对 +1（回切也算） |
| `CandidatePairs()` | 全部候选对快照（`writable`/`receiving`/`priority`/`rtt_ms`/计数） |
| `SelectedPairRemote()` | 当前选定对的远端（未连接/中继返回无效端点） |
| `EvaluateIceSwitchover()` | 外部驱动一次评估（无收发流量但仍需及时迁移的事件循环用） |
| `RebindLocalSocket(bind)` | 本端地址变化后重建 socket；`port() == 0` 沿用旧端口，会话不变（§9） |
| `P2PStats::ice_probes_sent` / `ice_pair_switches` | 探测包数 / 切换次数 |

---

## 3. 参数

`P2PConfig::ice_switchover`（类型 `IceSwitchoverConfig`）：

| 参数 | 默认 | 含义 | 调参建议 |
|------|------|------|----------|
| `enabled` | `true` | 总开关。关闭后不注册候选对、不发探测包、`Recv()` 不走备用对判定 | 单对场景自动无效，不必手动关 |
| `no_receive_timeout` | `1000ms` | 「不再接收」阈值；`0` 表示禁用该判定（永不因超时切换） | 移动网络 1–2 s；稳定 WiFi 可降到 500 ms |
| `allow_switch_back` | `false` | 原对恢复后是否回切（仅在优先级严格更高、且在收包时） | 默认关闭以避免抖动；路径质量差异大且能容忍抖动时再开 |
| `switch_cooldown` | `2000ms` | 两次切换的最小间隔；`0` 表示不限制 | 建议 ≥ 2 × `no_receive_timeout` |
| `probe_interval` | `500ms` | 主动探测间隔 | 越小迁移越快、包越多；500 ms 与 WebRTC ping 周期同量级 |
| `max_check_failures` | `3` | 从未成功过的对连续失败多少次后标记 `kFailed`（探测降频） | |
| `failed_probe_backoff` | `2` | `kFailed` 对的探测间隔倍数 | 防黑洞地址探测风暴 |
| `max_pairs` | `32` | 候选对上限 | 超出后新对注册失败（不影响已注册对） |

与 ICE 角色/提名相关的参数也在同一结构里（2026-11 新增）：

| 参数 | 默认 | 含义 |
|------|------|------|
| `role` | `kControlling` | 本端 ICE 角色；`P2PConfig::ice_role` 会覆盖它 |
| `tie_breaker` | `0` | 0 表示构造时生成安全随机值；冲突裁决要求稳定 |
| `nomination_mode` | `kAggressive` | aggressive：检查成功即提名；regular：等 Success 再提交 |
| `checklist.enabled` | `false` | 显式打开才启用 RFC 8445 checklist 状态机（Frozen/Waiting、pacing、per-pair 事务上限） |

**默认值的理由**：`no_receive_timeout=1s` 与 WebRTC 的 `receiving_timeout`
量级一致；`switch_cooldown=2s` 保证一次迁移后至少两个探测周期内不再动，
避免「切过去→新对还没收包→又切回来」的振荡；`allow_switch_back=false`
是因为弱网下「时通时不通」的旧路径更容易让上层看到地址反复变化。

---

## 4. 实现要点

1. **注册时机**：`Connect()` 算出直连目标后、打洞之前，把
   「本地候选 × 远端直连候选」注册进 `IcePairController`。中继候选不注册。
2. **按远端去重**：本模块所有本地候选共享**同一个 socket**（`SendTo` 的源地址
   由内核路由决定），「同一远端 + 不同本地候选」在物理上是同一条路径。逐对
   注册会出现「代数涨了但 `peer` 没变」的假切换，因此每个远端只保留本地
   优先级最高的那条。
3. **门控**：`m_ice_active` 只在候选对 ≥ 2 时为 `true`；单对场景下 `Recv()` 的
   收发热路径不碰控制器、不发探测包，行为与未引入该功能时一致。
4. **探测**：`Recv()` 循环里按 `probe_interval` 向所有对发 STUN Binding Request
   （`DueProbeTargets` 决定这一轮发给谁）；对端的成功响应或主动请求把该对置为
   `writable`。探测包同时兼任 NAT 映射保活。
5. **来源校验**：业务包只接受「选定对端」或「已确认可写的备用对」的来源。
   候选对来自信令交换，第三方地址不在集合里——这条约束替代了原来「只认
   `peer` 一个地址」的校验，不会被放宽成任意源可注入。
6. **提交点**：`EvaluateSwitchover()` 是唯一的切换提交处。它只做
   `PublishStateIfOpen(kConnected, new_peer)`，**不**改状态、**不**重置
   `m_last_data_sequence`，并重置收包/keepalive 计时到 `now`。

---

## 5. 与 WebRTC 的差异

对照 `p2p/base/basic_ice_controller.cc`（`SelectConnection`/
`ShouldSwitchConnection`）、`p2p/base/p2p_transport_channel.cc`
（`SwitchSelectedConnectionInternal`）、`p2p/base/connection.h`
（`writable()`/`receiving()`）。

| 维度 | WebRTC | 本实现 | 影响 / 说明 |
|------|--------|--------|-------------|
| 候选对与 socket 的关系 | 每个网络（`Port`）有独立 socket，local candidate 对应独立收发端口；网络变化时新建 `Port` 并保留旧 `Port` 一段时间 | 单 socket，多本地候选共享；按远端去重；**本端地址变化时用 `RebindLocalSocket()` 显式重建**（§9） | 同端口换 IP 已覆盖；**换端口 / 凭据级 ICE restart 仍不支持**（需要信令传播新候选） |
| 提名（nomination） | regular/aggressive nomination，`useCandidate` 位 | 已实现 aggressive/regular：controlling 端在检查里挂 USE-CANDIDATE，controlled 端收到后提名；`Connect()` 的首个成功对仍会先被 `Select()` | 初始选对与提名解耦：先连通再按 RFC 8445 补提名，提名不阻塞数据面 |
| 切换判据 | `IceControllerEvent`（`REMOTE_CANDIDATE_ADDED` / `NETWORK_CHANGE` / `SELECTED_CONNECTION_NOT_RECEIVING` / `REMOTE_CANDIDATE_GENERATION_CHANGE`…）+ 综合比较 `writable`/`receiving`/RTT/优先级 | 仅「收包超时 → 最高优先级可写对」 | 不主动切到 RTT 更好的路径；弱网抖动时可能选到 RTT 稍差的路径 |
| receiving 阈值 | `Connection::receiving_timeout_`，由 ping 周期推导（量级 1 s） | 固定 `1000ms`，可配 | 语义对齐；**具体上游常量值未在本地源码逐行核对**，本实现取同量级 |
| ICE restart | 应用层 `SetIceParameters` 换 ufrag/pwd，旧凭据保留，generation 排序 | 无凭据层，无 restart | 不做凭据轮换；NAT 映射彻底过期后仍需上层重建 |
| 旧路径生命周期 | 切换后旧 `Connection` **不销毁**，继续探测，可回切；`PresumedWritable()` 让 TURN-TURN 在 permission 未建好时也报可写 | 旧对不销毁、继续探测，但业务包**单发**只走选定对 | 无「双写」；切换瞬间在途包会丢，靠上层重传 |
| 抖动抑制 | `initial_select_dampening`、receiving 宽限、network 比较 | 冷却期 + 新对宽限期（`selected_since` 兜底） | 机制不同、目标一致 |
| 中继 | TURN 对参与 pair 比较与切换 | relay 不参与（`m_ice_active` 只在直连时成立） | 中继态网络切换仍需重连 |
| 多路径 | 无（WebRTC 也不做吞吐聚合） | 无 | 两边一致 |

---

## 6. 不适用范围

1. **中继连接（`IsRelayed() == true`）**：不注册候选对、不切换；中继态断线只能重连。
2. **本地地址变化**：`RebindLocalSocket()`（§9）覆盖「**换 IP、沿用端口**」；
   **换端口不覆盖**——对端的候选对里只有旧端口，没有信令传播新候选时它的包会全部
   打到黑洞（UDP 没有端口迁移语义），需要 ICE restart。**能覆盖的是**：对端地址变化
   （NAT 重绑定、多宿主、端口映射过期后对端换端口）、对端多候选中的某条路径中断、
   本端换 IP（同端口）。
3. **不提供可靠传输**：切换期间的丢包由上层负责（RTP/QUIC/RPC 自身的重传）。
4. **对端必须是本模块**：对端若只接受固定源地址且不跑候选对探测，切换后的
   业务包会被它丢弃。
5. **不做 NAT 映射保活之外的保活**：映射彻底过期（例如长时间休眠）后不保证
   仍能直连，需要重新收集候选。
6. **不适用于多路径并发聚合**（MPTCP / QUIC multipath 式吞吐叠加）。
7. **单候选对场景不启用**：没有可切换目标，功能自动关闭（零额外开销）。

---

## 7. 测试与验证

`tests/p2p/test_ice_switchover.cpp`（无外部框架，`P2P_CHECK` + `Summary`）：

| # | 场景 | 断言 |
|---|------|------|
| 1 | 当前对停止收包（注入时钟推进 1.5 s） | `kSwitch`、`event.from/to` 正确、`generation()==1`、选定对改变 |
| 2 | 原对恢复（更高优先级、且 writable+receiving） | `kNone`，选定对**仍是**当前对，代数不变 |
| 3 | 打开 `allow_switch_back` 后原对恢复 | `kSwitchBack`、切回、代数 +1 |
| 4 | 冷却期 | 冷期内 `kCooldownBlocked` 且选定对不变；冷期过后可切 |
| 5 | 无可用备用对 | `kNoCandidate`，保持当前对（不断链） |
| 6 | 探测调度 | 首轮全放行、`probe_interval` 生效、`kFailed` 对探测间隔翻倍 |
| 7 | 快照/查询 API | 排序、`writable`/`receiving`、RTT EWMA、`Clear()` 语义 |
| 8 | 真实双通道在线验证 | 切断 A 的当前路径入向后触发热切换；`SessionId()` 不变、`state()==kConnected`、`SelectedPairRemote()` 改变、切换后出向仍可达 |
| 9 | 真实双通道：本端换 IP（同端口）+ `RebindLocalSocket()` | 重建返回 true；`SessionId()` 不变、`state()==kConnected`、`LocalEndpoint()` 换到新地址且**端口沿用**、`PeerEndpoint()` 不变、候选对全部按新本地地址重注册、重建后 `Send()` 立即可用、**双向恢复 ≤ 1 s** |
| 10 | 重建失败（`192.0.2.1`，RFC 5737 TEST-NET-1）与未连接态 | 返回 false 且 `LastError()` 非空；SessionId/状态/端口/peer 全部不变；回滚后旧路径仍可用；未连接态直接拒绝 |
| 11 | Checklist 状态机与随机不变量（G10） | Frozen/Waiting 推进、pacing、per-pair 事务上限、随机操作序列下状态机不崩溃 |

实测（Linux 6.x，12 核，2026-11-08 晚；含场景 9/10）：

- `p2p_test_ice_switchover`：`checks=3920 failures=0 skips=0`（2026-11-17，HEAD
  `d23a921`，`.build-t3-p2p`；2026-11-08 记录为 145，之后补了 G10 checklist /
  随机不变量用例）
- 场景 9 实测：本机 5 个单播地址，重建前 `local=0.0.0.0:56222`、
  重建后 `local=10.255.255.254:56222`（端口沿用）、候选对 5 条全部换 local、
  `A→B=1 B→A=1`、**双向恢复 649–654 ms（5 轮）**、`SessionId` 不变、
  代数 A=1 B=1（双方各自的热切换各切了一次，收敛到实际可达的那条）。
- 场景 10 实测：`RebindLocalSocket(192.0.2.1)` 返回 false（`bind` 报
  `Cannot assign requested address`），回滚后旧路径 `SendReceive` 仍成功。
- 判别力反证：把 `RebindLocalSocket` 短路成 `return true`（不换 socket）后同一套
  测试 **9 个断言失败**（本地端点、候选对 local、对端未切换、绑定失败必须 false 等），
  说明这些断言抓的确实是「有没有真的重建」，不是空转。
- `ctest -R p2p`：10/10 通过（2026-11-17，HEAD `d23a921`；9 个 `p2p_test_*` +
  `go2cpp_p2p_cross_test`，总耗时 45.15s）。

---

## 8. 后续可做

1. **ICE restart / 凭据 generation**：NAT 映射过期后重新收集候选并让新候选优先，
   不动连接。
2. **换端口迁移**：`RebindLocalSocket()` 只覆盖「同端口换 IP」；换端口需要把新候选
   经信令传给对端（`AddRemoteCandidate` + 候选对重注册），再配合 ICE restart。
3. **切换双写窗口**：切换后 3–5 s 内双发，验证新路径可用后再摘旧路径
   （见 `docs/research/webrtc-public-network.md` §5「新旧并存」建议）。
4. **按 RTT 选优**：把 `rtt_ms` 纳入 `BestWritable` 的比较，而不只看静态优先级。

---

## 9. 本地 socket 重建（2026-11-08 新增）

### 9.1 为什么需要

热切换只能换「发给对端的哪个地址」。WiFi→4G 换网卡后**本端** IP 变了，旧 socket
仍绑在已失效的地址上——对端的包打不到、本端的包发不出去，表现就是「连不上但
状态还是 kConnected」。旧做法只能重建整个 `P2PChannel`，代价是 mux / WebSocket /
RPC 会话全部重置（用户看到掉线）。

### 9.2 API 与契约

```cpp
bool P2PChannel::RebindLocalSocket(const Endpoint& bind_endpoint);
```

| 输入 | 语义 |
|------|------|
| `bind_endpoint` 端口非 0 | 用它（调用方自己保证对端知道这个端口） |
| `bind_endpoint` 端口为 0 | **沿用旧 socket 端口**——换 IP 的标准用法 |

| 返回 | 语义 |
|------|------|
| `true` | 新 socket 已接管、本地候选已重采集、候选对已按新本地地址重注册；`SessionId()` / 状态 / 发送序列号不变 |
| `false` | 没有发生切换（或绑定失败已回滚）；读 `LastError()` 区分「参数/状态不对」与「新地址不可用」；**不要**据此认定连接已断 |

**前置条件**：`state() == kConnected`（中继态 / 失败态 / 未连接一律拒绝）。
**并发约束**：不得与其他线程的 `Send`/`Recv` 并发（内部会关闭并替换 socket）。

### 9.3 内部步骤（`Impl::RebindLocalSocket`）

1. 前置校验（未关闭 / 直连态 / 有传输 / 端点有效）；
2. 端口兜底：`port()==0` 时用旧端口；
3. **先释放旧绑定再建新 socket**：依赖 `SO_REUSEADDR` 让两个 socket 共存虽然通常
   可行，但「谁收包」由内核地址匹配规则决定、跨平台行为不可控；失败则
   `RestoreTransportBinding(old_local)` 把旧端点绑回来回滚；
4. 原子替换裸传输指针（`m_transport_raw`），旧 transport 退役到 Impl 析构
   （`m_retired_transports`，防并发调用栈里的裸指针 UAF）；
5. 中继客户端退役（`m_relay` 置空、对象移入 `m_retired_relays`）——它持有旧
   transport 裸指针；
6. 重采集本地候选（**不发布 kGathering**，状态保持 kConnected）；
7. 按「新本地候选 × 现有远端候选」重注册候选对，并把当前 peer 重新设为选定对
   （`RegisterCandidatePairs` 内部会 `Clear()`，不重新 `Select` 的话 controller 会
   处于「无选定对」状态，`Evaluate()` 永远返回 `kNone`）；
8. 计时基线重置到 now；`m_session_id` / `m_send_sequence` / `P2PState` 一律不动。

### 9.4 双方收敛过程（实测 649–654 ms）

```
A 换 IP（旧端口 P）                     B（对端）
  │ RebindLocalSocket(new_ip:P)          │
  │  └ 新 socket 绑 new_ip:P             │
  │  └ 候选对 local 全部换成 new_ip:P     │
  │                                      │
  ├── STUN 检查 → B 的候选地址 ─────────→ │ B 收到（源=new_ip:P），
  │                                      │ IsKnownPair=true → 回 Success
  │ ←──────────── Success ───────────────┤ 并把自己那条对标记 writable
  │                                      │
  │（A 的 selected 对指向 B 的旧地址，    │ B 的 selected 对指向 A 的旧地址，
  │  收不到包 → no_receive_timeout 后    │  同样收不到包 → 超时后切到
  │  切到「实际回包的那条」）             │  能收到 Success 的 new_ip:P）
  │                                      │
  └──────── 双向恢复（≈ 1 个 no_receive_timeout + 1 个探测周期）────────┘
```

**为什么双方都会切一次**：换网卡是「双向同时断」。A 的 selected 对（远端固定是
B 的地址）因为收不到 B 的包被判死；B 的 selected 对（远端是 A 的旧地址）同理。
两边各自收敛到「真的能收到包的那条」，这是正确行为，不是抖动——`SessionId` 全程不变。

### 9.5 不覆盖的情况

| 情况 | 后果 | 出路 |
|------|------|------|
| **换端口**（不是换 IP） | 对端候选对里只有旧端口，包全部打到黑洞 | ICE restart（新候选经信令交换） |
| 中继态（`IsRelayed()`） | peer 是 TURN 出口，重建会拆掉 allocation | 重连 |
| 对端也在换 IP 且**没有**预先交换候选 | 对端不认识新地址，需要信令补候选 | 信令 `AddRemoteCandidate` + 重建候选对 |
| 新地址绑不上（地址消失/权限） | 返回 false 并回滚旧端点 | 上层降级（重建通道 / 提示网络不可用） |

