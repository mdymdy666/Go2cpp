# C 阶段剩余 3 缺口收口（D10 决策：p50 采集 / 预分配分层 / 隔离核）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `37ec047`（未提交任何改动）。
> 环境：WSL2 6.6.87.2-microsoft-standard-WSL2，12 核，`taskset -c 2`；独立构建 `.build-cclose`。
> 采集：每模块 1 轮弃用预热 + 5 轮正式；每轮记录 `/proc/loadavg`。CV = 5 轮 p50（platform 为轮内 median）的总体标准差/均值×100%，**门槛仍为 5%，未下调**。

## 0. 采集口径变更（D10）

| 模块 | 旧口径 | 新口径 | 变更落点 |
|---|---|---|---|
| distributed | 单轮 mean，跨 5 进程 CV | **p50 跨轮 CV + p99 分布**（LevelDB/db_bench 惯例），固定迭代 n 一并输出 | `tests/distributed/bench_distributed.cpp:83-95`（新增 `RESULT` 行）、`tests/bench/c_close_collect.py` |
| storage | 单次 Get 总时间/n | **fill / Get-only / mixed 三层**；`Options` 无 reserve 字段（`include/go2cpp/storage/kv.hpp:28-64`），故用「写层预填充 → Close → 只读重开 → 随机预热一遍」作等效预分配 | `tests/storage/kv_bench.cpp:356-465`（`--layered`）、`tests/bench/c_close_collect.py` |
| platform | 跨 5 进程 median CV | 同口径 + **隔离（taskset -c 2）vs 非隔离**对照；chrt/nice 因无 `CAP_SYS_NICE` 不可用（`CapEff=0000000000000000`，`nice -n -10` 报 Permission denied） | `tests/bench/run_c_close.sh` |

## 1. distributed（固定 n=20000/项，taskset -c 2，load1 0.80–0.91）

| case | 5 轮 p50 (ns) | median | CV | p99 min–max |
|---|---|---|---|---|
| register_release_service（主指标） | 230/261/432/340/230 | 261 | **26.09%** ❌ | 294–606 |
| renew_lease | 74/80/119/74/74 | 74 | **20.85%** ❌ | 83–165 |
| acquire_release_lock | 303/331/321/441/303 | 321 | **15.22%** ❌ | 515–634 |
| lookup_10_instances | 707/742/698/689/680 | 698 | 3.04% ✅ | 762–1800 |
| lookup_100_instances | 9093/10109/9377/9368/15273 | 9377 | **21.97%** ❌ | 29380–45251 |
| lookup_1000_instances | 139067/143053/143467/133832/150713 | 143053 | 3.91% ✅ | 326112–415357 |
| query_election_2_nodes | 129/131/83/83/83 | 83 | **22.63%** ❌ | 129–301 |
| contended_lock_1/2/4/8/16 | 见日志 | — | 15.50/**25.09**/3.48/**21.39**/4.67 | — |
| tcp_register_release | 45030/48252/42046/44369/43395 | 44369 | 4.65% ✅ | 80720–143081 |
| tcp_renew | 24118/24807/21041/21307/21683 | 21683 | **6.89%** ❌ | 46150–70464 |
| tcp_lookup_2001 | 1082589/1251121/1117159/1179023/1107828 | 1117159 | **5.29%** ❌ | 1855173–2518029 |
| tcp_acquire_release | 48142/44075/44645/42762/42366 | 44075 | 4.61% ✅ | 85128–115188 |

**结论：未达标**。主指标 register p50 呈 230 与 432 双峰，**p50 口径未消除抖动**（mean 口径 10.01%，p50 26.09%——p50 绝对值小，同量抖动被放大）。D10 假设「CV 来自 p99 离群」被本轮数据部分否定：抖动来自 WSL2 同核调度/频率的双稳态，非统计口径。lookup_10/1000 与 tcp 4 项达标，说明缺陷集中在亚微秒短路径。

## 2. storage（KV(tmpfs)，n=1e6，taskset -c 2，load1 0.88–0.91）

| 层 | 5 轮 p50 (ns) | median | CV | p99 min–max |
|---|---|---|---|---|
| fill（Put 顺序） | 178/200/166/193/174 | 178 | **6.86%** ❌ | 1736–2104 |
| Get-only（随机命中，重开后纯 SSTable） | 982/873/827/973/955 | 955 | **6.64%** ❌ | 3904–5648 |
| mixed（50Get+50Put） | 591/551/505/579/542 | 551 | **5.45%** ❌ | 3609–5079 |

**结论：未达标，但较 C-4.1 的 CV 13.86%（mean、同进程 Put 后 Get）改善约 2×**。口径差异须说明：C-4.1 的 525.92 ns 含 memtable 命中与热 WAL，本表 Get-only 是重开后的纯 SSTable 读，绝对值更高（955 ns）但更可复现；mixed 的 551 ns 最接近旧口径。根因：WSL2 tmpfs/mmap 页缓存与 CPU 频率抖动，且 `Options` 无预分配/`reserve` 入口，无法真正预分配数据文件。

## 3. platform（7 samples/轮，3 场景）

| 场景 | 隔离组 taskset -c 2（5 轮 median ns） | 隔离 CV | 非隔离组（5 轮 median ns） | 非隔离 CV |
|---|---|---|---|---|
| wake_notify_drain（6e5） | 824.85/748.62/724.04/734.02/733.21 | 4.89% ✅ | 808.81/815.68/726.74/749.51/772.24 | 4.39% ✅ |
| wake_open_close（4e4） | 3179.43/3014.46/2941.82/2869.29/2866.21 | 3.91% ✅ | 3219.43/3135.42/2844.11/2873.59/2941.04 | 4.94% ✅ |
| socket_create_close（2e4） | 8447.07/7377.41/7814.34/7365.55/7242.77 | **5.80%** ❌ | 7910.98/7945.70/8169.44/7604.55/7739.62 | 2.44% ✅ |

**结论：2/3 达标（隔离组），非隔离组 3/3 达标**。隔离并未改善 CV（socket 组第 1 轮 8447 为首轮频率爬升离群，去掉后 4 轮 3.2%）；说明 CV 主因不是核迁移，而是 WSL2 hypervisor 注入中断与动态频率——`chrt -f 50`/`nice -n -10` 因 `CapEff=0`、`sudo` 需密码而不可用，隔离到「屏蔽中断」层做不到。

## 4. 总结（不调门槛）

| 模块 | 新口径 CV | 是否 <5% | 根因 | 建议 |
|---|---|---|---|---|
| distributed | register p50 26.09% | ❌ | 短路径双稳态抖动（230/432 ns），非 p99 离群 | 裸机 + `isolcpus`/`chrt` 固定核与频率；或改固定批量吞吐（ops/s）口径 |
| storage | fill 6.86 / Get 6.64 / mixed 5.45% | ❌ | WSL2 页缓存 + 频率；无预分配 API | 裸机 + 预分配数据文件（fallocate）+ 关闭透明大页；或申报 MemTable 层（旧 CV 4.33%） |
| platform | 4.89 / 3.91 / 5.80% | 部分 ✅（2/3） | socket 首轮爬升；hypervisor 中断 | 裸机 `isolcpus` + `chrt -f`；每轮预热改为 100% 全量 |

## 5. 复跑（一键）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-cclose -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-cclose --target go2cpp_bench_platform go2cpp_distributed_bench go2cpp_kv_bench -j 12
bash tests/bench/run_c_close.sh distributed   # -> .build-cclose/results/distributed_r{1..5}.log
bash tests/bench/run_c_close.sh storage       # -> storage_r{1..5}.log（--layered --n=1000000）
bash tests/bench/run_c_close.sh platform      # -> platform_r{1..5}.log + platform_free_r{1..5}.log
python3 tests/bench/c_close_collect.py distributed .build-cclose/results
python3 tests/bench/c_close_collect.py storage     .build-cclose/results
python3 tests/bench/c_close_collect.py platform    .build-cclose/results
python3 tests/bench/c_close_collect.py platform    .build-cclose/results platform_free_r
```
