# p2p 独立上下文复核（第 4 轮 · D 维，2026-11-28）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；HEAD `42acff5`（≥ `479ef16`）。
- 方法：**全新上下文 reviewer**（非同一 agent 换文件/视角），只读 `src/p2p/**`，逐项 file:line 复核；与
  `p2p-turn-compliance-review.md`、`p2p-review-independent-2026-11-28.md` 交叉（差异见 §5）。
- 未跑构建/测试（只读约束）；结论由代码路径静态复核给出，RFC 引文对照 RFC 5766 / RFC 5389 原文。

## 1. 协议合规（8 项）

| # | 检查项 | 证据（file:line） | 结论 |
|---|---|---|---|
| 1.1 | Allocate 属性顺序 USERNAME→REALM→NONCE→REQUESTED-TRANSPORT→LIFETIME→M-I | `turn_rfc.cpp:383-430` | ✅ RFC 不强制顺序；M-I 在最后 |
| 1.2 | 401 带 REALM+NONCE 且无 M-I；438 带新 NONCE+M-I | `:1750-1764`、`:1778-1791` | ✅ |
| 1.3 | 400/442/437/508 分支与计数 | `:1098-1134`；437 并发插入回滚 fd `:1150-1160` | ✅ |
| 1.4 | **授予 lifetime 不得低于 default(600 s)** | `:1054-1060` `GrantedLifetime` | ❌ **P2**：请求 100 s 即授予 100 s；RFC 5766 §6.2（Allocate）/§7.2（Refresh）要求 `max(default, min(req,max))` |
| 1.5 | Refresh LIFETIME=0 释放、缺省用 default | `:1220-1234` | ✅ |
| 1.6 | CreatePermission 空列表 400、非法 peer 400、多 peer、IP 粒度、300 s | `:1470-1552`、`:1255-1270` | ✅ |
| 1.7 | ChannelBind 范围 400、同 channel 异 peer 400、同 peer 迁移、同时装 permission | `:1572-1666` | ✅ |
| 1.8 | Send/Data indication 无响应、无 allocation/无 permission 静默丢弃 | `:1341-1373`、`:1392-1445` | ✅ |

## 2. 安全（5 项）

| # | 检查项 | 证据（file:line） | 结论 |
|---|---|---|---|
| 2.1 | key=MD5(user:realm:pass)、HMAC-SHA1 覆盖至 M-I、常量时间比较 | `:367-381`；`stun_message.cpp:631-706`、`:752-758` | ✅ |
| 2.2 | **M-I 之后的属性必须忽略（RFC 5389 §15.4）** | `stun_message.cpp:708-760` 不检查位置；`turn_rfc.cpp:1500-1516` 遍历全部属性 | ❌ **P1**：on-path 攻击者可在合法 CreatePermission 的 M-I 后追加 XOR-PEER-ADDRESS（同步改 length；校验时被回填为 M-I 末尾）→ HMAC 仍通过 → 越权安装任意 IP 的 permission |
| 2.3 | NONCE 无状态签名、过期/伪造回 438 | `:247-306`、`:1046-1049`、`:1786-1788` | ✅（不绑定 client/username，300 s 重放窗口为已知 P3） |
| 2.4 | permission IP 粒度、上下行双向过滤 | `:1245-1252`、`:1358`、`:1417`、`:1722` | ✅ |
| 2.5 | ChannelData 帧校验（长度/范围/绑定/过期/permission） | `:1688-1738`；客户端 `:2687-2721` | ✅（客户端空帧处理见 4.4） |

## 3. 并发/资源（4 项）

| # | 检查项 | 证据（file:line） | 结论 |
|---|---|---|---|
| 3.1 | allocation 生命周期、Stop/join/fd 关闭顺序 | `:764-785`、`:1875-1885`、`:1899-1936` | ✅ 单线程 poll；join 后才关 fd |
| 3.2 | **客户端控制面与数据面共用接收缓冲/读端** | `:2105-2106`（Transact）、`:2676-2677`（RecvFrom）、`hpp:647` | ❌ **P1**：`m_recv_buffer` 与 transport 读端无锁共用；Refresh 与 RecvFrom 并发时互相抢包（响应被数据面丢弃）且构成数据竞争（UB）；文档未禁止该用法 |
| 3.3 | 畸形包/超大属性防御 | `stun_message.cpp:321-380`、`:805-870` | ✅ 长度严格、TLV 边界、无尾随 |
| 3.4 | 多 allocation 配额/上限 | `:1122-1126`、`:390` | ✅ 超限 508；P3：`max_allocations=0` 时全拒（配置问题） |

## 4. 正确性边界（4 项）

| # | 检查项 | 证据（file:line） | 结论 |
|---|---|---|---|
| 4.1 | 同一 5 元组重复 Allocate → 437 | `:1115-1120`、`:1150-1160` | ✅（400/442 先于 437，与 RFC §6.2 步骤 2→3 相反，仅畸形请求可见 → **P3**） |
| 4.2 | lifetime=0、过期 allocation 回收 | `:1226-1234`、`:1899-1936` | ✅ 过期关 fd 并清 permission/channel 两表 |
| 4.3 | 成功响应缺 LIFETIME 时客户端状态 | `:2238-2256` | ❌ **P3**：`value_or(0)` → `allocated=true` 且 lifetime=0，违反 `hpp:534`「true 时 lifetime>0」契约 |
| 4.4 | 空 ChannelData / Data indication peer 校验 | `:2698-2700`、`:2745-2747` | ⚠ **P3**：空帧被丢弃；客户端未按 RFC 5766 §10.4 校验 XOR-PEER-ADDRESS 对应本地 permission |

## 5. 与前两份报告的差异

- 前两份结论均为 **P0=0/P1=0/P2=0**；本轮新增 **P1×2、P2×1**：2.2（M-I 后属性未忽略）与
  3.2（客户端接收缓冲竞争）是两轮都未覆盖的路径；1.4 是 RFC 5766 §6.2/§7.2 的 default 下限
  （前两份只核对了「超过 max 时回落」，未核对「低于 default 时抬升」）。
- 一致项：nonce 无状态、permission IP 粒度、437/441 顺序、ChannelData 校验等复核通过，无冲突。

## 6. 修法建议（P0/P1 本轮不修，src 只读）

1. **2.2**：`VerifyMessageIntegrity` 增加「M-I 后仅允许 FINGERPRINT」校验；`HandleControl` 的
   未知属性扫描与方法分派以 M-I 偏移为界。测试：合法 CreatePermission 尾部追加 XOR-PEER-ADDRESS，
   期望 400 或忽略（不得安装 permission）。
2. **3.2**：`RecvFrom` 使用独立接收缓冲；控制面与数据面读端串行化（单一收包线程分发），
   或在头文件明确禁止「控制面 + 数据面 RecvFrom 并发」（会削弱现有契约，不推荐）。
3. **1.4**：`GrantedLifetime` 改为 `max(default, min(req,max))`（0 仍走释放/default 分支），
   补 1/100/3600 s 三档响应断言，并与 coturn 对拍。

## 7. 结论

- 审查 **21 项**：✅ 15、❌ 4（P1×2、P2×1、P3×1）、⚠ 2（P3×3，4.4 含两子项）；**P0=0 / P1=2 / P2=1 / P3=4**，**未达「零 P1」**，D 维不能以既有两份报告结项。
- 局限：未跑构建/测试与真实注入实验；2.2 为静态推导（RFC 5389 §15.4 要求忽略 M-I 后属性），建议补红绿用例。
