# C 阶段三次采集（D10-R3：distributed 低负载 warm/cold 对照）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `f16e4dd`。采集 2026-11-28 00:16–00:21。
> 环境：WSL2 6.6.87.2，12 核，`taskset -c 2`；loadavg 门禁 1m<1.0 命中后开跑（起始 0.62），全程 0.57–1.31、中位 1.28（后段回升）。
> 构建：独立 `.build-cc3`（99 步 0 error）。口径：吞吐 ops/s = 1e9/mean_ns，5 轮 CV<5%；**门槛未调**。
> 每项每轮独立进程；warm = 测量前固定预热 20000 次，cold = 新建实例直接测（同进程单轮）。

## 1. 7 项 × warm/cold（5 轮 ops/s，taskset -c 2）

| case | 模式 | 5 轮 ops/s | median | CV | p50 中位 ns | <5% |
|---|---|---|---|---|---|---|
| register_release_service | warm | 3907776/3915044/3953772/3604851/3823946 | 3907776 | 3.27% | 251 | ✅ |
| register_release_service | cold | 4264065/4341974/4117446/4347883/4292214 | 4292214 | 1.96% | 229 | ✅ |
| lookup_10_instances | warm | 1314352/1362014/1361352/1361042/1354423 | 1361042 | 1.36% | 731 | ✅ |
| lookup_10_instances | cold | 1556280/1565688/1480532/1539376/1420259 | 1539376 | 3.62% | 634 | ✅ |
| lookup_1000_instances | warm | 7326/7487/7295/8149/8303 | 7487 | **5.54%** | 128585 | ❌ |
| lookup_1000_instances | cold | 7387/7387/7554/7741/7436 | 7436 | 1.79% | 129295 | ✅ |
| tcp_register_release | warm | 21961/23299/24007/23939/22950 | 23299 | 3.22% | 41893 | ✅ |
| tcp_register_release | cold | 22762/22385/23161/23218/21732 | 22762 | 2.43% | 42558 | ✅ |
| tcp_renew | warm | 48564/48017/47416/49102/48752 | 48564 | 1.22% | 20313 | ✅ |
| tcp_renew | cold | 46861/46162/45139/44572/47332 | 46162 | 2.24% | 20968 | ✅ |
| tcp_lookup_2001_instances | warm | 826/867/837/810/853 | 837 | 2.38% | 1191418 | ✅ |
| tcp_lookup_2001_instances | cold | 840/806/852/890/846 | 846 | 3.17% | 1170028 | ✅ |
| tcp_acquire_release | warm | 23073/23049/23267/24210/23041 | 23073 | 1.92% | 41705 | ✅ |
| tcp_acquire_release | cold | 21974/21328/22220/21264/21008 | 21328 | 2.13% | 45115 | ✅ |

## 2. 结论（对比 round2：4/7，loadavg 2.22–3.35）

- **warm 6/7、cold 7/7 达标**。register 9.47%→3.27%/1.96%；tcp_acquire 5.73%→1.92%/2.13%；lookup_10 26.49%→1.36%/3.62%。
- **lookup_10 双峰不是冷启动**：cold（无预热、新实例）CV 3.62%、warm 1.36%，均远低于 26.49%；round2 的 0.66↔1.29 M 双峰是并行负载下的调度/频率双稳态（C++ 无 GC）。
- **唯一 >5%：lookup_1000 warm 5.54%**。复跑两次 5.54%/5.79% 均 >5%，cold 复跑 1.79%/2.32% 均 <5%。warm 曲线非单调：两次复跑各有一轮 120–132 µs（常态 130–143 µs，快 10–15%），cpu MHz 固定 2495 不可见，判断为预热 2 万次后堆/分配器稳态漂移 + WSL2 vCPU host 调度；**需裸机 isolcpus/chrt 排除，不调门槛**。
- warm 组 register/lookup_10 比 cold 慢 9–13%，但 cold 组在更高 loadavg（1.24–1.30）下反而更快 → 不能归因预热，属时间窗口混杂（频率/调度），冷热结论只对 lookup_10 的 26.49% 成立。

## 3. 复跑（一键）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-cc3 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-cc3 --target go2cpp_distributed_bench -j 8
bash tests/bench/run_c_round3.sh .build-cc3/results/round3
python3 tests/bench/c_round3_collect.py .build-cc3/results/round3
```

## 4. 限制

- 低负载门禁只保证开跑时刻（0.62）；后段回升至 1.24–1.31，tcp_* CV 仍 ≤3.22%，说明其抗噪。
- warm/cold 未交错 A/B，时间窗口与负载不同，短路径 warm/cold 差值不可单独归因预热。
- 未提交；改动仅 `tests/distributed/bench_distributed.cpp` + 新增 `tests/bench/run_c_round3.sh`、`tests/bench/c_round3_collect.py`。
