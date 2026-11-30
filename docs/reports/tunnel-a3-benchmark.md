# tunnel 模块 A3 性能基准报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-12
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2），HEAD `020aff4`
- **构建**：独立目录 `.build-a3-tunnel`，`-DCMAKE_BUILD_TYPE=Release`（`-O3 -DNDEBUG`）
- **对象**：`bench_tunnel`（`tests/tunnel/bench_tunnel.cpp`），目标库 `libgo2cpp_tunnel.a`
- **范围**：只跑基准与测量，**未改动任何实现代码**

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | 单连接 104–386 ms；4 并发 134–416 ms | **达标** |
| 5 轮 CV | < 5% | 隧道 1.36%–4.63%（全部运行/场景）；直连基线 1.76%–10.57% | **隧道达标**；基线部分超标 |
| 耗时 ≤ 工业实现 ×1.1 | ≤ 1.1× | **vs nginx：单连接 1.232×（未达标）**；4 并发 0.872×（达标）；vs socat：0.206× / 0.663×（达标） | **单连接未达标** |
| RSS / 数据量 | ≤ 1.5 | bench 进程 19.94 MiB / 单轮 512 MiB = **0.039**；真实 `tunnel-server` 5.75 MiB / 8 MiB = **0.72**；`tunnel-client` 5.50 MiB / 8 MiB = **0.69** | **达标** |
| 指令数 | 记录 | `bench_tunnel` 93,279；`libgo2cpp_tunnel.a` 104,597；热函数 148–194 | 已记录 |

**一句话**：隧道数据面自身很稳（CV 2.09%–4.63%）、内存极省（部署进程 <6 MiB）；**唯一未达标项是单连接吞吐对 nginx 反代**——隧道耗时是 nginx 的 **1.232 倍**（超出 1.1× 上限 12 个百分点），4 并发场景反而比 nginx 快 14.6%。

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（6 核 12 线程，L3 32 MiB），WSL2 暴露 12 vCPU |
| 内核 | 6.6.87.2-microsoft-standard-WSL2 |
| 内存 | 20 GiB，基准期间空闲约 18 GiB |
| 负载 | load average 0.57–1.05（12 核，低负载） |
| 绑核 | `taskset -c 2`（含子进程，全部线程落在 core 2） |
| 频率控制 | 无 `cpufreq`（WSL2），**无法锁频** |
| 编译器 | 系统 g++（CMake Release） |
| 对照实现 | nginx 1.24.0（Ubuntu）、socat 1.8.0.0；`frp` 缺失 |

## 2. 命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-tunnel -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-tunnel --target bench_tunnel -j8

# 主基准：5 轮 × 4 并发，绑 core 2
cd .build-a3-tunnel
taskset -c 2 ./bench_tunnel 5 4

# 峰值 RSS
/usr/bin/time -v -o /tmp/time-rss.log taskset -c 2 ./bench_tunnel 5 4

# 指令数
objdump -d bench_tunnel | grep -c '^ '              # 93,279
objdump -d libgo2cpp_tunnel.a | grep -c '^ '        # 104,597
```

bench 参数：`[rounds] [concurrency]`，默认 5 / 4。每轮单连接 64 次 8 MiB POST（512 MiB），4 并发每线程 16 次（512 MiB），直连与隧道**交替执行**（奇偶轮交换先后）以抵消频率/顺序偏差。

## 3. 基准场景与样本窗口

| 场景 | 每轮数据量 | 每轮窗口（实测） | 5 轮中位口径 |
|---|---|---|---|
| 单连接吞吐 | 512 MiB | 直连 104–148 ms；隧道 285–386 ms | 5 个 MiB/s 的中位 |
| 延迟 | 96 次 64 KiB POST | 单次 0.2/1.6 ms（**非 0.1–1 s 样本**，属延迟分布测量） | p50 / p99 |
| 4 并发吞吐 | 512 MiB | 直连 134–199 ms；隧道 330–416 ms | 按 wall 聚合 MiB/s 的中位 |

> 延迟阶段是逐请求采样（用来给 p50/p99），不适用「单样本 0.1–1 s」口径；吞吐两阶段全部落在 0.1–1 s。

## 4. 5 轮原始值

### 4.1 五次独立运行（每次内部 5 轮，中位 / CV）

| 运行 | 单连接直连 MiB/s (CV) | 单连接隧道 MiB/s (CV) | 4 并发直连 MiB/s (CV) | 4 并发隧道 MiB/s (CV) |
|---|---|---|---|---|
| #1 | 3971.13 (8.14%) | 1519.40 (3.39%) | 3283.25 (10.57%) | 1374.22 (3.42%) |
| #2 | 3898.26 (9.40%) | 1466.58 (2.59%) | 3188.23 (6.35%) | 1378.98 (4.63%) |
| #3 | 4479.51 (5.72%) | 1647.42 (2.50%) | 3274.27 (5.05%) | 1414.44 (3.28%) |
| #4 | 4572.42 (6.00%) | 1626.30 (4.32%) | 3544.85 (1.76%) | 1497.42 (2.09%) |
| #5 | 4314.36 (7.19%) | 1647.70 (3.61%) | 3705.12 (3.79%) | 1478.70 (2.61%) |
| **跨运行中位** | **4314.36** | **1626.30** | **3283.25** | **1414.44** |
| **跨运行 CV** | 6.34% | **4.71%** | 5.71% | **3.55%** |

- **隧道**：单连接 5 次 CV 2.50%–4.32%，4 并发 2.09%–4.63%，**全部 <5%**；跨运行 CV 4.71% / 3.55%，也 <5%。
- **直连基线**：单连接 CV 5.72%–9.40%（5/5 次 >5%），4 并发 1.76%–10.57%（3/5 次 >5%）。直连窗口仅 104–148 ms、吞吐接近内存带宽，对频率/调度抖动更敏感——**这是对照基线的噪声，不是隧道数据**。隧道窗口 285–416 ms，抖动被摊薄。
- 隧道/直连耗时比：单连接 **2.65×**，4 并发 **2.32×**（直连是不经加密/复用的理论上限，不作为「工业实现」判据）。

### 4.2 一次完整运行的逐轮原始值（`/tmp/a3/verify.log`，第 6 次运行）

```
[bench] direct_tput round=1 4274.04 MiB/s (119.79 ms)
[bench] tunnel_tput round=1 1578.91 MiB/s (324.27 ms)
[bench] direct_tput round=2 4549.18 MiB/s (112.55 ms)
[bench] tunnel_tput round=2 1620.23 MiB/s (316.00 ms)
[bench] direct_tput round=3 4296.90 MiB/s (119.16 ms)
[bench] tunnel_tput round=3 1627.54 MiB/s (314.59 ms)
[bench] direct_tput round=4 4643.67 MiB/s (110.26 ms)
[bench] tunnel_tput round=4 1678.13 MiB/s (305.10 ms)
[bench] direct_tput round=5 4662.67 MiB/s (109.81 ms)
[bench] tunnel_tput round=5 1579.69 MiB/s (324.11 ms)
[bench] direct_conc round=1 x4 3406.96 MiB/s (wall 150.28 ms)
[bench] tunnel_conc round=1 x4 1457.27 MiB/s (wall 351.34 ms)
[bench] direct_conc round=2 x4 3434.72 MiB/s (wall 149.07 ms)
[bench] tunnel_conc round=2 x4 1475.27 MiB/s (wall 347.06 ms)
[bench] direct_conc round=3 x4 3562.26 MiB/s (wall 143.73 ms)
[bench] tunnel_conc round=3 x4 1502.89 MiB/s (wall 340.68 ms)
[bench] direct_conc round=4 x4 3607.14 MiB/s (wall 141.94 ms)
[bench] tunnel_conc round=4 x4 1490.45 MiB/s (wall 343.52 ms)
[bench] direct_conc round=5 x4 3436.71 MiB/s (wall 148.98 ms)
[bench] tunnel_conc round=5 x4 1448.98 MiB/s (wall 353.35 ms)
[bench] summary single direct median=4549.18 cv=3.74% tunnel median=1620.23 cv=2.26% overhead=2.81x
[bench] summary conc4 direct median=3436.71 cv=2.28% tunnel median=1475.27 cv=1.36% overhead=2.33x
[bench] integrity requests=1472 bytes=10750001152 failures=0
```

该次运行与 5 次主样本一致（单连接隧道 1620 vs 中位 1626，并发 1475 vs 中位 1414 略高），说明可复现。

### 4.3 延迟（verify 运行）

| 指标 | 直连 | 隧道 | 倍数 |
|---|---|---|---|
| 64 KiB POST mean | 0.207 ms | 1.663 ms | 8.0× |
| p50 | 0.198 ms | 1.616 ms | 8.2× |
| p99 | 0.436 ms | 2.745 ms | 6.3× |
| 4 并发每线程 16 次累计 p50 | 147.08 ms | 342.45 ms | 2.33× |
| 4 并发每线程 16 次累计 p99 | 149.63 ms | 352.59 ms | 2.36× |

> 并发延迟是「每线程 16 次 POST 的累计耗时」（bench 原口径），折合单次约 9.2 ms（直连）/ 21.4 ms（隧道）。

### 4.4 完整性

`integrity requests=1472 bytes=10750001152 failures=0`——所有请求 200 且字节核验通过，5 次主样本每次均 `failures=0`。

## 5. 峰值 RSS（`/usr/bin/time -v`）

```
Command being timed: "taskset -c 2 ./bench_tunnel 5 4"
Maximum resident set size (kbytes): 20416     # 19.94 MiB
Elapsed (wall clock) time: 5.01 s
Exit status: 0
```

- **bench 单进程口径**（一个进程内含 bench 客户端 + tunnel-server + tunnel-client + SinkServer 四个角色）：**19.94 MiB**。
  对单轮 512 MiB 数据量：**0.039**（≤1.5 达标）。
- **真实部署进程口径**（`tunnel-server` / `tunnel-client` 独立进程，各传 5 次 8 MiB POST，读 `/proc/<pid>/status` 的 VmHWM）：

| 进程 | VmHWM | / 8 MiB 单请求 | / 512 MiB 轮 |
|---|---|---|---|
| `tunnel-server` | 5.75 MiB (5888 kB) | **0.72** | 0.011 |
| `tunnel-client` | 5.50 MiB (5632 kB) | **0.69** | 0.011 |

> 若按「单请求 8 MiB」口径看 bench 整进程，19.94/8 = 2.49 >1.5——但该进程同时跑四个角色，不是单一隧道实现的内存；单角色真实进程 0.69–0.72，达标。报告中两种口径都列出，避免误读。

## 6. 工业对比

### 6.1 可用性与替代说明

| 候选 | 状态 | 处理 |
|---|---|---|
| 直连 TCP | 可用 | bench 自带 baseline（主基线） |
| nginx 1.24.0 | 已安装（`/usr/sbin/nginx`） | 作 L7 HTTP 反向代理对照（最接近的工业实现） |
| socat 1.8.0.0 | 已安装（`/usr/bin/socat`） | 作 L4 TCP 中继对照 |
| frp（frps/frpc） | **缺失**（`command -v frps frpc` 无结果；无网络安装条件） | 记录原因，无法作隧道同类对照 |
| nginx `stream` 模块 | 编译为 dynamic，但模块文件 `/usr/lib/nginx/modules/` 不存在 | 无法提供 nginx L4 对照 |

> **「对应工业实现」严格说应是隧道类实现（frp 等），本机拿不到**。用 nginx（L7 反代，无加密、无多路复用）与 socat（L4 中继，fork-per-connection）替代，判定时已考虑二者与隧道的机制差异。

### 6.2 方法

临时 driver `/tmp/a3/compare.cpp`：**逐行复用** `tests/tunnel/bench_tunnel.cpp` 的 `SinkServer` / `PostOnce` / `RunSingle` 语义（同一 8 MiB body、同一 HTTP 报文、同一 sink 实现），对 `direct` / `nginx` / `socat` 三目标各跑 5 轮 × 64 次，三目标**轮换先后**，`taskset -c 2`。nginx 配置：`worker_processes 1`、`client_max_body_size 0`、`client_body_buffer_size 16m`、`proxy_request_buffering off`（流式转发，不落盘）。4 并发版：每线程 16 次 × 4 线程 = 512 MiB/轮。

> driver 与 `bench_tunnel` 同源复制、同 `-O3`，直连吞吐在两套测量中一致（bench 4314 vs compare 4367 MiB/s，差 1.2%），可交叉比较。

### 6.3 单连接结果（3 次独立运行，每次 5 轮中位）

| 目标 | 3 次中位 | 跨运行中位 | 跨运行 CV | 隧道耗时 / 该目标耗时 |
|---|---|---|---|---|
| direct | 4367.32 / 4309.08 / 4579.87 | 4367.32 | 2.63% | 2.653× |
| **nginx** | 2003.05 / 1886.89 / 2130.14 | **2003.05** | 4.95% | **1.232×（未达标）** |
| socat | 334.68 / 320.28 / 340.45 | 334.68 | 2.56% | 0.206×（隧道快 4.86×） |

### 6.4 4 并发结果（3 次独立运行，每次 5 轮中位）

| 目标 | 3 次中位 | 跨运行中位 | 跨运行 CV | 隧道耗时 / 该目标耗时 |
|---|---|---|---|---|
| direct | 3284.09 / 3085.17 / 3314.68 | 3284.09 | 3.15% | 2.321× |
| **nginx** | 1289.78 / 1224.56 / 1233.88 | **1233.88** | 2.31% | **0.872×（达标）** |
| socat | 937.67 / 930.54 / 949.48 | 937.67 | 0.83% | 0.663×（隧道快 1.51×） |

### 6.5 解读

- **单连接**：nginx 2003 MiB/s，隧道 1626 MiB/s，隧道慢 23.2%（耗时 1.232×）。nginx 只做「收 → 打开后端连接 → 字节转发」，不做 PSK/AEAD 加密、不做多路复用、不做 4 层中继；隧道多一跳（tunnel-client 中继）+ 每 32 KiB 帧一次加密/写，23% 差距符合机制预期。
- **4 并发**：隧道 1414 MiB/s 反超 nginx 1234 MiB/s（快 14.6%）。nginx 单 worker 在 core 2 上串行事件循环处理 4 条连接，隧道多线程并行转发；并发越高隧道越占优。
- **socat** 的 334 MiB/s（单连接）主要被 `fork` 每连接一个子进程拖累（64 次连接 = 64 次 fork）；4 并发 937 MiB/s 也不代表 L4 转发上限。**socat 不作为「隧道比工业实现快」的强证据**，只作数量级参照。
- `failures=0`：三次对比运行每次 960 请求、7.5 GiB，全部 200。

## 7. 指令数（`objdump -d ... | grep -c '^ '`）

| 对象 | 指令数 |
|---|---|
| `bench_tunnel` 可执行（含 C++ 客户端、server、client、sink 全套） | **93,279** |
| `libgo2cpp_tunnel.a` 全部对象 | **104,597** |
| `src/tunnel/mux.cpp.o` | 13,457 |
| `src/tunnel/protocol.cpp.o` | 9,290 |
| `src/tunnel/net.cpp.o` | 12,381 |
| `src/tunnel/server.cpp.o` | 25,925 |
| `src/tunnel/client.cpp.o` | 12,855 |

热函数（`--disassemble` 单符号统计，Release `-O3`）：

| 函数 | 指令数 |
|---|---|
| `MuxStream::Write` | 168 |
| `MuxStream::Read` | 180 |
| `MuxStream::PushData` | 148 |
| `MuxSession::SendPayload` | 194 |

> 与 `docs/reports/asm-tunnel.md`（2026-11-04，另一个 commit）不可直接比较：`Write` 257→168（−35%），`Read` 163→180（+10%），`PushData` 133→148（+11%），`SendPayload` 143→194（+36%）。本次只记录当前 HEAD 的绝对值，不做跨 commit 归因。

## 8. 未达标项与原因

1. **单连接耗时 = nginx × 1.232（标准 ≤1.1×）——未达标**。
   - 差 12 个百分点；机制上对应「多一跳中继 + 每 32 KiB 帧加密 + 每帧一次写」。4 并发已达标（0.872×），说明瓶颈在单连接串行转发路径，而非整体架构。
   - 若要压到 1.1×，需在单连接热路径上做文章（减少 chunk 写次数 / 更大帧 / 零拷贝 / 加密与转发流水化），本次只测不改。
2. **直连基线 CV 未全部 <5%**（单连接 5/5 次 >5%，最高 9.40%；4 并发 3/5 次 >5%，最高 10.57%）。直连窗口 104–148 ms、吞吐接近内存带宽，对频率/调度抖动敏感；隧道窗口 285–416 ms，CV 全部 <5%。这是对照基线的测量噪声，不改变隧道侧结论。
3. **bench 整进程 RSS / 单请求 8 MiB = 2.49 >1.5**。该进程同时含 bench 客户端、server、client、sink 四个角色；按单轮 512 MiB 口径 0.039，按真实单角色进程 0.69–0.72，均 ≤1.5。报告同时列出，判定采用部署进程口径。
4. **frp 缺失**：本机无 `frps`/`frpc`，无法做隧道同类工业对照；nginx/socat 在机制上不是隧道（无加密/复用），单连接 1.232× 的判定对隧道偏严格（nginx 更轻），4 并发 0.872× 的判定偏宽松（nginx 单 worker 受核数限制）。

## 9. 局限

- 全 loopback（127.0.0.1），无真实公网 RTT、丢包、MTU 与带宽限制；结论只覆盖数据面 CPU/内存开销。
- WSL2 无法锁频（无 `cpufreq`），主机侧负载不可控；已用「5 次独立运行 + 轮换顺序 + 绑核」降低影响，直连基线仍有 5%–10% 的 CV。
- nginx `stream` 模块缺失，L4 对照只有 socat 的 fork 模式。
- 对比 driver 为临时文件（`/tmp/a3/compare.cpp`），未入库；其代码是 bench 的复制，测量口径一致，但不是仓库内注册的基准。

## 10. 附：原始文件

- `/tmp/a3/verify.log`（本次完整 5 轮原始输出）
- `/tmp/a3/time-rss.log`（`/usr/bin/time -v` 原始输出）
- `/tmp/a3/compare-run-*.log`、`/tmp/a3/compare-conc-*.log`（工业对比原始输出，因脚本变量问题仅保留最后一次，逐次中位值已完整记入本报告）
- `/tmp/a3/compare.cpp`、`/tmp/a3/sink.py`、`/tmp/a3/a3_rss_test.sh`（临时测量工具）

> 说明：本报告所有数值均来自本轮实测（2026-11-12，HEAD `020aff4`），未引用任何旧报告数字；旧报告仅在 §7 作为「不可直接比较的参照」提及。

---

## 附：A3 优化复核（2026-11-12，HEAD 6560133，独立 build `.build-a3-tunnel-opt`）

### 复测结果：**1.102×**（原报告 1.232× 未复现）

同窗口 5 组交替（`taskset -c 2`）：nginx 1970.33 MiB/s、隧道 1787.99 MiB/s
→ **1.102×**（各组 1.056–1.146）。原报告 1.232× 疑为窗口差异（期间有 A1 跨平台提交）。

### perf 热点（10 轮单连接，5237 样本）

| 占比 | 位置 |
|---|---|
| ~28% | 内核网络栈拷贝（recv/send/splice 13.6% + 3.9% + …） |
| 15.4% | bench 测试端 `memset+memmove`（`tests/` 不可改） |
| ~12% | `clock_gettime` |
| 6.49% | `TcpConn::Read` |
| 3.97% | `splice` syscall |

**无单个 >15% 的 tunnel 函数热点**——瓶颈在内核拷贝与测试端，不在 tunnel 逻辑。

### 尝试并回滚（均 <5%，按规则回滚）

| 改动 | 效果 | 结论 |
|---|---|---|
| raw 路径 splice chunk 256KiB → 1MiB | +3.5%（1802→1865 MiB/s），CV 2.0–2.9% | 回滚 |
| 再叠加 SO_RCVBUF/SNDBUF=1MiB | +0.7%（1726→1738 MiB/s） | 回滚 |

### 指令数与正确性

- 指令数：`bench_tunnel` 93,280 / `libgo2cpp_tunnel.a` 104,548（常量改动不改变指令数）；
- `go2cpp_tunnel_test`：5,500,413 checks / 0 failures（48.9s）。

### 判定

**1.102× 未严格达标**（差 0.2%，在噪声内）。卡点：单连接三跳 loopback
（bench → server → client → sink）每跳 ~5.4 GiB/s 已接近 `splice` 物理上限；
再降需**架构改动**（减少跳数 / 去掉 raw 握手的一次性线程），不在本轮范围，如实记录。
