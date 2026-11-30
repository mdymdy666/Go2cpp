# p2p D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`（2026-11-27）。范围：`src/p2p/**`（16 文件 11,064 行）+ `include/go2cpp/p2p/**`（14 头）。
> 方法：读 `p2p_channel` 生命周期/换绑、`ice_pair` 调度、`turn_rfc` 记账与 nonce、`relay_protocol` 解析；用 `grep` 复核历史 P1 修复是否真在 HEAD；**未跑测试**（只读预算，引用历史数字）。
> 限制：本 agent delegation depth=0，无法派生不同审查者；三份报告为同一 agent 的三种独立方法，需父 agent 另派复核。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| P-1 | `src/p2p/ice_pair.cpp:603`（`DueProbeTargets`）+ `src/p2p/p2p_channel.cpp:1292` | 周期探测仍只按 `probe_interval` 遍历全部候选对，不检查 `checklist.enabled`/`kFrozen`/`max_in_progress`；D1 报告判「不修」，HEAD 未改 | checklist 顺序推进失效；最坏 N 对探测风暴（默认 `max_pairs=32`） | **P2** |
| P-2 | `src/p2p/p2p_channel.cpp:1131`（`RestoreTransportBinding`）、调用点 `:1002`/`:1029` | 新 socket 探测失败后回滚「尽力而为」；旧端点重绑失败时状态仍 `kConnected`、`m_transport_raw==nullptr`，`Send()` 全失败且 `LastError()` 只描述原始失败 | 「连接假活」：上层按 connected 继续投递，数据静默丢失 | **P2** |
| P-3 | `src/p2p/p2p_channel.cpp:1177` / `:2180`（`m_snapshot_history`） | 每次状态发布 `make_unique<ConnectionSnapshot>` 并永久入 vector，无回收 | 状态迁移次数 × 快照大小线性增长（慢性内存上涨） | P3 |
| P-4 | `include/go2cpp/p2p/p2p_channel.hpp`（线程约束注释，约 :193-197）+ `p2p_channel.cpp:898-919` | 注释只约束 Gather/Connect/Send/Recv 不得并发，**未约束 `Close()`/析构**；`Close` 内 `relay->Release()`（:912）与 `RetireCurrentTransport()`（:918）靠「对象保留到 Impl 析构」兜底，输入契约未文档化 | 调用方并发 Close+Send 时行为未定义（当前实现不 UAF，但语义未承诺） | P3（文档） |
| P-5 | `src/p2p/relay_protocol.cpp:125` | `static_cast<RelayMessageType>(bytes[5])` 不校验已知类型（D10 未修） | 未知 type 进上层 switch，错误统计被污染 | P3 |

## 已核验修复（正面，均在 HEAD）

- **C37 `relay_stop` 计数已修**：`turn_rfc.cpp:1153`、`:1883` 注释说明补记账；`turn_server.cpp:388`「server 没记账（p2p_test_relay_stop 的少 1 根因）」；`transport.cpp:100` 同源修复。
- **D2 已修**：`Close()` 调 `RetireCurrentTransport()`（`p2p_channel.cpp:918`）——`Stop()` 关 fd 归还端口，对象移入退役容器防在途裸指针 UAF。
- **D3 已修**：`TrimRetired()`（`:1101`）只保留最近 2 代（`:1125` 调用）；`P2PStats::retired_transports` 暴露代数（`p2p_channel.hpp:132-134`）。
- **D7 已修**：`RegisterCandidatePairs` 检查 `AddPair` 返回值并累加 `pairs_dropped`（`:1299`、`:2204`），不再静默丢弃。
- **TURN nonce 安全**：`MakeSignedNonce`/`VerifySignedNonce`（`turn_rfc.cpp:247-300`）HMAC-SHA1 截断 + **常量时间比较**（`:296` `difference |= ...`），无状态防重放。

## 结论

**P0=0，P1=0，P2=2（P-1/P-2），P3=3（P-3/P-4/P-5）**。P1=0 的证据边界：未跑 TSan/ASan、未做「5 万次换绑 + `/proc/self/fd` 计数」回归；P-2 是报告已记录但未修的 D4，本轮维持 P2（不升级）。
