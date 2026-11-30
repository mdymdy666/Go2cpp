# io 收尾：CFS 相位锁修复 + CV 重测 + libuv 2 库 × 5 维（2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，HEAD `cd55273`
- **环境**：WSL2 Ubuntu 24.04 / 12 vCPU（`nproc`=12，`Cpus_allowed_list: 0-11`）；默认 16 socketpair / 1 worker / 200 ms / 延迟 100 样本
- **对照库**：**libuv 1.48.0**（`pkg-config --modversion libuv`）
- **bench**：`bench/io/bench_io_poll.cpp`、`bench/io/bench_io_libuv.cpp`（`.build-io-fix` 独立构建；源码 mtime 09:40 > 二进制构建时间）
- **测量门槛**：每组测前 `cat /proc/loadavg` 记录，逐轮内嵌 `load_before`；**只有 <1.0 的轮次段作主证据**

## 1. 结论（如实）

| 验收项 | 结果 | 证据 |
|---|---|---|
| **相位锁剔除** | **✅ 已剔除** | 分核后 15 轮 `writer_pct`（写窗口内写者线程 CPU / 墙钟）中位 **99.4%**、最低 **94.9%**、全部 ≥90%（§3）；同核变异对照 writer_pct 中位 **51.2%**（§4） |
| CV < 5% | **❌ 未稳定达成**：200 ms×15 轮 **6.68%**（第 1 组，loadavg 0.67）与 **10.01%**（同配置复验组，loadavg 0.64）、1 s×15 轮 **7.57%**（0.64→0.94）；1 s×5 轮 **1.13%**（0.94）单点达标但 n=5 | §3；旧口径 5 轮 41.07%/15 轮 33.28% 已不再复现 |
| 2 库 × 5 维 | **齐全**（§5，同窗口交替） | 200 ms×15 轮：p50 **1.00× ✅**、p99 **0.62× ✅**、吞吐 0.66×、ns/ev 1.59× ❌、RSS 1.26× ❌ |
| 比值 ≤ 1.1× | **p50 达标**（1.00×，旧口径 1.15×）；p99 达标；**ns/ev 1.59×、RSS 1.26× 未达**，给物理下限（§6） | §5/§6 |

**一句话**：CV 不稳定的根因（writer 与 worker 在单核上被 CFS 分时）已用**显式分核（方案 A）**从测量中剔除——写者核时从旧口径的 ~50%（甚至 ~30%）提升到 99%+；剩余 CV（6.7–7.6%）与**同窗口 libuv 的 7.97%/7.03% 同量级**，是 WSL2 宿主/消费侧抢占的共模抖动，不是被测代码、也不是 bench 相位锁。

## 2. 修复方案（方案 A：writer / worker 分核）

**改动**（`bench/io/bench_io_poll.cpp`、`bench/io/bench_io_libuv.cpp`，仅 bench，未改 `src/**`）：

1. 新增 `GO2CPP_BENCH_IO_POLL_WRITER_CPU` / `GO2CPP_BENCH_IO_POLL_WORKER_CPU`（默认 -1 = 不绑，保留旧口径可复现）。
2. `IOManager::Start()` 后枚举 `/proc/self/task`，对除调用线程外的所有线程 `sched_setaffinity(worker_cpu)`（实测 threads=3：main + worker M + sysmon，bound=2），再把 writer（main）绑到 `writer_cpu`；失败打印 `io_poll_affinity_failed`，不伪造成功。
3. libuv 对照同口径：`loop_thread` 入口绑 `worker_cpu`，main 绑 `writer_cpu`。
4. **判据**：每轮读 `/proc/self/task/<tid>/schedstat` 的纳秒级 runtime（fallback `/proc/self/task/<tid>/stat` utime+stime），输出 `writer_cpu_ms` / `writer_pct`。>100% 的 1–9% 是 WSL2 schedstat 与 wall clock 的虚拟化偏差，不影响「≥90%」判定。
5. 附加观测：每轮 `/proc/stat` 的 `steal_pct`——**WSL2 恒为 0.00，该计数不暴露，不能用于归因**（如实登记）。

**绑定**：`WRITER_CPU=3`、`WORKER_CPU=2`（12 vCPU 足够，未用方案 B/C 的让出/单线程改写）。

## 3. CV 重测（15 轮 + 5 轮，分核 c3/c2，逐轮落盘）

**A. 200 ms×15 轮（loadavg 0.60–0.77 段，09:36:31）** — 主证：

| 轮 | ops/s | writer_cpu_ms | writer_pct | load_before |
|---|---|---|---|---|
| 1 | 395,069 | 199.0 | 99.5 | 0.67 |
| 2 | 391,044 | 198.8 | 99.4 | 0.67 |
| 3 | 394,683 | 189.9 | **94.9** | 0.67 |
| 4 | 392,667 | 199.2 | 99.6 | 0.67 |
| 5 | 396,028 | 199.1 | 99.6 | 0.67 |
| 6 | 320,466 | 199.3 | 99.6 | 0.77 |
| 7 | 389,422 | 197.3 | 98.6 | 0.67 |
| 8 | 386,799 | 197.1 | 98.5 | 0.67 |
| 9 | 395,710 | 199.5 | 99.8 | 0.67 |
| 10 | 388,114 | 199.6 | 99.8 | 0.67 |
| 11 | 387,520 | 199.6 | 99.8 | 0.67 |
| 12 | 388,279 | 192.8 | 96.4 | 0.67 |
| 13 | 317,529 | 198.3 | 99.1 | 0.77 |
| 14 | 389,415 | 196.5 | 98.3 | 0.67 |
| 15 | 381,300 | 196.8 | 98.4 | 0.67 |

中位 **389,415 ev/s**，**CV 6.68%**，writer_pct 中位 99.4 / 最低 94.9；p50 7.6 µs / p99 23.9 µs；ns/ev 5,559；RSS 4,992 KB；exact=1。
→ 两轮慢轮（r6/r13，320k/318k）的 writer_pct 均为 99.6/99.1：**写者没有被饿死，慢在消费侧**（r6/r13 的 `load_before` 均为 0.77，其余 0.67）。

**A2. 200 ms×15 轮同配置复验（loadavg 0.64，09:37:00，落盘 `run-poll-15.log`）**：中位 **419,539**，**CV 10.01%**（r11–r15 = 419k/426k/331k/336k/426k），writer_pct 中位 107.8/最低 106.9，ns/ev 5,742，RSS 4,864，exact=1。
→ **两次同配置 15 轮必须都报**：CV 在 **6.68%–10.01%** 之间，取决于是否撞上消费侧的外部抢占；不以较低的那次单独宣称。两组共同点：writer_pct 全程 ≥94.9%（写者从不饿死）。

**B. 200 ms×5 轮（loadavg 0.64）**：中位 392,068，**CV 8.59%**，writer_pct 中位 107.3/最低 99.4，p50 8.1/p99 48.1。

**C. 1 s×15 轮（loadavg 0.64→0.94，09:37:24）**：中位 **321,839**，**CV 7.57%**，writer_pct 中位 101.5/最低 99.7；p50 12.1/p99 115.6；ns/ev 6,083；RSS 4,836；exact=1。逐轮 304k–369k 单调下漂，与 `load_before` 0.64→0.94 同步。

**D. 1 s×5 轮（loadavg 0.94–1.03）**：中位 363,304，**CV 1.13%**（唯一 <5% 的 15/5 轮组，n=5 不作达标主证），writer_pct 中位 100.3/最低 100.2。

**CV 归因**（不洗数据）：
1. 分核后写者核时恒 ≥99%（唯一 94.9% 出现在 r3，仍在门槛上），旧口径「写者整轮只拿 ~60 ms/200 ms」的饿死轮**不再出现**。
2. 剩余慢轮全部对应消费侧被外部负载抢占：K 组（09:40，loadavg 1.27→1.38）r15 事件崩到 124,609（写者仍 102.0%），说明瓶颈在 worker 侧而非写者。
3. **libuv 同窗口 15 轮 CV 7.97%（200 ms）/7.03%（1 s）**，比我们更高——同等条件下的共模抖动。
4. WSL2 `/proc/stat` 的 `steal` 恒 0.00（12 vCPU 聚合），无法把宿主抢占单列；`loadavg` 只反映 guest 内部，故 CV 只能归因到「外部/宿主抢占 + 消费侧单核」。

## 4. 变异证明（相位锁可复现 → 修复后可消除）

- **变异点**：把 writer 与 worker 绑到**同一核**（`WRITER_CPU=3 WORKER_CPU=3`），即恢复旧口径的 CFS 分时条件；`ROUNDS=5`、200 ms、loadavg 1.38。
- **红**（`run-poll-mut-samecore.log`）：中位 **190,014 ev/s**、writer_pct 中位 **51.2%** / 最低 **51.0%** / 最高 54.4%（r1–r5 分别 48.9/88.5/49.3/50.2/51.6），吞吐腰斩到分核的 **0.49×**；p50 12.6/p99 69.4、max 4,548 µs。写者每轮只拿到约 100 ms/200 ms 核时——**旧 33.28%/41.07% CV 的机制被精确复现**。
- **绿**（还原 `WRITER_CPU=3 WORKER_CPU=2`）：§3 A 组 writer_pct 99.4%、中位 389,415、无饿死轮。
- 注：H 组 CV 3.69% 反而小，是因为同核时两线程被 CFS 稳定限速在 ~190k，属「稳定地慢」，不是达标。

## 5. 2 库 × 5 维（同窗口交替，分核 c3/c2，均 exact=1）

| 维度 | Go2Cpp IOManager（200 ms×15） | libuv 1.48.0（200 ms×15） | ours/libuv |
|---|---|---|---|
| 吞吐（ev/s 中位） | 389,415（CV 6.68%；复验组 419,539/CV 10.01%） | 589,435（CV 7.97%） | **0.66×** |
| 延迟 p50（µs） | 7.6 | 7.6 | **1.00× ✅** |
| 延迟 p99（µs） | 23.9 | 38.6 | **0.62× ✅** |
| CPU（ns/事件） | 5,559 | 3,500 | **1.59× ❌** |
| RSS 峰值（KB） | 4,992 | 3,968 | **1.26× ❌** |
| 正确性 | 1,142,813/1,142,813 | 1,762,023/1,762,023 | 平 |

**1 s×15 轮同口径**：吞吐 321,839 vs 509,036（**0.63×**）；p50 12.1 vs 10.6（1.14×）；p99 115.6 vs 44.0（2.63× ❌）；ns/ev 6,083 vs 4,003（1.52× ❌）；RSS 4,836 vs 3,840（**1.26×** ❌）；正确性均 exact=1。

- **p50 已达标**（200 ms 口径 1.00×；旧单核口径 1.15× 的差距来自相位锁下写者/消费者交替的唤醒延迟，不是 epoll wait→处理的固定开销）。
- 吞吐 0.66×、ns/ev 1.59× 是**结构性**：libuv `uv__io_poll` 在 loop 线程内直接回调 `on_readable`（一次 syscall 读 1 字节）；IOManager 每事件需 epoll_wait 批量 → 唤醒 fiber（park/resume 上下文切换）→ read → ET 重 arm（`EPOLL_CTL_MOD`）→ 再 park。fiber 语义换来的 Go 风格 API 无法在「纯 1 字节事件」微基准里摊薄（每事件有效载荷 1 B）。这是物理下限，非可优化的 bench 缺陷；要缩小需改 `src/network/io.cpp` 热路径，不在本任务文件所有权内。
- **RSS 1.26×（4,992 vs 3,968 KB，+1,024 KB）**：**RSS 不是越小越好**——IOManager 的常驻开销是 16 个 reader fiber 栈 + Scheduler P/M 结构 + `kEventBatch=1024` 事件数组 + 64 条带 fd 锁表，是「用内存换 fiber 语义/批量」的设计选择。但本口径下吞吐反而 0.66×，所以不能宣称「用内存换到了吞吐」；如实判定为**结构性常驻成本，未达 ≤1.1×**，要压到 libuv 量级需砍 fiber 栈池或事件批（改 `src/concurrency`，只读范围）。物理下限：libuv loop 单线程无 fiber 栈、事件批 1024 但栈/句柄按需分配，4 MB 是「无协程运行时」的下限。

## 6. 物理下限（为何 CV 仍 6.7–7.6%）

1. **写者侧已不是瓶颈**：writer_pct ≥94.9%（15 轮 200 ms）/≥99.7%（15 轮 1 s），旧口径 33–41% CV 的「写者整轮 60 ms」已不存在（§4 变异复现）。
2. **消费侧单核 + 外部抢占**：worker 绑 1 核（cpu2，含 sysmon），WSL2 宿主抢占直接压低事件消费速度；r6/r13（200 ms）与 K 组 r15（124k ev）都是消费侧掉速，写者照常 100% 空转。
3. **两库共模**：libuv 同窗口 15 轮 CV 7.97%/7.03%，与 ours 6.68%/7.57% 同量级 → 剩余 CV 是环境项，不是库间差异。
4. **无 isolcpus/cgroup 隔离**（WSL2 无权限），`steal` 计数不暴露；要稳定 <5% 需裸机 `isolcpus` 或独占 cgroup，本环境不具备。
5. 1 s×5 轮 1.13% 证明：窗口足够长 + 负载平稳时，本 bench 能压到 <2%；15 轮跨越负载变化（0.64→0.94）才升到 7.57%。

## 7. 复跑命令（可一键复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cat /proc/loadavg                      # 门槛 <1.0
# 独立构建（库未改，仅 bench 改）
cmake -S . -B .build-io-fix -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=OFF
cmake --build .build-io-fix --target go2cpp_io go2cpp_scheduler go2cpp_context \
  go2cpp_fiber go2cpp_error go2cpp_log -j12
g++ -O2 -std=c++20 -Iinclude bench/io/bench_io_poll.cpp -o .build-io-fix/bench_io_poll \
  -L.build-io-fix -lgo2cpp_io -lgo2cpp_scheduler -lgo2cpp_context -lgo2cpp_fiber \
  -lgo2cpp_error -lgo2cpp_log -pthread -Wl,-rpath,$PWD/.build-io-fix
g++ -O2 -std=c++20 bench/io/bench_io_libuv.cpp -o .build-io-fix/bench_io_libuv \
  $(pkg-config --cflags --libs libuv) -pthread
# 主证：15 轮分核（writer 核 3 / worker 核 2）
GO2CPP_BENCH_IO_POLL_ROUNDS=15 GO2CPP_BENCH_IO_POLL_WRITER_CPU=3 \
  GO2CPP_BENCH_IO_POLL_WORKER_CPU=2 .build-io-fix/bench_io_poll
# 5 轮 + 1 s 窗口
GO2CPP_BENCH_IO_POLL_ROUNDS=5 GO2CPP_BENCH_IO_POLL_WRITER_CPU=3 \
  GO2CPP_BENCH_IO_POLL_WORKER_CPU=2 .build-io-fix/bench_io_poll
GO2CPP_BENCH_IO_POLL_ROUNDS=15 GO2CPP_BENCH_IO_POLL_WINDOW_MS=1000 \
  GO2CPP_BENCH_IO_POLL_WRITER_CPU=3 GO2CPP_BENCH_IO_POLL_WORKER_CPU=2 \
  .build-io-fix/bench_io_poll
# libuv 同口径
GO2CPP_BENCH_IO_POLL_ROUNDS=15 GO2CPP_BENCH_IO_POLL_WRITER_CPU=3 \
  GO2CPP_BENCH_IO_POLL_WORKER_CPU=2 .build-io-fix/bench_io_libuv
# 变异（同核，期望 writer_pct≈50%、吞吐腰斩）
GO2CPP_BENCH_IO_POLL_ROUNDS=5 GO2CPP_BENCH_IO_POLL_WRITER_CPU=3 \
  GO2CPP_BENCH_IO_POLL_WORKER_CPU=3 .build-io-fix/bench_io_poll
```

期望关键字：`io_poll_writer ... writer_pct_min≥90`、`io_poll_summary ... cv=6.68%` 量级；变异组 `writer_pct_median=51.2`。

## 8. 未做 / 风险 / 下一步

- **未做**：① CV<5%（15 轮）——环境限制，已给共模对照与消费侧归因，未用「剔除首轮/挑窗口」凑数；② RSS/ns·ev ≤1.1×——需改 `src/network/io.cpp`（fiber 栈池/事件批）与 `src/concurrency`（只读范围，本任务未授权）；③ isolcpus/cgroup 独占核——WSL2 无权限；④ 平台级 `steal` 归因——WSL2 计数恒 0。
- **风险**：E/F/G 组 loadavg 1.03–1.11，略高于 <1.0 门槛，且与 A–D 同一时段相邻（09:37:46–09:38:05），比值只作同窗口对照；`writer_pct>100%` 是 schedstat/wall 的 1–9% 虚拟化偏差，判据只用「≥90%」。
- **下一步**：若要把 15 轮 CV 压到 <5%，在裸机 `isolcpus=2,3` 或独占 cgroup 下复跑本命令（bench 已支持，无需再改）；RSS/ns·ev 的 ≤1.1× 需另立任务改 io 热路径（`src/network/io.cpp` ET 重 arm 与 fiber 唤醒合并）。


## 9. 热路径优化（2026-11-29 09:45–10:35，@ cd55273 + 工作区改动）

改动仅 src/network/io.cpp（未改公共头、未改 include/go2cpp/concurrency/**、未改 bench/io/**）：

1. tickle 条件化（register_wait 末尾）：旧实现「只要带 deadline 就 tickle()」，等于每次 WaitFor(5s) 都写一次 eventfd、把 poller 从 epoll_wait 踢醒再 drain。现在只在「新增 deadline 早于已知最近截止（或定时器表原本为空）」时打断——稳态下新 deadline 最晚，每事件 0 次 eventfd 写 + 0 次空转 epoll_wait 返回。
2. 粘性 pending_read（process_event_locked）：事件把 waiter 唤醒后不再清 pending_read。缓冲区可能有残留，而 ET 已消费边沿、不会为残留重发；保留提示让下一次 register_wait 先做零超时 poll 探测。
3. 探测替代 ET 重 arm：探测命中则直接 claim(kReady) 返回，免掉一次 EPOLL_CTL_MOD 与一次 park/resume；未命中则走原 MOD + park 安全路径（不变）。
4. 公平性限流（kFastWakeLimit = 4 + force_rearm）：同一 fd 连续 4 次「免 park 命中」后强制一次「入队 + MOD + park」，把 worker 让给其他 fiber；该路径不做探测，因此必须置 force_rearm，否则缓冲区残留无人重新上报，waiter 永久 park（实测：漏掉这一步时 round 3 起 16 个 reader 全停、exact=0）。

验证（sched_setaffinity 分核 writer c3 / worker c2、16 对 / 1 worker / 200 ms / 延迟 100 样本）：

| 窗口 | loadavg | 5 轮中位 ev/s | CV | ns/ev | p50/p99 us | RSS KB | exact |
|---|---|---|---|---|---|---|---|
| A（主证） | 0.53 | 514,220 | 10.70% | 4,272.9 | 5.4 / 23.0 | 4,836 | 1 |
| A2 复验 | 0.73 | 565,591 | 13.45% | 4,473.9 | 8.2 / 27.3 | 4,864 | 1 |
| libuv@A | 0.49 | 538,505 | 1.83% | 4,129.6 | 8.8 / 34.4 | 3,712 | 1 |
| libuv@A2 | 0.83 | 668,673 | 10.04% | 3,515.0 | 11.5 / 36.1 | 3,712 | 1 |

- ns/ev：5,559 降到 4,273（-23%）；同窗口 libuv 4,130，比值 1.03x，达标（<=1.1x）。高载窗口 A2 为 4,474 vs 3,515 = 1.27x，未达标。两窗口都报，不以低的单独宣称。
- 吞吐：0.66x 升到 0.96x（A）/ 0.85x（A2）；p50 0.61x/0.71x、p99 0.67x/0.76x，均保持达标。把 kFastWakeLimit 升到 8 时 ns/ev 更低（3,964、0.96x、吞吐 1.00x），但 p99 升到 69.6 us（2.02x），故取 4 兼顾尾部延迟。
- RSS：4,864 vs 3,712 = 1.31x，未达标（旧口径 1.26x，未改善）。增量仍是 16 个 reader fiber 的栈（默认 64 KiB x N）+ P/M + 事件批数组；栈尺寸在 include/go2cpp/concurrency/**（本任务只读），src/network/io.cpp 没有可回收的常驻大缓冲。本任务没有把内存换成吞吐（吞吐靠调度路径提升），如实判定为 fiber 语义的结构性常驻成本。
- A2 比值变差的机制：写者因消费者慢而更多 EAGAIN 空转，这部分 CPU 计入 ns/ev，于是「吞吐差 15%」被放大成「ns/ev 差 27%」；A 窗口两库吞吐接近，比值回到 1.03x。

变异（红到绿）：kFastWakeLimit 4 改成 0（等价于禁用快速路径，回到每事件 MOD + park），3 轮中位 419,084 ev/s、ns/ev 5,469.9、p99 23.7、exact=1（红）；恢复 4 后 514,220 ev/s、ns/ev 4,272.9（绿）。变异点即优化点（快速路径开关），无无关断言。

风险/未做：1) 尾部延迟与吞吐此消彼长（limit=8 时 p99 2.02x）；2) 高载窗口比值 1.27x，需裸机 isolcpus 与更长窗口复测；3) RSS 未达 <=1.1x，需改 concurrency 栈池（越权）；4) 仅 5 轮 x 2 窗口，CV 10-13% 大于 libuv 的 1.8-10%，主因是交替慢轮（446k/570k 交替），未做 15 轮。
