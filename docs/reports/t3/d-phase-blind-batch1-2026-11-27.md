# D 阶段批次 1 独立盲复核汇总（2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），`feat/isolated` @ `2e1c4b8`。
> 复核者：blind-auditor（新 agent，未参与批 1）。方法：只读批 1 的结论摘要（`audit-<module>-r1.md` 的清单/结论），随后自行读码重找 P0/P1/P2；5 份细报告为 `docs/reports/t3/audit-blind-<module>.md`。
> 限制：只读审查，未跑测试；tunnel 工作区有另一 agent 未提交的修复，不在本基线内；Windows 分支无实机证据。

## 一、结果总表

| 模块 | 独立 P1 | 批 1 遗漏 | 批 1 误报 | 批 1「P1=0」是否成立 |
|---|---:|---:|---:|---|
| platform | 0 | 0 | 0 | ✅ 成立 |
| network | 0 | 1（P2：H2 WINDOW_UPDATE 无 2^31-1 上限） | 1（N-3：`http.hpp:490` 已声明不可跨线程） | ✅ 成立 |
| concurrency | 0 | 0 | 1（CON-1：行号指向 `FastSpscChannel`，机制实际在 `FastChannel`；`kClosed` 可区分） | ✅ 成立 |
| storage | 0（修复后） | 0 | 0 | 不适用：原 P1 成立，`a7dea83` 以 opt-in 缓解，默认仍严格失败 |
| tunnel | **2** | 0 | 0 | 不适用：P1×2 在 HEAD 成立 |
| **合计** | **2** | **1** | **2** | 3/3 个「P1=0」模块经独立复核成立 |

## 二、关键判断

1. **platform/network/concurrency**：独立读码后同样提不出 P1。三模块的残留都是 P2/P3（Windows errno、H2 窗口上限/header 组装阻塞、channel 关闭语义、WakePolicy 瞬时不一致），无内存破坏或数据竞争类 P1。
2. **storage**：批 1 的 S-1 在 `2af4496` 为真 P1；`a7dea83` 加了 `tolerate_corrupt_wal`（默认 false）与 105 行失败注入测试，但默认行为未变——单坏批默认仍整库打不开。判定从 P1 降为 P2 策略项；若交付要求默认可用，则仍按 P1 处理。
3. **tunnel**：HEAD 上无 half-close、CLOSE code 丢弃两条 P1 独立复现成立。工作区未提交 diff 已加 `CloseCode`/`ShutdownWrite`/`peer_write_closed`，但不改变 HEAD 结论；合入后需重审旧对端降级语义并重跑测试。
4. **批 1 的 2 条误报**均属“报告描述与当前代码不符”：N-3 的契约其实已写在头文件；CON-1 行号指向 `FastSpscChannel::Send`（无 `ParkAsSender`），真正的丢弃点在同文件 `FastChannel`，且 `kClosed` 与 `kOk` 可区分。建议批 1 报告维护者据此改写这两条。

## 三、D-1 严格性结论

- **代码结论层面**：本次独立复核未发现新的 P1，批 1 的 5 模块 P1 判定（含 storage 1、tunnel 2）全部可复现；同时补了 1 条 P2、纠了 2 条误报。可信度较批 1 提升。
- **流程层面（D-1「3 个不同 agent」）**：仍**不满足**。批 1 是同一 agent 的三视角；本次只有 1 名新 agent，累计不同 agent 数 = 2，差 1 名。要严格满足，需再派第 3 名独立 agent（只读代码、不看 A/B 报告）做一轮相同范围的盲复核；否则应由 D-1 判定人书面接受「1 人三方法 + 1 人盲复核」的偏差，不能写成“已满足”。
- **可核查性**：本次 5 份报告均给 `file:line`；tunnel 的复核基线写明 HEAD，避免把工作区修复误算成已修。

## 四、未做 / 下一步

- 未做：未跑 5 模块测试（只读）；未审 Windows 实机分支；未评审 tunnel 未提交修复的完整性；未覆盖 storage `orm/queue/memcache` 的深水区。
- 下一步（一个动作）：父 agent 派第 3 名独立 agent，范围限定为「5 模块 P1 确认/反驳 + platform/network/concurrency 的 P1=0 挑战」，产出 `audit-blind2-<module>.md`；在该报告落地前，D-1 严格性应记为「2/3 agent，未满足」。
