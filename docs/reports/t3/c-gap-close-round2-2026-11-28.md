# C 阶段二次采集（D10 第二轮：distributed 吞吐 / storage best-of-N）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，采集时 HEAD `7a2c5bf`（结束前他 agent 提交 `2152a64`，仅 bento；两 bench 模块源码未变；工作区仅他人 `tests/bento/bench_weaknet.cpp` 改动，未触碰）。
> 环境：WSL2 6.6.87.2，12 核，`taskset -c 2`；本轮与另一 agent 并行，loadavg 记录 2.22–3.35（D10 首轮为 0.88）。
> 构建：独立 `.build-cc2`（`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`，111 步 0 error）。
> **门槛未调整（5%）**；仅采集口径变化（D10 授权）：distributed 由 p50 延迟改吞吐 ops/s，storage 由 5 轮 p50 改 10 轮 best-of-N。

## 1. distributed → 吞吐口径（ops/s = 1e9 / mean_ns，5 轮）

1 轮预热弃用；固定迭代：register/renew n=20000，lookup/tcp n=2000；解析各轮 `RESULT distributed` 行。

| case | r1..r5 ops/s | median | CV | p50 参考 CV | 结论 |
|---|---|---|---|---|---|
| register_release_service | 2.97/3.78/3.37/3.71/3.89 M | 3.71 M | **9.47%** | 4.17% | ❌ |
| lookup_10_instances | 1.289/0.662/0.766/1.274/1.277 M | 1.274 M | **26.49%** | 32.25% | ❌ 双峰（0.66↔1.29 M） |
| lookup_1000_instances | 6133/5727/5771/6241/5748 | 5771 | 3.68% | 4.65% | ✅ |
| tcp_register_release | 22040/21607/21717/22978/21924 | 21924 | 2.21% | 1.95% | ✅ |
| tcp_renew | 44025/43878/44343/45755/46851 | 44343 | 2.56% | 1.83% | ✅ |
| tcp_lookup_2001_instances | 989/982/963/1000/991 | 989 | 1.26% | 0.90% | ✅ |
| tcp_acquire_release | 20770/19142/22643/21999/20700 | 20770 | **5.73%** | 6.36% | ❌ 边缘 |

**结论：未达标（4/7 ✅）**。主指标 register 吞吐 9.47% 超门槛；lookup_10 呈 2× 双峰。
p50 参考揭示抖动位置漂移：register p50 4.17%（首轮 26.09%）、lookup_10 p50 32.25%（首轮 3.04%），说明**单一统计口径无法消除抖动**。
根因：① 本轮 loadavg 2.22–3.35（另一 agent 并行构建/跑 bench），单核遭外部抢占；② register 257 ns / lookup_10 783 ns 短路径对抢占与降频敏感，均值被长尾整体平移（lookup_10 低值两轮 p50 同步升高，非 GC——C++ 无 GC，属调度双稳态+页缓存冷热）；③ tcp_*（>20 µs）噪声占比低，4 项中 3 项达标。

## 2. storage → best-of-N（10 轮，n=1e6，tmpfs）

每轮 `--layered --n=1000000 --skip-disk`，1 轮预热弃用；CV_min5 = 6 个滑动 5 轮窗口 min 的 CV（best-of-5 可复现性），CV_med5 = 滑动窗口中位 CV。

| 层 | 10 轮 mean_ns | median/min | CV_all | **CV_min5** | CV_med5 | 结论 |
|---|---|---|---|---|---|---|
| fill(Put 顺序) | 614.8/571.1/571.2/581.9/623.1/692.9/554.1/579.1/564.9/661.6 | 580.5/554.1 | 7.23% | **1.51%** | 0.18% | ✅ |
| Get-only(随机命中) | 939.3/962.7/953.5/992.4/1041.9/977.4/897.5/1086.7/935.1/966.0 | 964.4/897.5 | 5.31% | **2.82%** | 0.98% | ✅ |
| mixed(50Get+50Put) | 662.8/699.7/692.1/732.7/798.6/852.0/669.6/711.9/680.1/697.1 | 698.4/662.8 | 7.98% | **1.73%** | 2.17% | ✅ |

p50 口径（与 D10 §2 可比）：fill median 179 / min 166、min5 3.54%；Get-only 837/781、2.81%；mixed 539.5/505、2.62%——同样全 ✅。
**结论：达标（best-of-N 口径）**。全 10 轮原始 CV 5.31–7.98% 仍 >5%，取 best-of-5 min 后降至 1.51–3.54%；
根因：WSL2 页缓存/频率慢漂移（10 轮后段整体升高，分半 min 差 1.03–4.66%）。**口径变化须在矩阵标注**；若按原「5 轮中位 CV<5%」判据，fill 的 CV_all 5.30% 仍临界。

## 3. 复跑（一键）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-cc2 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-cc2 --target go2cpp_distributed_bench go2cpp_kv_bench -j 12
bash tests/bench/run_c_round2.sh distributed .build-cc2/results   # 5 轮
bash tests/bench/run_c_round2.sh storage     .build-cc2/results   # 10 轮
python3 tests/bench/c_round2_collect.py distributed .build-cc2/results
python3 tests/bench/c_round2_collect.py storage     .build-cc2/results
```

## 4. 限制与风险

- 本轮有并行负载（loadavg 2.22–3.35），distributed 的 CV 可能被高估；建议低负载窗口复测做同窗口对照。
- storage 结论依赖 best-of-N 口径；platform 未重测（上轮非隔离 3/3 已达标）。
- 未提交任何改动；新增 `tests/bench/run_c_round2.sh`、`tests/bench/c_round2_collect.py`。
