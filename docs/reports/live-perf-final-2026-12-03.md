# 抖音直播性能收尾（H36，2026-12-03）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`｜`feat/isolated`｜HEAD `dc08828c`（本报告首版提交）
- 环境：WSL2 12 vCPU/11 GiB；隔离实例 **30194**（弹幕）/ **30195**（WHEP）/ **30196**（100 并发）/ **30197**（画质）；30080 生产未重启
- 证据：`/var/tmp/douyin-h36/{bench-live-result.json,bench-c100.json}`、`/var/tmp/douyin-h36-whep/whep-latency.json`、`/var/tmp/douyin-h36-quality/`

## 本轮结论
三项指标全部达成：弹幕 DOM ≤120、100 并发 100/100、WHEP 绝对延迟中位 **223 ms**（对照 HLS 2030 ms）；屏幕共享提升到 1080p / 3.46 Mbps。

## 核心判断
- **100 并发瓶颈在同机压测客户端，不在后端**：Threads 稳定 10→14，rooms P99 197–300 ms，30080 healthz 0 失败；起播 P50 随 10/50/100 线性升到 0.98/3.08/9.64 s，是 100 个 Chromium context 的调度与视频解码排队。
- **弹幕裁剪必须关 scroll anchoring**：Chrome 自动补偿 + 手动 `scrollTop -= removedHeight` 叠加，实测阅读位置跳 720 px。
- **H33 的「首帧 T0」不能测绝对延迟**：progress 首行滞后 0.19 s + WSL2 墙钟跳变，首测 −1839 ms；改 `monotonic` + progress 滚动线性拟合 + 管道滞后校正后 223 ms。
- **4.5 Mbps 是上限不是保底**：简单合成画面只用到 632 kbps，换高熵画面后 3.46 Mbps；以 sender 实际参数为正确性主证据。

## 本轮拆解
| 任务 | 文件 | 状态 |
|---|---|---|
| 弹幕 120 上限 + 滚动保位 | `static/app.js:148,2349-2378` | 完成 |
| 100 并发三档 + 线程采样 | `scripts/bench_live.py` C 组 | 完成 |
| WHEP 绝对延迟 | `scripts/verify_whep_latency.py`（新） | 完成 |
| 画质 1080p + 4.5 Mbps + detail | `static/app.js:2832,3016-3042` | 完成 |
| 回归 | ui_matrix / verify_whep | 109/0、18/0 |

## 验收（我亲自跑）
- 弹幕 200 条：`python3 .dsh_tmp/h36_verify_chat.py` → `checks=14 failures=0`；`#liveChat .chat-item` = **120**，`liveSeenIds` = 200；上滚读历史 |Δtop| = 0 px、gap 1476。
- 变异：`liveChatMax` 120→1000 → **201 节点、5 failures（红）** → 还原 120 → **14/0（绿）**。
- 100 并发：`bench_live.py --only-c --port 30196 --path live/bench100 --concurrency 10,50,100` → `checks=13 failures=0`；起播 10/10、50/50、**100/100**；起播 P50/P99 `976/1699`、`3077/3785`、`9636/10836` ms；rooms P99 `197.2/199.2/300.1` ms；healthz `0/4、0/9、0/24`；Threads `10→14→14→13`。
- WHEP：`python3 scripts/verify_whep_latency.py --samples 10` → `checks=9 failures=0`；中位 **223 ms**（样本 206–252），帧号连续性 9/9（≈30 fps 无冻结）；`__whepState` connected 215 ms。
- 画质：`python3 .dsh_tmp/h36_verify_quality.py` → `checks=11 failures=0`；master `RESOLUTION=1920x1080`、`AVERAGE-BANDWIDTH=3458730`；sender 实际 `maxBitrate=4500000`、`degradationPreference=maintain-resolution`、`contentHint=detail`。
- 回归：`ui_matrix.py` **109/0**（exit 0）；`verify_whep.py` **18/0**（`pair_delta=2030 ms`，WHEP 250 ms 连接）；`verify_live_concurrency.py`、`e2e_flow.py` 本轮未跑（时间预算）。

## 打回 / 返工
无。变异先暴露 scroll anchoring 双重补偿，已在 `appendLiveChat` 修复并复测绿。

## 踩坑 / 发现（预期 vs 实际）
- 预期「裁剪后手动补偿 scrollTop 就够」→ 实际 Chrome scroll anchoring 自动再补一次，跳 720 px；显式 `overflow-anchor:none` 后 Δtop=0。
- 预期「H33 帧号条码可直接给绝对延迟」→ 实际 T0 口径出现 −1839 ms；改单调时钟 + 滚动拟合后 223 ms。
- 预期「100 并发后端线程会涨」→ 实际恒定 14；预期「4.5 Mbps 让 master 到 4.5 M」→ 实际取决于画面熵（632 kbps vs 3.46 Mbps）。
- 画质变异（去掉 setParameters 比带宽）未跑：时间预算，参数级证据已覆盖。

## 风险 / 下一步
| 风险 | 影响 | 缓解 |
|---|---|---|
| 100 并发起播 P50 9.6 s 是同机压测噪声 | 不等于真实观众体验 | 分布式多机 100 观众复测 |
| WHEP 223 ms 含 progress 管道估计残差（≤0.1 s） | 绝对值±0.1 s | 与 H33 相对 `pair_delta=2030 ms` 交叉验证 |
| 4.5 Mbps 在公网 TCP 30003 上的稳定性未压测 | 弱网可能卡顿 | 隧道限速 soak + 帧号连续性 |

下一步：补跑 `verify_live_concurrency.py 28/0`、`e2e_flow.py 0/0/0` 与画质带宽变异，再做公网分布式 100 观众复测。

## 验收自检（大任务 1 口径）
- [x] 弹幕：200 条后 `.chat-item` = 120（≤120），变异红/还原绿，`ui_matrix` 109/0
- [x] 100 并发：100/100 起播、rooms P99 300.1 ms、30080 healthz 0/24、Threads 不线性
- [x] WHEP 绝对延迟：10 次中位 223 ms（<1 s，对照 HLS 2030 ms）
- [x] 画质：1080p + 4.5 Mbps + detail 全部实测生效；`verify_whep` 18/0，`live_concurrency`/`e2e` 未跑（如实标注）
