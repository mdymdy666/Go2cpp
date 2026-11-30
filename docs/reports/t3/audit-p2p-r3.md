# p2p D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。目标：推翻 r1 的「P1=0」与 r2 的「无反向矛盾」，为每条 P2 构造可触发反例。
> 方法：对 r1 的 5 条逐条构造反例 → 判定是否升级；扫未覆盖分支；复核 r2 的矛盾清单。

## 对 r1 结论的挑战

| r1 项 | 构造的反例 | 结果 |
|---|---|---|
| P-1 探测越权（P2） | 开 checklist + 32 对，令 16 对 Frozen，观察是否被 `DueProbeTargets` 探测 | **升级失败**：`ice_pair.cpp:603` 确不检查状态，但探测只发 STUN binding，最坏是额外流量，不改连接结果；维持 P2 |
| P-2 假 connected（P2） | 换绑失败后旧端口被第三方占用 → `RestoreTransportBinding` 失败 → `state()==kConnected` 且 `Send()==false` | **接近 P1**：若上层无业务 ACK，表现为数据静默丢失（数据完整性）。但 `Send()` 返回 false 是可观测失败，且 `LastError()` 非空 → 维持 **P2**，建议下轮按 P1 处理（API 契约应声明「回滚失败 = 失败态」） |
| P-3 快照增长（P3） | 循环 `Connect()` 失败 10 万次，量 `m_snapshot_history` 大小 | **成立**：每次 `PublishState` 都 push（`p2p_channel.cpp:1177`），无清理；内存随迁移次数线性增长，但单条快照小 → 维持 P3 |
| P-4 Close 并发契约（P3） | 线程 A `Send()` 阻塞在 `sendto`，线程 B `Close()` | **不构成 UAF**：`RetireCurrentTransport` 只 Stop 不析构，对象在退役容器；`relay` 对象保留到 Impl 析构（`:908-913`）。B 返回后 A 的 `sendto` 得到 EBADF/错误 → 维持 P3（文档缺口），不升级 |
| P-5 relay type（P3） | 构造 type=0xFF 的 relay 帧 | 上层 switch 无 default 时静默丢弃；无内存安全影响 → 维持 P3 |

## 对 r2 结论的挑战

- r2 称「无报告称已修但代码未修」：复核 D2/D3/D7/C37 四点均在 HEAD，**成立**。
- r2 称「2 处内部矛盾」：`§11 S6` 写 D7 需修 vs `§9.3` D7 已修 —— 成立；`§11.1` 排期含已修 D2/D3 —— 成立。
- r2 称「§3 缺 CV 达标判定」：重读 §3.2 只有中位与历史偏差，无 `CV<5%` 结论行 —— 成立。

## 未覆盖分支（如实）

1. `#ifdef _WIN32` 的 UDP 换绑/`SO_REUSEADDR` 路径（`p2p/detail/socket_compat.hpp`）未读，Windows 实机证据为 0。
2. TURN over TCP / TLS 监听（若存在）未读；`turn_rfc.cpp` 2748 行只抽读认证与 HandleSend。
3. `VerifySignedNonce` 的时间窗口边界（`:280-310`）未逐行核，nonce 过期后的 438 路径未构造用例。
4. 未跑 ASan/UBSan/TSan；P-2 的假 connected 未在真实 socket 上复现（需故障注入）。

## 结论

**P1=0 复核成立**（在 `p2p_channel.hpp` 的线程约束下）；r1 的 P2×2 均未被推翻，P-2 是最接近 P1 的项（建议下轮升级处理）。**收敛判定：是**（r1/r2/r3 连续 P1=0），但收敛建立在「调用方遵守单线程 Connect/Send/Recv + Close 不同发」的契约上；该契约只在头文件注释、未在代码强制。
