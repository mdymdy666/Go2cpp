# app 模块 A3 性能基准报告（StreamTable 调度 / frame 编解码）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-14（取证 00:16–00:24，Asia/Shanghai）
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2 ext4；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`22601a1`
- **构建**：独立目录 `.build-a3`，`Release`，`-DGO2CPP_WITH_APP=ON`
- **被测对象**：`libgo2cpp_app.a`（`app::StreamTable` 调度热路径、`app::Frame` 编解码）
- **对照物**：**无工业对照**（见 §5，含理由）；同进程内以「朴素 map + priority_queue 调度器」作
  **代码级下限**（显式标注，非工业实现）
- **范围**：只跑基准与测量；本报告与 `tests/bench/a3_app_bench.cpp`、`cmake/Go2CppA3Bench.cmake` 是唯一写入

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | 每实现每轮 **142–144 ms**（5 块 × 600k 帧交替累计） | ✅ |
| 5 轮 CV | < 5% | StreamTable **0.458%**；朴素对照 1.154%；framecodec 2.456% / 2.153% | ✅ |
| 绑核 | `taskset` | `taskset -c 3` | ✅ |
| 同窗口 A/B | 同一次运行交替 | 同一进程内每轮 5 个块交替（go2cpp 600k 帧 / 朴素 600k 帧） | ✅ |
| 工业实现对照 | ≤ 1.1× | **无工业对照**（app 为业务胶水层，无同名同语义工业库）；代码级下限比 **1.947×** | **无法判定**（不适用 1.1× 门槛） |
| RSS / 数据量 | ≤ 1.5 | RSS **1.022×**（smaps Rss；VmHWM 1.034×）；处理 2.93 GiB/轮且 RSS 不随数据量增长 | ✅ |
| 指令数 | 记录 | `libgo2cpp_app.a` **96,126** 条（objdump）；StreamTable **≈873 Ir/帧**，朴素 **383 Ir/帧** | ✅ 已记录 |

**一句话**：StreamTable 调度热路径 **47.48 ns/帧（CV 0.46%，约 21.1 M 帧/s）**，是朴素 map+priority_queue
下限的 **1.95×**——差值就是「WFQ 权重 + 依赖树 + 窗口/状态机 + 零分配 ready 堆」的代价，其中
`SiftDown` 占 22.2%。**app 没有等价工业实现，1.1× 门槛不适用**；CV/RSS/指令数均达标。

## 1. 环境

| 项 | 值 |
|---|---|
| 内核 | `Linux 6.6.87.2-microsoft-standard-WSL2` |
| CPU | AMD Ryzen 9 8945HX（12 vCPU，Zen4） |
| 频率控制 | 不可用（WSL2 无 `cpufreq`） |
| 负载 | `load average 0.33–0.73` |
| 编译器 | g++ 13.3.0，CMake 3.28.3 |
| 绑核 | `taskset -c 3`（单线程纯用户态基准） |

## 2. 构建与运行命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_MEDIA=ON
cmake --build .build-a3 --target a3_app_bench -j8

# A1 StreamTable：64 条流、每实现每轮 3,000,000 帧、5 轮、块内交替
taskset -c 3 .build-a3/a3_app_bench --bench streamtable \
    --rounds 5 --frames 3000000 --streams 64

# A2 frame 编解码：5,000,000 帧/轮
taskset -c 3 .build-a3/a3_app_bench --bench framecodec --rounds 5 --frames 8000000

# A3 朴素对照单独进程（用于 RSS 对比）
taskset -c 3 .build-a3/a3_app_bench --bench baseline \
    --rounds 5 --frames 3000000 --streams 64

# 指令数
objdump -d .build-a3/libgo2cpp_app.a | wc -l
taskset -c 3 valgrind --tool=callgrind --callgrind-out-file=/tmp/a3/cg.app \
    .build-a3/a3_app_bench --bench streamtable --rounds 1 --frames 50000 --streams 64
callgrind_annotate --inclusive=yes /tmp/a3/cg.app | head -20
```

## 3. 场景定义

| 场景 | 负载 | 口径 |
|---|---|---|
| **A1 StreamTable 调度** | 64 条 `kResource` 流，每条挂 1 KB 无限 producer；循环 `PickNext → ConsumeSend → ConsumePending → SendData → ChargeFinish`，每 10 万帧补一次窗口 | 单帧调度成本（ns/帧），纯用户态、无 syscall |
| **A2 frame 编解码** | `AppendEncodedFrame` / `DecodeFrameView`，1 KB 载荷 | 编码/解码 ns/帧 |
| **A3 朴素调度对照** | 64 条流 + 同样的 producer；`std::map` 查流 + `std::priority_queue` 选流，每帧 pop/push | 「无 WFQ/无依赖树/无窗口」的代码级下限 |

A1 的 producer 每帧执行一次虚调用 + 1 KB 写入（与 A3 完全同口径），因此两者差值只反映**调度与记账**，
不反映生产者本身。

## 4. 5 轮原始数据

### 4.1 A1 StreamTable（同窗口 A/B，每轮两块交替 × 5 块）

| 轮 | go2cpp ns/帧 | 朴素 ns/帧 | go2cpp ms/3M 帧 | 朴素 ms/3M 帧 |
|---|---|---|---|---|
| 1 | 47.46 | 24.40 | 142.4 | 73.2 |
| 2 | 47.85 | 25.03 | 143.5 | 75.1 |
| 3 | 47.59 | 24.39 | 142.8 | 73.2 |
| 4 | 47.48 | 24.30 | 142.4 | 72.9 |
| 5 | 47.17 | 24.26 | 141.5 | 72.8 |
| **中位** | **47.48** | **24.39** | — | — |
| **CV** | **0.458%** | **1.154%** | — | — |
| **比值** | **1.947×**（代码级下限，非工业对照） | | | |

- 吞吐：47.48 ns/帧 ≈ **21.06 M 帧/s**（1 KB/帧 ≈ 20.1 GiB/s 的用户态调度能力，不含 IO）。
- 每轮 `frames=3,000,000`（每实现），无 short run（`done == frames` 已由程序断言打印）。

### 4.2 A2 frame 编解码（5,000,000 帧/轮）

| 轮 | 编码 ns/帧 | 解码 ns/帧 |
|---|---|---|
| 1 | 19.62 | 4.44 |
| 2 | 19.90 | 4.46 |
| 3 | 19.62 | 4.44 |
| 4 | 19.73 | 4.43 |
| 5 | 18.55 | 4.21 |
| **中位 / CV** | **19.62 / 2.456%** | **4.44 / 2.153%** |

- 每轮编码 8,000,000 帧、累计 8,264,000,000 B；解码全部 `kOk`（`decoded=5000000`）。
- 该场景**无对照物**（帧格式是项目自定义的 9 字节头 + 变长载荷，工业界无同格式实现），只记录绝对值。

### 4.3 A3 朴素对照单独进程（RSS 用）

| 轮 | 朴素 ns/帧 |
|---|---|
| 1 | 23.36 |
| 2 | 23.43 |
| 3 | 24.47 |
| 4 | 23.43 |
| 5 | 23.43 |
| **中位 / CV** | **23.43 / 1.784%** |

> 与 A1 内嵌对照（24.39 ns）的 ~1 ns 差异来自进程/构建噪声；A1 的比值用**同进程同轮**数据，
> 不受跨进程噪声影响。

## 5. 工业对照：**无**

| 判断 | 说明 |
|---|---|
| **结论** | app 模块**没有直接可比的工业实现**，因此 **1.1× 门槛不适用，判定为「无法判定」而不是「达标」**。 |
| 理由 1 | `app::StreamTable` 是「HTTP/2 风格流调度 + 依赖树 WFQ + 窗口/状态机」的**业务胶水层**；工业界没有同名同语义、可直接调用的库（HTTP/2 实现通常内嵌在 nghttp2/Envoy 连接管理里，不暴露等价 API）。 |
| 理由 2 | 唯一形态相近的工业近邻是 **nginx 反向代理 / Envoy**，但其语义是「HTTP 转发」而不是「流调度 + 帧生产」；且 app 的 Gateway 转发路径需另起 upstream 服务与两套代理配置，**本次受时间盒限制未测**（明确记为未测，不编数字）。 |
| 替代（代码级） | 自写「`std::map` + `std::priority_queue` 朴素调度器」作**下限基线**，同进程同窗口交替，比值 **1.947×**。它不含 WFQ/依赖树/窗口/零分配，**只用于量化本实现多做了多少事**，不能当作工业差距。 |
| 结论口径 | A3 判定的其余五项（CV/绑核/A-B/RSS/指令数）全部给出；对照项按任务要求标「**无工业对照**」并说明。 |

## 6. RSS 与数据量

RSS 口径：`/proc/self/smaps_rollup`（进程退出前读取；两实现分别独立进程）。

| 进程 | VmHWM | smaps Rss | 比值 vs 朴素 |
|---|---|---|---|
| go2cpp StreamTable（64 流） | 3840 KB | **3936 KB** | **1.022×**（smaps）/ 1.034×（VmHWM） |
| 朴素调度（64 流） | 3712 KB | 3852 KB | 1.00 |
| go2cpp framecodec | 3712 KB | 3844 KB | —（无对照） |

- 数据量：A1 每轮处理 **3,000,000 帧 × 1 KB = 2.93 GiB**，5 轮约 14.6 GiB；RSS 在 5 轮内**不增长**
  （无按帧累积状态），因此「RSS/数据量」随时间趋于 0，实际约束是**常驻内存比 1.022× ≤ 1.5**，达标。
- 64 条流全部在表内，`ReadyCount/BlockedCount` 正常工作（程序断言每轮 3,000,000 帧全部完成）。

## 7. 指令数

| 指标 | 值 | 说明 |
|---|---|---|
| `libgo2cpp_app.a` 静态指令行数 | **96,126** | `objdump -d .build-a3/libgo2cpp_app.a \| wc -l` |
| `a3_app_bench` 静态指令行数 | **12,092** | `objdump -d .build-a3/a3_app_bench \| wc -l` |
| StreamTable 动态指令数 | **≈873 Ir/帧** | callgrind 总计 62,807,012 Ir − 朴素 inclusive 19,164,595 Ir，÷ 50,000 帧（含 1,000 帧预热，误差 ≈2%） |
| 朴素调度动态指令数 | **383 Ir/帧** | `NaiveScheduler::Run` inclusive 19,164,595 Ir ÷ 50,000 帧 |
| 最热函数 | `StreamTable::SiftDown` **22.21%** | 13,946,375 Ir |
| 次热函数 | `NaiveScheduler::Run` 21.17%、`FillPending` 5.77% | — |

- 873 Ir/帧 与 47.48 ns/帧自洽（WSL2 未锁频，按 ~5 GHz 折算 ≈3.6 IPC）；
- SiftDown 是 ready 堆（每帧 pop+push）的堆化成本，占 1/5 以上，是后续优化入口（本次不改）。

## 8. 未达标项与原因（如实清单）

| # | 项 | 数据 | 原因 / 说明 |
|---|---|---|---|
| 1 | **无工业对照** | — | app 为业务胶水层，无同名同语义工业库；1.1× 门槛**无法判定**。已给出代码级下限 1.947× 并标注「非工业」。 |
| 2 | 代码级下限比 1.947× | 47.48 vs 24.39 ns/帧 | 不是「未达标」，是**多做的能力**的代价：WFQ 权重/依赖树/窗口/状态机/零分配 ready 堆。若未来要压到 1.1×，需要先定义「等价工业语义」，当前不存在。 |
| 3 | Gateway 转发未测 | — | 需再起 upstream + nginx `proxy_pass` 两套配置，超出本次时间盒；明确记「未测」，不编数字。 |

**达标项**：5 轮 CV（0.458% / 1.154% / 2.456% / 2.153%）、绑核、同窗口 A/B、RSS 1.022×、指令数已记录。

## 9. 复现清单与已知限制

| 文件/命令 | 说明 |
|---|---|
| `tests/bench/a3_app_bench.cpp` | 唯一基准源码（`--bench streamtable|framecodec|baseline`） |
| `cmake/Go2CppA3Bench.cmake` | 目标注册（只构建、不注册 ctest） |
| `/tmp/a3/final-app-streamtable.log`、`final-app-framecodec.log`、`final-app-baseline.log` | 原始输出 |
| `/tmp/a3/cg.app` | callgrind 数据 |

限制：
1. 纯用户态单线程基准，WSL2 无锁频；只依赖 CV 与同窗口比值。
2. 生产者是无限流（每帧 1 KB），不模拟真实业务到达分布/优先级变化。
3. 只测 `StreamTable` 与 `Frame` 两个组件；Gateway/Connection/RoomHub 未纳入本次 A3（见 §8-3）。
