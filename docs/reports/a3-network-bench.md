# network 模块 A3 性能基准报告（HTTP/1.1 服务端 · 对 nginx）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-14（取证 00:10–00:22，Asia/Shanghai）
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2 ext4；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`22601a1`（`fix(tools/bento): P2-10 两处 UB + FormatFloat 动态缓冲；P1-02 Karn 反向`）
- **构建**：独立目录 `.build-a3`，`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`
  （产物为静态/共享库 + 三个基准可执行文件；未改任何生产代码）
- **被测对象**：`libgo2cpp_network.so`（`http::Server` + `Router` + `StaticFiles` + `http::Parser`）
- **对照物**：nginx/1.24.0（Ubuntu），同机、同核、同客户端、同窗口交替
- **范围**：只跑基准与测量；本报告与 `tests/bench/a3_network_bench.cpp`、`cmake/Go2CppA3Bench.cmake` 是唯一写入

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | 每实现每轮 **0.72–0.98 s** | ✅ |
| 5 轮 CV | < 5% | 静态 **0.974% / 1.237%**；动态 **1.204% / 1.434%**；解析 **0.961%** | ✅ |
| 绑核 | `taskset` | 服务端/被测 `-c 2`，客户端 `-c 4`，nginx 与 go2cpp **同核** | ✅ |
| 同窗口 A/B | 改前/改后同一次运行交替 | 两服务端同时在线，一次客户端进程内按轮交替顺序（A/B、B/A…） | ✅ |
| 工业实现对照 | ≤ 1.1×（每请求耗时） | **N1 静态文件 1.114×**（nginx 108.77 µs vs go2cpp 121.14 µs）；**N2 内存响应 0.968×** | **N1 未达标（超 1.24%）；N2 达标** |
| RSS / 数据量 | ≤ 1.5 | 服务端 RSS **1.013×**（Pss 0.882×）；线上数据量 **0.965×**（N1）/ **0.924×**（N2） | ✅ |
| 指令数 | 记录 | `libgo2cpp_network.so` **89,746** 条（objdump）；解析 **5,872 Ir/请求**、序列化 **2,071 Ir/消息** | ✅ 已记录 |

**一句话**：**内存直出 1 KB 响应的 HTTP 路径比 nginx 快 3.2%（0.968×）**，解析器只需 276 ns/请求；
但**静态文件路径比 nginx 慢 11.4%（1.114×）**，超出 1.10× 门槛 1.24%。根因已定位到静态文件服务路径
（每请求 open/fstat/sendfile + 响应头单独一次 write），**不是**解析/路由/序列化——同一份服务端在
N2 内存响应下 CPU 与 nginx 持平（55.4 vs 54.2 µs/请求）。

## 1. 环境

| 项 | 值 |
|---|---|
| 内核 | `Linux 6.6.87.2-microsoft-standard-WSL2`（x86_64，PREEMPT_DYNAMIC） |
| CPU | AMD Ryzen 9 8945HX（12 vCPU 暴露给 WSL2，Zen4） |
| 频率控制 | **不可用**：`/sys/devices/system/cpu/cpu2/cpufreq` 不存在（WSL2 无 cpufreq） |
| 内存 | 19 GiB |
| 负载 | 测量期间 `load average 0.33–0.73`（12 核，低负载） |
| 编译器 | g++ 13.3.0（Ubuntu 24.04），CMake 3.28.3 |
| 绑核 | 服务端（go2cpp 与 nginx）`taskset -c 2`；客户端 `taskset -c 4`；解析基准 `taskset -c 3` |
| 对照 | nginx 1.24.0，`worker_processes 1; master_process off; sendfile on; tcp_nopush on;` 单进程 |

> 两个服务端同时在线、绑定同一个核（2），客户端在另一个核（4），一轮内 A/B 交替 → 机器漂移对两者同向，
> 比值可信；绝对值受 WSL2 调度影响，仅作同窗口对比。

## 2. 构建与运行命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 配置与构建（A3 独立构建目录）
cmake -B .build-a3 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-a3 --target a3_network_bench -j8

# 2) 准备静态文件（1024 B）
mkdir -p /tmp/a3/www
python3 -c 'open("/tmp/a3/www/f1k.bin","wb").write(bytes(range(256))*4)'

# 3) 启动 go2cpp 服务端（静态文件；核心 2）
taskset -c 2 .build-a3/a3_network_bench --serve 28081 /tmp/a3/www &

# 4) 启动 nginx（同核、同文件、关闭 access_log）
cat > /tmp/a3/nginx.conf <<'EOF'
worker_processes 1;
daemon off;
master_process off;
error_log /tmp/a3/nginx-error.log warn;
pid /tmp/a3/nginx.pid;
events { worker_connections 1024; }
http {
    access_log off;
    sendfile on;
    tcp_nopush on;
    keepalive_timeout 65;
    server { listen 127.0.0.1:28082; root /tmp/a3/www; }
}
EOF
taskset -c 2 /usr/sbin/nginx -c /tmp/a3/nginx.conf &

# 5) 同窗口 A/B：5 轮 × 8000 请求/实现，每轮交替顺序
taskset -c 4 .build-a3/a3_network_bench \
    --client 28081 28082 --rounds 5 --reqs 8000 --path /f1k.bin

# 6) 动态场景（内存 1 KB，隔离 sendfile 路径；端口 28084 / 28083）
taskset -c 2 .build-a3/a3_network_bench --serve 28084 - &
# nginx 侧：location = /hello { default_type application/octet-stream;
#                              return 200 "<1024 个 x>"; } 监听 28083
taskset -c 4 .build-a3/a3_network_bench \
    --client 28084 28083 --rounds 5 --reqs 8000 --path /hello

# 7) 纯解析/序列化（5 轮 × 200,000 次）
taskset -c 3 .build-a3/a3_network_bench --parse 400000
```

nginx 动态场景配置的完整生成脚本见 §10（`/tmp/a3/nginx-dyn.conf`，1024 字节 `return 200`）。

## 3. 场景定义

| 场景 | 负载 | 每轮样本 | 口径 |
|---|---|---|---|
| **N1 静态文件** | `GET /f1k.bin`，1024 B 文件，keep-alive 单连接顺序请求 × 8000 | 0.86–0.98 s | 完整服务端路径：accept/recv/parse/route/open+sendfile/write |
| **N2 内存响应** | `GET /hello`，handler 直接返回 1024 B，keep-alive × 8000 | 0.72–0.76 s | 同一路径但**不经文件系统** |
| **N3 纯解析** | 123 B 请求行+5 头，`Parser::feed` 单遍 Complete × 400,000 | 5 次 × 400k（~111 ms/轮） | 只测 CPU（不含 socket），用于解释 N1/N2 |

N1 与 N2 用同一份 `http::Server` 代码、同一种客户端；差别只在 `StaticFiles`。N2 存在的意义是
**把「HTTP 协议栈」与「静态文件服务」分开定位**——这是本报告判定 N1 不达标的根因证据。

## 4. 5 轮原始数据

### 4.1 N1 静态文件 1 KB（go2cpp vs nginx，同窗口交替）

| 轮 | go2cpp rps | nginx rps | go2cpp ms | nginx ms |
|---|---|---|---|---|
| 1 | 8255.29 | 9266.54 | 969.075 | 863.321 |
| 2 | 8359.34 | 9353.42 | 957.013 | 855.302 |
| 3 | 8258.26 | 9050.12 | 968.727 | 883.966 |
| 4 | 8178.65 | 9078.44 | 978.156 | 881.208 |
| 5 | 8122.95 | 9193.42 | 984.864 | 870.188 |
| **中位** | **8255.29** | **9193.42** | 968.73 | 870.19 |
| **CV** | **0.974%** | **1.237%** | — | — |
| 每请求耗时 | **121.14 µs** | **108.77 µs** | — | — |
| 每响应字节 | **1228 B** | **1272 B** | — | — |

- 5 轮全部 `reqs=8000`，无重连、无失败；客户端每轮新建一条 keep-alive 连接（连接建立不计入）。
- 每请求耗时 = 1e6 / 中位 rps；**耗时比 go2cpp/nginx = 121.14 / 108.77 = 1.1136×**。

### 4.2 N2 内存响应 1 KB

| 轮 | go2cpp rps | nginx rps | go2cpp ms | nginx ms |
|---|---|---|---|---|
| 1 | 10996.01 | 10839.97 | 727.537 | 738.009 |
| 2 | 11140.09 | 10875.45 | 718.127 | 735.602 |
| 3 | 11153.47 | 10649.18 | 717.265 | 751.231 |
| 4 | 10804.34 | 10468.99 | 740.443 | 764.161 |
| 5 | 10920.55 | 10589.66 | 732.564 | 755.454 |
| **中位** | **10996.01** | **10649.18** | 727.54 | 738.01 |
| **CV** | **1.204%** | **1.434%** | — | — |
| 每请求耗时 | **90.94 µs** | **93.90 µs** | — | — |
| 每响应字节 | **1105 B** | **1196 B** | — | — |

- **耗时比 = 90.94 / 93.90 = 0.9685×**（go2cpp 快 3.3%），达标。

### 4.3 N3 纯内存解析 / 序列化（`--parse 400000`，5 轮）

| 轮 | 请求解析 ns/次 | 响应序列化 ns/次 |
|---|---|---|
| 1 | 278.59 | 101.82 |
| 2 | 280.23 | 101.93 |
| 3 | 276.00 | 100.78 |
| 4 | 273.34 | 102.57 |
| 5 | 273.89 | 109.44 |
| **中位 / CV** | **276.00 / 0.961%** | **101.93 / 3.020%** |

- 解析 123 B 请求（5 个头）：**276 ns/次**；序列化 1 KB 响应（1121 B 文本）：**102 ns/次**。
- 276 ns 对应 91 µs 的静态请求只占 **0.3%** → 解析不是瓶颈。

## 5. 工业对照：nginx 1.24.0

| 场景 | go2cpp 中位 | nginx 中位 | 吞吐比（go2cpp/nginx） | 每请求耗时比 | 判定（≤1.10×） |
|---|---|---|---|---|---|
| N1 静态文件 1 KB | 8255.29 rps | 9193.42 rps | 0.8980× | **1.1136×** | ❌ **未达标（超 1.24%）** |
| N2 内存 1 KB | 10996.01 rps | 10649.18 rps | 1.0326× | **0.9685×** | ✅ 达标 |

口径说明：
- 两者都是「单进程 + 单核 + HTTP/1.1 keep-alive + 单连接顺序请求」，客户端同为 `a3_network_bench --client`；
- nginx 用 `sendfile on` 服务同一个 1024 B 文件，与 go2cpp `StaticFiles`（也走 `sendfile(2)`）同语义；
- 对照物**可用**（本机安装），因此没有使用「仅代码级对照」的降级口径。

## 6. 根因定位（服务端 CPU 与 syscall 实测）

用 `/proc/<pid>/schedstat` 的 CPU 时间与 `/proc/<pid>/io` 计数，在**同样 10,000 请求**（2000 预热 + 8000）
窗口内测量两个服务端进程：

| 场景 | 实现 | CPU µs/请求 | 每请求 rps 倒数（µs） | 备注 |
|---|---|---|---|---|
| N1 静态 | go2cpp | **91.49** | 121.14 | 响应头 `write` + 文件体 `sendfile` **两次提交**（源码 step5）；每请求 open/fstat/sendfile/close 无缓存 |
| N1 静态 | nginx | **71.12** | 108.77 | `/proc/io` 写字节 1272 B/请求（整响应）；精确提交次数未逐 syscall 验证 |
| N2 内存 | go2cpp | **55.36** | 90.94 | 无文件系统调用 |
| N2 内存 | nginx | **54.19** | 93.90 | 无文件系统调用 |

结论：
1. **N2 的 CPU 差只有 2.2%（55.36 vs 54.19 µs）**，且 go2cpp 吞吐还高 3.3% → 协议栈本身不落后；
2. **N1 的 CPU 差是 28.7%（91.49 vs 71.12 µs，多 20.4 µs/请求）** → 差距全部来自静态文件路径；
3. `/proc/<pid>/io` 的 `syscr/syscw` 只统计 `read/write/recv/send`，**不统计** `sendmsg/recvmsg/writev/sendfile`，
   因此上表不使用「系统调用次数」作结论（go2cpp 计 2 次/请求、nginx 3 次/请求，均不完整），只用 CPU 时间与吞吐。

**代码级定位**（只读核对，未改代码）：
- `src/network/http.cpp:1789` 起为响应发送：`step5: 写响应头；文件体走 sendfile(2)` —— 响应头与文件体是**两次提交**
  （头 `write` + 体 `sendfile`）；nginx 的具体提交次数本报告未逐 syscall 验证，只记录其 `/proc/io` 写字节为整响应；
- `src/network/http.cpp:1467` 起 `StaticFiles`：每请求 `open` + `fstat` + `sendfile` + `close`，无 open 缓存；
- 解析/路由开销可忽略：`Parser::feed` 5,872 Ir（§8），路由为哈希 + trie。

## 7. RSS 与数据量

RSS 口径：`/proc/<pid>/smaps_rollup`（服务端进程，基准跑完后立即读取）。

| 进程 | Rss | Pss | 对照比 |
|---|---|---|---|
| go2cpp 服务端（N1 静态进程） | **7380 KB** | **2010 KB** | Rss **1.0126×**；Pss **0.882×** |
| go2cpp 服务端（N2 动态进程） | **7332 KB** | **1962 KB** | Rss **1.0022×**；Pss **0.852×** |
| nginx 服务端（单进程） | 7288 KB | 2278 KB | 1.00 |
| go2cpp 客户端进程（`--client`） | 6984 KB（VmHWM 6776 KB） | — | — |

| 线上数据量 | go2cpp | nginx | 比值（≤1.5） |
|---|---|---|---|
| N1 静态 1 KB 响应 | 1228 B/请求 | 1272 B/请求 | **0.965×** ✅ |
| N2 内存 1 KB 响应 | 1105 B/请求 | 1196 B/请求 | **0.924×** ✅ |

- 数据量为客户端实测 `recv` 字节数（含状态行/头/体），不是估算；
- RSS 比 1.013（Rss）、0.882（Pss），均远低于 1.5。

## 8. 指令数

| 指标 | 值 | 命令 |
|---|---|---|
| `libgo2cpp_network.so` 静态指令行数 | **89,746** | `objdump -d .build-a3/libgo2cpp_network.so \| wc -l` |
| `a3_network_bench` 静态指令行数 | **8,429** | `objdump -d .build-a3/a3_network_bench \| wc -l` |
| 请求解析动态指令数 | **5,872 Ir/请求** | `callgrind_annotate --inclusive=yes`，`Parser::feed` 1,468,004,703 Ir ÷ 250,000 次（5 轮 × 50k） |
| 响应序列化动态指令数 | **2,071 Ir/消息** | 同上，`Response::to_string` 517,750,943 Ir ÷ 250,000 |

- 5,872 Ir 与 276 ns/请求自洽（WSL2 未锁频，按 8945HX 加速 ~5 GHz 折算 ≈4.2 IPC），说明解析路径本身没有多余工作；
- 指令数不是 N1 落后的原因（静态路径的差距在 syscall/IO 层，见 §6）。

复现：
```bash
cd /UserData/CodexWorkSpace/Go2cpp
taskset -c 3 valgrind --tool=callgrind --callgrind-out-file=/tmp/a3/cg.network \
    .build-a3/a3_network_bench --parse 50000
callgrind_annotate --inclusive=yes /tmp/a3/cg.network | grep -E "PROGRAM TOTALS|Parser::feed|to_string"
```

## 9. 未达标项与原因（如实清单）

| # | 项 | 数据 | 原因 / 下一步 |
|---|---|---|---|
| 1 | **N1 静态文件每请求耗时 1.1136×** | 121.14 vs 108.77 µs；超 1.10 门槛 **1.24%** | 静态路径多 20.4 µs CPU/请求：响应头与文件体两次提交（`write` + `sendfile`），且每请求 open/fstat/close 无缓存。**建议**（本次未改，A3 只测不改）：① 小文件把响应头与文件体合并为一次 `writev` 提交；② 头部序列化写进固定缓冲复用；③ 给 `StaticFiles` 加打开文件缓存。预期可消掉大部分 20 µs |
| 2 | N1 CV 与 N2 CV | 0.974%/1.237%、1.204%/1.434% | 均 < 5%，无异常，无需重测 |
| 3 | 并发场景未测 | — | 本基准为单连接顺序请求（测单核处理成本）；多连接并发下的 accept 竞争未纳入，属后续补测项 |

**达标项**：N2 内存响应 0.968×（快 3.3%）、解析 276 ns/请求（CV 0.961%）、RSS 1.013×、数据量 0.965×、指令数已记录。

## 10. 复现清单与已知限制

| 文件/命令 | 说明 |
|---|---|
| `tests/bench/a3_network_bench.cpp` | 本报告的唯一基准源码（三种模式：`--serve/--client/--parse`） |
| `cmake/Go2CppA3Bench.cmake` | 目标注册（只构建、不注册 ctest） |
| `/tmp/a3/final-N1-static.log`、`final-N2-dynamic.log`、`final-net-parse.log` | 本报告原始输出（临时目录，可重跑） |
| `/tmp/a3/nginx.conf`、`/tmp/a3/nginx-dyn.conf` | nginx 静态/动态对照配置 |
| `/tmp/a3/final-proc-static.log`、`final-proc-dynamic.log` | 服务端 CPU/RSS 测量 |

限制：
1. WSL2 无法锁频（无 `cpufreq`），绝对 rps 会随宿主负载变化；判定只依赖同窗口比值与 CV。
2. nginx 为 Ubuntu 发行版二进制（1.24.0），编译选项不可控；但两实现同机同核同窗口，比值有效。
3. 只测单连接顺序请求；keep-alive 并发/流水线未纳入（见 §9-3）。
4. 全部为 Linux/WSL2 结果，Windows 原生（IOCP/Winsock）行为不同，数字不可直接移植。
