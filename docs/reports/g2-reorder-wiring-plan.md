# G2 重排直方图接线方案（阶段 2 调研产出）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 调研日期 2026-11-08，基线 `b358e7f`，只读、未改代码。
> 目的：把「有库没接线」的 `ReorderHistogram` 接进 bento 可靠层，抑制「乱序被当丢包 → 重传风暴」。
> 所有行号已用 `grep -n` 对齐；行号会漂，引用时以**函数名**为准。

## 1. 现有判丢机制（没有「已丢失」状态，判丢即重发）

| 环节 | 位置 | 说明 |
|---|---|---|
| ACK 入口（独立帧） | `src/bento/net/link.cpp:1476` `Link::HandleAckFrame` | 转 `it->second->OnAck(view.ack)`（:1482） |
| ACK 入口（捎带） | `src/bento/net/channel.cpp:534` `ReliableChannel::OnFrame` | 数据帧里的 ACK 先消化 |
| **ACK/SACK 解释** | `channel.cpp:662` `ReliableChannel::OnAck` | 累积确认 :689、32 位位图 :702-711、扩展块 :713-724、`m_max_sacked` 单调保留 :758 |
| **判据 A：快速重传** | `channel.cpp:784` `TryFastRetransmit` | SACK 空洞（`m_max_sacked > first_unacked` 且 `m_sack_evidence >= 3`，:830-832）**或**纯重复 ACK 计数（:835-837）；触发后清计数进 `m_in_fast_recovery`（:842-844），批量补 ≤16 条（:869-897） |
| **判据 B：PTO/TLP** | `channel.cpp:927` `OnTimer` | `now-last_send_ms >= BackoffPtoMs(retransmits)`（:940-943，指数退避 :124-133），每 tick ≤8 条；TLP 半 PTO 探测（:961-974）。**不看乱序** |

`Outgoing`（`include/go2cpp/bento/net/channel.hpp:502`）只有 `retransmits` / `ever_retransmitted`，没有 lost 状态。

## 2. `ReorderHistogram` 契约

- `OnPacket(seq u64, arrival_ms u64, is_retransmitted=false)`（`include/go2cpp/net/reorder_histogram.hpp:180`）
  → `kInOrder/kOutOfOrder/kDuplicate/kTooOld`；作用是推进 `max_seq_seen` 与采样乱序距离（`src/net/reorder_histogram.cpp:53-108`）。
- `IsLikelyLost(seq)`（`hpp:207`）：无包 / `seq > max` / 已收 / `gap >= received_window(1024)` → **恒 false**；
  否则 `gap > tolerance()`（`cpp:110-126`）。带 `now` 版本只追加「停流兜底」（`cpp:128-147`）。
- **前置条件**：seq **单调 u64、不许回绕**（`hpp:151` 明写「回绕由调用方负责」）、单线程、与 `OnPacket` 同一执行流；
  时间维度只在 `stale_timeout_ms > 0` 时用（默认 0）。
- 容差：`tolerance() = clamp(ReorderPercentile(0.5) + 1, 1, 10)`，分位用最近秩 `ceil(0.5n)` 累加桶计数（`cpp:149-193`）；
  样本 < `min_samples(1)` → 返回 1。内存 ~1.6 KiB/实例，构造后零分配。

## 3. 接线方案（5 点，可 A/B 关闭）

| # | 位置 | 改动 |
|---|---|---|
| 1 | `channel.hpp:330`（Config）+ `channel.hpp:571`（成员） | 加 `bool reorder_filter = false;` 与 `net::ReorderHistogram m_reorder;`；构造在 `channel.cpp:290-332`。**默认 OFF**，`BENTO_REORDER_FILTER=1` 一键开（env 先例：`src/bento/net/crypto.cpp:560` 的 `BENTO_CRYPTO_SIMD`） |
| 2 | `channel.hpp:503`（`Outgoing`）+ `channel.cpp:418-421`（seq 分配） | 每条消息多记一个 **u64 单调 `hs_seq`**（并行计数器），把 u32 回绕挡在 hs 外——**否则回绕后 gap 变成 4e9** |
| 3 | `channel.cpp:702-724`（SACK 采纳循环） | 每个新被 SACK 的 seq 调 `m_reorder.OnPacket(hs_seq, now_ms)`；`m_max_sacked` 也喂一次——这是「包到达对端」在发送侧唯一可观测证据 |
| 4 | `channel.cpp:830-832` / `849-859` / `869-897` | `sack_gap` 追加 `&& m_reorder.IsLikelyLost(first_unacked_hs)`；批量循环内对 `!IsLikelyLost(it->hs_seq)` 的项 `continue` 且**不计入 holes** |
| 5 | `cmake/Go2CppBento.cmake:34-71` | 源列表加 `src/net/reorder_histogram.cpp`，或 `if(TARGET go2cpp_reorder_histogram)` 守卫后链接（该 target 在 `cmake/Go2CppTests.cmake:1362` 才定义，`GO2CPP_WITH_REORDER_HISTOGRAM=OFF` 时不存在；降级先例见同文件 :75-81 的 hash） |

**必须避开的两处**：
- `channel.cpp:833-837`（纯重复 ACK）：无 SACK 证据时 hs 必返 false，接上去会**误杀尾包快速重传**；
- `channel.cpp:940-974`（PTO/TLP）：是兜底，不该被乱序过滤影响。

## 4. 风险与 A/B

| 风险 | 说明 | 对策 |
|---|---|---|
| seq 空间 | bento u32 从 1 起、跨 0 回绕（`channel.cpp:419-421`） | 第 2 点的 u64 `hs_seq` 映射 |
| 时间基准 | `Now()`（`channel.cpp:334`）= 注入时钟或 `NowMs()`（`protocol.hpp:218`） | 建议 `stale_timeout_ms=0`，时间维度交给已有 PTO，避免双重超时 |
| **最大风险** | hs 只对「有 SACK 空洞」的判据有效；对纯重复 ACK 恒 false。误接会让尾包恢复退化为纯 PTO（p95 明显上涨） | 只改第 4 点，保留 :835-837 |
| 开销 | 1.6 KiB/通道；每 ACK ≤ 发送窗口(256) 次 O(1) | — |

**A/B 手段**：
- 确定性对比：`tests/bento/test_fast_retransmit.cpp:28-70` 的 Harness（假时钟 + 手构 `AckState`），看 `fast_retransmits` 前后差；
- 真实链路：`tests/bento/bench_weaknet.cpp:118-120` 已输出 retx/fast/pto；
  **但 `tests/bento/udp_proxy.hpp:43` 的 `UdpProxy` 只有 loss/delay/seed，没有乱序注入** → 必须先补 `reorder_rate` 才能测出收益（这是阶段 3 的前置）。

## 5. 未核实

- 「无外部调用者」已复核：`src/bento/` 无 `ReorderHistogram` 引用，`Go2CppBento.cmake:71` 只链 Threads/platform；
- 接线后真实 p95 / 重传率**未实测**（缺乱序注入工具）；
- `GO2CPP_WITH_REORDER_HISTOGRAM=OFF` 时 bento 的降级路径没有 CI 组合覆盖。

## 6. 落地顺序（阶段 4-5）

1. **先补 `UdpProxy` 乱序注入**（`tests/bento/udp_proxy.hpp`，加 `reorder_rate` + 确定性种子）——否则验收无判别力；
2. 按 §3 的 5 点接线（默认 OFF）；
3. 跑 A/B：同种子下 `BENTO_REORDER_FILTER=0/1` 的 fast_retransmits、重传率、p95；
4. 通过后默认值再评估（是否 ON）。
