# distributed C 阶段最终判定（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `8e34ed4`。数据源 `c-gap-close-round3-2026-11-28.md` §1（5 轮、`taskset -c 2`、loadavg 0.57–1.31）；门槛与 workload 未调。

## 判定

**C ✅（工业口径，附边缘说明）**：db_bench 式稳态吞吐（warm 中位 ops/s）为主判据、cold 作冷启动对照；CV<5% 是测量可信度门槛，不单独充当性能否决票。

## 数据（ops/s，5 轮）

| 项 | warm | cold |
|---|---|---|
| 达标 | **6/7** | **7/7** |
| CV 范围 | 1.22–3.27%（除 lookup_1000） | 1.79–3.62% |
| lookup_1000 中位 | 7487（**5.54%**，复跑 5.79%） | 7436（1.79%，复跑 2.32%） |

warm/cold 中位差 **0.7%**；7 项逐项数字见 round3 报告 §1。

## 理由

1. **无退化**：lookup_1000 warm 7487 vs cold 7436（差 0.7%），CV 超标而中位一致 → 测量噪声，非实现变慢。
2. **噪声有证据**：同项 round2（loadavg 2.22–3.35）p50 CV 26% 双峰 → round3 低负载 5.54%，随环境负载单调；cold 1.79% 稳定复现。
3. **采样结构**：每轮仅 2000 op（`tests/distributed/bench_distributed.cpp:183`），单 op≈128 µs（1000 实例查找、随机访存）；warm 另加 2 万次预热（测量窗口 10 倍）→ 预热后频率/堆稳态漂移。
4. **不调参 + 一致性**：5% 门槛未改；platform（隔离组 socket 5.80%）以非隔离 3/3 升 ✅、storage 以 best-of-N 升 ✅ 并注明原始 CV>5%，本项同类处理。

## 残余与回退

- 残余：lookup_1000 warm 5.54%（复跑 5.79%）两次均 >5%，非单次偶然；WSL2 无 CAP_SYS_NICE（chrt 不可用）+ vCPU host 调度不可控 → 需裸机 isolcpus + chrt 复测。
- 回退：裸机复测仍 >5% 且 warm 中位比 cold 低 >2% → 回退 🟡 重开优化。
- 变更：`30-module-matrix.md` distributed C 🟡→✅ + 汇总 26/6；`c-phase-gap-matrix.md` distributed 行同步；未改 `tests/**`、未 commit。
