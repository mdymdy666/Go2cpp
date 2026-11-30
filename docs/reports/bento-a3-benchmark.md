# bento 模块 A3 性能基准报告（ReliableChannel / PeerHub / LinkServer）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-12
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2），HEAD `5f88524`
- **构建**：独立目录 `.build-a3-bento`，`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_BENTO=ON`（`-O3 -DNDEBUG`）
- **对象**：`libgo2cpp_bento.a`、`bento_test_link_server`；最小 bench `bench`（树外，链接真树静态库）
- **范围**：只跑基准与测量，**未改动任何实现代码**（本报告是唯一写入产物）

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | 纯通道 268–281 ms；广播 257–479 ms；端到端 570 ms–10.5 s（3/5 轮超 1 s） | 通道/广播**达标**；端到端**未达标** |
| 5 轮 CV | < 5% | 纯通道 **1.95%**；广播 **21.03%**；建连 **5.49%**；端到端 **106.0%** | 仅纯通道**达标** |
| 耗时 ≤ 工业实现 ×1.1 | ≤ 1.1× | 纯通道 vs raw UDP **0.69×**、vs raw TCP **0.47×**、vs WebSocket **0.22×** | **达标** |
| 同上（端到端） | ≤ 1.1× | 端到端最好轮 285 µs/帧 vs raw UDP 3.9 µs = **73×**；中位口径 **415×** | **未达标** |
| RSS / 数据量 | ≤ 1.5 | RSS：纯通道 1.05×、建连 1.28×、广播 **1.61×**（3 peer）；线上数据量 **1.023×** | 数据量**达标**；广播 RSS 略超 |
| 指令数 | 记录 | `libgo2cpp_bento.a` 141,197 条；动态 **24,073 Ir/帧**；BBR 估计器占 **71.7%** | 已记录 |

**一句话**：`ReliableChannel` 单帧 1 KB 的**纯通道处理**很稳（361.3 MB/s、CV 1.95%、2.70 µs/帧），比 raw UDP/TCP/WebSocket 基线都快；但**经 PeerHub→LinkServer 的端到端可靠发送只有中位 0.60 MB/s（CV 106%）**，最好一轮也只有 3.43 MB/s，远未达到工业基线的 1.1× 上限——瓶颈在默认 ACK 20 ms 节奏与客户端驱动/锁竞争，而不是编解码。

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（12 vCPU，WSL2 暴露） |
| 内核 | 6.6.87.2-microsoft-standard-WSL2 |
| 内存 | 19 GiB（基准期间可用 18 GiB） |
| 负载 | load average 0.55–1.25（12 核，低负载） |
| 绑核 | `taskset -c 2,3`（核 2 未被占用；因端到端/基线均含收发两线程，单核会使两线程自竞争，实测 raw UDP 丢包 42%、TCP 抖动 48%，故统一绑 2 个核并记录） |
| 频率控制 | WSL2 无 `cpufreq`，**无法锁频** |
| 编译器 | g++ 13.3.0（Ubuntu 24.04），CMake 3.28.3 |
| 对比实现 | python websockets 17.4（venv）；raw TCP/UDP C++ 基线（同机同绑核） |

## 2. 构建与运行命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 注意：GO2CPP_WITH_BENTO 默认 OFF，必须显式打开，否则 bento_test_link_server 目标不存在。
cmake -B .build-a3-bento -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_BENTO=ON
cmake --build .build-a3-bento --target bento_test_link_server -j8

# 功能面：link_server 全 11 用例（绑核 2）
taskset -c 2 ./.build-a3-bento/bento_test_link_server
# 结果：exit 0，11/11 用例 failures=0，总耗时约 5.4 s，最长用例 305 ms（设计等待的 peer timeout）
```

最小 bench 源码：`/mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/a3bench/bench.cpp`（树外临时目录，未写入真树）。
链接方式与 CMake 测试目标一致：

```bash
g++ -std=c++17 -O3 -DNDEBUG -I/UserData/CodexWorkSpace/Go2cpp/include bench.cpp -o bench \
  .build-a3-bento/libgo2cpp_bento.a -Wl,-rpath,$PWD/.build-a3-bento \
  .build-a3-bento/libgo2cpp_platform.so.0.1.0 .build-a3-bento/libgo2cpp_hash.so.0.1.0 \
  .build-a3-bento/libgo2cpp_reorder_histogram.a .build-a3-bento/libgo2cpp_fec_controller.a -lpthread

# 四个场景（每场景 5 轮，串行、绑核 2,3）
taskset -c 2,3 ./bench --scene channel     --rounds 5 --frames 100000   # 纯通道 1KB 单帧
taskset -c 2,3 ./bench --scene throughput  --rounds 5 --frames 2000     # PeerHub→LinkServer 端到端
taskset -c 2,3 ./bench --scene broadcast   --rounds 5 --broadcast 1000  # LinkServer 广播 1000 次（3 peer）
taskset -c 2,3 ./bench --scene connect     --rounds 5 --conns 100       # 通道建连时延
```

> 场景映射说明：`test_link_server` 的 case8 是 `callback reentrancy/exception`（0 ms），**不是吞吐用例**；因此按要求另写最小 bench。`PeerHub` 无 `Broadcast` 公开 API，广播用其服务端对端 `LinkServer::Broadcast`（底层同一 hub），每次广播要求 3 个 peer 全部投递成功后才计次。

## 3. 场景定义与样本窗口

| 场景 | 负载 | 单轮样本窗口 | 口径 |
|---|---|---|---|
| A 纯通道 `ReliableChannel` | 1 KB/帧 × 100,000 帧（97.7 MiB），帧注入环回（tx→rx，同步回 ACK），关闭 pacing | 268–281 ms | 5 轮 MB/s 的中位与 CV |
| B 端到端 `PeerHub→LinkServer` | 1 KB 可靠 STREAM × 2,000 帧（1.95 MiB），回环 UDP，默认 ACK 20 ms | 570 ms–10.5 s | 5 轮 MB/s 的中位与 CV |
| C 广播 | 1 KB × 1,000 次 × 3 peer（2.93 MiB/轮） | 257–479 ms | 5 轮 broadcasts/s 的中位与 CV |
| D 建连时延 | `PeerHub::Open+AddPeer → on_peer_connected` × 100 次/轮 | 单次 26–30 µs（延迟分布） | 5 轮 p50 的中位与 CV |

A 场景是「单帧 1 KB 发送」的协议栈处理上限（无 socket、无调度）；B 场景是真实 UDP 回环下的端到端交付。两者都保留，判定以 B 为端到端口径、A 为处理能力口径。D 属延迟分布测量，不适用 0.1–1 s 单样本口径（与 tunnel A3 报告处理一致）。

## 4. 5 轮原始值

### 4.1 A 纯通道 1 KB 单帧（`--scene channel`）

| 轮 | MB/s | 每帧 µs | 窗口 ms | 编码帧数 | 线上开销 |
|---|---|---|---|---|---|
| 1 | 364.571 | 2.679 | 267.9 | 100,000 | 1.0234 |
| 2 | 347.841 | 2.807 | 280.8 | 100,000 | 1.0234 |
| 3 | 363.814 | 2.684 | 268.4 | 100,000 | 1.0234 |
| 4 | 361.323 | 2.703 | 270.3 | 100,000 | 1.0234 |
| 5 | 355.564 | 2.747 | 274.7 | 100,000 | 1.0234 |
| **中位** | **361.323** | **2.703** | 270.3 | — | — |
| **CV** | **1.95%** | — | — | — | — |

- 5 轮全部 `delivered=100000`、`retransmits=0`；线上开销 = (1024 B 载荷 + 16 B 帧头 + 8 B ACK 段)/1024 B = **1.0234**。

### 4.2 B 端到端 `PeerHub→LinkServer`（`--scene throughput`）

| 轮 | MB/s | 每帧 µs | 窗口 ms |
|---|---|---|---|
| 1 | 2.803 | 348.4 | 696.8 |
| 2 | 3.429 | 284.8 | 569.6 |
| 3 | 0.603 | 1620.0 | 3240.0 |
| 4 | 0.187 | 5230.7 | 10461.5 |
| 5 | 0.249 | 3924.0 | 7848.0 |
| **中位** | **0.603** | **1620.0** | — |
| **CV** | **106.0%** | — | — |

- 第 3 轮起急剧劣化且不可恢复（同进程内跨轮状态累积），5 轮内无稳定窗口；该场景的 5 轮中位与 CV 只能作为「不稳定」证据，不能作为吞吐能力值。
- 最好轮（第 2 轮）3.429 MB/s = 284.8 µs/帧，已作为「端到端最好口径」用于 1.1× 判定。

### 4.3 C 广播 1000 次 × 3 peer（`--scene broadcast`）

| 轮 | broadcasts/s | 窗口 ms | 收到帧数（目标 3000） |
|---|---|---|---|
| 1 | 2086.345 | 479.3 | 3002 |
| 2 | 3115.623 | 321.0 | 3014 |
| 3 | 3083.014 | 324.4 | 3013 |
| 4 | 3129.584 | 319.5 | 3010 |
| 5 | 3898.586 | 256.5 | 3012 |
| **中位** | **3115.623** | — | — |
| **CV** | **21.03%** | — | — |

- 1000 次广播全部 3 peer 投递成功（含少量窗口重试 5–10 次/轮）；多出的 2–14 帧是上一轮迟到/重传帧，已按轮重置计数仍被计入，属正常噪声。

### 4.4 D 建连时延（`--scene connect`）

| 轮 | p50 µs | p99 µs | max µs |
|---|---|---|---|
| 1 | 25.660 | 67.943 | 2899.680 |
| 2 | 26.735 | 59.549 | 63.306 |
| 3 | 27.745 | 58.034 | 4306.428 |
| 4 | 28.572 | 57.409 | 66.447 |
| 5 | 29.536 | 53.764 | 154.531 |
| **中位 / CV** | **27.745 / 5.49%** | — | — |

- p50 稳定在 25.7–29.5 µs；CV 5.49% 略超 5%。max 偶发 2.9–4.3 ms，对应 WSL2 调度暂停（见 §8）。

## 5. 工业对比（≥2 实现）

### 5.1 吞吐（1 KB 消息，单向，同机、绑核 2,3，5 轮中位）

| 实现 | 中位 MB/s | 每帧 µs | CV | 预热 | 备注 |
|---|---|---|---|---|---|
| **bento 纯通道（A）** | **361.3** | **2.703** | 1.95% | 无 | 帧注入环回，无 syscall；含可靠/ACK/窗口 |
| **bento 端到端（B）** | 0.603（最好轮 3.429） | 1620（最好 284.8） | 106% | 无 | 真实 UDP 回环，默认 ACK 20 ms |
| raw UDP | 250.7 | 3.90 | 4.76% | 1 轮 | 不可靠；100% 到达；含 sendto/recv |
| raw TCP | 170.2 | 5.74 | 8.90% | 1 轮 | 单向流；TCP_NODELAY |
| python websockets 17.4 | 81.2 | 12.03 | 1.68% | 1 轮 | 1 KB binary 消息，asyncio 回环 |

判定（耗时 = 每帧 µs，越小越好，上限 1.1× 基线）：

| 对比 | 耗时比（bento/工业） | 判定 |
|---|---|---|
| A vs raw UDP | 2.703 / 3.90 = **0.69×** | 达标 |
| A vs raw TCP | 2.703 / 5.74 = **0.47×** | 达标 |
| A vs WebSocket | 2.703 / 12.03 = **0.22×** | 达标 |
| B 最好轮 vs raw UDP | 284.8 / 3.90 = **73.0×** | **未达标** |
| B 中位 vs raw UDP | 1620 / 3.90 = **415×** | **未达标** |
| B 最好轮 vs WebSocket | 284.8 / 12.03 = **23.7×** | **未达标** |

> 口径提示：A 是「协议栈纯处理上限」，不含内核网络路径；B 才是与工业基线同口径的端到端交付。A 的快不能替代 B 的未达标结论。

### 5.2 建连时延（100 次/轮，5 轮中位）

| 实现 | p50 µs | p99 µs | CV | 备注 |
|---|---|---|---|---|
| **bento 通道（D）** | **27.7** | 53.8–67.9 | 5.49% | 含 hello/hello_ack 握手 |
| python WS 握手 | 514.1 | 661–715 | 1.39% | 含 TCP + HTTP Upgrade + Python 开销 |
| raw TCP connect（python） | 178.2 | 321–389 | 1.05% | **含 Python 解释器开销，真实内核值更低** |

- 建连时延比：bento 是 WS 握手的 **0.054×**、是 python TCP connect 的 **0.156×**，**达标**。
- raw TCP connect 的 python 客户端开销（约 50–150 µs）使该基线偏保守，不能据此宣称 bento 比内核三次握手更快；与 WS 同层对比仍有效。

## 6. RSS 与数据量

| 进程/场景 | 峰值 RSS | 与 raw 基线比 | 与 WS 比 |
|---|---|---|---|
| bento 纯通道 | 4,180 KB | 1.05× | 0.14× |
| bento 端到端 | 5,120 KB | 1.29× | 0.17× |
| bento 建连 | 5,076 KB | 1.28× | 0.17× |
| bento 广播（3 peer） | 6,400 KB | **1.61×** | 0.21× |
| raw TCP / raw UDP | 3,968 KB | 1.00× | 0.13× |
| python websockets | 30,668 KB | 7.73× | 1.00× |

- **RSS 判定**：单 peer 场景 1.05–1.29× **达标**；广播 3 peer 场景 1.61× **略超 1.5**（多出的是 3 个 peer 的通道/重传状态；该基线没有同 peer 数的等价实现，按标准仍记为未达标）。
- **数据量判定**：bento 应用层线上开销 1.0234（+2.34%）；计入 UDP/IP 28 B 后为 (1024+24+28)/1024 = **1.0508**；raw UDP 为 (1024+8+20)/1024 = 1.0273。比值 **1.0508 / 1.0273 = 1.023× ≤ 1.5**，**达标**。

## 7. 指令数

| 指标 | 值 |
|---|---|
| `libgo2cpp_bento.a` 静态指令数（`objdump -d` 行数） | **141,197** |
| `bento_test_link_server` 静态指令数 | 101,684 |
| `bench` 静态指令数 | 92,474 |
| 纯通道动态指令数（callgrind，5,000 帧） | 120,367,148 Ir → **24,073 Ir/帧** |
| 最长热函数 | `BbrRttEstimator::RecomputeMinRtt` **40.67%** |
| 第二热函数 | `BbrBandwidthEstimator::RecomputeMax` **31.02%** |
| 第三热函数 | `ReliableChannel::FillAck` **5.43%** |

- 纯通道每帧 2.703 µs，24,073 条指令/帧（按 ~3 GHz 估算约 8,100 cycles/帧、IPC≈3.0）。
- **71.7% 的指令花在 BBR 的 `RecomputeMinRtt` / `RecomputeMax`**：这两个估计器在每帧 ACK 处理时全窗口扫描，是单帧成本的主要来源；编解码与窗口管理合计不到 10%。这是后续最明确的优化入口（本次只测不改）。
- callgrind 下吞吐 12.6 MB/s（77 µs/帧）仅用于取指令数，不作为性能值。

## 8. 未达标项与根因（如实清单）

| # | 未达标项 | 数据 | 已定位的原因 / 下一步 |
|---|---|---|---|
| 1 | 端到端吞吐远低于工业基线 | 最好轮 284.8 µs/帧 vs raw UDP 3.8 µs（74×）；中位 1620 µs/帧（422×） | 默认 `ack_interval_ms=20`：接收端每 20 ms 才发一次独立 ACK，发送窗口满后只能按 ACK 节奏推进；实测每个 ACK 周期只确认约 56 帧（窗口上限 256）。客户端 would_block 与 ACK 处理之间的锁竞争进一步放大抖动。需实现侧评估「按字节/时间提前 ACK」或批量确认，bench 不改实现 |
| 2 | 端到端 CV 106%、样本 570 ms–10.5 s | 5 轮 0.187–3.429 MB/s，第 3 轮起单调劣化 | 同进程跨轮状态（拥塞窗口/重传退避）与 WSL2 调度叠加；单轮 10.5 s 已超样本窗口。该场景当前**不可作为稳定基准**，需先修稳定性再测 |
| 3 | 广播 CV 21.0% | 2,086–3,899 broadcasts/s | 每次广播要 3 个 peer 全部投递成功，客户端 pump 线程与主线程在 2 核上竞争；重试 5–10 次/轮也会放大尾部。中位 3,116 次/s 可用，但 CV 不达标 |
| 4 | 建连 CV 5.49% | p50 25.7–29.5 µs | 仅略超 5%；max 2.9–4.3 ms 的调度暂停拉高了轮间波动（p50 本身很稳） |
| 5 | 广播 RSS 1.61× | 6,400 KB vs 3,968 KB | 3 个 peer 的通道/重传状态；单 peer 场景 1.05–1.29× 达标。若标准要求所有场景 ≤1.5，需要按 peer 数归一或与同 peer 数基线比 |

**达标项**：纯通道吞吐（361.3 MB/s、CV 1.95%、0 重传）、纯通道对三个工业基线的耗时比（0.22–0.69×）、建连时延绝对值（27.7 µs，0.054× WS 握手）、数据量（1.023×）、单 peer RSS（1.05–1.29×）。

## 9. 已知 Windows 差异 / WSL2 限制

1. **本次全部在 WSL2（Linux 6.6.87.2-microsoft-standard-WSL2）运行**，不是 Windows 原生构建；产物为 Linux ELF，Windows 原生 MSVC/MinGW 的定时器、IOCP、调度行为不同，端到端数字不可直接移植。
2. **调度暂停导致的慢 case**：项目内 `test_link_server.cpp` 的多 peer 用例注释明确记录「Windows 上主线程偶发卡顿可达数十秒，peer_timeout 30 s 仍会被踢」，因此该用例把 `peer_timeout_ms` 放宽到 300 s。本次 WSL2 下 link_server 全 11 用例 5.4 s 通过，无此类慢 case；但建连场景仍观测到 max 2.9–4.3 ms 的单次暂停（p50 仅 27 µs），与 WSL2 vCPU 抢占一致。
3. **无法锁频**：WSL2 无 `cpufreq`，BBR/pacing 对 CPU 频率与调度延迟敏感，这是端到端 CV 偏高（106%）与广播 CV 21% 的环境放大因素之一；纯通道单线程场景不受影响（CV 1.95%）。
4. **单核绑定的副作用**：最初按「绑核 2」单核测，raw UDP 因收发线程同核丢包 42%、raw TCP CV 48%，bento 端到端也出现 0.25–0.46 MB/s 的反常低值；改为 `taskset -c 2,3` 后基线恢复稳定（UDP CV 4.76%）。核 2 本身未被其它进程占用。
5. 对比基线语义不同：raw UDP 不可靠、raw TCP 是内核可靠流、WS 是应用层可靠消息；bento 端到端是「可靠 UDP + ACK/重传/流控」。1.1× 判定按每帧耗时同口径比较，但语义差异应在解读时保留。

## 10. 复现清单

| 文件 | 路径 | 说明 |
|---|---|---|
| 最小 bench | `/mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/a3bench/bench.cpp` | 树外，链接真树 `libgo2cpp_bento.a`；4 场景 |
| raw 基线 | `/mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/a3bench/raw_bench.cpp` | TCP/UDP 回环，线程分核，1 轮预热 |
| WS 基线 | `/mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/a3bench/ws_bench.py` | python websockets 17.4 |
| 建连基线 | `/mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/a3bench/ws_connect.py` | WS 握手 / TCP connect |
| 原始日志 | `/tmp/a3-final.log`、`/tmp/a3-link.log`、`/tmp/cg.channel` | 5 轮原始输出与 callgrind |

> 以上临时文件不在真树内；若被清理，按 §2 命令与 §10 路径注释可重建。真树内唯一写入是本报告。
