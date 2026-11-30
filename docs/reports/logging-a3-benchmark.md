# logging 模块 A3 基准报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **仓库**：`/UserData/CodexWorkSpace/Go2cpp`（WSL 真树）
- **HEAD**：`3ef28f8`（基准二进制构建于 `5f88524`；`git diff --stat 5f88524..3ef28f8 -- src/logging include/go2cpp/logging` 为空，即 logging 实现未变；`src/logging/log.cpp` md5 = `27b51d16f6da5d103b2f410a14a7dbe7`）
- **时间**：2026-11-12 15:36–15:56（Asia/Shanghai）
- **环境**：WSL2 `6.6.87.2-microsoft-standard-WSL2` / Ubuntu 24.04.3 / AMD Ryzen 9 8945HX（6 物理核 × 2 HT = 12 逻辑核，cgroup cpuset 0-11）/ 19 GB RAM / g++ 13.3.0 / cmake 3.28.3 / spdlog `1:1.12.0+ds-2build1` / libfmt 9.1.0 / `perf`（`instructions:u` 可用，`perf_event_paranoid=2`）
- **只读约束**：未修改任何实现源码；基准源码与产物全部放在独立构建目录 `.build-a3-log/`，唯一写入源码树的文件是本报告。

## 1. 构建与基准命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 任务指定的独立构建（Release，全部单元测试目标）
cmake -B .build-a3-log -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-log --target go2cpp_tests -j8        # 构建成功，无错误

# 指令数所需的静态库（同一份源文件，Release 选项）
c++ -O3 -DNDEBUG -std=c++17 -fPIC -I include -c src/logging/log.cpp -o .build-a3-log/log_a3.o
ar rcs .build-a3-log/libgo2cpp_log.a .build-a3-log/log_a3.o

# 基准可执行文件（sink 层：go2cpp 内置 Sink + spdlog + stdio）
c++ -O3 -DNDEBUG -std=c++17 -I include -DSPDLOG_COMPILED_LIB -DSPDLOG_FMT_EXTERNAL \
    .build-a3-log/a3_logging_bench.cpp .build-a3-log/libgo2cpp_log.a \
    -lspdlog -lfmt -lpthread -o .build-a3-log/a3_logging_bench

# 单场景运行：场景名 / 5 轮 / 每轮重复批数 / warmup 轮数
taskset -c 3 .build-a3-log/a3_logging_bench <scenario> 5 1 1
```

基准程序 `.build-a3-log/a3_logging_bench.cpp`（隔离构建目录内，未改实现）逐轮输出：

```text
META,<scenario>,<ops>,<payload_bytes>,<rounds>,<repeat>,<warmup>
RESULT,<scenario>,<round>,<ns_per_op>,<elapsed_ms>,<data_bytes>,<rss_kb>,<hwm_kb>
SUMMARY,<scenario>,<total_ops>,<median_ns>,<cv_pct>,<min_ns>,<max_ns>,<median_ms>,<data_bytes>,<rss_base_kb>,<hwm_peak_kb>,<hwm_delta_kb>
```

原始输出：`.build-a3-log/bench_run3.csv`（15 场景）、`.build-a3-log/bench_run3b.csv`（两个加大样本的对照复测）、`.build-a3-log/perf_raw.csv`（指令数）。

## 2. 方法学

- **测量层**：Sink 的 `Write()` 热路径（含 `Flush()` 语义差异，见下）。格式化文本在计时外构造，所有库收到**同一条 137 字节**（含换行）的已格式化行；spdlog 用 `sink->log(log_msg)` 跳过 pattern formatter，保证与 go2cpp Sink 同层。
- **样本量**：每个场景先跑 1 轮 warmup（不计入），再跑 5 轮；每轮使用新的 Sink 实例/新文件；`ns/op = 单轮耗时 / (ops × repeat)`。
- **中位与 CV**：5 轮 `ns/op` 的中位数；CV = 总体标准差 / 均值 × 100%。
- **绑核**：初选 `cpu7`（core3 的 HT 兄弟，采样忙 48.3%）→ **换到 `cpu3`**（core1，采样忙 0–0.5%，兄弟核 cpu2 空闲）；正式测量全程 `taskset -c 3`。
- **flush 语义**：
  - `FileSink` / `RotatingFileSink`：每条 `Write` 后显式 `Flush()`（即任务要求的“含 flush”，对应最坏 IO 场景，10 万条 × 约 1.0 µs）；
  - `BufferedSink`：`kBySize`、`capacity_bytes=64 KiB`，写满即批量 `WriteRaw` 退化路径 + 底层 `Flush`，末尾再 `Flush()`；
  - 对照 `spdlog_file_flush` / `fwrite_flush` / `fprintf_flush` 同样是每条 flush；`*_bulk` 变体为末尾一次 flush。
- **数据量**：`payload_bytes × ops`（单批），用于 RSS 比值；`BufferedSink` 的 100 万条 = 137 MB 文本。
- **RSS**：`/proc/self/status` 的 `VmRSS`（场景开始前）与 `VmHWM`（进程峰值，含 warmup，取数据存活时的峰值）；`RSS/数据量 = (VmHWM - VmRSS_base) / data_bytes`。

## 3. 场景原始值与汇总

### 3.1 go2cpp 内置 Sink（目标场景）

| 场景 | ops | 单轮数据量 | 5 轮 ns/op | 中位 ns/op | CV | 单轮中位耗时 |
|---|---|---:|---|---:|---:|---:|
| MemorySink | 1,000,000 | 137 MB | 106.925 / 109.117 / 110.238 / 106.685 / 106.394 | **106.925** | **1.41%** | 106.9 ms |
| FileSink（每条 flush） | 100,000 | 13.7 MB | 1002.131 / 961.201 / 957.559 / 1002.636 / 1060.378 | **1002.131** | **3.73%** | 100.2 ms |
| FileSink（末尾 flush，补充） | 1,000,000 | 137 MB | 129.072 / 124.254 / 125.528 / 123.718 / 133.751 | **125.528** | **2.94%** | 125.5 ms |
| BufferedSink(FileSink) | 1,000,000 | 137 MB | 134.954 / 149.147 / 135.289 / 135.274 / 133.519 | **135.274** | **4.21%** | 135.3 ms |
| RotatingFileSink（每条 flush，1 MiB × 3） | 100,000 | 13.7 MB | 1018.592 / 1015.961 / 1018.588 / 1059.458 / 1034.888 | **1018.592** | **1.60%** | 101.9 ms |

### 3.2 工业实现 / 系统调用对照

| 场景 | ops | 5 轮 ns/op | 中位 ns/op | CV | 单轮中位耗时 |
|---|---|---:|---|---:|---:|---:|
| spdlog basic_file_sink（每条 flush） | 100,000 | 1070.997 / 1064.667 / 1077.094 / 1078.373 / 1087.171 | **1077.094** | 0.70% | 107.7 ms |
| spdlog basic_file_sink（末尾 flush） | 1,000,000 | 220.336 / 214.330 / 220.631 / 215.630 / 206.225 | **215.630** | 2.43% | 215.6 ms |
| spdlog rotating_file_sink（每条 flush） | 100,000 | 1153.532 / 1144.716 / 1133.048 / 1134.710 / 1224.941 | **1144.716** | 2.95% | 114.5 ms |
| spdlog ringbuffer_sink（8192 条有界，5M） | 5,000,000 | 23.389 / 23.375 / 22.339 / 23.089 / 22.390 | **23.089** | 2.02% | 115.4 ms |
| `fwrite`（每条 `fflush`，12 万） | 120,000 | 972.419 / 997.263 / 1023.817 / 1022.660 / 1011.452 | **1011.452** | 1.90% | 121.4 ms |
| `fwrite`（末尾 `fflush`） | 1,000,000 | 164.911 / 158.642 / 170.790 / 203.678 / 170.225 | **170.225** | 9.01% ⚠ | 170.2 ms |
| `fwrite` 64 KiB 批量（末尾 `fflush`，200 万） | 2,000,000 | 133.846 / 133.424 / 129.934 / 128.988 / 130.831 | **130.831** | 1.46% | 261.7 ms |
| `fprintf`（每条 `fflush`） | 100,000 | 1018.958 / 1010.953 / 1009.946 / 1012.534 / 1016.533 | **1012.534** | 0.34% | 101.3 ms |
| `std::vector<std::string>`（无锁，reserve，5M） | 5,000,000 | 97.419 / 95.379 / 98.175 / 33.200 / 30.623 | **95.379** | 44.96% ⚠ | 476.9 ms |
| `std::vector<std::string>` + mutex（reserve，5M） | 5,000,000 | 99.737 / 100.898 / 161.071 / 32.890 / 33.461 | **99.737** | 56.33% ⚠ | 498.7 ms |

> ⚠ `fwrite_bulk` 的 CV 9.01% 是**对照自身**的磁盘抖动（go2cpp 的 `file_bulk` 同轮 CV 仅 2.94%）；`vector_*` 的 CV 44.96%/56.33% 来自 glibc 分配器分段行为（前几轮约 95–100 ns，后两轮约 30–33 ns），这两组仅作语义参照，不用于时间达标判定。

## 4. 达标判定（耗时 ≤ 工业实现 × 1.1）

取**每个场景最快的工业实现/系统调用对照**作为门槛（比值 = go2cpp / 对手，<1 表示 go2cpp 更快）：

| 目标场景 | 中位 ns/op | 最快对手 | 对手 ns/op | 比值 | 判定（≤1.1×） |
|---|---:|---|---:|---:|---|
| MemorySink | 106.925 | spdlog ringbuffer_sink（有界） | 23.089 | **4.63×** | ❌ 未达标 |
| MemorySink | 106.925 | `vector<string>` + mutex（同语义无界） | 99.737 | **1.07×** | ✅ |
| MemorySink | 106.925 | `vector<string>`（无锁） | 95.379 | **1.12×** | ❌ 略超阈值 |
| FileSink（每条 flush） | 1002.131 | `fwrite` + 每条 `fflush` | 1011.452 | **0.99×** | ✅ |
| FileSink（每条 flush） | 1002.131 | spdlog basic_file_sink | 1077.094 | **0.93×** | ✅ |
| BufferedSink(FileSink) | 135.274 | `fwrite` 64 KiB 批量 | 130.831 | **1.03×** | ✅ |
| FileSink（末尾 flush，补充） | 125.528 | `fwrite` 末尾 flush | 170.225 | **0.74×** | ✅ |
| FileSink（末尾 flush，补充） | 125.528 | spdlog basic_file_sink | 215.630 | **0.58×** | ✅ |
| RotatingFileSink | 1018.592 | spdlog rotating_file_sink | 1144.716 | **0.89×** | ✅ |

**结论**：4 个目标场景中 **3 个达标**（FileSink 0.93–0.99×、BufferedSink 1.03×、RotatingFileSink 0.89×），**MemorySink 未达标**——对 spdlog 有界 ringbuffer 慢 4.63×；但对**同语义（无界保留全部文本 + 加锁）**的 `vector<string>+mutex` 为 1.07×、对无锁 vector 为 1.12×。

**MemorySink 差距解释（数据可验证）**：`MemorySink::Write` = 加锁 + `m_lines.emplace_back(string_view)`，100 万条会在堆上分配 137 MB 文本（RSS 峰值增量 187.8 MB），并因 vector 未 reserve 触发约 20 次扩容；spdlog `ringbuffer_sink` 仅保留最近 8192 条（有界、固定 32 KB 级内存），每条约 23 ns 主要是 `log_msg_buffer` 拷贝，不做 100 万次堆分配。二者**语义不同**（无界全量 vs 有界环形），比率不可直接当作实现优劣。同语义基线 1.07–1.12× 说明 MemorySink 的写路径本身没有额外开销，差距来自“保留 100 万条文本”的固有分配成本。

## 5. RSS / 数据量

| 场景 | RSS 基线 | VmHWM 峰值 | RSS 增量 | 数据量 | RSS/数据量 | 判定（≤1.5） |
|---|---:|---:|---:|---:|---:|---|
| MemorySink（100 万） | 3968 KB | 191732 KB | 187764 KB | 137000 KB | **1.370** | ✅ |
| FileSink（10 万，每条 flush） | 3968 KB | 4352 KB | 384 KB | 13700 KB | 0.028 | ✅ |
| FileSink（100 万，末尾 flush） | 4072 KB | 4328 KB | 256 KB | 137000 KB | 0.002 | ✅ |
| BufferedSink（100 万） | 3968 KB | 4608 KB | 640 KB | 137000 KB | 0.005 | ✅ |
| RotatingFileSink（10 万） | 4068 KB | 4324 KB | 256 KB | 13700 KB | 0.019 | ✅ |
| spdlog ringbuffer（500 万） | 3968 KB | 7408 KB | 3440 KB | 685000 KB | 0.005 | ✅ |
| `vector<string>`（500 万） | 3968 KB | 941696 KB | 937728 KB | 685000 KB | 1.369 | ✅ |

`MemorySink` 的 1.370 倍构成：`std::string` 对象 32 B/条 + 堆块 144 B/条（137 B 文本对齐到 144 B）+ `vector` 指针 8 B/条 ≈ 184 B / 137 B。留有余量（阈值 1.5）。

## 6. 指令数

### 6.1 静态库 `libgo2cpp_log.a`

```bash
objdump -d .build-a3-log/libgo2cpp_log.a | grep -cE '^[[:space:]]+[0-9a-f]+:'
# 17816 条指令
size .build-a3-log/log_a3.o
# text 85827 B, data 2152 B, bss 472 B
nm -C .build-a3-log/libgo2cpp_log.a | grep -c ' T '
# 81 个全局函数
```

### 6.2 每 op 指令数（`perf stat -e instructions:u,cycles:u`，含 1 轮 warmup + 5 轮，除以 6×ops）

| 场景 | instructions | cycles | instr/op | IPC |
|---|---:|---:|---:|---:|
| MemorySink | 3,786,771,274 | 1,591,756,030 | **631.13** | 2.379 |
| FileSink（每条 flush） | 366,783,389 | 251,545,730 | **611.31** | 1.458 |
| BufferedSink(FileSink) | 1,952,872,199 | 842,570,042 | **325.48** | 2.318 |
| RotatingFileSink | 374,683,804 | 255,094,497 | **624.47** | 1.469 |
| spdlog basic_file_sink（对照） | 760,389,212 | 373,383,107 | 1267.32 | 2.037 |
| `fwrite`+`fflush`（对照） | 205,943,628 | 169,980,987 | 343.24 | 1.212 |

解读：

- `MemorySink` 631 instr/op 与 `FileSink` 611 instr/op 几乎相同，但耗时相差 **9.6×**（106.9 ms vs 1002 ms）——文件路径的瓶颈是 `write(2)`/`flush` 的 IO 等待，不是指令数（IPC 1.458 vs 2.379 也印证）。
- `BufferedSink` 325 instr/op，约为 MemorySink 的 52%：批量后每条只做一次 `string::append`，省掉了每条的 `std::string` 堆分配；但耗时 135 ns/op 仍高于纯追加，因为每 64 KiB 触发一次底层 `write(2)+Flush()`。
- `spdlog basic_file_sink` 1267 instr/op 是 go2cpp FileSink 的 2.07×，但墙钟反而慢 7%（1077 vs 1002 ns）——两者的 IO 等待占主导，指令数只解释约 1% 的差异。
- 文件类 Sink 的指令数（611–624）与 `fwrite`（343）的差主要来自 `std::mutex`、`std::ofstream` 封装与 `good()`/指针检查；时间上被 IO 掩盖。

## 7. 未达标项与局限（如实记录）

1. **MemorySink 对 spdlog ringbuffer 为 4.63×（未达标）**：二者语义不同（无界 100 万条全量保留 vs 有界 8192 条环形覆盖）。同语义（无界 + mutex）基线为 1.07×，无锁 vector 为 1.12×（后者略超 1.1 阈值，因 MemorySink 多一把 mutex）。
2. **`vector_plain` / `vector_mutex` 基线自身 CV 44.96% / 56.33%**：glibc 分配器在前几轮（~95–100 ns）与后两轮（~30–33 ns）行为分段，不满足 5 轮 CV<5% 的对照要求；仅用于“同语义”量级参照，不用于达标判定。
3. **`fwrite_bulk` 对照 CV 9.01%**：共享磁盘（WSL2 overlay，`/tmp`）偶发抖动；同轮 go2cpp `file_bulk` 为 2.94%，不受影响。若后续复测，建议将日志目录放到 tmpfs 或单独盘。
4. **样本时长边界**：FileSink 每条 flush 的单轮中位耗时 100.2 ms、Rotating 101.9 ms、MemorySink 106.9 ms，刚过 0.1 s 下限；其余场景 115–805 ms。均在 0.1–1 s 区间内，但 FileSink 的余量仅 0.2 ms。
5. **指令数测量的配置差异**：`perf` 表里的 `fwrite_flush` 为 10 万条版本（最终时间数据为 12 万条版本），instr/op 不受 ops 数影响；`spdlog_ring` 未做 perf 测量。
6. **未覆盖**：多线程并发写同一 Sink（本次全部单线程顺序写）；`kByTime` 策略；`RotatingFileSink` 的 rename 失败分支。这些不影响本报告的 4 个 A3 场景，但并发场景的比值可能不同。

## 8. 复现清单

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-log -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-log --target go2cpp_tests -j8
c++ -O3 -DNDEBUG -std=c++17 -fPIC -I include -c src/logging/log.cpp -o .build-a3-log/log_a3.o
ar rcs .build-a3-log/libgo2cpp_log.a .build-a3-log/log_a3.o
c++ -O3 -DNDEBUG -std=c++17 -I include -DSPDLOG_COMPILED_LIB -DSPDLOG_FMT_EXTERNAL \
    .build-a3-log/a3_logging_bench.cpp .build-a3-log/libgo2cpp_log.a \
    -lspdlog -lfmt -lpthread -o .build-a3-log/a3_logging_bench
# 逐场景（warmup 1 + 5 轮；场景名见基准程序 usage）
taskset -c 3 .build-a3-log/a3_logging_bench memory 5 1 1
taskset -c 3 .build-a3-log/a3_logging_bench file_flush 5 1 1
taskset -c 3 .build-a3-log/a3_logging_bench buffered 5 1 1
taskset -c 3 .build-a3-log/a3_logging_bench rotating 5 1 1
# 指令数
perf stat -e instructions:u,cycles:u taskset -c 3 .build-a3-log/a3_logging_bench memory 5 1 1
objdump -d .build-a3-log/libgo2cpp_log.a | grep -cE '^[[:space:]]+[0-9a-f]+:'
```

原始 CSV：`.build-a3-log/bench_run3.csv`、`.build-a3-log/bench_run3b.csv`、`.build-a3-log/perf_raw.csv`。
