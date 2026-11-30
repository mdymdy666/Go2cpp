# p2p C 阶段：TurnServer vs coturn 五维对照（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `479ef16`。
> 被测：本机 `src/p2p/turn_server.cpp`（RFC 5766 `TurnServer`）vs 公网 coturn **4.6.1**
> `8.148.80.173:30000`（realm `go2cpp.test`，只读使用）。驱动：`tests/p2p/bench_turn_vs_coturn.cpp`。
> 环境：WSL2 12 vCPU，`taskset -c 2`，n=5（预热 1 轮不计），两实现同一窗口串行。
> 负载：本机 loadavg `1.31/1.10/0.77`；公网窗口 ping `min/avg/max/mdev = 45.9/62.1/118.1/28.1 ms`。

## 1. 五维结果（median / CV）

| 维度 | 本机 TurnServer | 公网 coturn | 比值（本机/coturn） | 口径 |
|---|---|---|---|---|
| ① Allocate 延迟 | **0.0469 ms / 1.71%** | 94.815 ms / **49.36%** | 0.000495× | coturn 含 2×RTT≈91.8 ms；扣网后处理≈3.0 ms |
| ② 中继吞吐（512 B，A→B） | **169.324 Mbps / 2.30%** | 2.748 Mbps / 2.28% | **61.62×** | 公网带宽上限≈2.7 Mbps；本机 2000 包/轮、公网 500 包/轮 |
| ③ 内存 RSS | 4736 KiB / 0.00% | 4608 KiB / 0.00% | 1.028× | 本机含服务端；coturn 只测到客户端进程 |
| ④ CPU | 26.558 µs/op / 3.02% | 53.800 µs/op / **5.10%** | 0.494× | 客户端侧 user+sys；coturn 服务端共享、不可归因 |
| ⑤ 正确性 | 50 checks / 0 fail（100%） | 50 checks / 0 fail（100%） | 1.000× | 同一套 Allocate/Permission/Send/ChannelBind/Refresh/Release |

复跑第二次（同命令）：coturn `alloc 94.815 ms / CV 49.36%`、`relay 2.748 Mbps / 2.28%`、
`cpu 53.80 µs / 5.10%`、`rss 4608 KiB`、`50/0`；首次 `alloc 99.356 ms / CV 48.43%`、
`relay 2.717 Mbps / 2.34%`、`cpu 61.36 µs / 2.68%`。两次中位差 4.6%，结论同向。

本机原始 5 轮：alloc `0.0469/0.0480/0.0463/0.0480/0.0467 ms`；relay
`169.09/169.32/173.78/163.52/172.00 Mbps`；cpu `26.56/26.67/25.36/27.54/26.12 µs`。

## 2. 口径差异（必须与数字一起引用）

1. **非同机**：coturn 在公网服务器、`TurnServer` 在 WSL2；Allocate 延迟含 2 次跨公网
   RTT（401 challenge + 认证 Allocate），中位 94.8 ms ≈ 2×45.9 ms(min RTT)，扣除网络后
   coturn 处理约 3.0 ms，仍比本机 0.047 ms 高约 64×。
2. **吞吐两边都走 TURN 中继**（client A→server→client B），差别只在跨公网；公网 2.7 Mbps
   是链路带宽上限，不是 coturn 的处理上限，不能用 61.6× 判 coturn 慢。
3. **内存/CPU**：本机进程含服务端；coturn 服务端进程共享且只读，无法取到「本实现」的
   RSS/CPU，故 1.028× 与 0.494× 只作客户端开销参考，**不构成服务端效率结论**。
4. 本机 coturn 同机对照**不可得**：`which turnserver` 为空、`sudo -n true` 需密码，
   apt 安装被拒；按任务允许的口径退化为「本机实现自含 + 公网 coturn 跨机」。

## 3. 判定

- **5 轮 CV<5%**：本机 **4/5 维达标**（Allocate 1.71%、吞吐 2.30%、CPU 3.02%、RSS 0%）；
  公网 coturn 吞吐 2.28% 达标，**Allocate 49.36% 不达标**（RTT 抖动支配，非实现问题），
  CPU 5.10% 边缘超 5%。
- **工业库**：coturn 1 个 × 5 维；Pion STUN 仅有历史编解码 2 维。严格「≥2 库 × 5 维」
  **未达标**（缺第 2 个 TURN 实现的 5 维数据）。
- **结论**：C 由「无工业库」补到「coturn 5 维 + 跨机口径透明」，判定 **部分达标**；
  剩余缺口 = 第 2 个工业 TURN 库（libnice/etcd 类）5 维 + 同机 coturn。
