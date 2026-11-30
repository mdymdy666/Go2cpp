# concurrency 模块 A3 性能基准报告（2026-11-12）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **基准构建时 HEAD**：`83b8fba`；采集结束仓库前进到 `93cb009`（platform A3 文档提交）。
  `git diff --stat 83b8fba -- src/concurrency include/go2cpp/concurrency include/go2cpp/channel.hpp include/go2cpp/fiber.hpp include/go2cpp/sync.hpp` 为空，并发实现未变。
- **构建**：独立目录 `.build-a3-conc`，`-DCMAKE_BUILD_TYPE=Release`（`-O3 -DNDEBUG`），默认共享库
- **对象**：自行编写的基准（`/tmp/a3conc/bench_concurrency.cpp`），只读包含项目头文件并链接 `.build-a3-conc` 的库；
  Go 对照为 `/tmp/a3conc/bench_go_channel.go`
- **范围**：只跑基准与测量，**未改动任何实现、测试或构建文件**；唯一写入的项目文件是本报告

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | C++ 150 轮 **106.20–155.27 ms**；Go 75 轮 106.92–149.84 ms | **达标** |
| 5 轮中位 + CV | CV < 5% | 6 场景 × 5 批，**30/30 批内 CV < 5%**（0.47–3.22%） | **达标** |
| channel 有缓冲 send/recv | ≤ 工业 ×1.1 | **36.802 ns/op**，Go 标准 channel **16.174** → **2.275×** | **未达标** |
| channel 无缓冲 1P1C 会合 | ≤ 工业 ×1.1 | **4,613.81 ns/op**，Go **80.302** → **57.46×** | **未达标** |
| mutex lock/unlock | ≤ 工业 ×1.1 | **3.261 ns/op**，`std::mutex` **3.822** → **0.853×** | **达标** |
| fiber spawn/join | ≤ 工业 ×1.1 | **115.51 ns/op**，Go goroutine **633.69** → **0.182×** | **达标**（参考口径） |
| 跨批稳定性 | 5 轮中位 + CV | fiber 合并 25 轮 CV **5.18%**（批内 0.93–1.67%） | **边缘未达标** |
| RSS / 数据量 | ≤ 1.5 | 峰值 RSS **5,248 KB**；100 万 int = 4,096 KB → **1.28** | **达标** |
| 指令数 | 记录 | 并发 5 个静态库合计 **96,268** 条；channel 往返 **352.01 条/op** | 已记录（口径见 §5.2） |

**一句话**：mutex 与 fiber 明显优于工业对照（0.85× / 0.18×），但 **channel 有缓冲往返是有量级意义的落后（2.28×）、
无缓冲 1P1C 会合落后近 57 倍**；RSS、窗口、批内 CV 全部达标。项目不存在 `libgo2cpp_concurrency.a`，
指令数按 5 个拆分库汇总统计并如实标注口径偏差。

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（12 vCPU） |
| 内核 | 6.6.87.2-microsoft-standard-WSL2 |
| 编译器 | g++ 13.3.0 / CMake 3.28.3 |
| Go | go1.27.1 linux/amd64（仅用于工业对照） |
| 绑核 | `taskset -c 2` |
| 频率控制 | WSL2 无 `cpufreq`，**无法锁频** |
| 低负载门禁 | loadavg(1m) **0.70–1.06**，`procs_running` = 1（采集时） |

> **采集窗口说明**：首次采集（15:2x）时另一并行 agent 正在跑 `bench_platform_a3`（绑核 5），
> loadavg 3.57–6.21，第 5 批 channel 出现 57.7/69.0 ns 的干扰轮（批内 CV 28.9%）。该批数据**已整批作废**，
> 报告只使用低负载窗口（15:28–15:32）重采的 5 批 × 5 轮数据。

## 2. 命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-conc -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-conc --target go2cpp_channel go2cpp_fiber go2cpp_sync \
    go2cpp_context go2cpp_scheduler -j8

# 基准源码在 /tmp/a3conc（不属于仓库）；编译：
g++ -O3 -DNDEBUG -std=c++17 -I/UserData/CodexWorkSpace/Go2cpp/include \
    /tmp/a3conc/bench_concurrency.cpp \
    -L/UserData/CodexWorkSpace/Go2cpp/.build-a3-conc \
    -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-a3-conc \
    -lgo2cpp_channel -lgo2cpp_fiber -lgo2cpp_scheduler -lgo2cpp_sync \
    -lgo2cpp_context -lgo2cpp_log -lgo2cpp_error -pthread \
    -o /tmp/a3conc/bench_concurrency

# 5 批 × 每批 5 轮（低负载门禁：loadavg<1.0 且 procs_running<=2）
bash /tmp/a3conc/run_cpp_lowload.sh     # → /tmp/a3conc-cpp2.log

# 峰值 RSS
/usr/bin/time -v taskset -c 2 /tmp/a3conc/bench_concurrency 5

# Go 对照（同窗口 5 批 × 5 轮）
bash /tmp/a3conc/run_go_lowload.sh      # → /tmp/a3conc-go2.log

# 指令数：静态重配（发生在所有计时之后，不影响已测数据）
cmake -B .build-a3-conc-static -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF
cmake --build .build-a3-conc-static --target go2cpp_channel go2cpp_fiber \
    go2cpp_sync go2cpp_context go2cpp_scheduler -j8
objdump -d .build-a3-conc-static/libgo2cpp_channel.a | grep -c '^ '
```

> 任务给的 `cmake --build .build-a3-conc -j8` 会拉起整个项目全部模块（platform/network/media/tunnel/…），
> 与并发基准无关且耗时数十分钟；实际按**目标**构建并发 5 个库，配置命令与任务给定的一致。

## 3. 场景定义与样本窗口

| 场景 | 操作定义 | 每轮迭代数 | 说明 |
|---|---|---|---|
| `channel_buffered_roundtrip` | `Channel<int>(1024)` 单线程 `Send(i)` + `Recv()` 往返，记 1 op | **4,000,000** | 任务基线 100 万次的 4 倍 |
| `channel_unbuffered_pingpong` | `Channel<int>(0)` 1P1C 双线程会合，记 1 op | **30,000** | 100 万次需 ~17.5 s，超出 0.1–1 s 窗口，故降采样并标为附加场景 |
| `mutex_lock_unlock` | `go2cpp::sync::Mutex` 无竞争 `Lock()` + `Unlock()`，记 1 op | 37,000,000–39,000,000 | 100 万次仅 ~3.3 ms，按窗口放大 |
| `fiber_spawn_join` | `Fiber f([]{}, 4096)` 构造 + `resume()` 至完成 + 析构（join），记 1 op | 1,000,000–1,200,000 | 任务基线 10 万次的 10–12 倍 |
| `std_mutex_lock_unlock` | `std::mutex` 无竞争 lock+unlock（工业对照） | 28,000,000–32,000,000 | 与 mutex 场景同循环 |
| `cv_queue_roundtrip` | 双条件变量有界队列（cap=1024）单线程 push+pop（Go 1.4 channel 的 C++ 近似） | 10,000,000 | 工业对照 |
| `go_channel_buffered_roundtrip` | Go `chan int`(1024) 单 goroutine `ch<-i; <-ch` | 7,000,000–8,000,000 | Go 1.27 标准 channel |
| `go_channel_unbuffered_pingpong` | Go 无缓冲 chan 2 goroutine 会合 | 1,500,000–1,600,000 | 同上 |
| `go_goroutine_spawn_join` | `go func(){wg.Done()}()` + `wg.Wait()` | 200,000 | fiber 的工业参考 |

- 每次 `Send`/`Recv` 都断言 `status == kReady`，任何丢值/关闭都会 `abort`；150 轮全部退出码 0、`SINK` 非零。
- 预热 + 校准后按「单轮 ≥ 120 ms」自适应选择迭代数（任务基线的整数倍），窗口实测 106.20–155.27 ms。

## 4. 5 批原始值与统计（ns/op）

### 4.1 Go2cpp（低负载窗口，每批 5 轮取中位）

| 场景 | B1 | B2 | B3 | B4 | B5 | 合并中位 | 合并均值 | 合并 CV% |
|---|---|---|---|---|---|---|---|---|
| channel_buffered_roundtrip | 36.42 | 36.94 | 36.84 | 35.73 | 36.80 | **36.802** | 36.726 | **2.15** |
| channel_unbuffered_pingpong | 4645.28 | 4707.30 | 4561.10 | 4578.22 | 4606.56 | **4613.810** | 4651.481 | **2.19** |
| mutex_lock_unlock | 3.20 | 3.31 | 3.31 | 3.28 | 3.26 | **3.261** | 3.267 | **1.71** |
| fiber_spawn_join | 115.39 | 112.17 | 126.91 | 111.89 | 121.44 | **115.510** | 117.826 | **5.18** |
| std_mutex_lock_unlock | 3.89 | 3.82 | 3.79 | 3.91 | 3.86 | **3.822** | 3.866 | **2.46** |
| cv_queue_roundtrip | 12.98 | 12.96 | 12.86 | 12.95 | 13.09 | **12.980** | 13.021 | **1.50** |

**批内 CV%（任务口径的 5 轮稳定性）**：

| 场景 | B1 | B2 | B3 | B4 | B5 |
|---|---|---|---|---|---|
| channel_buffered | 3.14 | 1.40 | 1.05 | 1.81 | 1.51 |
| channel_unbuffered | 2.18 | 2.36 | 2.36 | 2.01 | 1.67 |
| mutex | 0.47 | 1.79 | 1.58 | 1.82 | 1.23 |
| fiber | 1.11 | 1.51 | 0.93 | 1.02 | 1.67 |
| std_mutex | 1.49 | 2.82 | 0.51 | 1.72 | 3.22 |
| cv_queue | 1.39 | 1.43 | 2.24 | 0.73 | 1.14 |

### 4.2 Go 标准 channel（工业对照，同窗口）

| 场景 | B1 | B2 | B3 | B4 | B5 | 合并中位 | 合并 CV% |
|---|---|---|---|---|---|---|---|
| go_channel_buffered_roundtrip | 17.38 | 16.14 | 15.96 | 16.11 | 16.46 | **16.174** | 3.07 |
| go_channel_unbuffered_pingpong | 82.85 | 80.86 | 78.91 | 79.76 | 79.83 | **80.302** | 1.91 |
| go_goroutine_spawn_join | 688.14 | 600.58 | 657.73 | 617.23 | 603.55 | **633.688** | 8.24 |

> Go 的 goroutine spawn/join 批内 CV 4.41–9.66%，波动来自 Go 调度器批量调度；**不作为本模块的达标判定依据**，
> 只作数量级参考。Go 1.4 无法直接运行（见 §6）。

## 5. RSS 与指令数

### 5.1 峰值 RSS

`/usr/bin/time -v taskset -c 2 ./bench_concurrency 5`（全部 6 场景，wall 4.07 s，user 3.77 s）：

| 指标 | 值 |
|---|---|
| Maximum resident set size | **5,248 KB ≈ 5.12 MiB** |
| 数据量（channel 100 万次 int 往返载荷） | 4,096 KB = 4.00 MiB |
| **RSS / 数据量** | **1.28**（≤ 1.5 **达标**） |

该 RSS 是**整个基准进程**（6 场景 + Fiber 栈 arena + 库）的峰值，不是单场景占用；channel 缓冲只驻留 1024 个 int（4 KiB）。

### 5.2 指令数

**口径偏差（如实记录）**：项目**不存在** `libgo2cpp_concurrency.a`。并发模块按职责拆成 5 个静态库
（`cmake/Go2CppModules.cmake:79-108`），因此按 5 个库汇总统计，并用 `objdump -d | grep -c '^ '`（与 p2p A3 报告一致）：

| 静态库 | TU 数 | 指令数 |
|---|---|---|
| `libgo2cpp_channel.a` | 1 | 11,059 |
| `libgo2cpp_fiber.a` | 4 | 15,657 |
| `libgo2cpp_sync.a` | 1 | 12,154 |
| `libgo2cpp_context.a` | 1 | 15,789 |
| `libgo2cpp_scheduler.a` | 4 | 41,609 |
| **合计** | **11** | **96,268**（`call` 5,253 条） |

**每操作指令数**（`perf stat` 差值法：`rounds=0` 与 `rounds=1` 的 instructions 之差 ÷ 单轮迭代数）：

| 场景 | 每 op 指令数 | 说明 |
|---|---|---|
| channel_buffered_roundtrip | **352.01** | Send+Recv 往返，单程约 176 |
| channel_unbuffered_pingpong | **6,489.12** | 含 futex park/wake 的系统调用路径 |
| mutex_lock_unlock | **14.00** | Lock/Unlock 全部内联（CAS + store） |
| fiber_spawn_join | **2,341.77** | 含 mmap/mprotect/munmap |
| std_mutex_lock_unlock | **73.00** | 经 `pthread_mutex_lock/unlock` |
| cv_queue_roundtrip | **267.60** | mutex + 两个 condition_variable |

## 6. 工业对比（3 个）

1. **`std::mutex`**（libstdc++ 13.3）：mutex 场景直接对照；
2. **Go 标准 channel**（go1.27.1）：channel 场景对照。**Go 1.4 不能直接跑**——`GoSrc/go14` 只有
   `src/runtime/chan.go` / `chan.h` 源码（`chan.go:83 chansend`、`chan.go:325 chanrecv`、`chan.go:128/363 lock(&c.lock)`，
   `chan.h:17 struct Hchan`），Go 1.4 的 runtime 依赖当时的 C 工具链与旧 ABI，本机只有 Go 1.27.1，无法用 1.4 工具链构建；
   因此用**同语义标准 channel** 跑同口径基准，并如实注明版本差异，不冒充 Go 1.4 二进制；
3. **`std::condition_variable` 有界队列**：作为「Go 1.4 channel 的 C++ 近似」对照（任务允许）。

### 耗时比（本模块 ÷ 工业对照）

| 场景 | 本模块 ns/op | 工业对照 ns/op | 比值 | 判定（≤1.1） |
|---|---|---|---|---|
| mutex lock/unlock | 3.261 | std::mutex 3.822 | **0.853×** | **达标**（快 14.7%） |
| fiber spawn/join | 115.510 | Go goroutine 633.688 | **0.182×** | **达标**（快 5.5×，参考口径） |
| channel 有缓冲往返 | 36.802 | Go channel 16.174 | **2.275×** | **未达标** |
| channel 无缓冲会合 | 4613.810 | Go channel 80.302 | **57.46×** | **未达标** |
| channel 有缓冲（近似实现参照） | 36.802 | cv 队列 12.980 | **2.835×** | 说明 13 ns 量级在本机可达 |

## 7. 未达标项、原因与后续

### 7.1 channel 有缓冲往返（2.275×，未达标）

只读源码观察（未做 perf annotate，不冒充热点结论）：

- 每次 `Send` 走 `Channel::Send` → `SendUntil`（`channel.hpp:1692`、`:2947`），成功路径固定付出：
  `ContextSendStatus` 检查、`ChannelSpinLock`（`channel.hpp:1140`，内嵌 `FutexMutex`，先 64 次 `try_lock` 自旋）、
  `m_buffer.size() < m_capacity`、`PublishChangeLocked` + `NotifyChange`（`channel.hpp:2866`/`:2888`，
  两个 `relaxed load` 门控）；`Recv` 还每次调用 `RefillBufferLocked`。
- 对照 `GoSrc/go14/src/runtime/chan.go`：有缓冲快路径在 `lock(&c.lock)` 内只做
  `closed` 检查 → `qcount < dataqsiz` → `memmove` 入队 → `unlock`，没有额外的观察者门控。
- `GO2CPP_DEBUG_EVENT_SAMPLED` 在 Release 下是空宏（`debug_event_ring.hpp:721`），**不是**本差距来源。
- 每 op 352 条指令 vs `std::mutex` 单次加解锁 73 条，说明「固定检查 + 多层调用 + 双门控」占了成本的大头。

### 7.2 channel 无缓冲 1P1C（57.46×，未达标）

- 运行日志每次 park 都打印
  `[Channel] WARN: 在非 Scheduler 线程上阻塞等待（futex），会卡住当前线程`；
  基准是裸 `std::thread`，park/wake 走 futex 系统调用 + 内核调度，单次会合约 **4.6 µs**。
- Go 的 `gopark/goready` 在 runtime 内完成等待队列交接，不经过 syscall，故 80 ns 量级。
- 这不是「测错」：项目自身在 `SendUntil` 的注释里也把「Fiber 不支持时返回 `kNoScheduler`」列为已知边界
  （`channel.hpp:3083` 的实际返回点）；裸线程 + 无缓冲是明确的慢路径。

### 7.3 fiber 跨批 CV（5.18%，边缘未达标）

- 批内 5 轮 CV 0.93–1.67% 全部达标；**批间中位在 111.89–126.91 ns 漂移**（±6%），
  合并 25 轮 CV 5.18% 略超 5%。原因是 WSL2 无法锁频 + 每批重新冷启动进程、Fiber 栈 arena 复用状态不同。
- 后续：把 fiber 基准做成「单进程多轮 + 固定栈池预热」的稳定入口（需改基准，超出本次范围）。

### 7.4 口径偏差

- `libgo2cpp_concurrency.a` 不存在，指令数按 5 个拆分库汇总（§5.2）。
- channel 无缓冲场景按 3 万次/轮采样（100 万次会达 ~17.5 s，违反 0.1–1 s 窗口）。
- mutex / fiber 场景按 37–39 倍 / 10–12 倍迭代放大到窗口内；ns/op 口径不变。

## 8. 可复现性与证据

- 原始日志：`/tmp/a3conc-cpp2.log`（C++ 150 轮）、`/tmp/a3conc-go2.log`（Go 75 轮）、
  `/tmp/a3conc-time.log`（RSS）、`/tmp/a3conc-env.txt`（环境）。
- 数据正确性：两个基准的每次 send/recv 都检查 `status`，任何失败 `abort`；150 + 75 轮全部退出码 0。
- 计时全部 `taskset -c 2`；静态重配在所有计时之后，指令数统计不影响基准结果。
- 低负载门禁：采集期间 loadavg(1m) 0.70–1.06、`procs_running` = 1；
  首次采集的 5 批受并行 `bench_platform_a3` 干扰，已全部作废。
