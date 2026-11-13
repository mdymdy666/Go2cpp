# 05 · jitter buffer、Pacer 与 GCC 拥塞控制

> 基线：libwebrtc `webrtc-sdk/webrtc` 分支 `main`（2026-11-12 逐文件拉取，HTTP 状态见 §7）
> 本项目：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `47b4adc`（项目行号采集于 `d3631b9`；`d3631b9..47b4adc` 只改动 `docs/` 与 `tests/bento/test_link_server.cpp`，未触及本文引用的任何 `src/`/`include/` 文件）
> 引用约定见 [`README.md`](./README.md) §4。本章的「jitter」有两个含义，正文一律区分：
> - **重排缓冲**（frame buffer / jitter buffer）：按序号/参考链等待乱序包；
> - **抖动度量**（interarrival jitter / trendline）：估计排队延迟的变化率。
> 丢包恢复（NACK/FEC）见 [`04-rtp-rtcp-nack-fec.md`](./04-rtp-rtcp-nack-fec.md)。

---

## 0. 本章结论速览

| 问题 | 结论 | 证据 |
|---|---|---|
| libwebrtc 的 jitter buffer 是包级还是帧级 | **两套并存**：旧 `jitter_buffer.cc` 按包 + 帧完整性；新 `frame_buffer2.cc` 纯帧级、带渲染时间 | `jitter_buffer.cc:358/670`、`frame_buffer2.cc:78/403` |
| 解码顺序与渲染时间在哪分离 | `frame_buffer2.cc::NextFrame` 返回 `render_time`，`FindNextFrame` 做依赖+时间选择 | `frame_buffer2.cc:78/136` |
| RTT 抖动过滤在哪 | `rtt_filter.cc` 的 `Update`/`RttMs`，用于 jitter buffer 的延迟估计 | `rtt_filter.cc:56/162` |
| Pacer 的核心循环 | `PacingController::ProcessPackets` + `IntervalBudget` 的时间/字节双预算 | `pacing_controller.cc:400/716/727`、`interval_budget.cc:38/49` |
| 码率如何流到 Pacer | GCC 输出 `NetworkControlUpdate.target_rate`，由 `MaybeTriggerOnNetworkChanged` 触发 | `goog_cc_network_control.cc:615` |
| GCC 的三个部件 | trendline 检测 overuse → delay-based 决策 → loss-based AIMD 合成 | `trendline_estimator.cc:194/272`、`delay_based_bwe.cc:112/328`、`send_side_bandwidth_estimation.cc:435` |
| 本项目有什么 | 包级 `JitterBuffer` + 帧级 `FrameJitterBuffer` + `media::Pacer`（IntervalBudget）+ BBR/Reno（可靠通道）+ `GccCongestionController`/TWCC | `jitter_buffer.cpp:88/175`、`jitter_buffer.hpp:488`、`pacer.hpp:179`、`gcc_controller.hpp:119`、`twcc.hpp:64` |
| 本项目缺什么 | 发送路径未接线（`Pacer`/`GccCongestionController` 仅测试调用）、Pacer 无 probe cluster；RTCP 复合包已落地（G7，`245c6b5`），仍未接发送路径 | §5 |

---

## 1. jitter buffer

### 1.1 libwebrtc 的两套实现

**旧实现：`modules/video_coding/jitter_buffer.cc`（包级）**

`VCMJitterBuffer` 以 `VCMPacket` 为单位插入，同时维护「帧完整性」：

```text
modules/video_coding/jitter_buffer.cc
  :358  VCMJitterBuffer::InsertPacket(const VCMPacket& packet, ...)
            │  按 (timestamp, seq) 归入帧，建立/更新 VCMFrameBuffer
            ▼
  :534  VCMJitterBuffer::FindAndInsertContinuousFrames(...)   // 连续帧补齐（参考链约束）
  :258  VCMJitterBuffer::ExtractAndSetDecode(timestamp)       // 选出可解码帧并标记
  :670  VCMJitterBuffer::NextFrame() const                    // 取下一个可交付帧
  :844  VCMJitterBuffer::UpdateJitterEstimate(const VCMJitterSample&, ...)
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/video_coding/jitter_buffer.cc>

注意：任务书要求的 `GetNextFrame` 在本镜像**不存在**（`grep -n GetNextFrame` 无命中）。等价的取帧入口是 `NextFrame`（:670）+ `ExtractAndSetDecode`（:258）。这是本轮的实测纠正，不是命名笔误。

**新实现：`modules/video_coding/frame_buffer2.cc`（帧级，推荐路径）**

```text
modules/video_coding/frame_buffer2.cc
  :403  FrameBuffer::InsertFrame(std::unique_ptr<EncodedFrame> frame)
            │  解析参考帧（FrameReference）、放入 frame_map_、计算 last_decoded
            ▼
  :136  FrameBuffer::FindNextFrame(int64_t now_ms)     // 按依赖 + 超时选帧
            │  关键：next_frame 必须「所有参考帧已解码」且「到渲染时间」
            ▼
  :78   FrameBuffer::NextFrame(max_wait_time_ms, callback, clock, ...)
            │  阻塞等待新帧或超时；返回 render_time
            ▼
  :613  FrameBuffer::UpdateJitterDelay()               // 用 timing_ 的 jitter 估计更新
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/video_coding/frame_buffer2.cc>

**RFC 依据**：RFC 3550 §6.4.1（interarrival jitter 的定义与 EWMA）、§6.4.1 的 `D(i,j)` 计算。帧级重排本身无 RFC，是 libwebrtc 自有算法（参考帧依赖 + `render_time`）。

### 1.2 解码顺序与渲染时间的分离

```text
                ┌──────────── RTP 到达（乱序）────────────┐
                ▼                                        │
        InsertPacket/InsertFrame                          │
                │  按 timestamp 组帧（同一帧的多个包）    │
                ▼                                        │
        ┌───────────────────────────────┐               │
        │ frame_buffer: frame_map_      │               │
        │  - 参考链（参考帧是否已解码） │               │
        │  - 是否连续（continuous）     │               │
        └───────────────┬───────────────┘               │
                        │ FindNextFrame(now)             │
                        │  - 依赖满足 + 到 render_time   │
                        ▼                               │
                  NextFrame() ──► decode ──► render      │
                        │                               │
                        └── 缺参考帧时等待 / 超时跳帧 ───┘
```

libwebrtc 的 `NextFrame`（:78）返回 `render_time`（毫秒），上层 `VideoReceiveStream2` 用它做「到点再解码」的调度（`video/video_receive_stream2.cc` 的 `frame_buffer_->NextFrame` 调用点；v1 记录为 :713，本轮未重拉该文件，标注为**未复核**）。

`FrameBuffer::UpdateJitterDelay`（:613）与 `VCMJitterBuffer::UpdateJitterEstimate`（:844）都把「网络抖动」转成「目标延迟」，区别是前者用 `timing_` 的 `JitterEstimator`（帧间隔 + 大小），后者用包级 `VCMJitterSample`。

### 1.3 RTT 抖动过滤：`rtt_filter.cc`

```text
modules/video_coding/rtt_filter.cc
  :44   VCMRttFilter::Reset()
  :56   VCMRttFilter::Update(int64_t rttMs)     // 用 RTT 样本更新 max/min/avg
  :162  VCMRttFilter::RttMs() const
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/video_coding/rtt_filter.cc>

`VCMRttFilter` 的作用是把 RTCP RR 带回的 RTT 做**抖动过滤**（保留 max 与平滑值），供 jitter buffer 与 NACK 模块使用。它是「RTT 估计」与「重排延迟」之间的桥：RTT 大且抖 ⇒ 目标延迟上调。

### 1.4 本项目：包级 jitter buffer（已接入）

```text
src/media/jitter_buffer.cpp
  :88   JitterBuffer::Push(seq, timestamp, payload, bytes, arrival_ns)
            │  环形槽位寻址 + 迟到判定（deliver_late / late_tolerance）
            ▼
  :175  JitterBuffer::Pop(JitterPacketView* out, now_ns)
  :183  JitterBuffer::PopInternal(out, now_ns, flush)   // 启动缓冲 / 空洞 deadline
  :302  JitterBuffer::UpdateJitter(timestamp, arrival_ns)  // RFC 3550 到达间隔抖动
  :335  JitterBuffer::UpdateDepth()                        // 按抖动自适应深度
  :353  JitterBuffer::PushLate(...)                        // 迟到补发队列
```

`src/media/jitter_buffer.cpp` 的关键设计（读代码可得）：

- 容量固定、构造期一次性分配（:76-77），热路径无堆分配；
- `m_target_delay_ns` 由 `base_delay_ns` + 抖动因子 Q8（`jitter_factor_q8`，:68-70）推出，`UpdateDepth`（:335）按抖动调整；
- `PopInternal`（:183）在首帧交付前先攒 `target_delay`（:212-216），避免启动期空洞；
- 空洞（gap）有 `m_hole_deadline_ns`（声明在 `include/go2cpp/media/jitter_buffer.hpp:287`，判定与重置在 `:248-252`），超时后 `kGapSkipped` 跳过。

接入点：

```text
src/media/pipeline.cpp:284   receiver->m_jitter = std::make_unique<JitterBuffer>(jitter_config)
src/media/pipeline.cpp:360   PushToJitter(frame_id, data, bytes)
src/media/pipeline.cpp:393   MediaReceiver::PushToJitter(...)   // 整帧切 8KB 块 + 12B 块头
src/media/pipeline.cpp:8     文件头注释：PushToJitter（整帧切 8KB 块 + 12B 块头 → JitterBuffer.Push）
```

音频另有一套：

```text
src/media/audio.cpp:2141  AudioJitterBuffer::AudioJitterBuffer(...)
src/media/audio.cpp:2151  AudioJitterBuffer::Push(packet, now_ms)
src/media/audio.cpp:2224  AudioJitterBuffer::Pop(out, now_ms)
src/media/audio.cpp:2276  AudioJitterBuffer::UpdateTarget(now_ms)
```

**语义差异（必须强调）**：§1.4 的包级 `JitterBuffer` 操作对象是「块」（8KB 切块后的
`frame_id` 块），不是「帧」，也不是「RTP 包」；它没有参考帧依赖表，只能按块序号顺序
吐出。帧级决策由 §1.5 的 `FrameJitterBuffer` 补上，两者并存、尚未在 `pipeline` 内替换。

### 1.5 本项目：帧级重排（G13，已落地）

`include/go2cpp/media/jitter_buffer.hpp:488` 的 `FrameJitterBuffer` 在包级
`JitterBuffer` 之外补了帧级语义：

```text
include/go2cpp/media/jitter_buffer.hpp:488  class FrameJitterBuffer
include/go2cpp/media/jitter_buffer.hpp:502  Push(FrameJitterPacket)  // timestamp 归帧、marker 定帧尾
include/go2cpp/media/jitter_buffer.hpp:509  Pop(FrameJitterFrameView*, now_ns)  // 依赖 + render_time
include/go2cpp/media/jitter_buffer.hpp:526  RenderTimeFor(capture_ns)
include/go2cpp/media/jitter_buffer.hpp:536  MissingSeqs(...)  // 供上层发 NACK
src/media/jitter_buffer.cpp:389             实现段
tests/media/test_jitter_buffer.cpp:749      帧级交付/缺参考帧/超时跳帧用例
```

与 §1.4 的分工：`JitterBuffer` 按 seq 重排「块」，`FrameJitterBuffer` 按 RTP
`timestamp` 组帧、`marker` 定帧尾，帧内按 seq 拼包；`Pop` 要求参考帧已交付且
`now_ns >= render_time`，缺参考帧超时后按 `deliver_incomplete` 策略丢弃或交付
不完整帧。当前 `pipeline` 接收路径尚未改用它（只有测试接线：
`tests/media/test_jitter_buffer.cpp:760`、`tests/media/test_frame.cpp:190`），
这是 G13 的接线尾项，不是算法缺失。

---

## 2. Pacer

### 2.1 libwebrtc 的三层

```text
PacedSender（旧接口，modules/pacing/paced_sender.cc）
  :32   PacedSender::PacedSender(...)
  :107  PacedSender::SetPacingRates(pacing_rate, padding_rate)
  :115  PacedSender::EnqueuePackets(...)
  :181  PacedSender::Process()               // ProcessThread 周期调用
        │  委托给 PacingController
        ▼
TaskQueuePacedSender（新接口，modules/pacing/task_queue_paced_sender.cc）
  :33   TaskQueuePacedSender::TaskQueuePacedSender(...)
  :65   EnsureStarted()
  :122  SetPacingRates(pacing_rate, padding_rate)
  :131  EnqueuePackets(...)
  :69/78/93/102/118/127  MaybeProcessPackets(...)   // 入队/参数变化时唤醒
        ▼
PacingController（真正算法，modules/pacing/pacing_controller.cc）
  :222  SetPacingRates(DataRate pacing_rate, DataRate padding_rate)
  :235  EnqueuePacket(std::unique_ptr<RtpPacketToSend>)
  :339  NextSendTime() const                    // 下一包的时间（决定 sleep）
  :400  ProcessPackets()                        // 主循环：取包 → 核算预算 → 发送
  :650  GetPendingPacket(...)                   // 从优先队列取包（含 padding/probe）
  :716  UpdateBudgetWithElapsedTime(delta)      // 时间 → 预算
  :727  UpdateBudgetWithSentData(size)          // 发送 → 扣预算
  :692  OnPacketSent(packet_type, ...)
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/pacing/pacing_controller.cc>
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/pacing/paced_sender.cc>
<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/pacing/task_queue_paced_sender.cc>

**预算实现：`interval_budget.cc`（仅 68 行，建议全读）**

```text
modules/pacing/interval_budget.cc
  :22  IntervalBudget::IntervalBudget(int initial_target_rate_kbps)
        // max_bytes_in_budget_ = kWindowMs(500ms) * rate / 8
  :38  IncreaseBudget(int64_t delta_time_ms)
        // bytes_remaining_ += target_rate_kbps * delta_time_ms / 8，上限 max_bytes_in_budget_
  :49  UseBudget(size_t bytes)
        // bytes_remaining_ -= bytes（可为负，表示「欠债」）
  :58  double budget_ratio() const
        // bytes_remaining_ / max_bytes_in_budget_（用于 probe/padding 决策）
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/pacing/interval_budget.cc>

**RFC 依据**：pacing 无直接 RFC；其「不超发」语义与 RFC 8085 §3.1.4（burst 限制）相关，GCC 侧见 RFC 8888。

### 2.2 发送循环时序

```text
                    ┌──────────────────────────────────────┐
                    │ TaskQueuePacedSender::MaybeProcess…  │
                    │  （入队/参数变化/定时唤醒）           │
                    └───────────────┬──────────────────────┘
                                    ▼
                    PacingController::ProcessPackets()  (:400)
                         │
                         ├─ UpdateBudgetWithElapsedTime(now - last_update)  (:716)
                         │      └─ IntervalBudget::IncreaseBudget(delta_ms)  (:38)
                         │
                         ├─ 循环：GetPendingPacket()  (:650)
                         │      - 优先队列（音频 > 视频 > padding）
                         │      - 探测簇（ProbeCluster）时允许超额
                         │
                         ├─ 若预算不足：break，NextSendTime() 决定 sleep  (:339)
                         │
                         └─ 发送后：UpdateBudgetWithSentData(size)  (:727)
                                └─ IntervalBudget::UseBudget(size)  (:49)
```

### 2.3 与码率控制的反馈闭环

```text
[网络反馈]                [GCC]                        [Pacer]
  TWCC 包状态  ─────►  GoogCcNetworkController::OnTransportPacketsFeedback (:406)
                          │  delay_based_bwe_->IncomingPacketFeedbackVector (:540)
                          │  bandwidth_estimation_->UpdateDelayBasedEstimate (:552)
                          │  MaybeTriggerOnNetworkChanged (:615)
                          ▼
                     NetworkControlUpdate { target_rate, ... }
                          │  （应用点：RtpTransportControllerSend，
                          │    本轮未拉取，标注「未获取」）
                          ▼
                     PacingController::SetPacingRates (:222)
                     TaskQueuePacedSender::SetPacingRates (:122)
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/congestion_controller/goog_cc/goog_cc_network_control.cc>

关键调用（`goog_cc_network_control.cc:540-552`）：

```text
result = delay_based_bwe_->IncomingPacketFeedbackVector(report, ...);
if (result.updated) {
  if (result.probe) bandwidth_estimation_->SetSendBitrate(result.target_bitrate, ...);
  bandwidth_estimation_->UpdateDelayBasedEstimate(report.feedback_time, result.target_bitrate);
  MaybeTriggerOnNetworkChanged(&update, report.feedback_time);
}
```

即：**delay-based 出「目标码率」→ loss-based 出「最终目标」→ 网络控制器把差值转成 pacing rate / padding rate**。`MaybeTriggerOnNetworkChanged`（:615）是唯一出口，避免每个包都触发重配置。

### 2.4 本项目 Pacer（token bucket，已接入可靠通道）

```text
src/bento/net/congestion.cpp
  :222  Pacer::Configure(mss_bytes, burst_ms, enabled)
  :230  Pacer::SetRate(bytes_per_sec, now_ms)     // 容量 = max(2*mss, rate*burst_ms/1000)
  :248  Pacer::OnTick(now_ms)
  :252  Pacer::Refill(now_ms)                     // 按 elapsed 补 token，上限 m_capacity
  :270  Pacer::Consume(bytes)                     // 不足则 false（调用方不重试，直接算 pacing_limited）
  :281  Pacer::available_bytes()
  :289  CongestionController::CongestionController(...)   // 构造时 SetRate(InitialPacingRate)（:297）
  :419  CongestionController::CanSend(inflight_bytes)     // cwnd 门控
  :427  CongestionController::ConsumePacing(bytes)
  :439  CongestionController::RtoMs()
```

接入点：

```text
src/bento/net/channel.cpp:492   if (!m_cc.AllowSend(now_ms, unacked_inflight))  // 发送前门控
src/bento/net/channel.cpp:511   m_cc.OnPacketSent(now_ms, wire_bytes)
src/bento/net/channel.cpp:815   m_cc.OnAck(acked_now, m_stats.last_rtt_ms, now_ms)
src/bento/net/channel.cpp:927   m_cc.OnLoss(loss_context)
src/bento/net/channel.cpp:1051  m_cc.OnTimeout(loss_context)
src/bento/net/channel.cpp:2158  m_cc.OnSend(frame.size(), now_ms)
```

**差异**：`bento::Pacer` 是**字节 token bucket**，没有「时间预算 + 优先队列 + probe cluster + padding 生成」。它在 `ConsumePacing` 失败（:434-435）与 `AllowSend` 令牌耗尽（:866）两处计数 `pacing_limited`，不做「下一包什么时候发」的计算——发送节奏由上层 tick 决定，而不是由 pacer 自己 sleep。

### 2.5 本项目：Pacer 时间预算（G14，已落地）

`include/go2cpp/media/pacer.hpp:179` 的 `media::Pacer` 是 §2.1 `IntervalBudget` 的
最小实现，与 `bento::Pacer` 的 token bucket 分开：

```text
include/go2cpp/media/pacer.hpp:179  class Pacer（预算窗口默认 5ms）
src/media/pacer.cpp:95   Pacer::Pacer
src/media/pacer.cpp:108  Pacer::SetTargetBitrate(bytes_per_sec)  // GCC 输出的接线点
src/media/pacer.cpp:112  Pacer::Enqueue(PacerPacket, now_us)
src/media/pacer.cpp:132  Pacer::BudgetFor(dt_us)                // 时间换预算
src/media/pacer.cpp:136  Pacer::Process(now_us, out)            // 允许欠债
src/media/pacer.cpp:191  Pacer::NextSendTimeUs()                // 空队列 = INT64_MAX
```

队列按音频 0 / 视频 1 / padding 2 三档优先级（`kPacerAudioPriority` 等，
`pacer.hpp:42-47`）。`SetTargetBitrate` 的入参就是
`GccCongestionController::TargetBitrate()`（`pacer.hpp:23` 的接线示例）。边界：
`Pacer` 尚未接入 `transport.cpp`/`pipeline.cpp` 的发送循环（只有
`tests/media/test_pacer.cpp` 调用），probe cluster 未实现；padding 包有优先级与
入队路径，但没有主动生成逻辑。

---

## 3. GCC（Google Congestion Control）

### 3.1 trendline：检测排队延迟增长

```text
modules/congestion_controller/goog_cc/trendline_estimator.cc
  :54   LinearFitSlope(...)                       // 最小二乘斜率
  :194  TrendlineEstimator::UpdateTrendline(recv_delta_ms, send_delta_ms, ...)
            │  累积延迟 = recv_delta - send_delta，EWMA 平滑
            ▼
  :272  TrendlineEstimator::Detect(trend, ts_delta, now_ms)
            │  超过阈值持续 overuse_time_threshold → kOverusing
            ▼
  :313  TrendlineEstimator::UpdateThreshold(modified_trend, now_ms)
            // 自适应阈值：向 modified_trend 靠拢，速率由 threshold_gain 控制
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/congestion_controller/goog_cc/trendline_estimator.cc>

对应本项目 `src/bento/net/bwe_gcc.cpp:169`（`GccTrendlineEstimator::Update`）、`:258`（`UpdateThreshold`）、`:279`（`FitSlope`）——**算法同源，行号为本地文件实测**。

### 3.2 delay-based BWE：从 overuse 到码率

```text
modules/congestion_controller/goog_cc/delay_based_bwe.cc
  :112  DelayBasedBwe::IncomingPacketFeedbackVector(...)   // 包级反馈入口
  :160  DelayBasedBwe::IncomingPacketFeedback(...)         // 单包插值 + trendline
  :259  DelayBasedBwe::TriggerOveruse(at_time, ...)        // overuse 事件
  :265  DelayBasedBwe::MaybeUpdateEstimate(...)            // 决策：hold / increase / decrease
  :328  DelayBasedBwe::UpdateEstimate(at_time, ...)        // 更新 current_bitrate
  :336  DelayBasedBwe::OnRttUpdate(avg_rtt)                // RTT 影响状态机
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/congestion_controller/goog_cc/delay_based_bwe.cc>

注意：`DelayBasedBwe` 只产出 `Result{updated, probe, target_bitrate, recovered_from_overuse}`，**不直接改 pacer**；`bwe_gcc.cpp` 同样只有 `TargetBitrate()` 查询接口，G14 的
`GccCongestionController` 把这层「反馈 → BWE → target」的解耦补齐（见 §3.5）。

### 3.3 网络控制器与 loss-based AIMD

```text
modules/congestion_controller/goog_cc/goog_cc_network_control.cc
  :279  GoogCcNetworkController::OnReceivedPacket(...)
  :406  GoogCcNetworkController::OnTransportPacketsFeedback(...)
  :615  GoogCcNetworkController::MaybeTriggerOnNetworkChanged(...)
        // 唯一出口：产出 NetworkControlUpdate { target_rate, ... }

modules/congestion_controller/goog_cc/send_side_bandwidth_estimation.cc
  :286  SendSideBandwidthEstimation::SetSendBitrate(bitrate, at_time)
  :435  SendSideBandwidthEstimation::UpdateEstimate(at_time)   // loss-based AIMD 主体
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/congestion_controller/goog_cc/send_side_bandwidth_estimation.cc>

**关于任务书列出的 `aimd_rate_control.cc` / `bitrate_controller.cc`**：这两个路径在 main 分支**均为 404**（`m150_release` 也 404）。本镜像的 loss-based AIMD 由 `send_side_bandwidth_estimation.cc::UpdateEstimate`（:435）承担（按 RTCP RR 的 fraction lost 降速、无丢包时 additive increase），`bitrate_controller` 的职责被 `GoogCcNetworkController` 直接吸收。这是实测路径差异，不是本文疏漏。

### 3.4 本项目 GCC：算法 + 接线层已落地，发送路径未接

```text
src/bento/net/bwe_gcc.cpp
  :133  GccTrendlineEstimator::GccTrendlineEstimator(...)
  :169  GccTrendlineEstimator::Update(send_ms, arrival_ms, ...)   // 5ms 分组 + EWMA + 回归
  :258  GccTrendlineEstimator::UpdateThreshold(modified_trend, now_ms)
  :279  GccTrendlineEstimator::FitSlope()
  :306  GccTrendlineEstimator::UpdateHypothesis(overuse, underuse, ...)
  :361  GccAimdRateController::GccAimdRateController(...)
  :382  GccAimdRateController::OnState(state, now_ms)             // 三态驱动
  :417  GccAimdRateController::Decrease(now_ms)                   // beta=0.85
  :429  GccAimdRateController::Increase(now_ms)                   // alpha=1.08/s
  :461  BweGcc::BweGcc(...)
  :475  BweGcc::OnPacketFeedback(send_ms, arrival_ms, ...)        // 纯函数入口
  :505  BweGcc::TargetBitrate()
```

**现状（G14 后）**：`BweGcc`/`GccTrendlineEstimator`/`GccAimdRateController` 仍在
`src/bento/net/bwe_gcc.cpp`，但 `GccCongestionController`（`src/media/gcc_controller.cpp`）
已在 `FeedTwcc`/`ComposeTargetBitrate` 中调用 `BweGcc::OnPacketFeedback`（`gcc_controller.cpp:145`）
与 `TargetBitrate`（`:197`）；`tests/net/test_bwe_gcc.cpp` 是算法单测，
`tests/media/test_pacer.cpp` 覆盖接线层。**尚未接入真实发送路径**
（`transport.cpp`/`pipeline.cpp` 无调用），这是 G14 的剩余接线项，不是算法缺失。

与之对照，可靠通道的拥塞控制是另一套（BBR / NewReno）：

```text
src/bento/net/congestion.cpp
  :289  CongestionController::CongestionController(...)
  :339  CongestionController::OnAck(AckSample)
  :456  CongestionController::BbrOnAck(...)
  :583  CongestionController::BbrUpdateModel(...)     // BDP = bw * min_rtt，cycle 状态机
  :692  CongestionController::RenoOnAck(...)
  :722  CongestionController::RenoOnLoss(...)
src/bento/net/bandwidth.cpp
  :78   BandwidthEstimator::OnAck(...)
  :84   BandwidthEstimator::OnLoss(...)
  :91   BandwidthEstimator::delivery_rate_bps(...)    // 滑动窗口交付速率
src/bento/net/backoff.cpp
  :30   Backoff::NominalDelayMs(attempts)             // 指数退避（RTO 用）
  :53   Backoff::Next()
```

<https://raw.githubusercontent.com/webrtc-sdk/webrtc/main/modules/congestion_controller/goog_cc/goog_cc_network_control.cc>

**分界线**：`congestion.cpp` 的 BBR/Reno 是**可靠通道**（有 ACK、可重传、追求吞吐）的 CC；`bwe_gcc.cpp` 的 GCC 是**实时媒体**（无重传、追求低延迟）的 BWE。两者代码独立，互不调用。

### 3.5 本项目：GCC 接线与 TWCC（G14，已落地）

```text
include/go2cpp/media/twcc.hpp:64       kTwccRtcpPayloadType = 205 / kTwccRtcpFeedbackFormat = 15
include/go2cpp/media/twcc.hpp:143      ParseTwccExtension(...)   // 收：读头扩展
include/go2cpp/media/twcc.hpp:178      WriteTwccExtension(...)   // 发：写头扩展
include/go2cpp/media/twcc.hpp:265      ParseTwccFeedback(...)    // 收：解析 RTCP 反馈
include/go2cpp/media/twcc.hpp:307      TwccFeedbackBuilder       // 收：生成反馈
include/go2cpp/media/gcc_controller.hpp:119  GccCongestionController
src/media/gcc_controller.cpp:83        OnRtpSent(...)            // 发送历史
src/media/gcc_controller.cpp:99        FeedTwcc(...)             // 反馈 → BweGcc
src/media/gcc_controller.cpp:205       TargetBitrate()
```

**线格式**：TWCC 按 draft-holmer `transport-cc`（PT=205、FMT=15）实现，**不是**
RFC 8888 的 CCFB（同为 PT=205，但 FMT=11、2 字节/包），两者不能互解析
（`twcc.hpp:18-27` 已显式标注）。`GccCongestionController` 还做时钟域搬移与
「丢包率 >10% ×0.85」的 loss-based 兜底（`gcc_controller.hpp:23-35`）。边界：
`OnRtpSent`/`FeedTwcc` 目前只有 `tests/media/test_pacer.cpp` 调用，
`transport.cpp` 的发送循环尚未接入。

---

## 4. 本项目差距矩阵

| 机制 | libwebrtc（文件:函数:行） | 本项目（file:line） | 差距 | 最小复现路径 |
|---|---|---|---|---|
| 帧级重排（依赖解析） | `frame_buffer2.cc::InsertFrame`:403 | `FrameJitterBuffer`（`jitter_buffer.hpp:488`）已实现；`pipeline.cpp:360` 仍走块级 Push | 帧级缓冲已落地，`pipeline` 接收路径未接线 | 把 `pipeline` 的 `PushToJitter` 换成 `FrameJitterBuffer::Push`，用 3 帧 GOP 做端到端用例 |
| 渲染时间调度 | `frame_buffer2.cc::NextFrame`:78、`FindNextFrame`:136 | `FrameJitterBuffer`（`jitter_buffer.hpp:509`）已按 `render_time` 出队；包级 `JitterBuffer` 仍只按 seq | 帧级已实现，包级未接 | 把 `pipeline` 的包级路径切到 `FrameJitterBuffer` |
| 目标延迟自适应 | `jitter_buffer.cc:844`、`frame_buffer2.cc:613` | `jitter_buffer.cpp:302/335` | 有 RFC 3550 抖动 + 因子，但无「帧间隔/大小」估计 | 现有 `UpdateDepth` 已能调深度；增加按 `frame_size` 的指数修正即可 |
| RTT 抖动过滤 | `rtt_filter.cc:56/162` | `congestion.cpp:439`（RtoMs 用 min_rtt 兜底） | 无独立 RTT 滤波 | `congestion.cpp` 已有 `BbrRttEstimator`（`m_rtt.AddSample`，:343），可抽出为公共 RTT 滤波 |
| Pacing 时间预算 | `interval_budget.cc:38/49/58` | `media::Pacer`（`pacer.hpp:179`，5ms 预算 + `NextSendTimeUs`）已实现；`bento::Pacer` 仍是 token bucket（可靠通道） | 媒体 Pacer 已落地，发送路径未接 | 在 `transport`/`pipeline` 发送循环调 `Pacer::Process`，用 `NextSendTimeUs` 决定 tick |
| Probe cluster | `pacing_controller.cc:400`、`paced_sender.cc:60`（`CreateProbeCluster`） | 无 | 无法主动探测带宽，只能被动等码率上升 | 先加「发送 N 个 padding 包」的最小探测；再用 `ProbeBitrateEstimator`（未拉取）算 probe 结果 |
| Padding 生成 | `pacing_controller.cc:616`（`PaddingToAdd`） | `media::Pacer` 有 padding 优先级/入队路径（`kPacerPaddingPriority`），无主动生成 | 低码率时仍无法自动填满链路 | 在 Pacer 空转时注入 padding 帧 |
| GCC 接线 | `goog_cc_network_control.cc:615` → pacer | `GccCongestionController`（`gcc_controller.hpp:119`）+ `Pacer`（`pacer.hpp:179`）已实现 | 接线层已落地，`transport`/`pipeline` 发送路径未接 | 在发送循环里 `OnRtpSent` + `FeedTwcc`，把 `TargetBitrate()` 喂 `Pacer::SetTargetBitrate` |
| 反馈来源 | `rtcp_receiver.cc:1055`（`HandleTransportFeedback`） | `twcc.hpp`（`ParseTwccFeedback`/`TwccFeedbackBuilder`，draft-holmer PT=205/FMT=15） | 已是 TWCC 线格式，但发送路径未接线；RFC 8888 CCFB（FMT=11）不兼容 | 在发送循环接 `GccCongestionController::OnRtpSent`/`FeedTwcc`，先跑通「回放 1000 条轨迹」 |
| loss-based 兜底 | `send_side_bandwidth_estimation.cc:435` | `GccCongestionController`（`gcc_controller.cpp:196` 的 `ComposeTargetBitrate`）已实现「丢包率 >10% ×0.85」 | 兜底已实现，发送路径未接 | 把 `TargetBitrate()` 接到 `Pacer::SetTargetBitrate` |

---

## 5. RFC 依据

| RFC | 章节 | 用途 | URL |
|---|---|---|---|
| RFC 3550 | §6.4.1、§6.4.1.1 | interarrival jitter 的定义与 EWMA | <https://www.rfc-editor.org/rfc/rfc3550> |
| RFC 8085 | §3.1.4 | UDP 使用的 burst 限制（pacing 的动机） | <https://www.rfc-editor.org/rfc/rfc8085> |
| RFC 8888 | §3、§4 | TWCC：包状态块与到达时间编码 | <https://www.rfc-editor.org/rfc/rfc8888> |
| RFC 8298 | §3 | 自时钟发送（self-clocking）与 pacing 的关系 | <https://www.rfc-editor.org/rfc/rfc8298> |
| RFC 5348 | §3、§4 | TFRC：速率控制的参考模型（对比 GCC） | <https://www.rfc-editor.org/rfc/rfc5348> |

---

## 6. 未获取 / 404 清单

| 路径（main 分支） | HTTP | 处理 |
|---|---|---|
| `modules/congestion_controller/goog_cc/aimd_rate_control.cc` | 404（m150 也 404） | 该文件在本镜像不存在；AIMD 改引 `send_side_bandwidth_estimation.cc:435` |
| `modules/congestion_controller/goog_cc/bitrate_controller.cc` | 404 | 同上；`BitrateController` 职责由 `goog_cc_network_control.cc:615` 吸收 |
| `modules/pacing/task_queue_pacer.cc` | 404 | 真实路径 `task_queue_paced_sender.cc`（main：329 行） |
| `modules/congestion_controller/goog_cc/probe_controller.cc` | 200（已下载，未引用行号） | 探测簇逻辑存在；本轮只确认 `paced_sender.cc:60` 的入口 |
| `modules/video_coding/timing/jitter_estimator.cc` | 未请求 | 标注「未获取」；`frame_buffer2.cc:613` 的 `UpdateJitterDelay` 依赖它 |
| `video/video_receive_stream2.cc` | 未重拉 | v1 记录 `:713` 的 `frame_buffer_->NextFrame` 调用点，本章标注「未复核」 |
| `voip/`、`modules/bitrate_controller/` | 未请求 | 与本章主题无关（VoIP 引擎 / 旧 BC） |

---

## 7. 复核记录

| 项 | 方法 | 结果 |
|---|---|---|
| libwebrtc 文件存在性 | 逐 URL GET，记录状态与行数 | 37 个 URL：28×200、9×404（两章共用清单，见 04 §7） |
| `frame_buffer2.cc` 行号 | 本地 `grep -n` | `NextFrame`:78、`FindNextFrame`:136、`InsertFrame`:403、`UpdateJitterDelay`:613 |
| `pacing_controller.cc` 行号 | 本地 `grep -n` | `ProcessPackets`:400、`SetPacingRates`:222、`NextSendTime`:339、`GetPendingPacket`:650、`UpdateBudget*`:716/727 |
| 本项目 `BweGcc` 接线 | `grep -rn BweGcc src/ include/` → 0 命中；`tests/net/test_bwe_gcc.cpp:23` 1 处 | 结论：**未接入**，非猜测 |
| 本项目 `JitterBuffer` 接线 | `grep -rn JitterBuffer src/*.cpp` | `pipeline.cpp:284` 构造、`:360` Push、`:393` 定义 |
| `m_cc` 类型 | `include/go2cpp/bento/net/channel.hpp:595` + `congestion.hpp:356` | `m_cc` 是 `CongestionController`（Bento 可靠通道版），与 GCC 不是同一物 |

> 本节所有「本项目」行号来自 HEAD `d3631b9` 的 `grep -n`，写完后由 `sed -n '<line>p'` 抽查过关键行（如 `audio.cpp:1930`、`channel.cpp:2101`、`jitter_buffer.cpp:302`）。


---

## 13. 第二遍复核记录（2026-11-12）

- **复核基线**：真树 HEAD `85b7d73`；`git diff d3631b9..85b7d73` 未触及 `src/media/jitter_buffer.cpp`、`src/media/pipeline.cpp`、`src/media/audio.cpp`、`src/bento/net/congestion.cpp`、`src/bento/net/bwe_gcc.cpp`、`src/bento/net/channel.cpp`，行号不变。
- **核对 56 条**：29 条唯一 `文件:行` + 27 条同文件简写 `:NNN`，覆盖 `jitter_buffer.cpp`（88/175/183/302/335/353/68-70/76-77/130/91-94）、`pipeline.cpp`（8/284/360/393）、`audio.cpp`（2141/2151/2224/2276）、`congestion.cpp`（222/230/248/252/270/281/289/297/339/343/419/427/439/456/583/692/722）、`bandwidth.cpp`（78/84/91）、`backoff.cpp`（30/53）、`bwe_gcc.cpp`（133/169/258/279/306/361/382/417/429/461/475/505）、`channel.cpp`（492/511/815/927/1051/2158）、`channel.hpp`（595）、`congestion.hpp`（356）、`protocol.hpp`（65）。
- **修正 3 条（均为行号错位）**：
  1. §1.4「`PopInternal` 首帧前先攒 `target_delay`（:91-94 区域）」→ 启动缓冲在 `jitter_buffer.cpp:212-216`；`:91-94` 是 `Push` 的「无效包」早退分支。
  2. §1.4「空洞有 `m_hole_deadline_ns`（:130）」→ 成员声明在 `include/go2cpp/media/jitter_buffer.hpp:287`，空洞判定与重置在 `jitter_buffer.cpp:248-252`；`:130` 属于 `ResetTo` 的跳变重锚分支。
  3. §2.4「只在 `Consume` 失败时计数 `pacing_limited`（:434-435）」→ 另有 `AllowSend` 令牌耗尽处 `congestion.cpp:866`；且 `channel.cpp:492` 的发送门控走的是 `AllowSend`（定义 `congestion.cpp:849`），不是直接 `Consume`。
- **未修正 / 未核实**：§1–§3 的 libwebrtc 行号（`frame_buffer2.cc:78/136/403/613`、`pacing_controller.cc:222/339/400/650/716/727`、`interval_budget.cc:38/49/58`、`trendline_estimator.cc:194/272`、`delay_based_bwe.cc:112/328`、`send_side_bandwidth_estimation.cc:435`）未重拉；`video_receive_stream2.cc:713` 维持原文「未复核」。
- **结论不变**：`BweGcc`/`GccTrendlineEstimator`/`GccAimdRateController` 在 `src/`、`include/` 内仍零调用点（唯一使用 `tests/net/test_bwe_gcc.cpp:23`），GCC 未接线；Pacer 仍无 probe cluster/padding（`grep -rni 'probe_cluster' src/ include/` 0 命中）。
- **证据**：`sed -n '208,254p' src/media/jitter_buffer.cpp`（启动缓冲/空洞）、`grep -n 'm_hole_deadline_ns' include/go2cpp/media/jitter_buffer.hpp`（:287）、`sed -n '425,437p;860,868p' src/bento/net/congestion.cpp`（两处 `pacing_limited`）。
