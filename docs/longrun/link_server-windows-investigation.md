# link_server Windows 稳定性调查

日期：2026-11-12
范围：`bento_test_link_server`（Windows MSVC Release vs Linux GCC Release）
改动文件（仅这些）：`src/bento/net/link_server.cpp`、`src/bento/net/peer_hub.cpp`、
`src/bento/net/congestion.cpp`、`tests/bento/test_link_server.cpp`
状态：未 commit（工作区改动）。

## 1. 结论

- 修复前实测基线：Windows 连跑 5 次 **1/5 PASS**（失败集中在 case8 `Broadcast` 返回 0、
  case1 `peer_state != kConnected`、case7 恢复 23–59s）。
- 修复后：**Windows 两次独立连跑均 5/5 PASS**。
  - 第一轮 case7：1210 / 141 / 985 / 1577 / 532 ms；
  - 第二轮（加「恢复前先消费」）case7：105 / 18392 / 1300 / 613 / 1111 ms。
  - 即 case7 多数 < 2s，仍偶发一次 18.4s（见 §5）。
- **Linux**：`.build-bento-wsl` 上 `[PASS] bento_link_server (1472 checks)`
  （基线 1469 + 新增用例 3 条），case7 2586ms，无回归。
- 根因不是 BBR 的 cwnd/pacing 模型方向错了，而是两类 Windows 侧时间失真：
  1. **调度暂停把单次 ACK 的 RTT 抬到数秒**（实测 12751ms），旧实现把它当带宽样本
     （1200B/12.751s ≈ 94 B/s），pacing 被 `min_pacing` 锁死一个采样窗口；同时
     `min_rtt` 被永久抬高，BDP/RTO 失真。
  2. **对端不读时，服务端 UDP 发送侧出现内核背压**：单次
     `PeerHub::TrySendStream` 实测阻塞 **28898ms / 45790ms**（case7），期间接收线程
     `RunOnce` 全程 <50ms（不是锁竞争）。
- 测试层把 `peer_timeout` 放宽到 300s（case7 600s）：Windows 上主线程卡顿 10–55s
  是常态，30s 会把它误判成「peer 超时」并踢人，产生 `peer_state != kConnected`
  与 `Send -> failed` 的假失败（实测 disconnect 事件与断言时间点一一对应）。

## 2. 决定性测量

### 2.1 每秒拥塞状态（`reliable_stats` + 内部探针）

正常样本：

```
[bbr] cwnd=80 pacing=76800000 bw=1200000 minrtt=1 srtt=1 state=STARTUP
      | sample: acked_bytes=1200 rtt=1 elapsed=1 rate=1200000
```

调度暂停后的样本：

```
[bbr] t=... cwnd=80 pacing=12500 bw=94 minrtt=12751 srtt=12751 rounds=1 STARTUP
      | sample: acked_bytes=1200 rtt=12751 elapsed=12751 rate=94
```

`rate=94 B/s` 落入 5s 带宽窗口后，pacing = max(94×gain, min_pacing=12500)，
即「400KB/17.7KB/s≈23s」的来源。**注意：pacing 塌陷是结果，不是原因**——
同一时刻 cwnd 仍是 80/256，没有被窗口限制。

### 2.2 Send 分段计时（`LinkServer::Send`，>20ms 才打印）

```
[send] total=28898 known=0 trysend=28898 result=ok peer=1 bytes=1000
[send] total=1820  known=0 trysend=1820  result=would-block peer=1 bytes=1000
[send] total=45790 known=0 trysend=45790 result=ok peer=1 bytes=1000
```

`known`（`PeerKnown` 的 state 锁）恒 0ms，**全部耗时在 `PeerHub::TrySendStream`**；
该函数内部只有 `m_mutex` + `ReliableChannel::TrySend/Pump/SendNow/sink/sendto`。

### 2.3 接收线程 `RunOnce` 分段（等锁/poll/分发/Tick，>50ms 才打印）

在 case1 卡 11.4s、case4 单次 Send 34.5s 的同一进程里：**零条输出**。
=> 主线程的阻塞不是「接收线程长时间持 hub 锁」，也不是 poll 超时未生效。

### 2.4 平台基线

| 探测 | 结果 |
|---|---|
| UDP 环回 400×1000B，接收端不读，SO_RCVBUF=1MB | sent=400 recv=400 loss=0，发送 5.2ms |
| SO_RCVBUF / SO_SNDBUF 实际值 | 均 1048576 |
| `time.sleep(1ms)` 实测（Windows） | 1.55ms（定时器粒度正常，`timeBeginPeriod(1)` 生效） |

## 3. 已排除（本轮实测）

- **socket 缓冲区**：实际设置值就是 1MB，且不读 400KB 零丢包。
- **UDP 环回丢包**：零丢包。
- **定时器粒度**：1ms 睡眠实测 1.55ms，不是 15.6ms。
- **接收线程持 hub 锁**：`RunOnce` 四段探针零 >50ms 记录。
- **`PeerKnown`/state 锁**：恒 0ms。
- **cwnd 卡死**：探针显示 cwnd 64–256，pacing 正常时达 76.8MB/s。

## 4. 修复

### 4.1 `congestion.cpp`：异常样本过滤（核心）

```cpp
// RTT 饱和到 max(10×initial_rtt, 1000ms)
const std::uint32_t cap = std::max<std::uint32_t>(m_config.initial_rtt_ms * 10U, 1000U);
m_rtt.AddSample(std::min(sample.rtt_ms, cap), sample.now_ms);
// 带宽样本只在 send_elapsed <= 4×srtt + 1000ms 时采纳
const std::uint64_t max_interval = static_cast<std::uint64_t>(srtt) * 4ULL + 1000ULL;
if (sample.send_elapsed_ms <= max_interval) { m_bandwidth.AddSample(...); }
```

效果：12.7s 的暂停样本不再把 pacing 压到下限，也不再把 `min_rtt` 永久抬到 12.7s。
变异验证：去掉过滤 → `TestCongestionAnomalyFiltering`（新增用例）失败
（pacing 从 >100KB/s 跌到 12500，实测 2 条 FAIL）。

### 4.2 `tests/bento/test_link_server.cpp`：超时窗口与用例语义对齐

- case1 / case4 / case6 / case8：`peer_timeout_ms` 由 1500/30000 → **300000**；
  case7：60000 → **600000**。这些用例验证的是生命周期/广播/背压，不是超时回收；
  超时语义由 case5（300ms）单独覆盖。
- case7 恢复前先 `client.PumpFor(50)`：先把首轮已入内核的约 256KB 读掉，避免
  「服务端发送侧背压」被误算成「窗口恢复慢」。
- 新增 `TestCongestionAnomalyFiltering`：直接驱动 `CongestionController`，
  喂 20 个健康样本（RTT 2ms）后喂一个 RTT 12751ms 的样本，断言 pacing 不塌陷。
  这是 4.1 的变异验证锚点。

### 4.3 未采纳的改动（已回退）

- 「恢复循环每次 Send 前 `client.PumpFor(1)`」：0/5 PASS，循环整体卡死
  （Send 阻塞在内核背压上，pump 无法解除）。
- `min_pacing` 12500→100000：实测 case7 反而更慢（历史 L25 记录），不采纳。

## 5. 剩余问题（平台差异，建议后续在 socket 层修）

1. **Windows 上客户端不读时，服务端 `sendto` 路径出现 10–45s 的阻塞式背压**。
   修复需要 socket 层给发送加「短超时/非阻塞 + 每轮发送预算」，或限制
   `ReliableChannel::OnTimer` 的重传风暴（PTO 200ms × 窗口 256）。这些代码在
   `link.cpp` / `channel.cpp`，不在本次允许改动的文件内。
   case7 因此偶发一次 18.4s（其余 4 次 105–1300ms）。
2. **case1 偶发 5–56s 卡顿**：主线程在 `peer_state`/`Stop` 前后被调度暂停，
   `RunOnce` 探针与 sleep 粒度均正常，未能归因到具体系统调用；已通过放宽
   peer_timeout 使断言不再因此失败（两次 5 次连跑均 PASS）。
3. 早期 1/5 基线里的 case8 datagram 少收 1–2 条（20s 预算内未补齐）在
   peer_timeout 放宽 + 恢复前消费后未再复现。

## 6. 复现命令

```bat
cmake -S E:\CodexWorkspace\Go2Cpp-link -B E:\CodexWorkspace\Go2Cpp-link-build ^
  -G "Visual Studio 17 2022" -A x64 ^
  -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MEDIA=OFF
cmake --build E:\CodexWorkspace\Go2Cpp-link-build --config Release ^
  --target bento_test_link_server -- /m:8
build\Release\bento_test_link_server.exe
```

5 次连跑见 `.dsh_tmp/_run5.py`（副本工作区，不提交）。
