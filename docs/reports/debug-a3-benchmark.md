# debug 模块 A3 性能基准报告（EventRing Record / DumpText / DumpJson / DebugServer 启停）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-12
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`5629652`（报告撰写时）；debug 模块最后提交 `9792f09`（2026-11-12 14:05，`src/debug`/`include/go2cpp/debug` 工作区干净）；主构建发生于 `5f88524`
- **构建**：主构建 `.build-a3-debug`（用户指定命令，Release，`GO2CPP_DEBUG_DUMP=ON`）；静态构建 `.build-a3-debug-static`
  （`-DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF`，只构建 `go2cpp_debug`/`go2cpp_debug_event`，产物 `libgo2cpp_debug.a`）
- **范围**：只跑基准与测量，**未改动任何实现代码**；基准程序位于构建目录 `.build-a3-debug/a3_bench/`（源码树外）
- **口径**：单场景单轮一个独立进程；5 轮取中位，CV = 样本标准差 / 均值；
  主窗口绑核 `taskset -c 4`（1 分钟 load average 0.09–0.31），复测窗口绑核 6（load 4.60，见 §6）

---

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | 合规样本：Record 1e7 = **268.9 ms**、DumpText 1e4 = **236.7 ms**、DumpJson 3e3 = **804.5 ms**、Server 10 次 = **1.004 s**<br>任务指定规模：Record 1e6 = 27.0 ms（<0.1 s）、DumpJson 1e4 = **2.71 s**、Server 1e3 = **100.4 s**（均超 1 s） | **部分未达标** |
| 5 轮 CV | < 5% | Record 1e6 **6.22%** / 1e7 **6.72%**、DumpText **6.04%**、DumpJson 1e4 **4.59%** / 3e3 **5.18%**、Server 1e3 **0.09%** / 10 次 **1.70%** | **3/5 场景未达标** |
| 耗时 vs 工业 ×1.1 | ≤ 1.1× | Record / **等价无锁环基线 1.077×（达标）**；Record / spdlog async 0.111×（快 9.0×）；DumpText/DumpJson/Server 无直接工业对照（N/A） | **有对照项达标；其余 N/A** |
| RSS / 数据量 | ≤ 1.5 | go2cpp **9,668 KB** vs 基线进程 **7,296 KB** = **1.325×**（HWM 同值） | **达标** |
| 指令数 | 记录 | `libgo2cpp_debug.a` **90,932**；`libgo2cpp_debug_event.a` **19,571**；合计 **110,503**（共享库合计 103,481） | 已记录 |

**一句话**：Record 对「同语义无锁环形队列」只慢 **7.7%**（1.077×，达标）、RSS 1.33×（达标）、DebugServer 1000 次启停 CV **0.09%**；
但 **Record/DumpText 的 5 轮 CV 6%+ 超标**（主因 WSL2 无锁频、round2 系统性 +10~15%）、**DumpJson 与 DebugServer 样本窗口严重超 1 s**，
且 **DebugServer 单次启停 100.4 ms 由 `poll(100 ms)` 超时主导**（无 eventfd/shutdown 唤醒），是本次最大的绝对性能问题。

---

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（12 vCPU，WSL2） |
| 内核 | `6.6.87.2-microsoft-standard-WSL2` |
| 内存 | 20,481,228 kB（约 20 GiB） |
| 负载 | 主窗口 1 分钟 load average **0.09–0.31**；复测窗口 **4.60**（并行 agent 压测） |
| 绑核 | 主表 `taskset -c 4`；复测 `taskset -c 6`（记录见 §6） |
| 频率控制 | 无 `cpufreq`（WSL2 暴露），**无法锁频**；跨轮漂移见 §3 |
| 编译器 | g++ 13.3.0（Ubuntu 13.3.0-6ubuntu2~24.04.1），CMake 3.28.3，`-O3 -DNDEBUG` |
| 构建新鲜度 | `libgo2cpp_debug.so` 15:36 > debug 源码 14:05；静态 `.a` 16:08 |

---

## 2. 命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# ① 主构建（用户指定命令；默认 BUILD_SHARED_LIBS=ON → .so）
cmake -B .build-a3-debug -DCMAKE_BUILD_TYPE=Release -DGO2CPP_DEBUG_DUMP=ON
cmake --build .build-a3-debug --target go2cpp_tests -j8     # 100%，exit 0

# ② 静态构建（为 libgo2cpp_debug.a 指令数口径）
cmake -B .build-a3-debug-static -DCMAKE_BUILD_TYPE=Release -DGO2CPP_DEBUG_DUMP=ON \
      -DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF
cmake --build .build-a3-debug-static --target go2cpp_debug go2cpp_debug_event -j8

# ③ 编译基准（源码见附录 A；链接命令与 go2cpp_tests 的 link.txt 同库集合）
g++ -DGO2CPP_DEBUG_DUMP=1 -DGO2CPP_DEBUG_EVENT_CAPACITY=256 \
    -DGO2CPP_DEBUG_EVENT_CRITICAL_CAPACITY=64 -Iinclude -O3 -DNDEBUG -std=c++17 \
    .build-a3-debug/a3_bench/bench_a3b.cpp -o .build-a3-debug/a3_bench/bench_a3 \
    -Wl,--no-as-needed -Wl,-rpath,$PWD/.build-a3-debug \
    .build-a3-debug/libgo2cpp_debug.so .build-a3-debug/libgo2cpp_debug_event.so \
    .build-a3-debug/libgo2cpp_network.so .build-a3-debug/libgo2cpp_scheduler.so \
    .build-a3-debug/libgo2cpp_io.so .build-a3-debug/libgo2cpp_fiber.so \
    .build-a3-debug/libgo2cpp_sync.so .build-a3-debug/libgo2cpp_channel.so \
    .build-a3-debug/libgo2cpp_platform.so .build-a3-debug/libgo2cpp_net_addr.so \
    .build-a3-debug/libgo2cpp_log.so .build-a3-debug/libgo2cpp_config.so \
    .build-a3-debug/libgo2cpp_metrics.so .build-a3-debug/libgo2cpp_os_monitor.so \
    .build-a3-debug/libgo2cpp_json.so .build-a3-debug/libgo2cpp_error.so \
    .build-a3-debug/libgo2cpp_hook.so .build-a3-debug/libgo2cpp_context.so \
    .build-a3-debug/libgo2cpp_hash.so .build-a3-debug/libgo2cpp_encoding.so \
    .build-a3-debug/libgo2cpp_container.so .build-a3-debug/libgo2cpp_compress.so \
    .build-a3-debug/libgo2cpp_math.so .build-a3-debug/libgo2cpp_os.so \
    .build-a3-debug/libgo2cpp_path.so .build-a3-debug/libgo2cpp_rand.so \
    .build-a3-debug/libgo2cpp_future.so .build-a3-debug/libgo2cpp_control_flow.so \
    .build-a3-debug/libgo2cpp_relay_pipe.so .build-a3-debug/libgo2cpp_reflect.a \
    .build-a3-debug/libgo2cpp_replay_core.a -ldl -lm -lpthread

# ④ 工业基线（spdlog 1.12，系统包；无锁环为自写 std::atomic 基线）
g++ ... .build-a3-debug/a3_bench/baseline.cpp -o .build-a3-debug/a3_bench/baseline \
    -lspdlog -lfmt -lpthread

# ⑤ 主基准：5 轮独立进程，绑核 4，日志 /tmp/a3_r{1..5}.log
for r in 1 2 3 4 5; do
  taskset -c 4 .build-a3-debug/a3_bench/bench_a3 "$r" > "/tmp/a3_r$r.log" 2>&1
done

# ⑥ 基线 5 轮：/tmp/a3_b{1..5}.log
for r in 1 2 3 4 5; do taskset -c 4 .build-a3-debug/a3_bench/baseline > "/tmp/a3_b$r.log" 2>&1; done

# ⑦ 指令数
objdump -d .build-a3-debug-static/libgo2cpp_debug.a      | grep -c '^ *[0-9a-f]*:'
objdump -d .build-a3-debug-static/libgo2cpp_debug_event.a | grep -c '^ *[0-9a-f]*:'
```

---

## 3. 主结果（核 4，各 5 轮）

### 3.1 原始值

| 场景 | 5 轮原始值 | 中位 | CV |
|---|---|---|---|
| `EventRing::Record` 100 万次 | 26.540 / 30.675 / 26.712 / 26.951 / 28.308 ns/op | **26.951 ns/op** | 6.22% |
| `EventRing::Record` 1000 万次（合规样本） | 26.476 / 30.899 / 26.555 / 26.885 / 28.277 ns/op | **26.885 ns/op** | 6.72% |
| `DumpText` 1 万次 | 23,475.097 / 26,877.951 / 24,636.447 / 23,672.975 / 23,346.912 ns/op | **23,672.975 ns/op（23.7 µs）** | 6.04% |
| `DumpJson` 1 万次 | 280,828.113 / 296,119.827 / 271,077.200 / 264,652.613 / 268,141.686 ns/op | **271,077.200 ns/op（271 µs）** | 4.59% |
| `DumpJson` 3000 次（合规样本） | 290,925.132 / 295,186.904 / 268,168.855 / 265,375.313 / 267,588.579 ns/op | **268,168.855 ns/op** | 5.18% |
| `DebugServer` 启停 1000 次 | 100,556.279 / 100,420.477 / 100,414.572 / 100,418.385 / 100,614.577 µs/op | **100,420.477 µs/op（100.4 ms）** | 0.09% |
| `DebugServer` 启停 10 次（合规样本） | 100,454.158 / 100,422.498 / 100,420.560 / 100,350.476 / 104,258.403 µs/op | **100,422.498 µs/op** | 1.70% |

单轮样本时长：Record 1e6 = 27 ms、1e7 = 269 ms、DumpText 1e4 = 237 ms、DumpJson 1e4 = **2.71 s**、DumpJson 3e3 = 804 ms、
Server 1e3 = **100.4 s**、Server 10 次 = 1.004 s。

### 3.2 产物规模（Dump 场景的「数据量」）

| 项 | 值 |
|---|---|
| 事件环容量 | 普通区 256 + 关键区 64 = 320 条/线程；`sizeof(EventRecord)=112 B` → **35.8 KB/线程** |
| `DumpText` 输出 | **18,269 B**/次（含 320 条事件 + 计数器头） |
| `DumpJson` 输出 | **106,934 B**/次（20+ 字段/事件） |
| Dump 内一致性探针 | `DumpText`/`DumpJson` 各调用 2 次 `TotalCountAll()` = 2×16 shard×256 atomic loads ≈ 8,192 次原子读 |

### 3.3 DebugServer 启停分解

单轮内每次 `Stop()` 的耗时（1000 次的 p50/p95/max）：

| 轮次 | p50 | p95 | max |
|---|---|---|---|
| 1 | 100.259 ms | 101.640 ms | 101.829 ms |
| 2 | 100.237 ms | 100.312 ms | 100.746 ms |
| 3 | 100.232 ms | 100.296 ms | 100.421 ms |
| 4 | 100.236 ms | 100.301 ms | 100.658 ms |
| 5 | 100.241 ms | 100.604 ms | 107.577 ms |

`Start()` 本身仅 **0.23–0.37 ms**（探针实测；socket/bind/listen/两线程创建 + HTTP 绑定）。
`Stop()` 的 100 ms 来自 `DebugServer::Run()` 与 `HttpRun()` 的 `poll(fd, 100 ms)` 超时轮询：
`Stop()` 先 `join` socket 线程（等一次 100 ms 超时），再 `StopHttp()`；
探针在「Start 后立即读状态再 Stop」时实测到 **200 ms**（两个线程的 poll 相位都未到超时，串行 join 两次超时）。
即 **Stop 耗时 = poll 相位 0~200 ms**，干净窗口下稳定落在 100 ms。

关键对照（探针 probe2，同进程）：`GO2CPP_DEBUG_HTTP_PORT=0` 禁用 HTTP 后 Stop = **0.07–0.10 ms** —— 证明启停本身的
socket/线程开销极小，100 ms 完全是「HTTP 线程 + socket 线程的 poll 超时等待」。

### 3.4 CV 超标的归因（诊断，非正式口径）

round2 的全部场景同时偏高：Record 1e7 30.899 ns（+15%）、DumpText 26,878 ns（+13.6%）、DumpJson 296,120 ns（+9%）。
这是**整轮的环境偏移**（WSL2 无锁频 / 调度），不是场景内噪声。剔除 round2 后 4 轮 CV：

| 场景 | 4 轮 CV（剔 round2） |
|---|---|
| Record 1e7（26.476/26.555/26.885/28.277） | **3.10%** |
| DumpText（23,475/24,636/23,673/23,347） | **2.46%** |
| DumpJson（280,828/271,077/264,653/268,142） | **2.56%** |

即**测量系统本身重复性 <5%**；5 轮正式口径超标来自单轮环境偏移。报告不剔除数据，仍按 5 轮给 CV 并判未达标。

---

## 4. 工业对比（核 4，各 5 轮）

### 4.1 无锁环形队列基线（自写 `std::atomic`，单写者，容量 320，与 EventRing 同布局）

| 变体 | 5 轮原始值 | 中位 | CV |
|---|---|---|---|
| `plain`（纯写入：`head` release store，无时间戳/计数） | 5.321 / 5.358 / 5.902 / 5.363 / 5.445 ns/op | **5.363 ns/op** | 4.41% |
| `eventring_like`（同语义：`clock_gettime` + 分片 `fetch_add` + seq 三写发布 + memcpy） | 24.967 / 24.824 / 25.281 / 24.173 / 25.361 ns/op | **24.967 ns/op** | 1.90% |

**比值**：`EventRing::Record` / `eventring_like` = 26.885 / 24.967 = **1.077×**（≤1.1，达标）。
对 `plain` 为 5.01×，但 plain 不含 8 字段记录、时间戳、累计计数与发布协议，**不是等价基线**，仅作拆解参考：
差值 ≈ 21.5 ns = `steady_clock::now`（vDSO，~15–18 ns）+ 分片 `fetch_add` + `memcpy` 104 B + 采样/critical 判断。

### 4.2 spdlog async 日志（1.12，系统包 `/usr/lib/x86_64-linux-gnu/libspdlog.so.1.12`，1 worker，8192 队列，block 策略，null sink）

| 项 | 值 |
|---|---|
| 5 轮 | 242.550 / 273.916 / 249.544 / 232.819 / 209.614 ns/op（每条 `info("park gid={} arg2={} code={}")`） |
| 中位 | **242.550 ns/op** |
| CV | 9.72%（spdlog 自身线程池调度抖动，作为基线仍可用） |
| 比值 | go2cpp Record **0.111×**（快 **9.0×**） |

> 说明：spdlog 每条约 150–200 ns 花在 fmt 格式化 + log_msg 构造 + 队列入队，且本基准用 `%v` pattern；
> go2cpp `Record` 是固定字段结构体写入，不做文本格式化，因此两者是「事件记录 vs 文本日志」的跨语义对比，
> 结论只能说明「Record 的单位成本远低于工业异步文本日志」，**不能**据此宣称 Record 达到某工业事件环水平。

### 4.3 无直接工业对照的场景

- `DumpText`/`DumpJson`：工业界无「统一 dump 契约」标准库；spdlog 的 320 条格式化粗估 242.55 ns×320 = **77.6 µs**，
  与 DumpText 23.7 µs 同量级（go2cpp 不做逐字段格式化，直接 `to_string` 拼接），但**不是同语义**，标 N/A。
- `DebugServer` 启停：无同协议工业对照；自身绝对值 100.4 ms 明显不合理（见 §6），标 N/A 并列为未达标项。

---

## 5. RSS 与指令数

### 5.1 RSS（进程内 `/proc/self/status`，5 轮）

| 进程 | RSS 5 轮 | 中位 | HWM |
|---|---|---|---|
| `bench_a3`（go2cpp debug） | 9,700 / 9,668 / 9,668 / 9,668 / 9,540 KB | **9,668 KB** | 同 RSS（无额外峰值） |
| `baseline`（无锁环 + spdlog） | 7,296 / 7,296 / 7,260 / 7,260 / 7,168 KB | **7,296 KB** | 同 RSS |

**比值 9,668 / 7,296 = 1.325×**（≤1.5，达标）。go2cpp 侧内存构成：事件环 320×112 B≈35.8 KB/线程（单线程）、
全局表 128 个 `atomic<ThreadRing*>` 槽、累计计数 16 shard×256 atomic、DebugServer 组件的 `std::map` 与 provider 表；
其余为进程基线（8.7 MB 启动 RSS，其中调试库/线程栈占大头）。

### 5.2 指令数（`objdump -d` 反汇编行数，含 PLT）

| 产物 | 指令数 | `.text` |
|---|---|---|
| `libgo2cpp_debug.a`（静态，debug_dump + debug_server 两个对象） | **90,932** | 428,595 B（两对象合计） |
| `libgo2cpp_debug_event.a`（静态，debug_event_ring） | **19,571** | 91,794 B |
| 合计（静态） | **110,503** | — |
| `libgo2cpp_debug.so` / `libgo2cpp_debug_event.so`（共享，主构建） | 83,043 / 20,438 = **103,481** | 443,760 B / 115,756 B |

静态 `.a` 比 `.so` 多 7,022 条，差异来自共享库链接期的重复代码合并/裁剪（`.a` 保留全部对象代码）。

---

## 6. 复测与并行负载（核 6）

16:11–16:16 在核 6 复测 5 轮，期间 1 分钟 load average **4.60**（并行 agent 压测）：

| 场景 | 5 轮中位 | CV |
|---|---|---|
| Record 1e7 | 27.223 ns/op | 6.03% |
| DumpText 1e4 | 24,006.775 ns/op | 7.21% |
| DumpJson 1e4 | 266,523.212 ns/op | 7.90% |
| Server 1e3 | 100,421.150 µs/op（前 3 轮 100.4 ms；后 2 轮 **90.2 ms / 15.1 ms**） | 45.84% |

后 2 轮 `Stop` p50 掉到 **0.056 ms**：`Start` 后线程尚未进入 `poll`，`Stop` 的 `join` 立即返回（`start_failures=0`，
`http_error=none`）。这说明 **Stop 耗时依赖线程调度相位**（0.056 ms ←→ 200 ms），本身就是不稳定的实现缺陷；
并行负载下 HTTP 端口 39101 也是共享资源，行为会漂移。**主表不采用核 6 数据**，仅作鲁棒性证据。

---

## 7. 结论与未达标项

### 达标

1. **Record vs 等价无锁环 1.077×**（26.885 vs 24.967 ns/op），满足 ≤1.1×；对 spdlog async 快 9.0×。
2. **RSS 1.325×**（9,668 vs 7,296 KB），满足 ≤1.5×。
3. **DebugServer 1000 次启停 CV 0.09%**（p50 Stop 100.237 ms），测量重复性极好。
4. **DumpJson 1 万次 CV 4.59%** 达标；DumpText 样本窗口 237 ms 达标。
5. **无实现代码改动**；debug 源码工作区干净（最后提交 `9792f09`）。

### 未达标

| # | 项 | 实测 | 根因 / 说明 |
|---|---|---|---|
| 1 | **5 轮 CV < 5%** | Record 6.22%/6.72%、DumpText 6.04%、DumpJson 3e3 5.18% | round2 整轮 +10~15% 环境偏移（WSL2 无锁频）；剔 round2 后 4 轮 CV 2.46–3.10% |
| 2 | **样本窗口 0.1–1 s** | Record 1e6 = 27 ms（<0.1 s）；DumpJson 1e4 = 2.71 s；Server 1e3 = 100.4 s（≫1 s） | 任务指定迭代数决定；已补合规样本（1e7/3e3/10 次） |
| 3 | **DebugServer 单次启停 100.4 ms** | 1000 次 = 100.4 s | `Run()`/`HttpRun()` 用 `poll(fd, 100 ms)`，`Stop()` 无 eventfd/shutdown 唤醒，只能等超时后 join；探针禁用 HTTP 时 Stop 仅 0.09 ms，证明瓶颈是 poll 等待而非 socket/线程创建 |
| 4 | **DumpJson 271 µs/次（107 KB）** | 比 DumpText 慢 11.3×；输出字节 5.9× | 每事件 20+ 字段 `to_string` + 无预留的字符串拼接（多次 realloc）；`Snapshot` 320 条排序与 2 次 `TotalCountAll` 也在内 |
| 5 | **无直接工业对照** | DumpText/DumpJson/DebugServer | 工业界无同协议实现，A3「≤1.1×」无法判定，标 N/A（不伪装达标） |
| 6 | **HTTP 端口 39101 共享** | 并行负载下行为漂移（§6） | 端口是进程外共享资源，多实例/并行 agent 下应可配置或禁用 |

### 建议（不改实现，仅记录）

1. `DebugServer::Stop()`：用 `shutdown(m_listen_fd, SHUT_RDWR)` / `eventfd` 唤醒 `poll`，或把 `poll` 超时降到 5–10 ms，
   可把 100 ms 启停降到 <1 ms 量级（探针已证明 Stop 本身只需 0.09 ms）。
2. `DumpJson`：按 `events.size()*320 + 1024` 预留 `out`，并复用 buffer，预计可省 20–40% 时间。
3. 对 A3 的 CV 口径：WSL2 无锁频场景建议以「同轮内重复 + 跨轮中位」并记录 4 轮 CV 作为鲁棒性证据（本报告 §3.4）。

---

## 附录 A：基准程序要点

- `bench_a3.cpp`（`.build-a3-debug/a3_bench/bench_a3b.cpp`）：
  - 场景 1：`EventRing::Record(kParkEnter, i+1, i&0xFF)` 连续 1e6 / 1e7 次（`kParkEnter` 不在调度高频采样集合内，全量记录）；
  - 场景 2/3：先写 400 条填满 320 槽环，再循环 `DumpText(0)` / `DumpJson(0)` 1e4 次（各加 50 次热身），累计 `size()` 防优化；
  - 场景 4：20 次热身 + 1000 次 `Start()`/`Stop()`，每次记录 `Stop` 耗时与 `http_port()`/错误；
  - RSS：每个阶段后读 `/proc/self/status` 的 `VmRSS`/`VmHWM`；
  - 每轮进程独立（`round` 参数只打印）。
- `baseline.cpp`：`PlainRing`/`EventRingLike` 均为容量 320 的 `std::atomic<uint32_t> head` 单写者环，后者与
  `EventRing::WriteSlot` 同协议（seq 清零→memcpy 104 B→seq 写→release store）+ `steady_clock` + `fetch_add`；
  spdlog 用 `create_async` 等价配置（`init_thread_pool(8192,1)` + `async_logger` + `null_sink` + block）。
- 原始日志：`/tmp/a3_r{1..5}.log`（主）、`/tmp/a3_b{1..5}.log`（基线）、`/tmp/a3_c6_r{1..5}.log`（复测）；
  本报告 §3/§4 已内嵌全部原始值，日志丢失也可复算。

## 附录 B：与实现相关的字段/容量依据

- `EventRing::kCapacity=256`、`kCriticalCapacity=64`（`debug_event_ring.hpp:538-544`，CMake 缓存变量同名）；
- `Record()` 路径：`IsSchedHotEventCode` 采样判断 → `EventRecord` 构造 → `NowNs()` → 分片 `fetch_add`
  → `SchedEventCodeIsCritical` → `WriteSlot`（`debug_event_ring.cpp:854-903`）；
- `Stop()`/`Run()`/`StopHttp()`/`HttpRun()`：`debug_server.cpp:714-760`、`1799-1885`（两份构建分支，ON 构建用前者）。
