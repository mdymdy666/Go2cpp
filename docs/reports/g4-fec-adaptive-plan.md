# G4 自适应 FEC 接线方案（阶段 2 调研产出）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 调研日期 2026-11-08，基线 HEAD `ccc4cb8`（工作树因 G2 未提交，FEC 段行号 +42）。
> 只读、未改代码。行号会漂，引用时以**函数名**为准。

## 1. 现状：FEC 只有程序化配置，没有自适应

| 环节 | 位置 | 说明 |
|---|---|---|
| 配置链 | `channel.hpp:354` `ReliableChannel::Config::fec` → `fec.hpp:55-67` `FecConfig` | `enabled=false`、`kind=kXor`、`k=8`、`m=1`、`max_payload=1200`、`group_timeout=2000ms`；来源 `link.hpp:141` 或 `peer_hub.hpp:119`（Open 时覆盖，`peer_hub.cpp:328-329`）。**无 env、无自适应**；视频另有 `video_fec_group_size`（`link.hpp:146` → `link.cpp:658`） |
| 生成 | `Pump`（`channel.cpp:476-479`）→ `AppendFecSource`（:1911，只收非分片帧 :1920-1928）→ 满 k 或 seq 不连续调 `FlushFecGroup`（:1960，**此刻才读 k/m**：:1964-1965、建编码器 :1977）→ `SendFecOutbox`（:2032；`Pump`:485 / `OnTimer`:989） |
| 恢复 | `kFec` 路由（`link.cpp:1671-1678`、`peer_hub.cpp:1557-1566`）→ `OnFecFrame`（:2075，按帧头 k/m 建组 :2144-2158）→ `TryRecoverFec`（:2139，任意 k 片可解）→ 合成 STREAM 帧注入 `OnFrame`（:2249） |
| **按丢包率调整** | — | **全仓不存在**：`parity_shards=` 只在默认值与测试/bench 出现，运行期零写点 |

## 2. `FecController` 契约

- `OnLossSample(loss)`：**原始周期丢包率** 0..1（丢包数/期望到达数），内部 EWMA α=0.25（首样本直取）；NaN/负→0、>1→1；无锁、无分配、**须串行**。
- 输出：`RecommendedRedundancy()` ∈ [0.02, 0.50]；`RedundancyForLoss()` 稳态映射（≤2%→2%、10%→15.7%、≥30%→50%）；
  `RecommendedParityShards(k, max_m=16)` = round(r·k) 夹 [0, max_m]，k=0→0。
  **XOR 必须传 `max_m=1`**（`fec_controller.cpp:62-63` 只允许 m=1）。
- 调用方要求：固定周期（1 s）、≥20 包/周期、每实例串行。
- 三道闸门（`fec_controller.cpp:123-158`）：幅度 up=0.02 / down=0.05（贴底特例 `target==min` 时忽略 down_margin）；
  驻留 dwell=2 采样；降档确认 down_confirm=3 连续采样；构造时 `since_change_=dwell`（:47）让首采样立即生效；硬上限 0.50。

## 3. 接线方案（4 点）

| # | 位置 | 改动 |
|---|---|---|
| 1 | `cmake/Go2CppBento.cmake:92` 之后 | 加 `fec_controller` 依赖（照 reorder_histogram 的 `if(TARGET)` 兜底写法）——bento **当前不链接**该库（`Go2CppFecController.cmake:9-11` 明说），不加会链接失败 |
| 2 | `channel.hpp:50` 旁 + `Config` 尾（:354 后）+ 私有 FEC 块（:628-633）+ `:543` | include `go2cpp/net/fec_controller.hpp`；`Config` 加 `fec_adaptive=false` + `FecControllerConfig` + `window_ms=1000` + `min_packets=20`（放 Config 可直通 `LinkConfig::reliable` 与 `PeerHubConfig::reliable`）；加 `m_fec_ctl`、`m_fec_last_acked/lost`、`m_fec_next_sample_ms`；声明 `MaybeAdaptFec` |
| 3 | `channel.cpp` ctor（G2 env 块之后） | 读 `BENTO_ADAPTIVE_FEC`（照 G2 的 env 写法），构造体里 `m_fec_ctl = FecController(cfg)`（**避开 G2 的 init-list hunk**） |
| 4 | 新函数 `MaybeAdaptFec`（`FlushFecGroup` 之后，HEAD 2030 后）+ 调用点 `OnTimer`（:927，在 `PruneFecGroups` :988 前） | 窗口到期取 `m_bandwidth.Snapshot(now)` 的累计 acked/lost（`bandwidth.hpp:36-37`）差分 → expected ≥ min_packets → `OnLossSample(lost/expected)` → `m = RecommendedParityShards(k, kind==kXor ? 1 : 16)` → 写 `m_config.fec.parity_shards`（下一组生效点 :1964-1965）。**不要放 `OnAck`**（每 ACK 噪声大，且 G2 正在改 OnAck） |

**档位分辨率**：默认 XOR + k=8 只有 m ∈ {0,1}（等价于开/关）；要连续冗余需 `kReedSolomon`（m 1..16）。
多可靠通道各自加冗余会叠加（模块文档 §6），聚合预算需 Link 层另管，本次不动。

## 4. 与 G2 的冲突点（**必须串行**）

- `channel.cpp`：G2 已改 ctor init list + env、`OnAck`、`TryFastRetransmit`；FEC 段与 `OnTimer` G2 未碰——按段可不冲突，但**同一文件的相邻 hunk 并行合并风险高**。
- `cmake/Go2CppBento.cmake`：G2 已占 80-92，G4 要加在 92 之后 → 同文件相邻 hunk，**建议 G2 先提交**。
- **语义耦合（最重要）**：G2 的 `reorder_filter` 抑制伪丢包 → `OnLoss` 变少 → 自适应 FEC 看到的丢包率更低。
  **A/B 必须固定 `BENTO_REORDER_FILTER` 状态**，否则会把 G2 的收益算到 FEC 头上。

## 5. 验证方案

- 单测：新增 `bento_test_fec_adaptive`（假时钟，0/5/20% 序列断言 `m` 与 `changes()`），保留 `go2cpp_fec_controller_test`（100 checks）。
- 弱网 A/B：`bench_weaknet.cpp` 现只有 1 个 FEC 场景且**输出缺开销** → 加 `clean-fec / loss10-fec / loss20-fec` 场景与
  `fec_bytes_sent` / `fec_frames_sent` 列（:249、:261-274 旁）；`UdpProxy` 已支持 loss（`udp_proxy.hpp:57-58`、:204）。
- 命令：`cmake -S . -B .build-fec-adapt -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_BENTO=ON -DGO2CPP_BUILD_TESTS=ON`；
  `BENTO_ADAPTIVE_FEC=0|1 .build-fec-adapt/bento_bench_weaknet --skip-bulk --weak-frames=10000` ×3 轮。
- 期望：0% 时校验开销 12.5%→≈0、p99 不退化；20% 时开销↑而 retx/p99↓；
  **默认 OFF 时必须与基线逐字节一致**（`fec_bytes_sent` / `fec_groups_encoded` / `StatsJson`）。

## 6. 未核实

- 未编译/未运行（只读）。
- `BandwidthEstimator::OnLoss` 在 PTO 路径按 `retransmitted`（≤8）批量计（`channel.cpp:986`），可能高估突发丢包；
  未实测对闭环影响，**备选口径**：`fast_retransmits + timeout_loss_events`。
- standalone Bento（不 include `Go2CppFecController.cmake`）时兜底编译未验证；`BENTO_ADAPTIVE_FEC` 是否与既有 env 冲突未查。
- 未实测 RS 动态 m 的 CPU 代价；未验证接收端 `fec_max_groups=8` 在高丢包 + 大 m 下是否够。
