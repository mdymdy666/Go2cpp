# 基准测试方法论子专项：工业标准 vs 本项目 bench 现状

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`。
> 调研起点 HEAD `430b07a175cd1e2f6d9c465dcc730fd255bee13a`；调研期间 HEAD 前进（0ed9848 → 888b5d8，均为 docs 提交，源码未变），
> 复核时 `git log -1` = `888b5d87175de2af1f743fb86b3ae64751c0ebd4`（`430b07a` 为祖先，满足 ≥430b07a）。
> 调研范围：`tests/bench/**`、`tests/tunnel/bench_tunnel.cpp`、`tests/math/test_math.cpp` 的 `[bench]` 段、
> `docs/reports/t3/json-vs-simdjson.md`、`important_docs/compiler_diff/MinGW_With_MSVC/05-PERF*.md`。
> 本文只写该 md；未改 src/include/cmake/tests，未 commit。
> 路径校正：`docs/reports/t3/mingw-test-run.md` 实际位于 `docs/reports/mingw-test-run.md`（t3 下不存在）；
> `tests/bench/bench_math.cpp` 不存在，math 基准在 `tests/math/test_math.cpp` 的 `[bench]`/`[bench2]` 段。

## ① 工业框架：机制、默认参数与出处

| 框架 | 关键机制 | 官方默认（已核实） | 出处 |
|---|---|---|---|
| Google Benchmark | `--benchmark_min_time`、`MinWarmUpTime`、`--benchmark_repetitions`、`--benchmark_enable_random_interleaving`、`DoNotOptimize`/`ClobberMemory` | min_time=`0.5s`；min_warmup_time=`0.0s`（**默认关闭预热**）；repetitions=`1`；随机交错默认关 | [user_guide](https://chromium.googlesource.com/external/github.com/google/benchmark/+/refs/heads/main/docs/user_guide.md) |
| Google Benchmark（降噪） | governor=performance、关 boost、`taskset -c 0`、`nice -n -20`/`chrt -f 80`、关 SMT、关后台程序、NUMA | 均为「建议」而非默认 | [reducing_variance](https://chromium.googlesource.com/external/github.com/google/benchmark/+/refs/heads/main/docs/reducing_variance.md) |
| JMH 1.37 | `@Warmup`、`@Measurement`、`@Fork`、`@State`、`Blackhole.consume` 防死代码消除 | warmup=`5` 轮（`Defaults.WARMUP_ITERATIONS=5`）；measurement=`5` 轮；测量 fork=`5`、warmup fork=`0`（`MEASUREMENT_FORKS=5`/`WARMUP_FORKS=0`）；每轮时长默认 10s（`Defaults.WARMUP_TIME/MEASUREMENT_TIME`，javadoc 常量表未列，**待核**） | [Warmup javadoc](https://javadoc.io/static/org.openjdk.jmh/jmh-core/1.37/org/openjdk/jmh/annotations/Warmup.html)、[Defaults 常量表](https://javadoc.io/static/org.openjdk.jmh/jmh-core/1.37/constant-values.html)、[Blackhole](https://javadoc.io/static/org.openjdk.jmh/jmh-core/1.37/org/openjdk/jmh/infra/Blackhole.html) |
| BenchmarkDotNet | 自动 Pilot/Warmup/Actual 阶段；Affinity；`MaxRelativeError` 按 **99.9% CI 半宽**；outlier 默认 `RemoveUpper`（剔除 >Q3 上侧） | `MinWarmupIterationCount=6`、`MaxWarmupIterationCount=50`、`MinIterationCount=15`、`MaxIterationCount=100` | [Jobs 文档](https://benchmarkdotnet.org/articles/configs/jobs.html) |
| Criterion（Haskell） | `defaultConfig`/`--warmup`/`--measurement`；`Config.resamples` 做 **bootstrap 重采样** | `resamples` 默认值未取得（官方示例用 10）；Haskell 版默认 warmup/measurement 未取得 | [Hackage Criterion.Main](https://hackage.haskell.org/package/criterion-1.6.4.0/docs/Criterion-Main.html)（本轮 hackage 部分页/GitHub raw 不可达，未核实项已标注） |
| Criterion（Rust 移植版） | 统计驱动；`SamplingMode::Auto` 依据 warm-up 阶段选迭代数；`black_box` 防优化 | 默认 warm-up/measurement 本次未取证 | [docs.rs criterion 0.8.2](https://docs.rs/criterion/latest/criterion/) |
| Brendan Gregg | Active Benchmarking：基准运行中用其它工具确认「测的是目标」；统计只能在数据有效后做；CoV 过高应判不可信 | 长稳态运行（小时级） | [Active Benchmarking](https://www.brendangregg.com/activebenchmarking.html) |

**事实核查**：Google Benchmark 没有名为 `WarmUp` 的 API，等价物是 `MinWarmUpTime()` / `--benchmark_min_warmup_time`（原文 "calling `MinWarmUpTime` on the registered benchmark object"）。JMH 的 `@Warmup` 注解默认值是 `-1`（继承全局），全局默认 5 轮。

## ② 预热到底预什么（以及常见取值）

| 预什么 | 机制 | 证据/来源 |
|---|---|---|
| CPU 频率（turbo/thermal） | 冷态低频→热态降频，首轮数秒内频率不稳；performance governor + 关 boost 只能压一部分 | Google reducing_variance 列 Turbo/Precision Boost 为方差源 |
| 页表/TLB、栈/堆 page fault | 首次触碰内存触发缺页，分配器 arena 首次扩容 | Google 文档：warmup 可填 cache；"caching effects of the code under benchmark" |
| I-cache/D-cache、分支预测器 | 首轮指令/数据未驻留 L1/L2，分支历史为空 | 同上（cache effects） |
| 内存分配器热身 | 首次 malloc/pool 扩容成本计入首轮；后续复用才代表稳态 | 各框架用 warmup 阶段丢弃首轮结果 |
| 文件系统 page cache | 首次读文件走磁盘，后续走缓存；I/O 基准差异可达数倍 | Criterion/BDN 的 setup 与 warmup 分离 |
| JIT | Java/.NET 需 C1/C2 编译；**本项目 C++ 无 JIT**，此项不适用 | JMH/BenchmarkDotNet 设计前提 |

**常见取值**：Google 默认 0（显式开时常用 `0.5s`）；JMH 5 轮（每轮 10s，待核）；BenchmarkDotNet 6–50 个 warmup iteration（自动）；工程折中 **≥1s 或 ≥3 轮，取大者**，且 warmup 不计入统计。本项目基准多为 ns–ms 级，1s 或 3–5 轮足够覆盖 cache/分配器，不必照搬 50s。

## ③ 机器负载控制：何时需要、做不到如何记录

| 手段 | 做法 | 何时需要 | 来源 |
|---|---|---|---|
| 绑核 | `taskset -c 3 ./bench`（固定单核；多线程用 `-c 2-3`） | 所有跨实现/跨编译器对比；CI 门禁 | `taskset(1)`（man7）；Google 建议 `taskset -c 0` |
| 优先级 | `nice -n -20`、`chrt -f 80`（需 root/CAP_SYS_NICE） | 有后台负载但无法清场时 | Google reducing_variance |
| cgroup cpuset | `cpuset.cpus`/`cpuset.mems`、`cpu_exclusive`，把 bench 关进独占 cpuset | 共享 CI runner / 容器 | `cpuset(7)`（man7） |
| 关后台进程 | 关浏览器/桌面/自动更新；`/proc/loadavg` 门禁 | 本机测量；CI 无法控制邻居时至少记录 | Google 建议；项目 `run_concurrency_baseline.sh` 已有 `LOAD_MAX=2.0` |
| 频率锁定 | `cpupower frequency-set --governor performance`；`echo 0 > /sys/devices/system/cpu/cpufreq/boost` | 报绝对 ns/op、跨天对比 | Google reducing_variance（给出两条命令） |
| SMT/超线程 | BIOS 关闭或 `/sys` 关 HT | 与线程数相关的基准（fast_channel/fiber） | Google reducing_variance |
| NUMA/IRQ 亲和 | `numactl --cpunodebind`、`/proc/irq/*/smp_affinity`、`isolcpus=` 内核参数 | 多路服务器、延迟敏感基准 | 本轮未取得官方可引用页，标注「待核」 |
| 做不到时 | 报告必须写：`nproc`、`taskset -pc $$` 实际掩码、`/proc/loadavg`、`lscpu`、governor、是否 WSL/容器、CV；结论降级为「同机同窗口比值」，不报绝对值 | WSL2（无 cpufreq）、Windows（无一致绑核）、共享 runner | 项目 `05-PERF.md` 已采用「未绑核 + CV>15% 不可用」的降级写法 |

## ④ 统计方法

- **中位数 vs 均值**：长尾/偏态用 median；均值+标准差用于近似正态。延迟类必须给 p50/p99/p999，不能只给均值。
- **CV**：`stddev/mean`；项目 `05-PERF.md` 已定「CV>15% 标不可用」，与 Brendan Gregg「CoV 过高判不可信」一致。
- **outlier**：IQR（<Q1−1.5IQR 或 >Q3+1.5IQR）或 MAD；BenchmarkDotNet 默认剔除 >Q3 上侧（`RemoveUpper`）。**剔除必须报条数**，否则等于藏数据。
- **多轮重复**：≥5 轮（项目现状 5 轮；并发脚本 3 轮）；A/B 场景轮内交替或随机交错（Google `--benchmark_enable_random_interleaving`）。
- **报告五要素（缺一不可）**：环境（CPU/OS/容器/WSL）、绑核与频率、轮数与 warmup、统计量（median/CV/p50/p99）、对照与判据（如 ≤10%）。

## ⑤ 本项目现状对照表

| 项 | 现状（file:line / 事实） | 工业标准 | 差距 |
|---|---|---|---|
| warmup | 仅 `tests/bench/bench_gzip_crc.cpp:211` 有 `max(1, iterations/5)` 轮不计时预热；`bench_json_vs_simdjson.cpp`、`a3_*_bench.cpp`、`bench_tunnel.cpp`、`tests/math/test_math.cpp` `[bench]`、`bench_fast_channel.cpp`、`ops_bench.cpp` **全部无 warmup**（`grep warmup` 仅 1 处） | Google 可配 0.5s；JMH 5 轮；BDN 6–50 轮 | **最大差距**：JSON 首轮 pool/page fault、math 首次 libm 分支、fast_channel 首次 futex 都计入 |
| 轮数/聚合 | JSON 5 轮但 `best=min`（`bench_json_vs_simdjson.cpp:77/98`，注释 `:4` 却写「取中位」）；a3 默认 `rounds=5` + median/CV（`a3_app_bench.cpp:363`）；tunnel 默认 5 轮 + median/mean/std/cv/p50/p99（`bench_tunnel.cpp:357,529`）；fast_channel 单次 median/min；math `[bench]` 单次（`test_math.cpp:983`）、`[bench2]` 5 轮 median+CV | 多轮 + 中位 + CV；A/B 交替 | 口径不统一；**best-of-5 系统性低估**，且与注释/报告口径矛盾 |
| 绑核 | JSON 报告靠外部 `taskset -c 3`（`json-vs-simdjson.md` §5）；`perf_uncovered/run_5rounds.sh:21` 用 `taskset -c 1`；`run_channel_thread_mixed_retry.sh` 的 `TASKSET` 默认空；其余脚本不绑 | Google 建议固定单核 | **差距**：默认不绑；同一批结果可能落在不同核/CCX |
| 负载门禁 | `run_concurrency_baseline.sh:86` `LOAD_MAX=2.0`，超限轮 `valid=0` 剔除；`perf_uncovered/run_5rounds.sh` 只 `echo loadavg` 不门禁；其余无 | loadavg 门禁 + 记录 | 仅 1 个脚本有门禁 |
| 锁频/boost/SMT/NUMA | 无任何脚本处理；JSON 报告注明 WSL2 无 cpufreq；`05-PERF.md` 注明「未绑核」 | governor=performance、关 boost/SMT、NUMA | 全缺；WSL2/Windows 上需记录「不可用」 |
| CV/percentile | a3/tunnel/math-bench2/`run_concurrency_baseline.sh`（p50/p99/p999）有；JSON、fast_channel、ops_bench、math-bench1 无 | 所有 benchmark 报 CV + p99 | 约半数无 CV，无法判可信度 |
| outlier | 无 IQR/MAD 剔除，也无剔除条数 | BDN 默认 RemoveUpper；IQR/MAD | 全缺 |
| 交替/随机交错 | gzip 轮内交替、tunnel direct/tunnel 交替、`05-PERF` 奇偶轮交换平台顺序；JSON 固定「go2cpp 先、simdjson 后」 | 轮内交替或随机交错 | JSON 有顺序偏差（后者受益于 cache/freq 稳态） |
| CI | `.github/workflows/ci.yml` 只跑 ctest，无 bench job | 可选 bench-smoke + 存档 | 无 CI 基准 |
| 报告模板 | `05-PERF.md` 有环境/轮数/CV/未绑核；`mingw-test-run.md` 只是逐 exe PASS/FAIL 表；`bench-methodology` 之前无统一模板 | 五要素固定表头 | 无统一模板；`ops_bench.cpp` 当前还编译不过（`cmake/Go2CppTests.cmake:1974` 注释） |

## ⑥ 改进清单（P0 → P2）

**P0（本周做，改动小、直接消除最大偏差）**
1. `tests/bench/bench_json_vs_simdjson.cpp`：加预热（每模式先跑 `max(1, n/10)` 次或 ≥0.5s，不计时）；`best=min` 改 `median`，同时输出 `min/median/cv`；两种实现改为**轮内交替**（`i % 2` 决定先后）；sync 注释与报告口径。
2. 新增 `tests/bench/run_bench_suite.sh`（照 `run_concurrency_baseline.sh` 的 `flock`+`LOAD_MAX` 模式）：统一 `taskset -c ${CPU:-3}`、5 轮、`median/CV/p50/p99`、打印 `lscpu`/`governor`/`taskset -pc $$`；loadavg 超限轮标 `valid=0`。
3. `important_docs/compiler_diff/MinGW_With_MSVC/05-PERF.md`：复跑协议加 `taskset -c 3`（Windows 用 `start /affinity 8` 近似），表头补 `warmup/绑核/loadavg` 三列；CV>15% 项强制重跑而非只标「不可用」。
4. `tests/math/test_math.cpp` `[bench]` 段（`:983`）：单次计时改 5 轮中位 + 1 轮预热，与 `[bench2]` 统一口径。

**P1（两周内）**
5. 抽 `tests/bench/bench_stats.hpp`：`median/mean/stddev/cv/percentile/IQR 剔除`，供 `a3_*`、`bench_tunnel`、`bench_fast_channel`、`ops_bench` 复用；输出加 `outliers_removed=`。
6. `bench_json_vs_simdjson.cpp` 增加 `--reps/--warmup/--seed`，结果落 TSV/JSON，报告由脚本生成（避免手抄 best）。
7. CI 加 `workflow_dispatch` 的 `bench-smoke` job：固定 runner、`taskset`、1 轮冒烟，**只存档不设门禁**。
8. 加锁频检查脚本：`cpupower frequency-info -o proc`、`cat /sys/devices/system/cpu/cpufreq/boost`；WSL2/无权限时写 `freq_locked=no`。

**P2（有余力/专用 runner）**
9. 引入 Google Benchmark（`third_party` 或 FetchContent）复跑核心 4 项：`--benchmark_min_time=0.5s --benchmark_repetitions=5 --benchmark_min_warmup_time=0.5 --benchmark_enable_random_interleaving`，与自研 harness 对拍。
10. 专用 Linux runner：cgroup cpuset + `isolcpus` + IRQ 亲和 + NUMA 绑定；在 WSL2/Windows 明确标「不适用」。
11. 统计显著性：bootstrap 95% CI 或 Mann-Whitney U，替代「5 轮中位差 10%」的单点判据。
12. `perf stat -e cycles,instructions,cache-misses,branch-misses` 辅助归因 CV 高的项；WSL2 无 perf 时记录不可用。

## ⑦ 复跑协议（可直接照做，JSON 基准为例）

> **历史协议**：本段写于 2026-11-22 之前，仍按 `best_ns` 汇总、且第 4 步注明「尚需补 warmup」；
> P0 落地后 `best_ns` 已替换为 `median_ns/cv_pct/p50_ns/p99_ns`，实际复跑命令与结果见 §⑧，
> 本段保留仅作对照。

```bash
# 0) 环境与版本固化
cd /UserData/CodexWorkSpace/Go2cpp
git log -1 --format='%H %s'; nproc; lscpu | grep -E 'Model name|^CPU\(s\)|Thread|NUMA'; cat /proc/loadavg
# 1) 固定核 + 记录实际掩码（WSL2 可用；无权限则记录失败原因）
export CPU=${CPU:-3}; taskset -pc $$
# 2) 锁频（有 root 时；WSL2 无 cpufreq，失败即记 freq_locked=no）
sudo cpupower frequency-set --governor performance || echo 'freq_locked=no'
cat /sys/devices/system/cpu/cpufreq/boost 2>/dev/null || true
# 3) 构建（JSON bench 未注册 CMake，按 json-vs-simdjson.md §5 手动编译）
g++ -std=c++17 -O2 -DNDEBUG -Iinclude -I/tmp/simdjson-dev/usr/include \
  tests/bench/bench_json_vs_simdjson.cpp -o /tmp/bench_json_vs_simdjson \
  -L.build-p204 -lgo2cpp_json -lgo2cpp_hash -lgo2cpp_error -lgo2cpp_platform -lgo2cpp_os \
  /tmp/simdjson-dev/usr/lib/x86_64-linux-gnu/libsimdjson_static.a -pthread
# 4) 5 轮（每轮内部先 warmup 再计时；当前源码尚需补 warmup，见 P0-1）
for r in 1 2 3 4 5; do
  LD_LIBRARY_PATH=$PWD/.build-p204 taskset -c $CPU /tmp/bench_json_vs_simdjson --medium | tee /tmp/bj_r$r.txt
done
# 5) 汇总：中位/CV/min，并检查 loadavg 是否超过 2.0（超过则该轮作废）
python3 - <<'PY'
import re,glob,statistics
v=[float(re.search(r'go2cpp best_ns=([\d.]+)',open(f).read()).group(1)) for f in glob.glob('/tmp/bj_r*.txt')]
print('n=%d median=%.2f cv=%.2f%% min=%.2f'%(len(v),statistics.median(v),100*statistics.pstdev(v)/statistics.mean(v),min(v)))
PY
# 6) 报告必写：轮数=5、warmup=1、绑核=3、loadavg、CV、判据（如 ≤10%）；未锁频/未绑核时降级为同窗口比值
```

## ⑧ 已实施（2026-11-22，P0 1–5）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `c32b770`
> （`git merge-base --is-ancestor 888b5d8 HEAD` 返回 0）。未 commit。
> 只改 `tests/bench/**`、本文件、`important_docs/compiler_diff/MinGW_With_MSVC/05-PERF.md`。

### P0-1 JSON 基准口径（已落地）

- 文件：`tests/bench/bench_json_vs_simdjson.cpp`（+210/−45 行）。
- 改动：
  1. 3 轮预热（不计入统计）；
  2. 每轮 N 由倍增探测按 `min_time=0.5s` 反推（上限 4,000,000），不再固定 2000/50；
  3. 统计从 `best=min` 改为 **5 轮 median + CV**，并输出 `p50_ns`/`p99_ns`；
  4. 奇偶轮交换 ours/ref 先后顺序（轮级交替），消除「后跑者」顺序偏差。
- 输出新增：`go2cpp median_ns=<x> cv_pct=<x> p50_ns=<x> p99_ns=<x>`（simdjson 同）。
- 验证命令：
  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp
  g++ -std=c++17 -O2 -DNDEBUG -Iinclude -I/tmp/simdjson-pkg/root/usr/include \
    tests/bench/bench_json_vs_simdjson.cpp -o .build-p0-bench/bench_json_vs_simdjson \
    -L.build-t3-json -lgo2cpp_json -Wl,-rpath,$PWD/.build-t3-json \
    -L/tmp/simdjson-pkg/root/usr/lib/x86_64-linux-gnu -lsimdjson \
    -Wl,-rpath,/tmp/simdjson-pkg/root/usr/lib/x86_64-linux-gnu -pthread
  taskset -c 10 .build-p0-bench/bench_json_vs_simdjson --medium
  ```
- 结果（`--medium`，doc_bytes=10491，n_per_round≈1.0e5，5 轮）：go2cpp **9861.41 ns/op，
  CV 1.32%，p99 10115.86**；simdjson **5124.59 ns/op，CV 1.61%，p99 5373.92**；
  `ratio_median=1.924`。旧口径为 best-of-5，CV 不可用；新口径 25 样本 CV <2%。

### P0-2 统一套件（已落地）

- 文件：`tests/bench/run_bench_suite.sh`（新增，约 390 行）。
- 能力：
  - `flock -n` 单实例（锁 `/tmp/go2cpp-bench-suite.lock`）；
  - `taskset -c $CPU` 单核、`CPU_PAIR` 双核；绑核失败退出码 4；
  - 1min loadavg > `nproc*20%` 先等待 60s，仍超限则退出 3（`LOAD_GATE=warn` 降级）；
  - 每 bench 先跑 1 轮**预热**（不计入），再跑 5 个进程轮；
  - 逐 bench 汇总 median/CV/p50/p99 到 `summary.json` + `summary.md`，并记录每轮 loadavg/valid/rc；
  - `--build` 可编译 `bench_json_vs_simdjson` 与 `bench_math`。
- 验证：`bash -n tests/bench/run_bench_suite.sh` 通过；完整运行退出码 0（见 P0-4）。
- 结果目录：`tests/bench/results/bench-suite-20261122T014633Z/`。

### P0-3 math 5 轮 + 预热（已落地）

- `tests/bench/bench_math.cpp` 不存在，且 `tests/math/test_math.cpp` 属 math 模块所有权
  （本任务只读），故按清单的「或」新增 `tests/bench/bench_math.cpp`（约 190 行）：
  1 轮预热 + 5 轮、1000 万次/轮、固定种子 4096 输入、输出 median/CV/p50/p99。
  MinGW 需链接 `src/math/exp_log.cpp`（fdlibm 定义）；Linux/MSVC 头文件即可。
- 验证：Linux `g++ -std=c++17 -O3 -DNDEBUG -Iinclude tests/bench/bench_math.cpp`，
  运行 `failures=0`；Windows 由 `run_win_bench.py --build` 编 MinGW/MSVC 两版，均 `failures=0`。
- 结果（Linux，CPU10）：sqrt **412.01 Mops/s CV 3.42%**、exp **255.51 CV 2.49%**、
  log **287.89 CV 1.61%**；MinGW/Windows：sqrt 539.08 CV0.82%、exp 213.55 CV3.69%、
  log 220.46 CV0.96%；MSVC/Windows：539.10 CV0.61%、313.54 CV4.65%、276.69 CV4.66%。
- 说明：旧 `[bench]` 每迭代写 `volatile` 累加器，sqrt 被加约 1ns/op（400 vs 539 Mops/s）；
  exp/log 差 <2%，可互证。

### P0-4 4 个关键基准新数据（已落地）

Linux/WSL（g++ 13.3，`CPU=10`/`CPU_PAIR=10,11`，1 预热 + 5 进程轮，loadavg 1.46–1.91）：

| bench | 指标 | n | median | CV% | p99 |
|---|---|---:|---:|---:|---:|
| json | go2cpp ns/op | 25 | 9861.41 | 1.32 | 10115.86 |
| json | simdjson ns/op | 25 | 5124.59 | 1.61 | 5373.92 |
| math | exp Mops/s | 25 | 255.51 | 2.49 | 267.87 |
| math | log Mops/s | 25 | 287.89 | 1.61 | 299.72 |
| relay | Lease Renew ns | 5 | 22.70 | 2.06 | 23.80 |
| relay | Lease 迟到 P50 ms | 5 | 6.00 | 8.75 | 6.00 |
| fast_channel | FastChannel cap1024 ns | 5 | 16.76 | 21.08 | 24.12 |
| fast_channel | FastChannel cap64 ns | 5 | 10.44 | 53.51 | 26.87 |

Windows（MinGW/MSVC，CPU 30 / SMT 对 30-31，5 轮，CPU util ≤25%）：

| bench | 指标 | MinGW median/CV/p99 | MSVC median/CV/p99 |
|---|---|---|---|
| math | exp Mops/s | 211.57 / 0.11% / 211.92 | 303.77 / 0.61% / 306.09 |
| math | log Mops/s | 217.41 / 0.11% / 217.90 | 283.22 / 3.50% / 286.58 |
| relay | Lease Renew ns | 32.9 / 0.49% / 33.2 | 24.5 / 0.48% / 24.6 |
| relay | Lease 迟到 P50 ms | 20.0 / 13.54% / 23.0 | 14.0 / 27.48% / 18.0 |
| fast_channel | cap1024 ns | 5.54 / 2.78% / 5.70 | 4.67 / 4.53% / 5.04 |
| fast_channel | cap64 ns | 5.22 / 8.79% / 6.40 | 12.97 / 25.06% / 13.83 |

> Linux 侧 fast_channel 仍有离群轮（cap64 单轮 26.87、spsc1024 单轮 48.93），CV 21–54%；
> 同代码在 Windows 绑 SMT 兄弟核后 CV 0.6–8.8%，说明残余噪声来自 WSL2 共享宿主调度，
> 不是 benchmark 本身。MSVC lease_p50 的 27.48% 来自 Windows 定时器/调度唤醒抖动
> （5 轮 P50 = 14/18/17/7/14ms；MinGW 15–23ms），非绑核可消除。

### P0-5 05-PERF 更新（已落地）

- `important_docs/compiler_diff/MinGW_With_MSVC/05-PERF.md`：
  - §3/§4/§5 标「旧口径」；lease_p50、fast cap64、spsc_cap1024 三行改「旧口径·不可用」；
  - math exp/log 标「旧口径（已修复）」，并说明 `79c0d71` fdlibm 修复使 +941.2%/+689.0% 失效；
  - 新增 §7（环境/主表/bench_math/新旧 CV 对照/结论/复跑命令/残余限制），
    新表含 median/CV/p99 与相对差；
  - §7.4 给出三项 CV 50–90% 的新旧对照：32.6/50.8→13.54/27.48、90.0/73.3→8.79/25.06、
    50.8/33.9→0.74/2.61。
- 原始数据归档：`tests/bench/results/windows-p0-20261122T014847Z/`、
  `tests/bench/results/windows-math-p0-20261122T015138Z/`。

### 残余与未做

1. Linux fast_channel 的 cap64/spsc1024 仍有单轮离群（CV 21–54%），已在 P0-4 表下注明；
   彻底消除需要 benchmark 内部按线程绑核（`tests/concurrency/bench_fast_channel.cpp`
   不在本任务所有权内）。
2. Windows `lease_p50`（MSVC）仍 >15%，根因是 Windows 定时器/调度唤醒抖动
   （P50 观测 7–23ms），非绑核可解；要改需在 benchmark 里 `timeBeginPeriod(1)`
   或改用高精度等待，同样不在所有权内。
3. math `[bench]` 原文件未改（所有权），P0-3 以新增 `bench_math.cpp` 交付；
   若要统一 `test_math.cpp` 口径，需要 math 模块 owner 另行处理。
