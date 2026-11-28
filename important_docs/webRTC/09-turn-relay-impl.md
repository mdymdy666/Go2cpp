# 09 · TURN 中继：本项目最小实现路径

> 基线：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `0ec0de4`（2026-11-12 核对）。
> 引用约定沿用 [`README.md`](./README.md) §4：本项目一律 `文件:行`，行号以本 HEAD 为准。
> 上游依赖：[`02-ice-stun-turn.md`](./02-ice-stun-turn.md) §9/§13、[`08-gap-plan.md`](./08-gap-plan.md) §3.2（G3/G10/G11）、§5.1/§5.4。
> 写作约束：只读源码，未改任何代码；未构建、未提交。**未取得源码或未实测的结论一律标「待核实」**。

---

## 0. 证据等级与本轮取证的边界

| 等级 | 含义 | 本文件的使用方式 |
|---|---|---|
| **A** | 本仓库源码 `文件:行` 实读，或 01–08 已核验过的引用 | 直接写结论 |
| **B** | RFC 条款（章节号来自 02/README 已核对清单） | 写「依据 RFC」并给章节 |
| **C** | 未取得源码 / 未实测，按 API 契约或 RFC 推导 | 必须带「待核实」与缺什么证据 |

**本轮取证的一个硬缺口**：`p2p/base/turn_server.cc`（libwebrtc **服务端**）未取得。
`web_fetch` 对 `raw.githubusercontent.com` 与 `cdn.jsdelivr.net` 两个源各试一次，均返回
`TypeError: fetch failed`；WSL 侧无本地缓存（`find /UserData /tmp -name turn_server.cc` 空）。
因此 §6.1 的 libwebrtc 服务端描述整段是 **C 级**，只写**结构性**结论（不写行号、不写函数名），
并显式列出「缺什么证据」。客户端侧（`turn_port.cc`）仍可用 02 §9 已核验的 A 级行号。

---

## 1. 结论摘要（先看这五条）

| # | 结论 | 依据 |
|---|---|---|
| 1 | 本项目**已有一个可用的 UDP 中继服务端**：单线程 `poll`、每 allocation 一个 socket、`Allocate/Refresh/Release/Send/Data` 五类消息全部实现，数据面零拷贝转发 | `src/p2p/turn_server.cpp:188`、`:258`、`:291`、`:305`、`:318`、`:345`、`:395` |
| 2 | 但它**不是 TURN**：线格式是自研 16B 头 `G2TR`，无 TLV、无鉴权、无权限表、无 channel 表 | `src/p2p/relay_protocol.hpp:6`、`:53`；`turn_server.cpp` 中 `permission/channelbind/nonce/realm/integrity` **0 命中** |
| 3 | **协议编解码层几乎不用重写**：`stun_message.cpp` 的 `EncodeStunType/DecodeStunMethod` 是 method 无关的，TURN 的六种方法可直接落在同一套 TLV 上；TURN 属性常量也已在头文件预留 | `src/p2p/stun_message.cpp:124`、`:330`、`:385`；`include/go2cpp/p2p/stun_message.hpp:72`–`:86` |
| 4 | tunnel 的 relay **不能承载 TURN 的 UDP 数据面**（它是 TCP 字节流管道）；可复用的是**服务面**：token 鉴权骨架、配额、指标、CLI/优雅退出 | `docs/modules/tunnel.md:225`；`src/tunnel/server.cpp:516`、`:530`、`:1239`；`include/go2cpp/tunnel/server.hpp:63` |
| 5 | 真正的新增代码只有三块：**TURN 消息层 + long-term credential + 权限/Channel 表**；估算 1200–1500 行，而不是从零的 3500–5000 行（估算，非实测） | 本文件 §4.1 的行数拆解表 |

---

## 2. 现状盘点

### 2.1 TURN 服务端已有的能力（`src/p2p/turn_server.cpp`，544 行）

| # | 能力 | 实现位置（file:line） | RFC 8656 对应 | 判定 |
|---|---|---|---|---|
| 1 | 控制面监听 socket + 收发缓冲设置（`SO_RCVBUF/SO_SNDBUF`） | `:38`（`BindUdpSocket`）、`:59`–`:73` | §6（Allocations 的传输前提） | ✅ 有 |
| 2 | 单线程 `poll` 事件循环，100 ms 超时 | `:33`、`:188`–`:214` | 实现细节，无对应条款 | ✅ 有 |
| 3 | 控制面收包 → 零拷贝视图解析 → 按类型分派 | `:216`–`:256`（`HandleControl`）、`:233` | §6/§7.1 | ✅ 有（格式是 G2TR） |
| 4 | **Allocate**：以 **client 端点**为 key 的幂等分配 | `:258`–`:289`（`HandleAllocate`）、`:259` | §6、§7.1 | ⚠️ 半（key 不是 5 元组） |
| 5 | 每 allocation 独立 relay socket + 内核分配端口 | `:270`–`:278`、`:273`（`BindUdpSocket(listen.WithPort(0))`） | §6（relayed transport address） | ✅ 有 |
| 6 | relay 端点 = `advertised_ip` + 实际端口 | `:281`、`:111`–`:130` | §6（XOR-RELAYED-ADDRESS 语义） | ✅ 有 |
| 7 | allocation 配额（默认 256） | `:265`–`:269`；`include/go2cpp/p2p/turn.hpp:55` | §6（配额/486 的简化） | ✅ 有（无 per-user） |
| 8 | **Refresh**：按 client 查表续期，固定 lifetime | `:291`–`:303`、`:298` | §8（Refresh） | ⚠️ 半（不读请求的 REQUESTED-LIFETIME） |
| 9 | **Release**（自研消息，标准 TURN 无此方法） | `:305`–`:316` | 无（TURN 用 lifetime=0 的 Refresh 代替） | ⚠️ 私有扩展 |
| 10 | **Send**：从接收缓冲直接 `sendto` 到 peer，不复制 body | `:318`–`:343`、`:334` | §11（Send indication） | ✅ 有（但无权限检查） |
| 11 | **Data**：relay socket 收包 → 3 段 iovec 一次性发回 client | `:345`–`:369`、`:395`–`:450` | §11（Data indication）、§12.5 | ✅ 有（Windows 上退化为拼缓冲，`:413`–`:425`） |
| 12 | allocation 过期回收（关闭 relay fd） | `:477`–`:492` | §6（lifetime 到期） | ✅ 有 |
| 13 | 统计（allocation 数、双向包/字节、丢弃数） | `include/go2cpp/p2p/turn.hpp:60`–`:70`；`turn_server.cpp:166`–`:178` | 无（运维） | ✅ 有（无 Prometheus 导出） |
| 14 | **来源权限校验** | 无 | §9（Permissions）、§10（CreatePermission） | ❌ **缺**（`turn.hpp:75`–`:77` 自述「不校验来源权限」） |
| 15 | **ChannelBind / ChannelData** | 无 | §12、§12.1、§12.5 | ❌ **缺**（`relay_protocol.hpp:59`–`:69` 只有 9 种消息，无这两种） |
| 16 | **鉴权**（401 + REALM/NONCE + MESSAGE-INTEGRITY） | 无 | §6（鉴权失败路径）、RFC 8489 §14.5 | ❌ **缺**（`turn_server.cpp` 中 `nonce/realm/integrity/hmac` 0 命中） |
| 17 | **可部署入口**（独立可执行） | 无 | 无 | ❌ **缺**（`RelayServer` 只被 `tests/` 使用：`test_stun.cpp:442`、`test_p2p.cpp:296`、`test_relay_refresh.cpp:220`、`test_p2p_cross.cpp:583`；`tools/` 与 `examples/` 无引用） |
| 18 | error response 的错误码语义 | `:381`–`:386`（只回 1 字节 `RelayStatus`） | §16（错误码） | ⚠️ 半（无 401/437/438/441/442/486/508） |

**Allocation 结构体目前只有四个字段**（`turn_server.cpp:181`–`:186`）：

```cpp
struct Allocation {
    Endpoint client;      // 主键
    Endpoint relay;       // 通告地址
    int fd = -1;          // relay socket
    Clock::time_point expires;
};
```

没有 `username`（鉴权后绑定）、没有 `permissions`、没有 `channels`、没有 `requested_lifetime`。
**这三项缺失就是 §4 要补的全部状态。**

### 2.2 TURN 客户端已有的能力（`src/p2p/turn_client.cpp`，408 行）

| # | 能力 | 实现位置 | 判定 |
|---|---|---|---|
| 1 | 请求/响应配对（request_id 匹配，丢弃不匹配的数据报） | `:106`–`:174`、`:155` | ✅ 有（比 RFC 的 transaction id 简化，但语义等价） |
| 2 | Allocate 重试（默认 5 次）+ 解析 relay 端点与 lifetime | `:203`–`:240`、`:226`–`:230` | ✅ 有 |
| 3 | Refresh 续租 + 更新 lifetime | `:242`–`:270`、`:266` | ✅ 有 |
| 4 | Release（200 ms best effort，析构时兜底） | `:53`–`:57`、`:272`–`:284` | ⚠️ 私有扩展 |
| 5 | 数据面 SendTo：16B 头 + 端点 + 载荷，单次 `sendto`，无堆分配 | `:298`–`:333`、`:313`–`:326` | ✅ 有（格式是 G2TR） |
| 6 | 数据面 RecvFrom：只接受 `kDataIndication`，零拷贝视图 | `:335`–`:390`、`:368`、`:374` | ✅ 有 |
| 7 | 40 字节级无锁热路径（只读 `m_allocated` 原子量） | `:300`、`:338` | ✅ 有 |
| 8 | 401 挑战重试 / CreatePermission / ChannelBind | 无 | ❌ **缺** |

### 2.3 线格式对照：G2TR vs TURN

| 维度 | G2TR（本项目） | TURN（RFC 8656） | 差距影响 |
|---|---|---|---|
| 消息头 | 16 B 固定：magic + version + type + len + req_id + reserved | 20 B STUN 头：type + len + magic cookie + 12 B transaction id | **不能同 socket 混用**；`relay_protocol.hpp:10`–`:22` |
| 属性 | 无 TLV，body 内按固定布局拼 | 全部 TLV（type/len/pad） | 无法扩展属性，无法承载 UNKNOWN-ATTRIBUTES |
| 鉴权 | 无 | MESSAGE-INTEGRITY（HMAC-SHA1）+ FINGERPRINT（CRC32） | 无鉴权，任何知道地址者可发包 |
| 权限 | 无 | permission（IP 粒度）+ channel（IP:port 粒度） | 开放中继，可被滥用 |
| 数据面 | `SendIndication`/`DataIndication` 每包带端点 | ChannelData（4 B 头）或 Send/Data indication | 每包多 ~19 B 开销 |
| 方法集 | 9 种（`relay_protocol.hpp:59`–`:69`） | Allocate/Refresh/Send/Data/CreatePermission/ChannelBind + indication | 缺 3 种 |

> `relay_protocol.hpp:6`–`:8` 自述已经写明「这是**自定义协议**，不是 RFC 5766 TURN」，
> 与代码事实一致，02 §9.1 的结论无需修正。

### 2.4 `p2p_channel` 的 relay 接线（客户端侧）

| 事实 | 位置 | 说明 |
|---|---|---|
| relay 候选的触发条件 | `src/p2p/p2p_channel.cpp:400` | `enable_relay && turn_server.valid()` |
| relay 候选的 base 被写成 `turn_server` | `p2p_channel.cpp:407` | 与 libwebrtc「relay 候选的 base 是候选自身」（02 §3.3，`turn_port.cc:869` 注释）**不一致**；接标准 TURN 后 base 应改为 relay 地址本身 |
| 续租调度：lifetime/3，下限 100 ms | `p2p_channel.cpp:250`（`RelayRefreshInterval`）、`:1379`（写 due）、`:1416`（`MaybeRefreshRelay`） | 这套节奏 RFC 是允许的（Refresh 由客户端决定），可保留 |
| relay 客户端构造点 | `p2p_channel.cpp:990`（`EnsureRelay`）、`:996` | 新增鉴权字段从这里注入 |
| 中继降级预算（直连优先 / 70–30） | `p2p_channel.cpp:514`、`:527`、`:537` | 接 TURN 时不变 |
| 配置字段 | `include/go2cpp/p2p/p2p_channel.hpp:127`（`stun_servers`）、`:129`（`turn_server`）、`:153`（`enable_relay`） | 只有单个 `Endpoint`，无 username/password/realm/传输方式 |

### 2.5 tunnel 的 relay 能力（可复用面的真实边界）

| 能力 | 位置 | 能不能用于 TURN |
|---|---|---|
| 双向字节中继（有界队列 + 背压 + 写 deadline） | `include/go2cpp/relay/relay_pipe.hpp:1`–`:20`；`src/tunnel/server.cpp:1298`–`:1320` | ❌ **不能**：`Stream::Read/Write` 是字节流语义，TURN 要**数据报边界** |
| 零拷贝拼接（`splice`） | `src/tunnel/server.cpp:1307`–`:1313`；`src/tunnel/client.cpp:665`–`:672` | ❌ 不能（同上） |
| 裸 TCP 双向转发 | `src/tunnel/server.cpp:1444`–`:1452`；`src/tunnel/client.cpp:728`–`:740` | ❌ 不能 |
| token → PSK 派生 + 挑战应答 | `src/tunnel/server.cpp:516`–`:518`、`:846`–`:885` | ⚠️ **协议不能复用**（TURN 是 long-term credential：MD5 key + HMAC-SHA1，不是 ChaCha20-Poly1305），但「失败即拒 + 计数」骨架可复用 |
| 鉴权失败指标 | `src/tunnel/server.cpp:536`、`:874`–`:876` | ✅ 可复用模式 |
| 每隧道并发流配额 | `include/go2cpp/tunnel/server.hpp:79`；`src/tunnel/server.cpp:1239`–`:1263`、`:1354`–`:1363` | ✅ 可复用为 allocation 配额 |
| 指标注册表 | `src/tunnel/server.cpp:530`–`:537` | ✅ 可复用 |
| CLI 解析 + 端口配置 + 优雅退出 | `src/tunnel/server_main.cpp:87`–`:97`；`include/go2cpp/tunnel/server.hpp:63`–`:96`（`control_port=7443`、`public_port=8443`、`token`、`max_streams_per_tunnel`、`drain_timeout_ms`） | ✅ 可复用为 TURN 服务端入口的参数形态 |
| UDP 转发 | **不存在** | `docs/modules/tunnel.md:225` 明确「UDP 转发 ❌，只做 HTTP 路由 + TCP 字节流」；`src/tunnel/server.cpp:654` 唯一的 `SOCK_DGRAM` 是 `DetectLocalAddress()`（`:649`–`:684`，只 `connect` 选路、不发包） |

**一句话**：tunnel 是**TCP 应用层隧道**，TURN 是**UDP 数据报中继**；两者的数据面没有交集，
交集只在「服务进程该长什么样」这一层。

### 2.6 可复用点 / 缺口矩阵

| 组件 | 现状 | 复用度 | 复用方式 | 证据 |
|---|---|---|---|---|
| STUN 消息编解码（TLV、地址属性、错误码） | 27 KB 实现，method 无关 | **高（~80%）** | 直接承载 TURN 消息；无需改 `EncodeStunType` | `src/p2p/stun_message.cpp:124`–`:139`、`:330`–`:347`、`:385`–`:386`、`:613`–`:614` |
| TURN 属性常量 | 已预留 8 个 | **高** | 直接使用；补 5 个缺失常量 | `include/go2cpp/p2p/stun_message.hpp:72`、`:74`、`:76`、`:78`、`:80`、`:82`、`:84`、`:86` |
| UDP 服务端骨架（poll + 每 allocation socket） | 完整可用 | **高（~90%）** | 原地扩展，不重写循环 | `src/p2p/turn_server.cpp:188`–`:214`、`:270`–`:278` |
| 中继数据面零拷贝转发 | 完整可用 | **高** | 保留；前面插权限检查 | `turn_server.cpp:318`–`:343`、`:395`–`:450` |
| 客户端 Allocate/Refresh/重试 | 完整可用 | **中（~60%）** | 加 401 分支与协议分派 | `src/p2p/turn_client.cpp:203`、`:242`；`p2p_channel.cpp:250` |
| MD5（long-term credential 的 key） | 有 | **高** | 直接用 | `include/go2cpp/hash/md5.hpp:91`、`:120` |
| SHA-1（M-I 的 HMAC 底层） | 有 | **高** | 直接用 | `include/go2cpp/hash/sha1.hpp:84` |
| CRC-32（FINGERPRINT） | 有，IEEE 多项式 | **高** | `ChecksumIEEE` 后 XOR `0x5354554E` | `include/go2cpp/hash/crc32.hpp:208`、`:240` |
| **HMAC 包装** | **无** | **0** | 必须新写（内外 pad + 密钥规范化） | `include/go2cpp/hash/hash.hpp:69` 明确「本项目没有密钥/认证场景，留待安全模块统一设计」 |
| p2p 对 hash 的链接关系 | **未链接** | — | 需在 CMake 加依赖 | `cmake/Go2CppP2P.cmake:52` 只链 `Threads::Threads go2cpp_platform` |
| 权限表 / channel 表 | 无 | **0** | 新写 | `turn_server.cpp` 全文件 0 命中 `permission/channelbind` |
| 服务面（鉴权骨架/配额/指标/CLI） | tunnel 有 | **中** | 抄形态不抄协议 | `src/tunnel/server.cpp:516`、`:530`、`:1239`；`server_main.cpp:87` |
| 可部署入口 | 无 | **0** | 新写 main | `tools/`、`examples/` 无 `RelayServer` 引用 |

---

## 3. 目标形态：给 WebRTC ICE 用的最小可用集合

判定口径沿用 08 §1：**「能否与浏览器/coturn 建立一条可用媒体通道」**。
P0 = 少了它浏览器就分配不到 relay 候选或发不出包；P1 = 影响效率/安全但可先不做；延后 = 明确不进本轮。

### 3.1 消息清单

方法号是 STUN 的 method 值（低 12 位）；「线类型」一列可用 `EncodeStunType(method, class)` 直接算出，
本文给出期望值供 §5.1 的断言使用（依据 `src/p2p/stun_message.cpp:124`–`:139` 的位布局）。

| 优先级 | 消息 | method | class | 线类型（期望） | 方向 | 作用 | RFC 章节 |
|---|---|---|---|---|---|---|---|
| **P0** | Allocate Request | `0x003` | Request | `0x0003` | C→S | 申请 relay 端点 | RFC 8656 §6、§7.1 |
| **P0** | Allocate Success/Error | `0x003` | Success/Error | `0x0103`/`0x0113` | S→C | 返回 XOR-RELAYED-ADDRESS + LIFETIME，或 401 | 同上 |
| **P0** | Refresh Request/Response | `0x004` | Request/Success | `0x0004`/`0x0104` | C↔S | 续租 | RFC 8656 §8 |
| **P0** | CreatePermission Request/Response | `0x008` | Request/Success | `0x0008`/`0x0108` | C→S | 授权 peer IP | RFC 8656 §9、§10 |
| **P0** | Send Indication | `0x006` | Indication | `0x0016` | C→S | 无 channel 时的发数据（降级路径） | RFC 8656 §11 |
| **P0** | Data Indication | `0x007` | Indication | `0x0017` | S→C | 无 channel 时的收数据（降级路径） | RFC 8656 §11 |
| **P0** | ChannelBind Request/Response | `0x009` | Request/Success | `0x0009`/`0x0109` | C→S | 绑定 channel number ↔ peer | RFC 8656 §12.1 |
| **P0** | ChannelData | —（非 STUN） | — | 首字节 `0x40`–`0x7F` | 双向 | 4 B 头的高频数据面 | RFC 8656 §12.5 |
| **P0** | 鉴权：401 + REALM + NONCE，后续请求带 M-I | — | Error | `0x0113` | S→C | long-term credential | RFC 8489 §14.5；RFC 8656 §6（401 的精确小节**待核实 U13**） |
| P1 | FINGERPRINT | — | — | — | 双向 | 完整性快速校验 | RFC 8489 §14.7 |
| P1 | 438 Stale Nonce 重试 | — | Error | `0x0113` | S→C | nonce 轮换 | RFC 8656（小节**待核实 U13**） |
| P1 | Requested-Address-Family / Additional-Address-Family | — | — | — | C↔S | IPv6 双栈 | RFC 8656（小节**待核实 U13**） |
| 延后 | EVEN-PORT / RESERVATION-TOKEN | — | — | — | — | 端口对的 RTP/RTCP | RFC 8656（小节**待核实 U13**） |
| 延后 | DONT-FRAGMENT | — | — | — | — | DF 位与 MTU 发现 | 同上 |
| 延后 | TURN over TCP/TLS（RFC 6062） | — | — | — | — | 只在 UDP 全被封时用 | 浏览器支持但不默认 |

**P0 共 8 条**（表格前 8 行）：Allocate、Refresh、CreatePermission、Send、Data、ChannelBind、ChannelData、401 鉴权。
其中 **Send/Data indication 与 ChannelBind/ChannelData 是二选一的两条数据面路径**，
但两条都要实现：ChannelData 是主路径，Send/Data 是 ChannelBind 失败或未 bind 时的降级
（libwebrtc 的 `TurnPort` 也是两条都实现，见 02 §9.3）。

### 3.2 属性清单

| 属性 | 值 | 已在本项目? | 位置 / 缺口 |
|---|---|---|---|
| XOR-RELAYED-ADDRESS | `0x0016` | ✅ | `stun_message.hpp:84` |
| XOR-PEER-ADDRESS | `0x0012` | ✅ | `stun_message.hpp:76` |
| XOR-MAPPED-ADDRESS | `0x0020` | ✅ | `stun_message.hpp:88`（`AddAddress(..., xored=true)`） |
| LIFETIME | `0x000D` | ✅ | `stun_message.hpp:74` |
| CHANNEL-NUMBER | `0x000C` | ✅ | `stun_message.hpp:72` |
| DATA | `0x0013` | ✅ | `stun_message.hpp:78` |
| REALM | `0x0014` | ✅ | `stun_message.hpp:80` |
| NONCE | `0x0015` | ✅ | `stun_message.hpp:82` |
| REQUESTED-TRANSPORT | `0x0019` | ✅ | `stun_message.hpp:86` |
| USERNAME | `0x0006` | ✅ | `stun_message.hpp:66` |
| MESSAGE-INTEGRITY | `0x0008` | ⚠️ 常量有、**不生成不校验** | `stun_message.hpp:17`–`:21` 自述；`:68` 常量 |
| FINGERPRINT | `0x8028` | ⚠️ 同上 | `stun_message.hpp:21`；`:92` |
| ERROR-CODE | `0x0009` | ✅ | `stun_message.hpp:64` |
| **REQUESTED-ADDRESS-FAMILY** | `0x0017` | ❌ | 需新增常量（P1） |
| **EVEN-PORT** | `0x0018` | ❌ | 延后 |
| **RESERVATION-TOKEN** | `0x0022` | ❌ | 延后 |
| **DONT-FRAGMENT** | `0x001A` | ❌ | 延后 |

> 结论：**P0 所需属性 100% 已有常量**（9 个），缺的 4 个都是 P1/延后。
> 这是「协议层不用重写」最硬的证据。

### 3.3 三个状态机（本轮要新增的全部状态）

```text
Allocation（以 5 元组为 key：client addr + server addr + transport）
  └─ 创建：Allocate 通过鉴权 → 分配 relay socket → 记 username、lifetime
  └─ 续期：Refresh（只允许同一 username，否则 441）
  └─ 过期：lifetime 到 → 关 socket、删 permission/channel

Permission（IP 粒度，默认 300 s，RFC 8656 §9）
  └─ 由 CreatePermission 创建；Send/Data 与 relay 收包前都要查

Channel（IP:port 粒度，默认 600 s，RFC 8656 §12.1）
  └─ 由 ChannelBind 创建；number 必须是 0x4000–0x7FFF
  └─ 失效后回落到 Send/Data indication
```

| 状态机 | 现有代码 | 需要新增的字段/表 | 触达位置 |
|---|---|---|---|
| Allocation | `Allocation{client,relay,fd,expires}` | `username`、`requested_lifetime`、`permissions`、`channels` | `turn_server.cpp:181`–`:186`、`:258`–`:289` |
| Permission | 无 | `vector<Permission>`（IP + expires） | 新增；`HandleSend`/`HandleRelay` 前置检查 |
| Channel | 无 | `map<uint16_t, Channel>`（number + peer + expires） | 新增；ChannelData 编解码 |

### 3.4 与 ICE 的接线点

| 步骤 | 现在（G2TR） | 接标准 TURN 后 |
|---|---|---|
| 候选收集 | `p2p_channel.cpp:400` → `EnsureRelay()`（`:990`）→ `RelayClient::Allocate` | 同一个调用点，按 `RelayClientConfig.protocol` 分派 |
| 候选地址 | `relay->relayed_endpoint()`（`:405`） | 相同（XOR-RELAYED-ADDRESS 解析结果） |
| 候选 base | `candidate.base = m_config.turn_server`（`:407`） | 改为 relay 地址本身（对齐 02 §3.3 的 libwebrtc 语义） |
| 续租 | `MaybeRefreshRelay`（`:1416`）按 lifetime/3（`:250`） | 不变 |
| 发数据 | `RelayClient::SendTo`（`:298`） | 有 channel 走 ChannelData，否则 Send indication |
| 收数据 | `RelayClient::RecvFrom`（`:335`） | 先看首字节是否 `0x40`–`0x7F`（ChannelData），否则按 STUN 解析 |
| 权限 | 无 | 首次 SendTo 某 peer 前必须 `CreatePermission`（可懒创建 + 缓存） |

> **重要**：TURN 的 permission 是**服务端入口过滤**，客户端不做 permission 也能发包，
> 但服务端会静默丢弃（RFC 8656 §9）。所以「懒创建 + 缓存 + 定期续」是必须的，
> 否则会出现「Socket 发得出去、对端永远收不到」的静默黑洞——这正是
> `test_relay_refresh.cpp:1`–`:20` 记录的同类故障模式（服务端回收、客户端无感知）。

---

## 4. 复用方案与模块边界

### 4.1 三方案成本对比

| 方案 | 数据面 | 协议层 | 服务面 | 估算新增行数 | 判定 |
|---|---|---|---|---|---|
| **A 从零写** | 新写 UDP 转发 | 新写 STUN/TLV/M-I | 新写 CLI/指标/配额 | 3500–5000 | ❌ 重复造 3 套已有轮子 |
| **B 在 `turn_server.cpp` 上扩协议（推荐）** | 复用 `:188`–`:214`、`:270`–`:278`、`:395`–`:450` | 复用 `stun_message.cpp` + 补 TURN 消息层 | 抄 tunnel 形态 | **1200–1500** | ✅ 成本最低 |
| **C 基于 tunnel relay 改造** | ❌ 不可行（TCP 字节流 vs UDP 数据报） | 需先把 RelayPipe 换成数据报语义 | 复用度高 | 2000+（且要动 tunnel 的稳定面） | ❌ 改造成本反而高 |

**方案 B 的 1200–1500 行拆解（估算，非实测）**：

| 模块 | 估算行数 | 依据（已有代码的规模） |
|---|---|---|
| TURN 消息层（方法/属性/错误码 + 构造/解析） | 350–450 | `relay_protocol.cpp` 227 行是同类「自定义消息层」的规模；TURN 属性更多，取 1.5–2× |
| long-term credential（MD5 key + HMAC-SHA1 + nonce 管理 + 401/438） | 250–300 | HMAC 包装 ~60 行（`hash.hpp:69` 说没有），nonce 表 + 挑战流程 ~150 行 |
| 服务端权限表 + channel 表 + ChannelData 编解码 | 350–450 | 三个状态机 + 前置检查 + 两个新消息处理器 |
| 客户端 401 重试 + CreatePermission + ChannelBind + 双协议分派 | 200–250 | 在 `turn_client.cpp` 408 行基础上加 ~50% |
| 可部署入口（CLI/信号/指标/优雅退出） | 100–150 | `tunnel/server_main.cpp` 292 行的子集 |
| 测试 | 300–400 | 对照 `test_relay_refresh.cpp` 的量级 |

### 4.2 为什么「基于 tunnel-server 的 relay」不等于「复用 RelayPipe」

这是本文件最需要说清的一点，因为 08 §3.2（G11）与 §5.1 已经给出了方向，但没有拆开讲：

| 层 | 能不能从 tunnel 复用 | 理由（file:line） |
|---|---|---|
| **数据面（每个字节怎么走）** | ❌ 不能 | tunnel 的 `relay::Stream::Read/Write` 是字节流，无消息边界（`include/go2cpp/relay/relay_pipe.hpp:1`–`:20`）；TURN 的 payload 是**一个 UDP 数据报**，多一次合并或拆分会破坏 RTP 的时间戳/序号语义 |
| **服务进程形态** | ✅ 能 | 控制端口 + 公网端口分离、token、`max_streams`、`drain_timeout_ms`（`include/go2cpp/tunnel/server.hpp:63`–`:96`）就是 TURN 需要的形态：`--listen 0.0.0.0:3478 --relay-port-range ... --realm ... --credential ...` |
| **鉴权骨架** | ⚠️ 半 | tunnel 是 PSK 挑战应答（`src/tunnel/server.cpp:846`–`:885`）；TURN 是 long-term credential（MD5 + HMAC-SHA1）。**协议不同，但「失败即拒 + 指标 + 不泄漏内部信息」的实现范式可照搬** |
| **配额** | ✅ 能 | `max_streams_per_tunnel`（`server.hpp:79`）→ `max_allocations`（`include/go2cpp/p2p/turn.hpp:55`）+ per-username 配额 |
| **指标** | ✅ 能 | `metrics::Registry`（`src/tunnel/server.cpp:530`–`:537`）→ `turn_allocations_active`、`turn_bytes_relayed`、`turn_auth_failures_total` |
| **优雅退出** | ✅ 能 | `drain_timeout_ms`（`server.hpp:93`）→ 停止收新 Allocate、等在途数据、关 relay socket |

**所以正确的复用表述是**：**数据面复用 `turn_server.cpp`，协议层复用 `stun_message.cpp`，
服务面复用 tunnel 的形态**。三者拼起来的成本远低于任一单项从零写。

### 4.3 模块边界（新文件 / 改哪些文件，file:line 级）

**新增文件（6 个）**

| 文件 | 职责 | 关键接口 |
|---|---|---|
| `include/go2cpp/p2p/turn_rfc.hpp` | TURN 方法/属性/错误码常量；`TurnMessage` 构造与解析；`TurnAllocationKey`（5 元组） | `MakeAllocateRequest/MakeAllocateSuccess/MakeCreatePermissionRequest/MakeChannelBindRequest/MakeChannelData` |
| `src/p2p/turn_rfc.cpp` | 基于 `stun_message.cpp` 的 TLV 实现；**不重复实现 STUN 头** | 只用 `StunMessage`/`StunMessageView`（`include/go2cpp/p2p/stun_message.hpp:125`–`:220`） |
| `include/go2cpp/p2p/turn_auth.hpp` | long-term credential 接口 | `ComputeLongTermKey(username, realm, password)`、`SignMessage`、`VerifyMessage`、`NonceTable` |
| `src/p2p/turn_auth.cpp` | MD5 key（`hash/md5.hpp:91`）+ HMAC-SHA1（新写）+ FINGERPRINT（`hash/crc32.hpp:240`）+ nonce 生命周期 | — |
| `src/p2p/turn_server_rfc.cpp` | 服务端：401 挑战、权限表、channel 表、ChannelData 收发；**复用 `turn_server.cpp` 的 poll 循环与 socket 管理** | 与 `RelayServer::Impl` 同 TU 或通过内部接口挂接 |
| `src/p2p/turn_server_main.cpp`（或 `tools/turn-server/main.cpp`） | 可部署入口：CLI/信号/指标/优雅退出 | 抄 `src/tunnel/server_main.cpp:87`–`:97` 的参数形态 |

**修改文件（8 处，全部带行号）**

| # | 文件:行 | 改什么 | 为什么必须改 |
|---|---|---|---|
| 1 | `cmake/Go2CppP2P.cmake:34`–`:36` | 加入 `turn_rfc.cpp`、`turn_auth.cpp`、`turn_server_rfc.cpp`、`turn_server_main.cpp` | 新源必须注册，否则「0 tests / 0 目标」 |
| 2 | `cmake/Go2CppP2P.cmake:52` | 增加 `go2cpp_hash`（用 `if (TARGET go2cpp_hash)` 的 fallback 写法，参照 `cmake/Go2CppFrame.cmake:19`） | 现在只链 `Threads::Threads go2cpp_platform`，用不到 MD5/SHA1/CRC32 |
| 3 | `cmake/Go2CppP2P.cmake:76`–`:81` | 注册 `p2p_test_turn_rfc` | 验收要 `ctest -R` |
| 4 | `include/go2cpp/p2p/turn.hpp:109`–`:118` | `RelayClientConfig` 加 `protocol`（`kG2tr`/`kRfc8656`）、`username`、`password`、`realm` | 现在只有 `server/timeout/attempts/lifetime`，无凭据字段 |
| 5 | `include/go2cpp/p2p/turn.hpp:128`–`:194` | `RelayClient` 加 `CreatePermission`、`ChannelBind`、`SendChannelData` | 客户端缺这三件就发不出可送达的包 |
| 6 | `src/p2p/p2p_channel.cpp:400`–`:411` | relay 候选按 `protocol` 分派；`:407` 的 base 改为 relay 地址本身 | 双栈并存 + 修正 02 §3.3 指出的 base 语义偏差 |
| 7 | `src/p2p/p2p_channel.cpp:990`–`:1000` | `EnsureRelay` 注入凭据与协议 | 配置来源只有 `P2PConfig`（`p2p_channel.hpp:129`） |
| 8 | `src/p2p/turn_server.cpp:181`–`:186`、`:258`–`:289`、`:318`–`:343`、`:345`–`:369`、`:477`–`:492` | `Allocation` 加字段；`HandleAllocate` 读 REQUESTED-LIFETIME 并发 401；`HandleSend`/`HandleRelay` 前查权限；`ExpireAllocations` 连带清 permission/channel | 权限/通道/鉴权三件事的落点 |

> 注意第 8 项：`turn_server.cpp` 是**共享文件**。按协作规则，同一时刻只允许一个 agent 改它；
> 若并行开发，`turn_server_rfc.cpp` 应通过「扩展点」挂接（例如 `Impl` 暴露 `OnControlMessage` 回调），
> 而不是让两个 agent 同时改 `HandleControl`（`:238`–`:255` 的 switch）。

### 4.4 数据结构（新增的全部状态）

```cpp
// 建议放 turn_server_rfc.cpp 内部（不进公共头）
struct TurnPermission {
    std::array<std::uint8_t, 16> peer_ip{};   // IPv4 用前 4 字节，IPv6 用 16
    Clock::time_point expires;
};

struct TurnChannel {
    std::uint16_t number = 0;   // 0x4000–0x7FFF
    Endpoint peer;
    Clock::time_point expires;
};

struct TurnAllocationState {
    std::string username;                          // 鉴权通过后写；Refresh 时比对
    std::vector<TurnPermission> permissions;       // 上限 32（RFC 8656 §9 的建议值，待核实 U14）
    std::unordered_map<std::uint16_t, TurnChannel> channels;
};
```

`TurnAllocationState` 与现有 `Allocation`（`turn_server.cpp:181`）合并而不是替换：
现有结构负责「socket + 过期」，新结构负责「协议状态」。这样 `ExpireAllocations`（`:477`）只需要多清一份 map。

### 4.5 四步落地（每步都能单独验收）

| 步 | 内容 | 验收（详见 §5.1） | 预估 |
|---|---|---|---|
| **S1** | `turn_rfc.*` + 消息层单测：六种方法的构造/解析、属性往返、线类型断言 | `p2p_test_turn_rfc` 的 `MessageCodec` 组 | 2–3 人日 |
| **S2** | `turn_auth.*`：MD5 key、HMAC-SHA1、FINGERPRINT、nonce 表；用自算向量测 | `AuthVector` 组（不依赖外部文件） | 2–3 人日 |
| **S3** | 服务端：401 挑战 + 权限表 + channel 表 + ChannelData；客户端：401 重试 + CreatePermission/ChannelBind | `LocalLoopback` 组（§5.1） | 3–4 人日 |
| **S4** | 双协议分派 + 可部署入口 + 指标 + 配额 | `ctest` 回归 + 手工启动 | 1–2 人日 |

合计 **8–12 人日**，与 08 §3.2 的 G11「L（7–10 人日）」同量级（08 的估算未含可部署入口）。

---

## 5. 验收

### 5.1 本地 loopback（不依赖任何外部服务，必须全部可跑）

统一前缀（沿用 08 §0.4 的口径，但用独立 build 目录避免与并行 agent 冲突）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-turn-09 -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_WITH_P2P=ON -DGO2CPP_P2P_TESTS=ON
cmake --build .build-turn-09 --parallel
ctest --test-dir .build-turn-09 -N | grep -E 'turn|relay'   # 先确认目标已注册
```

| # | 命令 | 断言 | 期望结果 |
|---|---|---|---|
| L1 | `ctest --test-dir .build-turn-09 -R p2p_test_turn_rfc --output-on-failure` | 六种方法的线类型 | `EncodeStunType` 输出 `0x0003/0x0103/0x0113/0x0004/0x0008/0x0009/0x0016/0x0017`（§3.1 表） |
| L2 | 同上 | 属性往返 | XOR-RELAYED-ADDRESS / XOR-PEER-ADDRESS / LIFETIME / CHANNEL-NUMBER 构造→解析→回读全等 |
| L3 | 同上 | ChannelData 边界 | `0x4000`/`0x7FFF` 可绑；`0x3FFF`/`0x8000` 返回错误；payload 长度 `0`/`65535` 不越界 |
| L4 | 同上 | 权限过滤 | 未 CreatePermission 时 Send → 服务端 `dropped_packets` 增加且 peer 收不到；CreatePermission 后同一包可达 |
| L5 | 同上 | 鉴权负向 | 错误 password → 401（不是 200）；正确 password + 过期 nonce → 438；重发带新 nonce 后成功 |
| L6 | 同上 | FINGERPRINT | 篡改 1 字节后校验失败；用 `crc32.hpp:240` 的 `ChecksumIEEE` 独立算一遍，结果一致 |
| L7 | `ctest --test-dir .build-turn-09 -R p2p_test_relay_refresh --output-on-failure` | **旧路径不回归** | G2TR 的续租行为完全不变（`test_relay_refresh.cpp:217`–`:293` 的 1 s lifetime / 2.5 窗口断言） |
| L8 | `ctest --test-dir .build-turn-09 -R 'p2p_test_stun\|p2p_test_p2p$' --output-on-failure` | 旧路径不回归 | `test_stun.cpp:442`（`TestRelayServerProtocol`）与 `test_p2p.cpp:296`/`:343`（relay 场景）全过 |
| L9 | `sudo tcpdump -i lo -n 'udp port 3478' -w /tmp/turn.pcap`，跑 L4 后 `tshark -r /tmp/turn.pcap -Y turn` | 抓包能看到 401 → 带 M-I 的重发 → Success | 至少 3 条 TURN 消息；Allocate Success 里含 XOR-RELAYED-ADDRESS 与 LIFETIME |
| L10 | 本地双 NAT 模拟：`tests/p2p/mock_nat.hpp:1`–`:30` 的 Symmetric NAT，两端各起一个 `RelayClient` | 直连失败后走 relay 仍能互通 | 双向 payload 字节相等；`RelayServerStats.packets_client_to_peer > 0` 且 `packets_peer_to_client > 0` |

> L9 的 `tshark` 依赖「TURN dissector 存在」，本机未验证 **待核实 U15**；若没有，退化为
> `tcpdump -A` 人工看前 20 字节（`0x0003` 开头即 Allocate Request）。

### 5.2 公网 `82.157.147.127:7443/8443` 能做什么、不能做什么

依据 08 §5.1（A 级事实）：7443 是 tunnel 控制端口（`TUNL` over TCP），8443 是 tunnel 的 HTTP 前端，token `MyShop2026`，
二者**都不转发 UDP**（`docs/modules/tunnel.md:225`；08 §5.1 的「关键限制」）。

| 能力 | 能做 | 命令 | 期望 |
|---|---|---|---|
| 传输抓包/测试向量 | ✅ | `curl -sS -o /tmp/x.pcap http://82.157.147.127:8443/<sub>/turn.pcap` | 文件字节数与本地一致 |
| 传 SDP/配置文本 | ✅ | 同 08 §5.3 的 POST 模式 | 往返内容 `cmp` 相等 |
| 验证 TURN 控制面 | ❌ | — | 需要 UDP 3478；`turn_server` 目前**没有可执行入口**（§2.1 第 17 条） |
| 验证 TURN 数据面 | ❌ | — | relay 端口段是 UDP，tunnel 不承载 |
| 与 coturn 互通 | ❌（当前） | — | 需在 VPS 起 coturn 或本项目 `turn-server`：**待核实 U2**（08 §8）、**待核实 U11**（安全组是否放行 UDP 3478 与 relay 段） |

**结论**：公网端点只能做「文件/文本往返」，证明不了 TURN 的任何一件事。
真正的中继验收必须在**本地 loopback**（§5.1 L1–L10）或**拿到 VPS 的 UDP 权限后**（U2/U11）才能做。
08 §5.4 的步骤 1–5 因此仍然有效，且第 2 步现在多了一个前置：**先补 `turn-server` 可执行入口**（§4.3 新增文件第 6 项）。

### 5.3 与 coturn 互通（待核实 U2）

拿到 VPS 后的最小步骤：

| 步 | 命令 | 断言 |
|---|---|---|
| 1 | `turnserver -a -u user:pass -r example.org --listening-port 3478 --min-port 49152 --max-port 65535` | 进程存活，`ss -lunp \| grep 3478` 有监听 |
| 2 | 本项目客户端 `Allocate` + `CreatePermission` + `ChannelBind` | 三步都拿到 Success；抓包见 401 → 带 M-I 重发 |
| 3 | 两个客户端经 coturn 互发 1000 个 1200 B 包 | 到达率 100%，顺序允许乱序，字节全等 |
| 4 | 反向：用 coturn 的 `turnutils_uclient` 打本项目 `turn-server` | 同样三件套通过 |

> 第 4 步是真正的「双向互通」判据；只做第 2/3 步只能证明「我们像客户端」，不能证明「我们能当服务端」。

### 5.4 必须有的负向用例（防止「看起来通了」）

| 用例 | 期望 | 为什么必须有 |
|---|---|---|
| 错误 password | 401，且**不**返回 XOR-RELAYED-ADDRESS | 防止「鉴权失败仍分配」 |
| nonce 过期 | 438，客户端自动换 nonce 重试一次成功 | 防止长期运行后突然全失败 |
| 未建权限就 Send | 服务端丢弃 + `dropped_packets` 增加 | 防止开放中继被当放大器 |
| ChannelBind 冲突（同一 number 绑不同 peer） | 400 | RFC 8656 §12.1 的强约束 |
| 权限过期后继续 Send | 丢弃（需重新 CreatePermission） | 300 s 后静默黑洞是最难查的故障 |
| 同一 client 并发 Allocate | 幂等返回同一 relay 地址，不泄漏第二个 socket | 防止 fd 泄漏 |

---

## 6. 风险与不可照搬点

### 6.1 libwebrtc `p2p/base/turn_server.cc` 的抽象依赖（**C 级，未取得源码**）

**未取得的证据**：`https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/p2p/base/turn_server.cc`
与 `https://cdn.jsdelivr.net/gh/webrtc-sdk/webrtc@main/p2p/base/turn_server.cc` 均 `fetch failed`。
因此本节**不写行号、不写函数名**，只写「结构上必然成立」的判断，并标明需要补什么证据。

| # | 判断 | 置信度 | 需要补的证据 |
|---|---|---|---|
| 1 | libwebrtc 的服务端与客户端是**两套代码**：`turn_port.cc` 是客户端（`Port` 子类），`turn_server.cc` 是服务端（独立类 + 内部 allocation 对象） | 高（02 §9 已按此分层引用；`Port` 只在客户端侧出现） | 拉 `turn_server.h` 看类声明与成员 |
| 2 | 服务端**不依赖 `Port`/`PortAllocator`**：`Port` 是「本地候选 + 连通性检查」的客户端抽象，服务端没有候选概念，只有「client / relay socket / permission / channel」四张表 | 高（RFC 8656 的语义决定；`Port` 的职责在 02 §3/§6 已明确是客户端侧） | 同上；确认 `turn_server.cc` 的 include 列表里无 `port.h` |
| 3 | 服务端**依赖** `rtc::AsyncPacketSocket`（或等价的 `AsyncSocket` 抽象）与 `rtc::Thread`：每个 allocation 一个 socket，收包回调在 libwebrtc 的「网络线程」上跑 | 中高（这是 libwebrtc 所有网络组件的统一形态） | 拉源码看 `socket` 成员的类型与 `SignalReadPacket` 的连接点 |
| 4 | 服务端**依赖** `sigslot` + `MessageHandler` 做定时器（lifetime 到期、nonce 轮换） | 中（libwebrtc 通用形态） | 拉源码看 `OnMessage`/`PostDelayedTask` |
| 5 | 服务端的 allocation 生命周期与 `TurnServer` 对象**同生共死**，没有「跨进程/持久化」概念 | 高（由 3/4 推出） | 同上 |

**对「依赖 Port/Allocation 抽象」这一提法的修正**：
按 02 §2/§3 已核验的分层，`Port` 是**客户端**侧的候选抽象（`p2p/base/port.cc::AddAddress:252`），
`turn_server.cc` 属于**服务端**，它依赖的是 **`Allocation` 这个内部状态对象 + `AsyncPacketSocket` + `Thread`**，
而不是 `Port`。若后续拉到源码发现 `turn_server.cc` 确实引用了 `Port`，则以源码为准并更新本条
（**待核实 U12**）。

**这条修正的工程含义**：本项目**没有** `Port`/`PortAllocator`/`AsyncPacketSocket`/`sigslot`/`Thread` 任何一层，
所以 libwebrtc 服务端的「对象图」整体不可移植；能移植的只有**状态机语义**（allocation/permission/channel 的
生命周期与粒度）与**错误码**。这与 08 §4.1 的横向结论 1 完全一致。

### 6.2 本项目不可照搬的 8 条

| # | 不可照搬 | 原因 | 本项目应怎么做 |
|---|---|---|---|
| 1 | libwebrtc 的 `AsyncPacketSocket`/`Thread`/`sigslot` 事件模型 | 本项目是「裸 fd + 单线程 `poll`」（`turn_server.cpp:188`–`:214`），引入第二套事件循环会与 `p2p_channel` 的线程模型冲突 | 继续用 `poll`；定时用 `poll` 的 100 ms 超时（`:33`）+ 每次循环检查到期 |
| 2 | 每 allocation 一个线程 | 256 个 allocation = 256 线程 | 保持单线程（`:133` 一个 `m_thread`），socket 用 `poll` 多路复用 |
| 3 | libwebrtc 的 `Port` 生命周期绑定 | 本项目 `p2p_channel` 自己管候选（`p2p_channel.cpp:341`–`:425`） | `RelayClient` 保持独立对象，由 `EnsureRelay`（`:990`）持有 |
| 4 | G2TR 与 TURN 混在一条 allocation 里 | 线格式不兼容（§2.3）；`relay_protocol.hpp:53` 的 magic 与 STUN cookie 不同 | 按 `protocol` 字段二选一，同一 socket 上只跑一种（08 §3.2 的「双栈并存」就是这个意思） |
| 5 | tunnel 的 `RelayPipe` 承 TURN 数据面 | 字节流 vs 数据报（§4.2） | 数据面用 `turn_server.cpp` 的 socket 直发 |
| 6 | tunnel 的 PSK 鉴权协议 | token→SHA256→ChaCha20-Poly1305（`src/tunnel/server.cpp:516`–`:518`）与 TURN 的 long-term credential 不兼容 | 复用「失败即拒 + 指标」的骨架，协议另写 |
| 7 | 直接调 `OpenSSL` 做 HMAC | `go2cpp_p2p` 是**零外部依赖**目标（`cmake/Go2CppP2P.cmake:4`–`:6`「只使用 libc、pthread 与 Linux socket API」），加 OpenSSL 会破坏这条约束 | 用 `hash/sha1.hpp:84` 手写 HMAC-SHA1（~60 行），与零依赖约束一致 |
| 8 | 把 `DatagramTransport` 用作服务端 socket | 该接口**不暴露 fd**（`include/go2cpp/p2p/transport.hpp:40`–`:77` 只有 `SendTo/RecvFrom/LocalEndpoint/SetReceiveBufferSize`），服务端 `poll` 需要 fd | 服务端继续用 `platform::CreateSocket`（`turn_server.cpp:59`）；**不要**为了测试强行给接口加 `NativeHandle()` |

### 6.3 运行风险

| 风险 | 触发条件 | 后果 | 缓解 |
|---|---|---|---|
| **开放中继被滥用** | 无鉴权 + 无权限表（当前状态） | 被当 UDP 放大器 / 免费代理 | P0 的 401 + CreatePermission 必须一起上；`turn.hpp:75`–`:77` 的「可信内网」假设在公网不成立 |
| **fd 耗尽** | 每 allocation 一个 socket（`:270`–`:278`）+ `max_allocations=256`（`turn.hpp:55`） | `bind` 失败，新用户分配不到 | 先按 256 上限运行；后续可改「端口段 + 共享 socket」（coturn 的做法，**待核实 U16**） |
| **nonce 表无界增长** | 每个 client 一个 nonce，不清理 | 内存泄漏 | nonce 带过期时间，`ExpireAllocations` 同频清理（`:477`） |
| **lifetime 缩短导致静默断流** | 服务端回收、客户端未续租 | `Send` 返回 true 但对端收不到 | 已有 `test_relay_refresh.cpp:1`–`:20` 的故障记忆；TURN 侧要把「438/437」显式回给客户端，不能静默 |
| **MTU / 分片** | ChannelData 加了 4 B，payload 接近 1500 | 被路径 MTU 丢弃 | 客户端把 `kRelayMaxBody`（`relay_protocol.hpp:56`）从 65000 降到 1200 左右的媒体安全值（具体值待实测 U17） |
| **Windows 上无 `sendmsg`** | 3 段 iovec 退化为拼缓冲（`turn_server.cpp:413`–`:425`） | 每包多一次拷贝 | 已有正确处理；TURN 的 ChannelData 只有 4 B 头，退化代价可接受 |

---

## 7. 与 08-gap-plan 的 G3/G10/G11 依赖关系

### 7.1 依赖图（局部）

```text
G3（ufrag/pwd + MESSAGE-INTEGRITY + srflx base + RTO）  ← 08:265
  │  提供：HMAC-SHA1 的可用实现、M-I 的「覆盖范围」语义、
  │        P2PConfig 的凭据字段（ice_ufrag/ice_pwd）、
  │        STUN 属性的顺序与长度断言（08:271 的验收②）
  ├──► G10（角色 + 提名 + pair priority + checklist）  ← 08:349
  │     产出：能正确「选中」一条 relay 候选对
  └──► G11（标准 TURN）                                ← 08:361
        产出：能「分配并使用」relay 候选
```

### 7.2 G3 到底给 G11 提供了什么（逐条）

| G3 的产物 | G11 是否需要 | 用途 | 依据 |
|---|---|---|---|
| `P2PConfig` 的 `ice_ufrag`/`ice_pwd` 字段 | ❌ 不需要 | TURN 的凭据是 `username/password/realm`，与 ICE 的 ufrag/pwd **是两套** | 08:266 与 RFC 8656 §6 的鉴权模型不同 |
| **MESSAGE-INTEGRITY 的 HMAC-SHA1 实现** | ✅ **强依赖** | TURN 的每个 Allocate/Refresh/CreatePermission/ChannelBind 都要带 M-I | `stun_message.hpp:17`–`:21` 现在不生成；G3 会补 |
| M-I 的「覆盖到哪个属性为止」语义 | ✅ **强依赖** | TURN 的 M-I 必须覆盖到它之前的全部属性（含 XOR-RELAYED-ADDRESS 等），与 ICE 的规则相同 | RFC 8489 §14.5；08:271 验收② |
| 属性顺序断言（`USERNAME → PRIORITY → ... → M-I → FINGERPRINT`） | ✅ 可复用 | TURN 的消息里属性顺序不同，但「顺序敏感 + 长度回填」的**测试方法**直接搬 | 08:271 |
| srflx 的 base 修正 | ❌ 不需要 | TURN 的 relay 候选 base 是候选自身（02 §3.3） | — |
| `PendingChecks` 的 RTO 退避 | ⚠️ 部分 | TURN 的请求重传也需要 RTO，但 TURN 有明确的「事务」定义，可独立实现 | 08:266 |

**结论**：G11 对 G3 的依赖**只集中在 HMAC-SHA1 这一处**（外加测试方法）。
若 G3 先落地，G11 的 `turn_auth.cpp` 可以省掉 HMAC 那 60 行；若 G11 先做，
HMAC-SHA1 也可以独立写（不依赖 G3 的任何字段），两条路都通。
**08 §3.2 把 G11 标为「依赖 G3」是保守的**：真正的硬依赖只有 HMAC。

### 7.3 G10 与 G11 的交互

| 交互点 | 说明 | 依据 |
|---|---|---|
| relay 候选进入 checklist | G11 产出 relay 候选（`p2p_channel.cpp:400`），G10 的 pair priority 要能给它正确的类型偏好（relay=0） | `candidate.cpp:118`（类型偏好已实现） |
| 提名后的 relay pair | G10 提名成功后才用 relay 传媒体；未提名时 relay 只做备份 | 02 §7 |
| 切换回直连 | 已有 `EvaluateSwitchover`（`p2p_channel.cpp:1215`）应在 relay↔直连之间也能切 | 08:368 |
| **顺序** | G11 可以在 G10 之前完成（只做「能分配、能收发」），但「relay 被选为 selected pair」需要 G10 | 上图 |

### 7.4 工作量重估

| 项 | 08 的估算 | 本文件的估算 | 差异原因 |
|---|---|---|---|
| G11 | L（7–10 人日，08:368） | **8–12 人日**（§4.5） | 08 未计入「可部署入口」（§2.1 第 17 条）与「权限/channel 表的测试」 |
| G3 中与 G11 相关的部分 | 含在 G3 的 M（3–5 人日） | **0.5–1 人日**（仅 HMAC-SHA1） | G3 的其余产物（ufrag/pwd、srflx base、RTO）与 TURN 无关 |
| 合计对 M4 里程碑的影响 | 08:564 | 不变（仍等 U2/U11） | 公网验收的阻塞不在代码，在 VPS 权限 |

---

## 8. 未核实清单（本文件新增 U12–U18）

| # | 事项 | 影响 | 当前证据 | 核实方式 |
|---|---|---|---|---|
| **U12** | libwebrtc `p2p/base/turn_server.cc` 的实际依赖（是否引 `Port`、socket 类型、定时器形态） | §6.1 全部 5 条判断 | `web_fetch` 两个源均 `fetch failed`；WSL 无本地缓存 | 在可访问 GitHub 的环境拉 `turn_server.cc` + `turn_server.h`，看 include 与成员声明 |
| **U13** | RFC 8656 的鉴权小节号（401/438 的精确章节）与错误码定义章节 | §3.1 的「待核实」标注 | 02/README 只核对了 §3.2/§3.3/§3.5/§6/§7.1/§8/§9/§10/§11/§12/§12.1/§12.5 | 拉 `rfc8656.txt`，`grep -n 'Unauthorized\|Stale Nonce\|Error Response'` |
| **U14** | permission 300 s / channel 600 s / permissions 上限 32 的原文出处 | §3.3、§4.4 | 行业常识值，未核对 RFC 原文 | 同上，`grep -n '300\|600\|permission'` |
| **U15** | 本机 `tshark` 是否有 TURN dissector | §5.1 L9 | 未安装/未验证 | `tshark -G protocols \| grep -i turn` |
| **U16** | coturn 的「端口段 + 共享 socket」实现方式 | §6.3 的 fd 风险缓解 | 未读 coturn 源码 | 拉 coturn `turnserver.c` 的 `setup_relay_server` |
| **U17** | 媒体场景下 `kRelayMaxBody` 的安全上限（MTU 扣减） | §6.3 的 MTU 风险 | 现值为 65000（`relay_protocol.hpp:56`），是「UDP 最大载荷」而非「媒体安全值」 | 在 1500/1280 MTU 下实测 1200/1280/1400 B 的丢包率 |
| **U18** | `go2cpp_hash` 加入 `go2cpp_p2p` 后是否引入循环依赖 | §4.3 第 2 项 | `cmake/Go2CppP2P.cmake:4` 声称零外部依赖；`hash` 模块是否依赖 `platform` 未核 | 读 `cmake/Go2CppFrame.cmake:19` 的 fallback 写法，`cmake --build` 试一次 |

> 统计：本文件新增 **7 项**（U12–U18）；08 已有的 U2/U11 与本文件 §5.2/§5.3 直接相关，不重复登记。

---

## 9. 追溯索引

| 本文件结论 | 指向 |
|---|---|
| §2.1 服务端 18 条能力 | `src/p2p/turn_server.cpp` 全文、`include/go2cpp/p2p/turn.hpp`、`src/p2p/relay_protocol.hpp` |
| §2.3 线格式差距 | `relay_protocol.hpp:6`、`:53`；RFC 8656 §12.5 |
| §2.5 tunnel 能力边界 | `docs/modules/tunnel.md:225`；`src/tunnel/server.cpp:516`/`:530`/`:1239`/`:1298`；`include/go2cpp/tunnel/server.hpp:63` |
| §3.1 P0 集合 | RFC 8656 §6/§8/§9/§10/§11/§12/§12.1/§12.5；RFC 8489 §14.5 |
| §4.3 模块边界 | `cmake/Go2CppP2P.cmake:34`/`:52`/`:76`；`include/go2cpp/p2p/turn.hpp:109`/`:128`；`p2p_channel.cpp:400`/`:990`；`turn_server.cpp:181`/`:258`/`:318`/`:345`/`:477` |
| §5.1 本地验收 | `tests/p2p/test_stun.cpp:442`、`test_relay_refresh.cpp:217`–`:293`、`test_p2p.cpp:296`/`:343`、`mock_nat.hpp:1`–`:30` |
| §5.2 公网能力 | 08 §5.1（:475 起）、§5.4（:542 起） |
| §7 依赖关系 | 08 §3.2（G3:265）、（G10:349）、（G11:361）；08:188–:189 的 DAG |
| 上游文档 | [`02-ice-stun-turn.md`](./02-ice-stun-turn.md) §9/§13、[`08-gap-plan.md`](./08-gap-plan.md) §3.2 |

---

## 10. 变更记录

| 日期 | 版本 | 变更 |
|---|---|---|
| 2026-11-12 | v1 | 建档。基线 HEAD `0ec0de4`；盘点服务端 18 条 / 客户端 8 条能力；给出 P0 8 条消息集合；三方案成本对比与 6 新文件 8 处改动的模块边界；本地 10 条验收 + 公网能力边界；libwebrtc 服务端因源码未取得全部标 C 级；新增未核实 U12–U18 |

## 第二遍复核记录（2026-11-28）

> 复核基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `f1edeeb`（v1 写作时为 `0ec0de4`）。方式：`wc -l` / `grep -n` / `sed -n` 抽样，只读；未改任何 TURN 代码。
- **核对范围**：§2.1 的 18 条服务端能力 ↔ `src/p2p/turn_server.cpp`（660 行、21 处 `Handle*`）；§2.3 线格式 ↔ `relay_protocol.hpp:6/:53`，`kRelayMaxBody = 65000` 仍在 `:56`，未漂移。
- **未核实项**：U12–U18 **仍未核实**（本轮无公网 VPS、`tshark` 未安装、未读 coturn 源码）；U17「65000 是否媒体安全上限」仍开放，需 1500/1280 MTU 实测。
- **结论**：v1 的服务端能力盘点与 §4.3 模块边界在 `f1edeeb` 仍成立；本轮只复核事实/行号，未新增功能结论。
