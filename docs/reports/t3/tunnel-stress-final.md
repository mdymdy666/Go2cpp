# tunnel 最终压测：最新 HEAD + TLS（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **快照**：HEAD `d2773a1`（feat/isolated；`git log -1` 复核，`0ad8c14` 为祖先），含 TLS
> `0ad8c14`、安全 P0 `ee7117b`、P0-2 `64c1cd5`、T-08 `d2773a1`。压测开工 HEAD 为 `5aff4d3`，
> 期间主树前进到 d2773a1，**全量数据在 d2773a1 干净 worktree 重跑**；压测后 HEAD 到 `4530831`
> （仅 data-conn session-id 绑定，默认 `--data-conns=0` 不经过），增量构建后 A/B/C/D smoke 全过。
> **环境**：WSL2 12 核/12 GB，Release+Ninja `.build-final`（`-DGO2CPP_WITH_TLS=ON`，OpenSSL 3.0.13），
> 路径模式 `/shop/`，两端 `--token`。脚本 `.dsh_tmp/tunnel_final_stress.py`；原始采样
> `E:\CodexWorkspace\Go2Cpp\.dsh_tmp\tunnel_final_stress_result.json`。
> **基线**：`docs/reports/t3/tunnel-stress.md`（64c1cd5 + 快照 8afe70，Linux 非 TLS）。

## 1. 结论

| 场景 | 判定 | 关键数字（vs 基线） |
|---|---|---|
| A 50×HEAD 保持 120 s | **通过** | 活跃流全程 **0**、server fd/线程 **7/7**、RSS 23.8 MB 恒定（基线 0/7/7） |
| B 300/500/1000 GET ×3 | **通过** | 300/500 **100%**（=基线）；1000 **3000/3000=100%**（基线 2999/3000=99.97%） |
| C 60 s×50 混合 | **通过** | **61605 请求 100%**（基线 49436/100%）；结束流 0、fd/线程 7/7 |
| D TLS 300×3 | **通过** | 900/900 100%；P50 **97.2 ms** vs 明文 **123.1 ms**；P99 **146.6** vs **141.7 ms** |

- **A**：50/50 `200`，EOF 中位 **0.021 s**（max 0.026 s）；t=0/10/30/60/90/120 采样：流 0、
  server fd 7、线程 7、RSS 23.8 MB（+2 s 后 0/7/7）。与基线一致，T-01 无回归。
- **B**：

| 并发 | 成功 | 单轮耗时 | P50 / P99 | server 峰值 线程/fd/RSS |
|---|---|---|---|---|
| 300 | 900/900 (100%) | 0.41–0.42 s（基线 0.37–0.44） | 123 / 142 ms | 1142 / 163 / 130.8 MB |
| 500 | 1500/1500 (100%) | 0.70–0.75 s（基线 0.64–0.70） | 192 / 223 ms | 1243 / 207 / 163.1 MB |
| 1000 | 3000/3000 (100%) | 1.51–1.63 s（基线 1.47–1.56） | 345 / 470 ms | 2395 / 398 / 275.3 MB |

  基线峰值 1205/232/147.7、1963/469/236.6、4633/994/518.2。成功率与耗时回到基线量级
  （1000 比 5aff4d3 复测快约 12%）；1000 峰值仍低于基线（100 ms 采样为下界），不据此判
  T-04 改善（见 C）。
- **C**：200×41070、304×20535，0 错误/503/重置；流采样 37–59，server fd 54–59、线程 283–307、
  RSS **109.3→125.5 MB**（+16 MB 后平稳）；+2 s：流 0、server 7/7/120.7 MB、client **12.8 MB**；
  再 idle 60 s：client **12.2 MB**。**T-08 修复生效**：同一脚本在 5aff4d3 上复测 client final
  105.7 MB，d2773a1 降至 12.8 MB（-88%）。
- **T-04 未改善**：C 稳态 50 并发 → **307 线程 / 56 fd**，与基线 307/60 一致（每流 ~6 线程）。
  server RSS 60 s 内上升 16 MB、结束 120.7 MB（基线 76.4），短窗口不足以判定泄漏，记为观察项。
- **D（TLS）**：TLS 只加密 control/mux（server `TLS_PORTS=control`，client 仅
  `TLS_SERVER=127.0.0.1:control`），public 入口保持明文。900/900 100%；
  P50 97.2（明文 123.1）、P99 146.6（明文 141.7）→ **ΔP50 −25.9 ms / ΔP99 +4.9 ms（+3.5%）**，
  轮间波动 ±20–50 ms（明文 P50 101.8–147.3、TLS 90.8–109.0）→ 同机回环下 TLS 无可测稳定开销。
  明文客户端直连 TLS control 端口 **0.001 s 被直接关闭**（server 日志
  `SSL routines::http request`），探测后 server/client 存活、公网仍 200。
  独立冒烟 `tests/tunnel/run_pair.py --build-dir .build-final --tls --token …` **PASS rc=0**
  （证书 CN=127.0.0.1、明文探测「对端直接关闭」、公网 200、404 透传）。
- **未修 / 局限**：T-03（`Spawn()` 静默丢 task）、T-04 仍在；仅 Linux 回环、单 target；
  未测 Windows 客户端、raw 与 TLS 数据连接（`--data-conns`）、24 h 斜率。

## 2. 复跑

```bash
cd /UserData/CodexWorkSpace/Go2cpp
git worktree add --detach /tmp/wt-tunnel-final d2773a1
cmake -S /tmp/wt-tunnel-final -B /tmp/wt-tunnel-final/.build-final -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=ON
ninja -C /tmp/wt-tunnel-final/.build-final tunnel-server tunnel-client
python3 .dsh_tmp/tunnel_final_stress.py --scenario all   # 结果 JSON 同目录
```
