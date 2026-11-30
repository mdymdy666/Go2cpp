# bento 模块 A3 性能基准报告（HTTP 小包 · WS echo · 帧编解码）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-14（取证 16:17–16:21，Asia/Shanghai）
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2 ext4；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`b207fc5`（任务基线为 `6427d4e`；期间父 agent 提交的 `b207fc5` 只新增
  `docs/longrun/97-final-plan.md`，`git show --stat` 确认无代码差异，代码等于 `6427d4e`）
- **构建**：独立目录 `.build-f18-bento`，`Release`，
  `-DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON`（`-O2 -DNDEBUG`）
- **被测对象**：`libgo2cpp_bento.a`（`net::Frame` 编解码）、`libgo2cpp_bento_http.a`
  （`bento::HttpServer`）、`libgo2cpp_bento_ws.a`（`bento::WsServer`）
- **对照物**：**nginx 1.24.0**（HTTP）、**protobuf 3.21.12 CodedStream**（帧编解码）；
  **WS 无工业对照物**（`websocat` / `wscat` / python `websockets` 均未安装）→ 只做路径级对照（§5）
- **范围**：只新增 `tests/bench/a3_bento_bench.cpp`、在 `cmake/Go2CppA3Bench.cmake` 注册
  该目标、新增本报告；**未改任何生产代码**

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | S1 每轮 **0.946–0.984 s**；S2 **0.707–0.811 s**；S3 每个样本 **0.125–0.339 s** | ✅ |
| 5 轮 CV | < 5% | S1 **1.108% / 0.559%**；S2 **1.785% / 1.820%**；S3 **0.819% / 1.147% / 1.156% / 1.217%** | ✅ |
| 绑核 | `taskset` | 服务端（bento 与 nginx）`-c 2`；客户端 `-c 4`；帧基准 `-c 3` | ✅ |
| 同窗口 A/B | 同一次运行交替 | S1 两服务端同核同时在线，客户端每轮交替 A/B、B/A…；S2 同进程内 HTTP/WS 交替 | ✅ |
| 工业实现对照 | ≤ 1.1× | HTTP 1 KB：**1.0158×**（bento 120.88 µs vs nginx 119.00 µs）；帧编解码：**2.688×（encode）/ 2.543×（decode）**；WS：**无对照物** | HTTP ✅；帧 ❌；WS 不可判 |
| RSS / 数据量 | ≤ 1.5 | 服务端 **Rss 1.350×**（Pss 1.809×）；HTTP 线上数据量 **0.936×**；帧 **1.017×** | Rss ✅ / Pss ❌（副口径）；数据量 ✅ |
| 指令数 | 记录 | `libgo2cpp_bento.a` **144,546** 条（objdump）；帧 encode **900.0 Ir/次**、decode **770.0 Ir/次** | ✅ 已记录 |

**一句话**：bento HTTP 1 KB 小包每请求 **120.88 µs**，比 nginx（119.00 µs）只慢 **1.58%**，
5 轮 CV 1.11%，**达标**；WS echo 每往返 **130.56 µs**（对同载荷 HTTP 路径 1.089×），
但**没有 WS 工业对照物**，只能记录绝对值，**不可判定**；帧编解码比 protobuf 慢
**2.69×/2.54×**，callgrind 显示其中 **77.6%（encode）/ 90.6%（decode）的指令花在强制
CRC-32 校验**——扣除校验后 bento 只需 202/72 Ir，反而低于 protobuf 的 501/411 Ir，
但按整条路径时间口径仍记 **未达标**。

## 1. 环境

| 项 | 值 |
|---|---|
| 内核 | `Linux 6.6.87.2-microsoft-standard-WSL2`（x86_64） |
| CPU | AMD Ryzen 9 8945HX（12 vCPU 暴露给 WSL2，Zen4） |
| 频率控制 | **不可用**：WSL2 无 `cpufreq`，无法锁频 |
| 内存 | 19 GiB |
| 负载 | 测量期间 `load average 0.67–1.92`（12 核，低负载） |
| 编译器 | g++ 13.3.0（Ubuntu 24.04），CMake 3.28.3 |
| 绑核 | 服务端 `taskset -c 2`；客户端 `taskset -c 4`；帧基准 `taskset -c 3` |
| 对照 | nginx/1.24.0（Ubuntu，`worker_processes 1; master_process off; tcp_nopush on;`）；protobuf 3.21.12（系统 `libprotobuf.so.32`） |
| 缺失对照 | `websocat`、`wscat`、python `websockets`、`msgpack` 均未安装 |

> 两个 HTTP 服务端同时在线、绑定同一个核（2），客户端在另一个核（4），一轮内 A/B 交替
> → 机器漂移对两者同向，比值可信；绝对值受 WSL2 调度影响，仅作同窗口对比。

## 2. 构建与运行命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 配置与构建（A3 独立构建目录；bento 默认 OFF，必须显式打开）
cmake -B .build-f18-bento -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON
cmake --build .build-f18-bento --target a3_bento_bench -j8

# 2) nginx 配置：/hello 返回 1024 字节（body 由 python 生成，见 §10）
#    worker_processes 1; master_process off; tcp_nopush on; keepalive_timeout 65;
#    default_type application/octet-stream; access_log off;
#    location = /hello { return 200 "<1024 个 x>"; }

# 3) S1：bento HTTP 与 nginx 同时在线（同核 2），客户端核 4 同窗口 A/B
taskset -c 2 .build-f18-bento/a3_bento_bench --serve 28101 &
taskset -c 2 /usr/sbin/nginx -c /tmp/bento-a3/nginx.conf &
taskset -c 4 .build-f18-bento/a3_bento_bench \
    --client 28101 28102 --rounds 5 --reqs 8000 --path /hello

# 4) S2：同样 5 轮，客户端在 HTTP 与 WS 两条路径间交替（各 6000 次/轮）
taskset -c 2 .build-f18-bento/a3_bento_bench --serve-ws 28103 &
taskset -c 4 .build-f18-bento/a3_bento_bench \
    --client-ab 28101 28103 --rounds 5 --ops 6000

# 5) S3：帧编解码，纯 CPU、绑核 3，每轮每实现 5,000,000 次
taskset -c 3 .build-f18-bento/a3_bento_bench --frame --rounds 5 --iters 5000000

# 6) 指令数
objdump -d .build-f18-bento/libgo2cpp_bento.a | wc -l
taskset -c 3 valgrind --tool=callgrind --callgrind-out-file=/tmp/bento-a3/cg.frame \
    .build-f18-bento/a3_bento_bench --frame --rounds 1 --iters 20000
callgrind_annotate --inclusive=yes /tmp/bento-a3/cg.frame | \
    grep -E "PROGRAM TOTALS|EncodeInto|DecodeView|ComputeFrameChecksum|Protobuf"
```

## 3. 场景定义

| 场景 | 负载 | 每轮样本 | 口径 |
|---|---|---|---|
| **S1 HTTP 小包** | `GET /hello`，1024 B 响应，keep-alive 单连接顺序 8000 请求 | 0.95–0.99 s | 完整服务端路径：accept/recv/parse/route/write；bento `worker_threads=1` 对齐 nginx 单进程 |
| **S2 不同路径 A/B** | 同载荷 1 KB：HTTP 往返 vs WS 二叉树 echo，各 6000 次/轮 | 0.71–0.81 s | 客户端同进程内交替；两条路径各自完整协议栈 |
| **S3 帧编解码** | 1 KB 载荷：bento `Frame`（20 B 头 + CRC32 = 1044 B）vs protobuf `bytes`（field 1 = 1027 B），各 5,000,000 次/轮 | 0.126–0.339 s | encode 与 decode 分别计时，`EncodeInto`/`DecodeView` 为生产热路径 API |

S1 的 bento 侧使用 `bento::HttpServer`（非 network 模块的 `http::Server`），
`max_requests_per_connection=1000000` 避免默认 100 请求后断连重连污染吞吐。

## 4. 5 轮原始数据

### 4.1 S1 HTTP 1 KB（bento vs nginx，同窗口交替）

| 轮 | bento rps | nginx rps | bento ms | nginx ms |
|---|---|---|---|---|
| 1 | 8127.61 | 8322.88 | 984.299 | 961.205 |
| 2 | 8366.77 | 8441.10 | 956.163 | 947.744 |
| 3 | 8361.50 | 8459.47 | 956.766 | 945.686 |
| 4 | 8272.52 | 8400.46 | 967.057 | 952.329 |
| 5 | 8207.16 | 8403.25 | 974.759 | 952.012 |
| **中位** | **8272.52** | **8403.25** | 967.06 | 952.01 |
| **CV** | **1.108%** | **0.559%** | — | — |
| 每请求耗时 | **120.882 µs** | **119.002 µs** | — | — |
| 每响应字节 | **1105 B** | **1180 B** | — | — |

- 5 轮全部 `reqs=8000`，无失败、无重连；
- 每请求耗时比 **120.882 / 119.002 = 1.0158×**（bento 慢 1.58%）。

### 4.2 S2 不同路径 A/B（HTTP vs WS，1 KB）

| 轮 | HTTP ns/往返 | WS ns/往返 | HTTP ms | WS ms |
|---|---|---|---|---|
| 1 | 117855.48 | 127900.69 | 707.133 | 767.404 |
| 2 | 122543.09 | 130559.77 | 735.259 | 783.359 |
| 3 | 119864.55 | 130313.80 | 719.187 | 781.883 |
| 4 | 123028.28 | 131845.02 | 738.170 | 791.070 |
| 5 | 118196.33 | 135199.96 | 709.178 | 811.200 |
| **中位** | **119864.55** | **130559.77** | 719.19 | 783.36 |
| **CV** | **1.785%** | **1.820%** | — | — |
| 吞吐 | 8.54 MB/s | 7.84 MB/s（仅 payload） | — | — |

- **WS/HTTP = 1.0892×**：同样 1 KB 从客户端发出、服务端回 1 KB，WS echo 比 HTTP 慢 8.9%；
- WS 每消息线上字节 = 1024 payload + 2 B 帧头 + 4 B 客户端掩码 = 1030 B（客户端只统计 payload）。

### 4.3 S3 帧编解码（bento Frame vs protobuf，1 KB）

| 轮 | bento encode ns | bento decode ns | protobuf encode ns | protobuf decode ns |
|---|---|---|---|---|
| 1 | 68.92 | 63.36 | 25.31 | 24.92 |
| 2 | 67.70 | 63.44 | 25.18 | 25.53 |
| 3 | 67.68 | 62.63 | 24.54 | 24.59 |
| 4 | 68.56 | 63.38 | 25.09 | 24.95 |
| 5 | 67.52 | 64.87 | 25.33 | 24.92 |
| **中位** | **67.70** | **63.38** | **25.18** | **24.92** |
| **CV** | **0.819%** | **1.147%** | **1.156%** | **1.217%** |
| 线上字节 | **1044 B** | — | **1027 B** | — |

- 每轮每实现 5,000,000 次；每次样本 = `iters × ns` = bento 339/317 ms、protobuf 126/125 ms，均 ≥0.1 s；
- 比值：encode **2.688×**、decode **2.543×**（bento / protobuf）。

## 5. 工业对照

| 场景 | bento 中位 | 对照中位 | 耗时比（bento/对照） | 判定（≤1.10×） |
|---|---|---|---|---|
| S1 HTTP 1 KB（nginx 1.24.0） | 120.882 µs/请求 | 119.002 µs/请求 | **1.0158×** | ✅ 达标 |
| S3 帧 encode（protobuf 3.21.12） | 67.70 ns | 25.18 ns | **2.688×** | ❌ 未达标 |
| S3 帧 decode（protobuf 3.21.12） | 63.38 ns | 24.92 ns | **2.543×** | ❌ 未达标 |
| S2 WS echo | 130.56 µs/往返 | **无对照物** | — | **不可判** |

**WS 无工业对照（如实说明，不编数字）**：
- `websocat` 未安装、`wscat` 未安装、python `websockets` 包未安装；
- 因此 WS 只做「不同路径 A/B」（对同载荷 HTTP 1.089×）与绝对值记录，
  **不声称达到或未达到 1.1×**，也不使用任何估算/理论值。

**帧对照的口径差异（必须同时读）**：
- bento `Frame` 每帧强制 **CRC-32 校验**（编码写校验和、解码校验），protobuf 的 `bytes`
  字段**没有完整性校验**；两者不是同等工作量；
- protobuf 侧使用官方 `CodedOutputStream/CodedInputStream` 编解码 `field 1 = 1 KB bytes`，
  **没有**在树内新增 `.proto`/生成类（避免额外文件），线格式为合法 protobuf；
- callgrind 分解（§8）：CRC 占 encode 900 Ir 的 **77.6%**、decode 770 Ir 的 **90.6%**；
  扣除校验后 bento 为 202/72 Ir，**低于** protobuf 的 501/411 Ir。
  即便如此，A3 按整条路径时间判定，**仍记未达标**。

## 6. 根因与口径分析

1. **S1 的 1.58% 差距在噪声与头部差异量级**：bento 1105 B/响应 vs nginx 1180 B/响应，
   每请求少 75 B（更短的 Server/Date/Connection 头），却只慢 1.88 µs；5 轮 CV 1.108%，
   无单项异常。**没有证据表明 bento HTTP 路径存在结构性落后**（对照 network 模块报告：
   静态文件路径差距来自 sendfile/open，本次场景不经文件系统）。
2. **S2 的 WS 比 HTTP 慢 8.9%**：WS 路径多一层 RFC 6455 帧封装/解封装（mask、opcode、
   分片状态机）与 `read_message` 重组，且客户端每次 `read_message` 前设 `TCP_QUICKACK`；
   HTTP 路径是裸字节 `recv`。差异属协议复杂度，不是异常。
3. **S3 的 2.5–2.7× 几乎全部是 CRC-32**：`ComputeFrameChecksum` 698.0 Ir/次（40,000 次
   encode+decode 调用合计 27,920,752 Ir），占 encode 的 77.6%、decode 的 90.6%。
   protobuf 不做校验，故时间差与校验成本同量级（bento 67.70 ns vs 25.18 ns，差 42.5 ns ≈ 698 Ir
   在 ~4 IPC/5 GHz 下约 35 ns + 额外头部拷贝）。

## 7. RSS 与数据量

RSS 口径：`/proc/<pid>/smaps_rollup`（服务端跑完 5 轮后立即读取，进程仍存活）。

| 进程 | Rss | Pss | Private_Dirty | 与 nginx 比（Rss / Pss / Private） |
|---|---|---|---|---|
| bento HTTP 服务端（S1 后） | **9824 KB** | 5193 KB | 1196 KB | **1.3495×** / **1.8085×** / 0.877× |
| bento WS 服务端（S2 后） | **9812 KB** | 3329 KB | 1176 KB | **1.3478×** / 1.1620× † / 0.862× |
| nginx 1.24.0 服务端 | 7280 KB | 2872 KB | 1364 KB | 1.00 |
| bento 客户端（S1） | 8888 KB（VmHWM 8788） | — | — | — |
| bento 客户端（S2） | 9484 KB（VmHWM 9432） | — | — | — |

| 数据量 | bento | 对照 | 比值（≤1.5） |
|---|---|---|---|
| HTTP 1 KB 响应 | 1105 B/请求 | nginx 1180 B/请求 | **0.9364×** ✅ |
| 帧 1 KB 载荷 | 1044 B/帧 | protobuf 1027 B/帧 | **1.0166×** ✅ |
| WS 1 KB echo | 1024 B payload / **1030 B 客户端帧**（2B 帧头 + 4B 掩码） | 无对照物 | 不可判 |

† S2 快照时 nginx 的 Pss 为 2865 KB（S1 快照 2872 KB），WS 行的 Pss 比按同快照的
2865 KB 计算（3329/2865 = 1.162×）；Rss 比不受影响（7280 KB 两次相同）。

- **Rss 1.350× ≤ 1.5 达标**；但**Pss 1.809× 超过 1.5**，如实记录：bento 服务端进程
  额外加载 `libgo2cpp_network/io/error/platform/hash` 等共享库并有 1 条 worker 线程，
  Pss 分摊到本进程后仍高于 nginx（nginx 发行版二进制静态部分更多）；
- bento 自身 `Private_Dirty` 反而**低于** nginx（0.877×/0.862×），说明差异主要在共享库页
  而非堆。

## 8. 指令数

| 指标 | 值 | 命令/来源 |
|---|---|---|
| `libgo2cpp_bento.a` 静态指令行数 | **144,546** | `objdump -d .build-f18-bento/libgo2cpp_bento.a \| wc -l` |
| `libgo2cpp_bento_http.a` 静态指令行数 | **13,110** | 同上 |
| `libgo2cpp_bento_ws.a` 静态指令行数 | **11,662** | 同上 |
| `a3_bento_bench` 静态指令行数 | **28,762** | 同上 |
| 帧 encode 动态指令数 | **900.0 Ir/次** | callgrind：18,000,954 Ir ÷ 20,000 |
| 帧 decode 动态指令数 | **770.0 Ir/次** | callgrind：15,400,000 Ir ÷ 20,000 |
| 其中 CRC-32 | **698.0 Ir/次** | `ComputeFrameChecksum` 27,920,752 Ir ÷ 40,000（encode+decode 各一次） |
| protobuf encode | **501.1 Ir/次** | `ProtobufEncode` 10,021,002 Ir ÷ 20,000 |
| protobuf decode | **411.0 Ir/次** | `ProtobufDecode` 8,220,000 Ir ÷ 20,000 |
| callgrind 总指令数 | 63,088,526 Ir | `PROGRAM TOTALS`（含 8.7M 动态加载器启动） |

复现：
```bash
taskset -c 3 valgrind --tool=callgrind --callgrind-out-file=/tmp/bento-a3/cg.frame \
    .build-f18-bento/a3_bento_bench --frame --rounds 1 --iters 20000
callgrind_annotate --inclusive=yes /tmp/bento-a3/cg.frame | \
    grep -E "PROGRAM TOTALS|EncodeInto|DecodeView|ComputeFrameChecksum|Protobuf"
```
> `ProtobufEncode/ProtobufDecode` 在源码里加了 `noinline`（仅为让 callgrind 拿到独立
> 符号；函数体不变）。计时基准同样来自该二进制。

## 9. 未达标项与未测项（如实清单）

| # | 项 | 数据 | 原因 / 下一步 |
|---|---|---|---|
| 1 | **帧编解码 2.688× / 2.543×**（对 protobuf） | 67.70/63.38 ns vs 25.18/24.92 ns | 口径含强制 CRC-32（占 77.6%/90.6% Ir）。**本次未改实现**（A3 只测不改）。若要进入 1.1×，只能把校验做成可选策略（如"可信链路关闭校验"），或换更便宜的校验；这不是编码器本身的问题——扣除校验后 bento 202/72 Ir 低于 protobuf 501/411 Ir |
| 2 | **WS 无工业对照物** | `websocat`/`wscat`/python `websockets` 均未安装 | 按任务约定「没有就明说无对照物，只做代码级」，**不编数字**；WS 结果只作绝对值与路径对照（对 HTTP 1.089×） |
| 3 | **Pss 1.809×**（bento HTTP vs nginx） | 5193 KB vs 2872 KB | A3 主口径 Rss 为 1.350×（达标）；Pss 超标来自共享库页分摊（`Private_Dirty` 反而 0.877×）。若标准要求 Pss，需要裁剪链接库或静态链接 |
| 4 | 单连接串行，未测并发 | — | 与 `a3-network-bench.md` 同口径（单核处理成本）；多连接 accept 竞争/流水线未纳入 |
| 5 | WSL2 无锁频 | — | 绝对 rps 随宿主负载漂移；判定只依赖同窗口比值与 CV（本次 CV ≤1.82%） |

**达标项**：HTTP 每请求 1.0158×（≤1.1）、三场景 5 轮 CV 全部 <5%、绑核、同窗口 A/B、
RSS 1.350×、数据量 0.936×/1.017×、指令数已记录（objdump + callgrind）。

## 10. 复现清单与已知限制

| 文件/命令 | 说明 |
|---|---|
| `tests/bench/a3_bento_bench.cpp` | 本报告唯一基准源码（`--serve/--serve-ws/--client/--client-ab/--frame`） |
| `cmake/Go2CppA3Bench.cmake` | 目标注册（`go2cpp_bento_http`/`go2cpp_bento_ws` 存在时创建；`find_library(protobuf)` 决定帧对照是否编译） |
| `/tmp/bento-a3/nginx.conf` | nginx 对照配置（1024 B `return 200`，body 由 python 生成） |
| `/tmp/bento-a3/final-s1.log`、`final-s2.log`、`final-s3.log` | 三场景 5 轮原始输出 |
| `/tmp/bento-a3/final-rss-s1.log`、`final-rss-s2.log` | 服务端 RSS/Pss 快照 |
| `/tmp/bento-a3/final-instructions.log`、`final-callgrind.txt`、`cg.frame` | 指令数证据 |

限制：
1. WSL2 无法锁频（无 `cpufreq`），绝对时间会随宿主负载变化；判定依赖同窗口比值与 CV。
2. nginx 为 Ubuntu 发行版二进制（1.24.0），编译选项不可控；两实现同机同核同窗口。
3. protobuf 对照使用 `CodedStream` 手工构造 `field 1 = bytes`，未用 `protoc` 生成类；
   线格式合法但无 schema 语义，且**不做完整性校验**（口径差异见 §5）。
4. 只测单连接串行请求；并发/流水线未纳入（§9-4）。
5. 全部为 Linux/WSL2 结果，Windows 原生（IOCP/Winsock）行为不同，数字不可直接移植。
