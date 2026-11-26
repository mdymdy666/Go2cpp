# Go2Cpp 分平台性能基线

> 本目录是**性能基线**的唯一入口。三份文件分工：
>
> | 文件 | 内容 | 状态 |
> |---|---|---|
> | `README.md`（本文件） | 为什么分平台 / 测量协议 / 模块索引 / 全部可跑基准清单 | 有效 |
> | [`linux.md`](linux.md) | Linux（WSL2）实测：环境、5 轮原始值、中位/std/CV、`#44` 重测 | **实测** |
> | [`windows.md`](windows.md) | Windows：**无真机**，只有测量方法 + 预期差异点 | **待测（0 个数字）** |
>
> **时效（2026-11-26 复核）**：本文为测量协议与索引，不含实测数字，数据日期 / HEAD / 轮数不适用；下游 `linux.md` 为 2026-11-10 / HEAD `daf210c` 批次，`VS-INDUSTRY.md` 同批但 HEAD 未记录；均未在当前 HEAD `e1a3777` 复测，仅历史参考。

---

## 1. 为什么分平台

**绝对性能数字不能跨平台比较。** 同一份源码、同一个优化级别，Windows 与 Linux
在下面这些层面不是同一台机器：

| 层面 | Linux | Windows | 为什么影响数字 |
|---|---|---|---|
| IO 多路复用 | `epoll`（就绪通知） | IOCP（完成通知） | 每事件系统调用次数、缓冲区别名/拷贝策略不同 |
| 文件 IO | `O_DIRECT`（对齐块设备） | `FILE_FLAG_NO_BUFFERING`（对齐卷扇区） | 对齐失败路径与缓存行为不同 |
| 虚拟内存 | `mmap`（overcommit，首次触碰分配） | `VirtualAlloc`（`MEM_COMMIT` 即计费） | 分配延迟与失败时机不同 |
| 分配器 | glibc `malloc`（tcache/arena） | `HeapAlloc`（LFH） | 小对象分配、Arena 扩容的绝对 ns 不同 |
| 线程/协程 | `clone` + 自研 fiber 切换 | `CreateThread` + `SwitchToFiber` | 创建/切换成本不同 |
| 定时器 | `timerfd`/`clock_nanosleep`（slack 50 µs） | `CreateWaitableTimerEx`（高精度需 1803+） | 定时类基准的对齐误差不同 |

因此本目录的**唯一合法口径**是：

1. **同平台前后对比**（改动前 vs 改动后，同一台机器、同一窗口）；
2. **相对基线的倍率**（有对照组的模块，报对照组/被测组的比值，不报绝对吞吐）；
3. **Windows 数字只与 Windows 数字比**，禁止拿 `linux.md` 的 ns 当 Windows 结论。

> 反例（本仓库真实教训）：`#44` 曾报「`Json` 析构 +44%」，复测是 +25%——差异全部
> 来自「未绑核 / 单次测量 / 不同窗口」，不是代码变化。见 `linux.md` §5。

---

## 2. 测量协议（强制，四条）

依据 `C:\Users\m\.dsh\PROJECT_RULES.md` §8「基准设计」：

1. **单样本运行时间必须落在 100 ms – 1 s**。
   - **为什么下界**：< 100 ms 时计时器分辨率、调度抖动、缓存预热无法被摊薄；
     同环境同代码连跑 5 轮可差 2 倍（实测：bufio 5 MiB 窗口 0.05 s → CV 25%）。
   - **为什么上界**：单轮过长会挤占巡检窗口，也更容易被长任务干扰。
   - **不够就循环 N 次**：先估吞吐反推数据量（1 GB/s → 100 MB ≈ 100 ms），
     或在基准内用自适应迭代数（本仓库 `perf_uncovered/*` 的 `RunAdaptive`
     就是从 n0 起按实测吞吐外推，直到单次 ≥ 150 ms）。
2. **同一环境连续 5 轮，CV < 5% 才算稳定**。
   - 统计口径（本目录统一）：
     - 中位 = 5 个 `ns_per_op` 的中位数；
     - std = **样本标准差**（分母 `n−1`）；
     - **CV = std / mean × 100%**（分母是算术均值，不是中位）；
     - 原始 5 轮数值必须逐轮列出，不许只写中位。
3. **CV > 20% 说明基准不合格，必须改基准**（加数据量 / 加轮次 / 换测量点），
   **不允许靠反复重跑碰运气**；5% ≤ CV < 20% 必须在报告里写明「未达标 + 原因」。
4. **绑核 + 低负载门禁**：
   - `taskset -c <idle_core>`；选核依据：两次读 `/proc/stat` 取 idle 增量最大的核；
   - **`load1 < 1.0` 才开跑**（`cat /proc/loadavg`）；门禁不满足就等，
     不许「先跑一遍看看」；
   - 每轮记录一次 `loadavg`，写进 `linux.md` 的每轮表。

补充：**有对照组的模块优先报倍率**（例如 `#44` 的 base vs `~Json() = default`），
倍率天然抵消机器差异，比绝对 ns 更可迁移。

---

## 3. 目录与产物

```
docs/perf/
├── README.md      # 本文件：口径 + 索引 + 清单
├── linux.md       # Linux 实测（WSL2）
└── windows.md     # Windows 待测（无数字）
```

基线**不写进仓库的构建产物**：基准二进制与原始日志落在 `/tmp/perf/`
（`/tmp/perf/bin/*`、`/tmp/perf/results/*.log`），仓库内只保留本文档三份。
构建使用**独立目录** `.build-perf/`，不与任何其他 agent 的 `.build-*` 共用。

---

## 4. 模块索引

> 「数据」列指向具体表格；数字**只在** `linux.md` / `windows.md` 里出现，本表不复制，
> 避免两处不一致。

| 模块 | 可执行 | 主指标 | Linux | Windows |
|---|---|---|---|---|
| json | `bench_json` | `json_deserialize` / `json_serialize` ns/op | `linux.md` §4.1（5 轮 + CV） | `windows.md` §9 #1（待测） |
| io | `bench_io` | `io_manager_task` ns/op | `linux.md` §4.2 | 待测 |
| relay | `bench_relay` | `relay_hub_rw` ns/op | `linux.md` §4.3 | 待测 |
| metrics | `bench_metrics` | `metrics_counter_inc` / `gauge_add` / `gauge_set` ns/op | `linux.md` §4.4 | 待测 |
| config | `bench_config` | `config_parse_10k` / `config_get` ns/op | `linux.md` §4.5 | 待测 |
| arena（memory） | `bench_arena` | `arena_allocate64` ns/op | `linux.md` §4.6 | 待测 |
| json 析构（`#44`） | `bench44_base` / `bench44_ctrl` | `json_dtor_*` ns/op + 倍率 | `linux.md` §5 | 待测（必须单测） |
| 压缩/CRC | `go2cpp_bench_gzip_crc` | 解压 MB/s、CRC GB/s、对拍 | 未纳入（见 §7） | 待测 |
| bufio | `go2cpp_bufio_batch_bench` | msg/s、p50/p99/p999、syscalls/msg | 未纳入（见 §7） | 待测 |
| channel | `go2cpp_channel_vs_queue_benchmark` | msg/s、ping-pong µs | 未纳入（见 §7） | 待测 |
| 网络批量 | `bench_net_batch` | syscall/msg、吞吐、p99 | 未纳入（见 §7） | 待测 |

---

## 5. 全部能独立跑的 benchmark（可执行文件名）

「独立跑」= 自带 `main`、不依赖外部进程/服务、一条命令能出数。按构建方式分四类。

### 5.1 CMake 注册为 ctest 的 13 个（`-DGO2CPP_BUILD_BENCHMARKS=ON`）

源文件在 `tests/bench/`，目标名 `go2cpp_bench_<name>`：

| 可执行 | 源文件 | 测什么 |
|---|---|---|
| `go2cpp_bench_gzip_crc` | `bench_gzip_crc.cpp` | gzip 解压 MB/s（对拍 zlib）+ CRC 正确性 |
| `go2cpp_bench_fiber_thread_switch` | `fiber_vs_thread_switch.cpp` | fiber vs 线程切换 ns |
| `go2cpp_bench_sleep_nanos` | `p0b_sleep_nanos_concurrent_test.cpp` | 并发 sleep 精度 |
| `go2cpp_bench_perf_json` | `perf_uncovered/bench_json.cpp` | JSON 序列化/反序列化 |
| `go2cpp_bench_perf_error` | `perf_uncovered/bench_error.cpp` | 错误构造/格式化/包装 |
| `go2cpp_bench_perf_resilience` | `perf_uncovered/bench_resilience.cpp` | 熔断/限流判定 |
| `go2cpp_bench_perf_trace` | `perf_uncovered/bench_trace.cpp` | span 创建/派生/编码 |
| `go2cpp_bench_perf_metrics` | `perf_uncovered/bench_metrics.cpp` | counter/gauge 原子操作 |
| `go2cpp_bench_perf_config` | `perf_uncovered/bench_config.cpp` | INI 1e4 键解析/查找 |
| `go2cpp_bench_perf_log` | `perf_uncovered/bench_log.cpp` | 日志管线（过滤+格式化） |
| `go2cpp_bench_perf_io` | `perf_uncovered/bench_io.cpp` | IOManager 事件循环 |
| `go2cpp_bench_perf_relay` | `perf_uncovered/bench_relay.cpp` | Hub 注册/查找/注销 |
| `go2cpp_bench_perf_hook` | `perf_uncovered/bench_hook.cpp` | `read(2)` hook 开销（需 `LD_PRELOAD` 对照） |

### 5.2 `-DGO2CPP_BUILD_BENCHMARKS=ON` 下的 `benchmarks/` 目标（16 个）

| 可执行 | 源文件 | 备注 |
|---|---|---|
| `go2cpp_channel_vs_queue_benchmark` | `channel_vs_queue_benchmark.cpp` | ContextChannel vs 有界队列 vs 惊群写法 |
| `go2cpp_debug_observer_benchmark` | `debug_observer_overhead_benchmark.cpp` | 调试观察者开销 |
| `go2cpp_debug_lock_selector_benchmark` | `debug_lock_selector_overhead_benchmark.cpp` | 调试锁选择 |
| `go2cpp_debug_event_collector_benchmark` | `debug_event_collector_benchmark.cpp` | 事件采集 |
| `go2cpp_parking_condition_benchmark` | `parking_condition_benchmark.cpp` | parking 条件变量 |
| `go2cpp_sync_mutex_contention_benchmark` | `sync_mutex_contention_benchmark.cpp` | `sync::Mutex` 争用 |
| `go2cpp_futex_mutex_contention_benchmark` | `futex_mutex_contention_benchmark.cpp` | `FutexMutex` 争用 |
| `go2cpp_lock_overhead_matrix_benchmark` | `lock_overhead_matrix_benchmark.cpp` | 临界区长度 × 线程数矩阵 |
| `go2cpp_futex_mutex_fiber_benchmark` | `futex_mutex_fiber_benchmark.cpp` | GMP 下线程级 vs 协程级锁 |
| `go2cpp_timer_task_benchmark` | `timer_task_benchmark.cpp` | 定时任务精度/抖动 |
| `go2cpp_gmp_compute_benchmark` | `gmp_compute_benchmark.cpp` | GMP 计算 |
| `go2cpp_fiber_stack_probe` | `fiber_stack_probe.cpp` | fiber 栈占用探针 |
| `go2cpp_spin_mutex_benchmark` | `spin_mutex_benchmark.cpp` | SpinMutex vs Mutex vs std::mutex |
| `go2cpp_io_epoll_fair_benchmark` | `io_epoll_fair_benchmark.cpp` | **仅 Linux** |
| `go2cpp_mixed_random_benchmark` | `mixed_random_benchmark.cpp` | **仅 Linux** |
| `go2cpp_gmp_vs_thread_epoll_benchmark` | `gmp_vs_thread_epoll_benchmark.cpp` | **仅 Linux**（fork 子进程） |

### 5.3 默认构建就产出（`GO2CPP_BUILD_TESTS=ON`，默认）

| 可执行 | 源文件 | 备注 |
|---|---|---|
| `bench_net_batch` | `tests/network/bench_net_batch.cpp` | 批量 `recvmmsg/sendmmsg` + `sendfile`；不注册 ctest |
| `go2cpp_bufio_batch_bench` | `tests/bufio/bench_bufio_batch.cpp` | bufio 批量 flush（TCP loopback）；不注册 ctest |
| `go2cpp_fast_channel_bench` | `tests/concurrency/bench_fast_channel.cpp` | Channel（原 FastChannel）数据面；不注册 ctest |

### 5.4 手工编译（不进 CMake 或需额外源文件）

| 可执行 | 源文件 | 编译要点 |
|---|---|---|
| `bench_arena` | `tests/bench/perf_uncovered/bench_arena.cpp` | 必须同时编 `src/storage/arena.cpp` |
| `bench_orm` | `tests/bench/perf_uncovered/bench_orm.cpp` | 必须同时编 `src/storage/db.cpp`、`src/storage/orm.cpp`，链接 `sqlite3` |
| `bench_crc32_hw` | `tests/hash/bench_crc32_hw.cpp` | 必须同时编 `src/hash/crc32.cpp`、`src/hash/hash.cpp`，链接 `-lz`（zlib 作 oracle） |
| `bench_tools_industry` | `tests/bench/bench_tools_industry.cpp` | 依赖 protobuf 生成代码（`tests/bench/gen/`） |
| `bench_reflect_stage` | `tests/bench/bench_reflect_stage.cpp` | 依赖 `tools_bench.pb.h` |

### 5.5 `benchmarks/` 里没有 CMake 目标、需手工/外部驱动的

| 源文件 | 为什么不能一键跑 |
|---|---|
| `audit_concurrency_benchmark.cpp` | 无 CMake 目标（审计用一次性基准） |
| `coost_echo_server.cpp` + `go_echo_server.go` + `fair_bench.py` | 需要**两个进程**（服务端 + 客户端）以及 Go/coost 环境 |
| `gmp_vs_epoll_fair_benchmark.cpp` | 无 CMake 目标；需要外部驱动脚本做公平对照 |
| `io_coost_fair_benchmark.cpp` | 同上（coost 对照） |

### 5.6 `tests/bench/` 里需要外部脚本组织的（不能单进程一轮跑完）

| 源文件 | 为什么 |
|---|---|
| `concurrency_baseline.cpp` | 多进程/多配置对照（`run_concurrency_baseline.sh`） |
| `debug_overhead.cpp` | 多配置对照（`run_debug_overhead.sh`） |
| `fiber_vs_thread_memory.cpp` | 需外部脚本采内存（`run_memory_bench.sh`） |
| `channel_thread_mixed_retry.cpp` | 需外部脚本（`run_channel_thread_mixed_retry.sh`） |
| `persistence_bench.cpp` | 需外部脚本（`run_persistence_bench.sh`） |
| `ops_bench.cpp` | **当前编译不过**：源码仍调用已改名的 `File::WriteV`/`Statx`（`cmake/Go2CppTests.cmake` 注释有记录），改名修复后可注册 |

---

## 6. 复现命令（Linux）

```bash
# 1) 独立构建目录（勿复用他人 .build-*）
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-perf -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=OFF -DGO2CPP_BUILD_EXAMPLES=OFF
cmake --build .build-perf -j"$(nproc)" --target go2cpp_error go2cpp_json \
      go2cpp_io go2cpp_scheduler go2cpp_fiber go2cpp_context go2cpp_sync \
      go2cpp_relay go2cpp_metrics

# 2) 编译 6 个基准（产物落 /tmp/perf/bin，不进仓库）
#    命令见 tests/bench/perf_uncovered/README.md，逐模块 -l 列表见 §4

# 3) 门禁 + 绑核 + 5 轮（linux.md 的原始数据就是这么来的）
cat /proc/loadavg        # 必须 load1 < 1.0
taskset -c <idle_core> /tmp/perf/bin/bench_json
```

`bench_json` 需要**额外链接 `go2cpp_json`**（`tests/bench/perf_uncovered/README.md`
只写了 `-lgo2cpp_error`，实测会缺 `json::detail::Scanner::*` 符号）——这是本次
实测发现的文档偏差，已在 `linux.md` 记录。

---

## 7. 本次没有纳入基线的基准（如实列出）

| 基准 | 原因 | 需要怎么改 |
|---|---|---|
| `go2cpp_bufio_batch_bench` | 单次运行串行跑 36 个 case（3 尺寸 × 12 配置），部分 case 单样本 **< 100 ms**（batch 路径吞吐高）；整轮数分钟，无法按 5 轮协议取样 | 拆成「单 case + 参数化」的独立可执行，或对高吞吐 case 加 `repeat` 直到 ≥ 100 ms |
| `go2cpp_channel_vs_queue_benchmark` | SPSC 50000 个 int 约几 ms、ping-pong 10000 次往返也 < 100 ms；程序输出 min/median/max，不是单样本 | 同上：参数化消息数，使单样本 ≥ 100 ms |
| `bench_crc32_hw` | 硬件路径 256 MiB/样本约几十 ms（< 100 ms）；且程序内含 1e7 数据正确性校验（数秒），与基准混在一起 | 把「表驱动路径」作为被测（样本 ~200 ms），或把 `iterations` 参数化 |
| `bench_net_batch` | 需要真实 TCP/UDP 对端 + 内核参数（`SO_RCVBUF` 等），换机器即不可比 | 固定对端脚本 + 记录内核参数；本机未做 |
| `go2cpp_debug_*_benchmark` | 测的是「debug 开关的倍率」，已有专门报告 | 后续补倍率表即可 |

**结论**：这 5 类不是「跑不动」，而是**不满足协议第 1 条（100 ms 窗口）**或
**需要外部驱动**。按 §2 第 3 条，**先改基准，不许拿噪声当基线**。

---

## 8. 已知限制

1. 本目录的 Linux 数据来自 **WSL2（虚拟化）**，不是裸金属：宿主（Windows）的
   其他负载会通过 vCPU 抢占影响 `loadavg` 与尾延迟；因此每轮都记录了 loadavg。
2. `bench_io` 测的是 **IOManager 空任务提交→执行→完成**，**不含真实 fd 等待**，
   不能当网络吞吐用。
3. 绝对 ns 只对**同一台机器、同一构建目录**有效；升级编译器/内核/库后必须重测。
4. Windows 侧**全部待测**，见 `windows.md`。
