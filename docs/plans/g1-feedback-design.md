# G1 反馈通道设计对比（2026-11-08）

> 背景：G1（延迟梯度 BWE）的算法库已完成（`include/go2cpp/bento/net/bwe_gcc.hpp`，43 checks），
> 但 `BweGcc::TargetBitrate()` **全仓无调用者**——它需要的「逐包 send/arrival 配对」在当前协议里**不存在**。
> 本文对比三种补反馈通道的方案，供主线 A 开工前定案。

## 1. 问题定义

GCC / trendline 的输入是**一批包**的 `(send_time, arrival_time)` 序列，输出是排队延迟的斜率。
现有 `kAck` 帧（`include/go2cpp/bento/net/protocol.hpp:190-193`）只有：

| 字段 | 语义 | 够不够 |
|---|---|---|
| `ack_seq` | 下一个期望 seq | 只说明「收到了」，没有时间 |
| `ack_bits` (32 位) | 位图，bit i = ack_seq+i 已收到 | 同上 |
| SACK 多块扩展 | 16 块 × (start_offset, length) | 同上 |

**缺的是「到达时间」**。ACK 帧本身有到达时刻（发送端 `OnAck` 时可以取 now），但一个 ACK 覆盖的是**32+ 个包**，
无法区分「这 32 个包各自的发送时刻」→ 趋势估计只能拿到一个粗粒度样本，噪声远大于 WebRTC 的 transport-cc。

## 2. 三种方案

| 维度 | **A：ACK 回显单点时间戳** | **B：新增 `kTransportFeedback` 帧** | **C：复用 ACK + 到达时间表（推荐）** |
|---|---|---|---|
| 做法 | `kAck` 载荷尾部追加 4B：最近一个被确认包的发送时刻（ms） | 新帧类型 `0x0C`，载荷 = base_seq + count + 每包 delta（transport-cc 简化） | `kAck` 的 SACK 位图之后追加「时间表」：对每个置位包回显到达 delta（1B × 最多 16） |
| 样本量/ACK | **1** | 16–64 | **16**（与 SACK 块数对齐） |
| 趋势精度 | 差（样本稀疏，ACK 频率 ~1/N 包） | 高（对齐 WebRTC） | 中高（足够做 trendline） |
| 协议兼容 | ACK 变长，旧端按 8B 解析会丢尾部（需能力位） | **新帧类型**：旧端会判「未知类型」→ 可能直接断开 | 复用 `kAck` + 能力位 `kCapArrivalTime`，旧端忽略尾部 |
| 改动面 | `protocol.hpp` + `channel.cpp` 编解码（~40 行） | `protocol.hpp`（枚举/解析）+ `channel.cpp` + 版本协商 + 两端状态机（~300 行） | `protocol.hpp`（能力位 + 编码/解码）+ `channel.cpp`（回填 + 消费）（~150 行） |
| 工作量 | 0.5 天 | 3–5 天 | **2–3 天** |
| 风险 | 精度不足以驱动 AIMD → G1 接了也「看不出效果」 | 协议版本升级，两端必须同版本 | 中（时间基准/回绕、能力位协商要测） |
| 与 WebRTC 对齐 | 不对齐 | 高度对齐 | 部分对齐（结构等价，粒度小） |

## 3. 推荐：C

理由（按重要性）：

1. **不改帧类型枚举**——`FrameType` 是 wire 契约，新增值会让旧端在解析阶段判未知（`protocol.hpp:66` 注释：
   ver != kProtocolVersion 直接拒帧）。C 只在既有 `kAck` 尾部追加，配合 HELLO 能力位（已有一套：
   `kCapSackExt = 0x0001`），旧端忽略尾部不崩。
2. **样本量够 trendline**：16 个点/ACK 与 WebRTC 的 feedback 包同一量级（WebRTC 默认每 50 ms 一次，
   覆盖全部到达包）；SACK 位图已经把「哪些包到了」算出来了，追加时间表不增加新的状态机。
3. **可增量落地**：先只做「编码/解码 + 单元测试」（不改发送策略），再接 `BweGcc`，最后接 `Pacer`。
   任何一步失败都能独立回滚。

**A 不推荐**：样本稀疏会让趋势斜率被 ACK 调度噪声主导，接上 G1 也测不出「延迟上升先降速」，
无法通过验收（验收要求「延迟上升但零丢包时降速」的对比数据）。

**B 不推荐（本轮）**：它是正确终态，但需要协议版本升级 + 两端同时更新；当前项目没有跨版本共存测试设施，
风险与收益不匹配。可在 C 落地、有 netem 矩阵数据后再升级。

## 4. 落地步骤（给派活用）

| 步 | 内容 | 验收 |
|---|---|---|
| C1 | `protocol.hpp` 加 `kCapArrivalTime = 0x0002` + ACK 时间表的编码/解码（含非法长度降级） | 单测：往返一致、旧格式兼容、越界不崩 |
| C2 | `channel.cpp` 回填：SACK 置位包 → 记录到达时间（相对 ACK 的 delta，1B = 10 ms 粒度或 2B = 1 ms） | 单测：注入乱序/丢包序列，时间表与预期一致 |
| C3 | 接收端消费：把 `(send_time, arrival_time)` 喂给 `BweGcc::OnPacketFeedback` | 单测：喂 WebRTC 公开的 trace 片段，`TargetBitrate` 轨迹与论文/参考实现同量级 |
| C4 | 接 `CongestionController`：G1 与 BBR 并存（算法可选），默认仍 BBR | 回归：现有 bento 63 项全绿；BBR 轨迹不变 |
| C5 | 用 `include/go2cpp/net/simulated_network.hpp`（A0 产出）跑矩阵：丢包 0/1/5/10% × 延迟 20/100/300 ms | 报告：延迟上升且无丢包时，G1 先降速、BBR 不动（对照） |

## 5. 未决问题（开工前要定）

1. **时间基准**：用「相对 ACK 的 delta」还是「绝对 ms」？delta 省字节但需要锚点；绝对 ms 需要两端时钟粒度一致（毫秒即可）。
2. **粒度**：1B（10 ms）还是 2B（1 ms）？trendline 对 10 ms 粒度在小 RTT 下可能不够；建议 2B/1 ms，代价是 ACK 变大 16B。
3. **谁触发反馈**：每个 ACK 都带时间表，还是只在「有 SACK 空洞」时带？前者样本稳定、后者省带宽。
