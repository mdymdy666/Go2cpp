# p2p TURN 协议合规审查（RFC 5766 / 8656 / 5389）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated` / `5985bbb`（含 `d971e97`）
- **审查对象**：`src/p2p/turn_rfc.cpp`（RFC 5766 TURN 服务端/客户端，122 KB）、`src/p2p/turn_server.cpp`（legacy `RelayServer`，27 KB）、`src/p2p/stun_message.cpp`（M-I 编解码）
- **方法**：同一 agent 3 轮独立视角（控制面 / 鉴权与错误码 / 数据面与编码）+ 与既有 `audit-p2p-r1..r3` 交叉；每轮重新读实现而非复用上一轮结论。**未使用** subagent（delegation depth=0），故 3 轮为同 agent 换视角，非「新 agent 不共享上下文」，口径已在结论中降级说明。
- **运行证据**：`p2p_test_turn_rfc_stress` 72 checks/0 failures；`p2p_test_turn_public` 对 coturn 8.148.80.173:30000 18 checks/0 failures（relay→relay 往返、ChannelBind、Refresh/Release）。

## 逐条对照（章节 → file:line → 结论）

| # | RFC 条款 | 实现位置 | 结论 |
|---|---|---|---|
| 1 | RFC 5389 §15.4 M-I：key=MD5(user:realm:pass) | `turn_rfc.cpp:188` `ComputeTurnLongTermKey`；`stun_message.cpp:257-281` HMAC-SHA1 | ✅ UDP/TCP 无关，key 派生正确 |
| 2 | RFC 5389 §15.4 M-I：HMAC 覆盖到 M-I 属性、length 回填 | `stun_message.cpp:654-681`（编码：`mi_body_length=mi_offset+4` 后 HMAC over `mi_offset`）；`:725-752`（校验：线上 length 含 FP 时复制前缀回填） | ✅ 长度语义与 §15.4 一致 |
| 3 | RFC 5389 §10.2.2 401 必须带 REALM+NONCE，**不带 M-I** | `turn_rfc.cpp:1757-1759`；`SendUnauthorized` 无 auth.key | ✅ |
| 4 | RFC 5389 §10.2.2 / RFC 5766 §5 nonce 过期回 438 + 新 NONCE | `turn_rfc.cpp:1093`、`1202`、`1481`；`1786-1788` | ✅ 无状态签名 nonce（`:247-300`） |
| 5 | RFC 5766 §6.2 Allocate：REQUESTED-TRANSPORT 缺失/非 4B → 400 | `turn_rfc.cpp:1102-1105` | ✅ |
| 6 | §6.2 非 UDP transport → 442（不得静默给 UDP relay） | `turn_rfc.cpp:1110-1111` | ✅ |
| 7 | §6.2 已有 allocation → 437 | `turn_rfc.cpp:1117-1118`、`:1157-1158`（并发插入失败回滚 fd） | ✅ |
| 8 | §6.2 成功响应含 XOR-RELAYED-ADDRESS、XOR-MAPPED-ADDRESS、LIFETIME | `turn_rfc.cpp:1169-1172` | ✅ 顺序不强制；M-I 由 `SendMessage` 追加在最后 |
| 9 | §6.2/§7.2 容量不足 → 508 | `turn_rfc.cpp:1123-1124`、`:1132-1133`（配额/relay bind 失败） | ✅ |
| 10 | §7.2 Refresh：LIFETIME=0 释放、续期回落 max | `turn_rfc.cpp:1231`（回 0 并删除 allocation）、`:1221`（缺省用 default） | ✅ |
| 11 | §9.2 CreatePermission：多 XOR-PEER-ADDRESS、空列表 400、IP 粒度、300 s | `turn_rfc.cpp:1505-1521`（遍历）、`:1522-1526`（空→400）、`AddPermission`/`MakeAddressKey`；`permission_lifetime_seconds=300` | ✅ |
| 12 | §9.2 成功响应无附加属性（SOFTWARE 允许） | `turn_rfc.cpp:1550` | ✅ |
| 13 | §11.1 ChannelBind：channel ∈ 0x4000–0x7FFF，越界 400 | `turn_rfc.cpp:1610-1625` | ✅ |
| 14 | §11.1 同 channel 绑不同 peer → 400；peer 迁移删旧映射 | `turn_rfc.cpp:1636-1650` | ✅ |
| 15 | §11.1 ChannelBind 同时安装 permission、600 s | `turn_rfc.cpp:1655-1665` | ✅ |
| 16 | §11.4/§11.5 ChannelData 4 B 头，channel 必须已绑定且未过期 | `turn_rfc.cpp:1430-1441`（下行）、`1670+`（上行校验） | ✅ 未绑定/过期静默丢弃 |
| 17 | §10.2 Send indication：无 allocation/DATA 缺失/peer 非法 → 静默丢弃 | `turn_rfc.cpp:1345-1362` | ✅ indication 无错误响应 |
| 18 | §10.2 permission 不在表（或过期）→ 静默丢弃并计数 | `turn_rfc.cpp:1363-1368` | ✅ |
| 19 | §10.3 Data indication 属性：XOR-PEER-ADDRESS + DATA | `turn_rfc.cpp:1447-1451` | ✅ |
| 20 | §11.4 下行 ≤65535 走 ChannelData，否则 Data indication | `turn_rfc.cpp:1430-1446` | ✅ UDP 实际上限 65507，永远走 ChannelData |
| 21 | RFC 5389 §10.2.3 未知 comprehension-required → 420 + UNKNOWN-ATTRIBUTES（去重） | `turn_rfc.cpp:958` `SendUnknownAttributes`；测试 `test_turn_permission.cpp` 覆盖重复去重 | ✅ |
| 22 | RFC 5766 §5 5 元组 = client/server/transport | `turn_rfc.cpp:1099` `AllocationKey{client, m_listen_endpoint, kTurnTransportUdp}` | ✅ |
| 23 | RFC 5766 §9.1 441 Wrong Credentials（username 不匹配 allocation） | `turn_rfc.cpp:1216`、`:1496-1497`、`:1595-1600` | ✅ 有测试覆盖 |

## 三轮各自发现

**R1 控制面（Allocate/Refresh/CreatePermission/ChannelBind）**：状态机与属性顺序无 P1/P2。P3-1：TURN over TCP/TLS（RFC 5766 §3 的 client-server transport）未实现，`HandleAllocate` 只监听 UDP；TCP 请求回 442 的前提是收到 TCP 报文，实际不可达 → 属「范围裁剪」，能力位需在模块报告注明。
**R2 鉴权与错误码**：401/438/437/441/442/420/400/508 均有分支与计数（`TurnServerStats` 对应字段）。P3-2：`turn_server.cpp` 实现的是 legacy `RelayServer`（`turn.hpp`，G2TR relay 协议），并非 RFC 5766 服务器；文件名与术语容易让调用方误以为二者等价，建议在公开文档明确「RFC 5766 请用 `TurnServer`（turn_rfc.hpp），`RelayServer` 是内部简化中继」。
**R3 数据面与编码**：permission 双向过滤、ChannelData/Data indication 分支、M-I 长度回填均正确。P3-3：无 ALTERNATE-SERVER / EVEN-PORT / DONT-FRAGMENT / 443（IPv6）支持，未知 comprehension-required 属性按 420 拒绝——符合「未实现扩展不得忽略」的要求；IPv4-only 需在文档声明。

## 结论

- **P0 = 0，P1 = 0，P2 = 0，P3 = 3**（TCP/TLS 范围、legacy 命名、可选扩展缺失）。
- 21/23 条逐项 ✅；2 条属范围裁剪并在报告注明。RFC 5766 核心控制面 + 数据面（Allocate/Refresh/CreatePermission/ChannelBind/Send/Data/ChannelData/错误码/M-I）与标准 coturn 实测互操作通过（18 checks）。
- 变异证据：`turn_rfc.cpp:1035` 的 M-I 校验 key 改为 `key_text+"x"` → `p2p_test_turn_rfc_stress` 红（Allocate 全线超时/FAIL，≥8 条失败）→ 还原后 72 checks/0 failures；`git diff src/p2p/turn_rfc.cpp` 为空。
- **口径限制**：3 轮为同 agent 换视角，不等价于「3 个不共享上下文的新 agent」；与 `audit-p2p-r1..r3` 交叉后仍无 P1，但若按大任务 1 最严口径，建议后续再派 1 个独立 agent 复核 R1。
