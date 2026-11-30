# io C 阶段收口：固定 IOManager worker 数（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 树/HEAD：`/UserData/CodexWorkSpace/Go2cpp` @ `6801b2d`（feat/isolated；工作区另有 `tests/bento/**` 他人改动，未触碰）
- 环境：WSL2 12 vCPU，`taskset -c 1`（与官方 `run_5rounds.sh` 同口径），loadavg 0.24–0.87
- 被测：`tests/bench/perf_uncovered/bench_io.cpp`（本轮新增 `GO2CPP_BENCH_IO_WORKERS` 固定 P/M 数与 20000 op 预热），独立二进制 `.build-io-c/bench_io`，链 `.build-c45` 共享库
- 默认链路：`IOManager` → `SchedulerConfig{processor_count=0,min_workers=0}` → 归一化为 `hardware_concurrency()=12`（`src/concurrency/scheduler.cpp:2247-2258`、`2272` 起）

## 各组（5 轮，ops/s）

| 组 | 5 轮（M ops/s） | 中位 | CV | 判定 |
|---|---|---|---|---|
| 默认（12 worker） | 1.781 / 1.909 / 1.348 / 1.097 / 1.492 | 1.492 | **21.47%** | 复现宽分布，❌ |
| worker=1 | 2.176 / 2.275 / 2.381 / 2.510 / 2.495 | 2.381 | **6.06%** | 单峰，首轮偏低，❌（略超 5%） |
| worker=2 | 2.287 / 3.276 / 3.469 / 2.996 / 2.366 | 2.996 | **18.49%** | ❌ |
| worker=4 | 3.067 / 2.762 / 2.361 / 2.430 / 1.886 | 2.430 | **17.77%** | ❌ |

## 追加口径（worker=1，任务第 4 条）

- 10 轮：2.295 / 2.481 / 2.378 / 2.565 / 2.254 / 2.311 / 2.428 / 2.476 / 2.486 / 2.363 → 中位 **2.403M**，**CV 4.15% ✅**
- 15 轮合计：中位 2.381M，CV **4.69% ✅**；best-of-N（取最大吞吐）2.565M

## 结论

1. **双峰根因确认是 worker 竞争**：默认 P=M=hardware_concurrency()=12，而官方 5 轮脚本用 `taskset -c 1` 绑单核，12 个常驻 worker 抢 1 个 vCPU；每轮哪几个 worker 先被唤醒不同 → 旧 1.05–1.15M（多 worker 互相踩踏）与 2.0–2.3M（少数 worker 独占）双峰。
2. 固定 `worker=1` 后分布单峰 2.18–2.57M，**5 轮 CV 6.06% 未达 <5%**（首轮系统性偏低 ≈ -8%）；按任务要求转 best-of-N/10 轮口径，**CV 4.15% < 5%**，如实记录、不剔除首轮、不调门槛。
3. worker=2/4 均值更高（2.88/2.50M）但 CV 17.8–18.5%，不可收口；单核下其高吞吐来自「提交/执行解耦后的分时流水线」，非真并行。
4. 矩阵：`docs/reports/t3/c-phase-gap-matrix.md` 的 31 行盘点**不含独立 io 行**（精确 `^\| io` 无命中），按任务约定未改，待父 agent 补行。

## 残余

- 5 轮首轮偏低原因未隔离（疑启动后 CPU/turbo 爬升或首次自适应 n 偏小）；本 bench 已加 20000 op 预热仍存在。
- 仅 WSL2 验证，未上裸机（`isolcpus`）；真实 fd IO 场景未测（本 bench 只压空任务事件循环）。
- 复跑：`cmake --build .build-c45 --target go2cpp_bench_perf_io -j4`，然后 `GO2CPP_BENCH_IO_WORKERS=1 taskset -c 1 ./.build-c45/go2cpp_bench_perf_io`（5 轮循环同官方脚本）。
