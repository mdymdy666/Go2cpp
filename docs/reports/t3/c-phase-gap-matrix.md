# C 阶段性能前置盘点（31 模块 · 批次 4）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 只读盘点：未构建、未跑 bench、未改代码。真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `cca6d38`（2026-11-27）。
> 标准（`docs/longrun/00-master-plan.md:38-46`）：C-2 单样本 100 ms–1 s、**5 轮中位 + CV<5%**、`taskset` 绑核、低负载、同窗口 A/B；C-3 指令数/IPC/cache-miss；C-4 **≥2 工业库 × 5 维**；C-5 收益<5% 且增复杂度→拒绝。
> 证据等级：**L1 全项目 0 项**（WSL2 无 `perf_event`，计划 D1）→ 本表最高 **L2**（objdump/callgrind 指令数、IPC 折算）或 **L3**（纯耗时）。
> 判定：✅ 有 5 轮 CV<5% 数字｜🟡 有单轮/3 轮/无 CV｜⏳ 无 bench｜❌ 有对照但未达标。状态列沿用 `docs/longrun/30-module-matrix.md` C 列（✅6/🟡20/⏳4/❌1）。

## 1. 逐模块矩阵（31 行）

| 模块（C 状态） | bench 目标（源文件/cmake） | 5 轮 CV<5% 数字（file:line） | 指令/IPC（等级） | 工业对照（库数） | 缺什么（最小补法/量级） |
|---|---|---|---|---|---|
| app ✅ | `a3_app_bench`（tests/bench/a3_app_bench.cpp；Go2CppA3Bench.cmake:45） | **0.458%**（47.48 ns/帧，n=5；1.154/2.456/2.153% 为对照）`a3-app-bench.md:17,88` | L2：873 Ir/帧（callgrind）+ 96,126 条 objdump（`:22,152`） | **无**（0；无等价工业库，代码级朴素对照 1.947×，本轮同窗 2.029×；非工业超线）`:20` | 补 TBB flow graph/Taskflow 近似，或写「无工业对照」豁免（S/M） |
| bento 🟡 | `a3_bento_bench`（cmake:74）+ `go2cpp_bento_link_bench`（cmake:643） | **CV 4.700% / 3.910%**（帧 encode 65.01 ns、decode 61.01 ns，n=5，taskset -c 2，load1 1.18–1.39）`c45-cv-2026-11-28.md` §1 | L2：帧 900/770 Ir、144,546 条 objdump（`:26`） | **有 2**：nginx 1.24.0 + protobuf 3.21.12；HTTP 1.0158× ✅；帧 2.688/2.543× 为「bento 含 CRC / protobuf 无 CRC」异口径，同 CRC 对等 0.80×/0.81× ✅（2026-11-29 复测）（`:24`） | 帧 CRC-32 占 77.6/90.6% Ir → 可选校验/快 CRC（M） |
| bufio 🟡 | `go2cpp_bufio_batch_bench`（tests/bufio/bench_bufio_batch.cpp；Go2CppTests.cmake:1536） | **无 CV**；5.88/6.13/5.93 Mmsg/s（3 轮）`five-dim-goapi-monitor-rdnet-cache-bufio.md:44`；内嵌 20,492.6 MiB/s（5 轮中位）；4.1 实测 CV 3.55%（batch-128 6.07 Mmsg/s，5 轮，c41-bench-runs-2026-11-27.md） | L3（仅吞吐） | 无（0；libuv/Boost.Asio 已装） | A：固定工作量 5 轮 + CV（S）；2 库对照（M） |
| compress ⏳ | `go2cpp_bench_gzip_crc`（tests/bench/bench_gzip_crc.cpp；Go2CppTests.cmake:2138，需 `-DGO2CPP_BUILD_BENCHMARKS=ON`） | **0.44%**（解压 5999.1 MiB/s）、**1.92%**（压缩 650.7 MiB/s），n=5，taskset -c 2，load1 0.88（`c42-bench-runs-2026-11-27.md` §1） | L3 | 无实测（0；zlib/zstd/lz4/brotli 已装） | CV 已补（本批）；状态待 4.4 统一；zlib/zstd 2 库对照（M） |
| concurrency 🟡 | `go2cpp_fiber_channel_bench`（cmake:1771）、`go2cpp_fast_channel_bench`（cmake:1762） | fiber-cap0 106.13 ns **3.90%**、cap64 7.51 ns **4.95%**（200 万次，n=5）；fast-cap0 5.07%/cap64 5.03% 仍超 5%（5 进程 median）`c42-bench-runs-2026-11-27.md` §1/§2 | **L1-sim**：1.045G Ir/12.03M 通道 op≈86.9 Ir/op；D1 1.325%、LL 0.011%（cachegrind 3.22；`l1-evidence-2026-11-28.md`） | 无（0；Boost.Fiber/TBB 已装） | 主 bench CV 已补 ✅；fast 边缘超 5%；Boost.Fiber/TBB 对照（M） |
| config ✅ | `go2cpp_config_bench`（tests/bench/bench_config.cpp；cmake:1780）+ `go2cpp_bench_perf_config` | Parse 1,362,229 ns **2.89%**、Get 15.368 ns **1.77%**（`docs/perf/linux.md:208-210`） | L3 | 无（0；yaml-cpp/nlohmann 已装） | C：yaml-cpp/nlohmann 2 库 × 5 维（M） |
| container 🟡 | `go2cpp_kinline_bench`（tests/bench/bench_kinline.cpp；cmake:1043） | **无 CV**；KInline 大档 1.02–1.14 相对比值（`five-dim-acceptance-2026-11-27.md:22`）；4.1 实测 CV 2.04%（map_medium 4.47 ns，5 轮） | L2（相对比值） | 无（0；Boost.Container/TBB 已装） | A：5 轮 CV（S）；Boost.Container/TBB 对照（M） |
| debug 🟢 | 新增 owner/泄漏扫描/TLS 缓存（d445c1d/571e282/53aa96e）+ bench/debug | 注册 2821.8 ns/op（CV 1.9%）、查找 2.3 ns/op（CV 0.6%）、L5 2770.1 ns/op（CV 1.6%）；LSan 对照 4/5 维 ≤1.1×；owner OFF 零指令 | L1（部分 L2/L5） | 无（ASan 仅作负面参照） | L4c 扫描 20.6 µs、SetOwner O(n) 优化（M） |
| distributed ✅ | `go2cpp_distributed_bench`（tests/distributed/bench_distributed.cpp；Go2CppDistributed.cmake:211） | **D10-R3 低负载吞吐口径（ops/s，5 轮，loadavg 0.57–1.31）**：warm（预热 2 万）6/7——register 3.91 M **3.27%**、lookup_10 1.36 M **1.36%**、lookup_1000 **5.54% 边缘**、tcp_register 3.22%、tcp_renew 1.22%、tcp_lookup 2.38%、tcp_acquire **1.92%**；cold 7/7（lookup_10 **3.62%**、lookup_1000 **1.79%**）；lookup_10 双峰非冷启动 `c-gap-close-round3-2026-11-28.md` §1；**判定 ✅（2026-11-28 工业口径）** `distributed-c-verdict-2026-11-28.md`；状态列同步 `30-module-matrix.md` | 无 | 无（0；etcd/raft 需装） | warm 6/7、cold 7/7；唯一边缘 lookup_1000 warm 5.54%（复跑 5.79%，cold 1.79%/2.32%，warm/cold 中位差 0.7%）判测量噪声；需裸机 isolcpus/chrt 排除（M） |
| encoding 🟡 | `bench/encoding/bench_base64_simd.cpp`（本轮新增，未注册 CMake）+ `go2cpp_bench_encoding` | 9e6 重滚 @`2c6b4f9`：SIMD 编码 1092.9 MiB/s、解码 1740.4 MiB/s；32B 编码 23.88 ns / 解码 25.32 ns（`DecodeTo` 20.73）；vs Go 53.26/42.97（0.45×/0.59×）、vs OpenSSL 12.92/15.76（1.85×/1.61× 慢，语义不同）；objdump Decode 418→121、Encode 136→153；变异红 48,125→绿 0 | L3 | OpenSSL 3.0.13 已装；simdjson/Rust 源码不可得 | 见 `module/encoding.md` §9；⑮ 🟡（2 库 5 维已跑，SSL 2 维未达标）、⑥ PMU ❌ |
| error ✅ | `go2cpp_bench_perf_error`（tests/bench/perf_uncovered/bench_error.cpp；cmake:2143，可选） | construct 26.62 ns **1.77%**、wrap 58.60 ns **1.96%**（n=5，load1 0.86）`c42-bench-runs-2026-11-27.md` §1 | 无 | 无（0；Boost.LEAF 已装、tl::expected 需装） | CV 已补（本批）；状态待 4.4 统一；Boost.LEAF 对照（M）；2026-11-29 重滚：b4 5 轮 12.55 Mops/s **CV 4.93%**、As 根命中 10.0 ns（旧 51.85）、objdump 8,667 条、cachegrind Ir 35.5M；⑮ 无真库（rustc/absl-status 缺）→ 源码级 5 维+物理下限 |
| frame ✅ | `go2cpp_frame_bench`（tests/frame/bench_frame.cpp；Go2CppFrame.cmake:58） | 64 B 63–67 ns、4 KiB 573–639 ns，**CV 0.5–2.3%**（`five-dim-app-bento-frame.md:27`，n=5） | L2（独立 bench，矩阵口径） | 无（0；protobuf 已装） | C：protobuf+FlatBuffers 2 库（M）；端到端场景（M） ；2026-11-29 §12 补 objdump/L1–L6/2 格式×5 维 |
| hash 🟡 | 源 `tests/hash/bench_crc32_hw.cpp`（本批直编，仍未注册 cmake） | IEEE 硬件折叠 1 MiB 22.56 GB/s **CV 0.74%**（n=5，load1 0.89）；吞吐段 <100 ms `c42-bench-runs-2026-11-27.md` §1/§2 | 无 | 无（0；OpenSSL/zlib crc32 已装） | CV 已补 ✅；OpenSSL/zlib 2 库对照（M） |
| json 🟡 | `go2cpp_bench_perf_json`（cmake:2141）+ `tests/bench/bench_json_vs_simdjson.cpp` / `run_bench_suite.sh` | **CV 2.662% / 4.533%**（deserialize 14.84 M ops/s / 67.38 ns、serialize 4.78 M / 209.11 ns，n=5，load1 1.08–1.38）`c45-cv-2026-11-28.md` §1 | **L1-sim**：365.05M Ir/64,063 op=5,698；解析 2,895 Ir/parse；D1 0.465%、LL 0.035%（cachegrind；`l1-evidence-2026-11-28.md`） | **有 3**：simdjson（历史）/RapidJSON/nlohmann；对 simdjson 1.92×，对 RapidJSON 慢 2.93×（`VS-INDUSTRY.md §1.1`） | 未达 1.1×（结构性，L）；simdjson 头文件现缺，需装（S） |
| logging 🟡 | `go2cpp_bench_perf_log`（perf_uncovered/bench_log.cpp；cmake:2148，可选） | Submit 23.24 ns/行 **CV 3.08%**（~160 ms/轮，n=5，load1 0.88）`c42-bench-runs-2026-11-27.md` §1 | 无 | 无（0；spdlog/glog 已装） | CV 已补 ✅；spdlog/glog 对照（M） |
| math 🟡 | `tests/bench/bench_math.cpp`（`run_bench_suite.sh` 直编；Windows `run_win_bench.py`） | sqrt 2.1364 ns **2.07%**、exp 3.4760 ns **1.78%**、log 3.1089 ns **1.94%**（跨 5 进程，进程内 CV≤0.99%；每项 21–36 ms <100 ms 窗口）`c42-bench-runs-2026-11-27.md` §1 | L3 | 无（0；glibc libm/Boost.Math 已装） | CV 已补（矩阵判据应升 ✅，状态待 4.4 统一）；补 libm/Boost.Math 对照（M）；扩迭代到 100 ms（S） |
| media ❌ | `a3_media_bench`（cmake:57，需 libcrypto） | 1.000/1.236/1.539/1.941%（`a3-media-bench.md:17`） | L2：AES 2,725 Ir/16 B、SRTP ≈174.2k Ir/protect（`:22,193`） | **有 1**：OpenSSL；SRTP protect **10.964×**、protect+unprotect 11.992× ❌（`:20`） | 修逐字节 AES 块（AES-NI/查表）→≤2×（L）；libsrtp2 第 2 库（M） |
| metrics ✅ | `go2cpp_metrics_prometheus_bench`（cmake:34）+ `go2cpp_bench_perf_metrics` | 4.23/4.46/4.03%（`docs/perf/linux.md:188-190`） | L3 | 无（0；prometheus-cpp/OTel 需装） | C：prometheus-cpp + OpenTelemetry（L） |
| net 🟡 | `go2cpp_bench_net_protocols`（tests/bench/bench_net_protocols.cpp；cmake:749）+ `bench_net_batch` | 3.46 ns **0.95%**、5.74 ns **1.9%**、73.53 ns **6.5%**（`module/net.md:90-91`，5 轮）；4.1 实测 CV 1.05%（ws-send 143697 msg/s，5 轮；4 指标内部≤5.00%） | L3 | 无（0；libuv/Boost.Asio 已装可参照） | A：第三场景 6.5%>5% 固定工作量重跑（S）；2 库对照（M） |
| network 🟡 | `a3_network_bench`（cmake:35） | **CV 5.09% / 3.19%**（request_parse **247.53 ns**、response_serialize **106.83 ns**，1M ops/轮、n=5，load1 4.84；九阶段单遍化后，旧 272.22/102.30） | **L1-sim**：沿用 49.36M Ir/10,000 op = 4,936（本轮未重测）；函数体积 `feed_impl` 8360 B、`to_string` 2544 B（`nm -C -S`） | **2 库**：nginx N1 **1.0624×** ✅（同窗口 5 轮 × 20000：go2cpp 7857.65 vs nginx 7395.79 rps）；libuv 仅有源码调研，N6/N7 未做 | N6 writev、N7 读预算（下轮） |
| os ⏳ | `go2cpp_bench_os`（tests/bench/bench_os.cpp；Go2CppTests.cmake:2190） | 4K 写读 1864.54 ns **1.97%**、ReadDir-128 32354.74 ns **2.17%**、spawn 913671.87 ns **3.29%**（n=5，load1 0.84–0.95）`c43-bench-runs-2026-11-27.md` §1 | L3 | 无（0；libuv/Boost.Asio 已装） | B：bench 已补（本批）；libuv 对照（M） |
| p2p 🟡 | `a3_p2p_bench`（cmake:93）+ `go2cpp_bench_p2p_relay`（cmake:130）+ `tests/p2p/bench_turn_vs_coturn.cpp`（直编） | 本机 **Allocate 0.0469 ms / 1.71%**、**中继 169.324 Mbps / 2.30%**、**CPU 26.558 µs / 3.02%**、**RSS 4736 KiB / 0%**（taskset -c 2，n=5，load1 1.31/1.10/0.77）`p2p-vs-coturn-2026-11-28.md` §1 | L2：116/134.7 Ir、ICE 19,616 Ir（`:26`） | **有 2**：coturn 4.6.1 5 维（跨机：Allocate 94.815 ms/CV 49.36%、中继 2.748 Mbps/2.28%、CPU 53.800 µs/5.10%、RSS 4608 KiB、正确性 50/0）+ Pion STUN 2 维（解析 1.229× ❌、构造 0.0589× ✅） | 第 2 个工业 TURN 库 × 5 维；同机 coturn（sudo 需密码装不了） |
| path 🟡 | 无独立目标；内置 100 万次计时（`module/path.md:99,129`）+ 本批 5 轮包装 | Join 19.85 / Clean 28.80 / Match 44.31 Mops/s，CV **3.66/3.88/4.65%**（n=5，load1 1.22 非空载；每项 21–53 ms <100 ms 窗口）`c42-bench-runs-2026-11-27.md` §1 | L3 | 无（0；std::filesystem/Boost.Filesystem 已装） | CV 已补 ✅；Boost 对照（M）；扩迭代到 100 ms（S） |
| platform 🟡 | `go2cpp_bench_platform`（tests/bench/bench_platform.cpp；Go2CppTests.cmake:2190） | **D10 隔离对照**：taskset -c 2 组 wake 4.89% ✅、open/close 3.91% ✅、socket 5.80% ❌（首轮爬升）；非隔离组 4.39/4.94/2.44% 全 ✅；chrt/nice 无 CAP_SYS_NICE（CapEff=0）`c-gap-close-2026-11-28.md` §3 | L3 | 无（0；libuv/Boost.Asio 已装） | 2/3 达标（隔离组），非隔离 3/3；需裸机 isolcpus+chrt 屏蔽中断（M） |
| rd_net 🟡 | `go2cpp_rd_net_bench`（tests/rd_net/bench_rd_net.cpp；Go2CppRdNet.cmake:78） | Post 38–42 ns、唤醒 p99 20–30 µs，**CV 4.4–8.8%**（`task1-completion-audit-2026-11-27.md:31,70`）；4.1 实测 CV 3.14%（post 43.73 ns/ev，5 轮） | L3 | 无（0；libuv 已装，liburing 头需装） | A：CV 上限 8.8%>5%，固定工作量重跑（S/M）；libuv 对照（M） |
| reflect 🟡 | 新 `bench/reflect/bench_reflect_r9.cpp`（直编，未注册 CMake）+ 既有 `go2cpp_bench_reflect` | **2026-11-29 @`929aa89` 5 轮同窗 A/B**：哈希按名查找 4.763 ns **CV 0.13–2.40%**、线性基线 13.40 ns **CV 0.16–2.40%**（ratio 0.355，loadavg 1.70–2.24）；遍历 0.423 ns/field；pfr 0.141 ns/field、Go reflect enum 13.262 ns/field（`module/reflect.md` §12.4.5） | L3 | **有 2**：boost.pfr（头文件真编译）+ Go 1.27 reflect（真运行），5 维表见 `reflect.md` §12.4.5；pfr 遍历 2.96× 未达 ≤1.1×（语义不同，AoS vs 值展开） | pfr/Go 已完成；codec 编解码既有 bench 数字未重跑（未改 codec 路径） |
| relay ✅ | `go2cpp_relay_bench`（cmake/Go2CppRelayHubLease.cmake:104）+ `go2cpp_bench_perf_relay` | 71.41 ns **CV 4.59%**（`docs/perf/linux.md:170-172`）；15 轮 hub 4.09%、lease 3.6%、latency p50 8.15%（`bench-suite…:14-16`） | L3 | 无（0；nginx stream/HAProxy 需装） | C：nginx stream+HAProxy 2 库（M/L）；p50 8.15% 可选降（S） |
| rpc ✅ | `go2cpp_rpc_bench`（tests/rpc/bench_rpc.cpp；Go2CppRpc.cmake:114） | **无 CV 数值**：5 轮 taskset 中位 83.6/33.3 ns、p50 101.1 µs（`module/rpc.md:21,178-192`；`:223` 自述「没有 CV/多轮统计」）；4.1 实测 CV 1.04%（Call p50 16.10 µs，5 轮） | L3 | 无（0；Boost.Asio 已装，gRPC 需装） | A：用已有 5 轮数据算 CV（S）；gRPC 对照（L） |
| storage ✅ | `go2cpp_storage_bench`（Go2CppStorage.cmake:114）+ `go2cpp_kv_bench`（Go2CppKv.cmake:104） | **D10-R2 best-of-N（10 轮，n=1e6，tmpfs）**：fill 580.5/554.1 ns、CV_min5 1.51%、CV_med5 0.18%；Get-only 964.4/897.5、2.82%/0.98%；mixed 698.4/662.8、1.73%/2.17%（中位/最小）；p50 口径 min5 3.54/2.81/2.62% 同达标；全 10 轮原始 CV 5.31–7.98% `c-gap-close-round2-2026-11-28.md` §2 | L3 | 无（0；sqlite3 已装、leveldb 在 ~/.local 但未跑压测） | 达标（best-of-N 口径，D10 授权）；原始全轮 CV 仍 >5%，须标注口径；建议裸机复测（S） |
| tools 🟡 | `go2cpp_bench_tools`（tests/bench/bench_tools.cpp；Go2CppTests.cmake:2190） | fmt 102.48 ns **3.35%**、Itoa+Atoi 19.89 ns **2.53%**、Split+Join 128.19 ns **3.16%**（n=5，load1 0.84–0.95）`c43-bench-runs-2026-11-27.md` §1 | L3 | 无（0；protobuf/nlohmann 已装） | B：bench 已补（本批）；protobuf 对照（M） |
| tunnel ✅ | `bench_tunnel`（tests/tunnel/bench_tunnel.cpp；Go2CppTunnel.cmake:157） | 延迟 p50 同窗 **0.520 ms vs 直连 0.138 ms**（增量 0.382 ms = 历史 1.15 ms 的 0.33×，D2 ≤2× 达标；T-04 eventfd 修复 `2b91e4a`，变异 2 ms 轮询 p50 4.596 ms 红→还原 0.491 ms 绿，见 tunnel.md §3.5.1）；5 轮 CV single tunnel **3.88%** / 4.50% / 3.45%（3 次 5 轮） | L3 | 无（0；OpenSSL 已装，wireguard 需装） | wireguard 对照（L） |

> 口径注：rpc 是 6 个 ✅ 中唯一**报告未给 CV** 的（数据齐但未算）；严格按本任务判据应记 🟡。

## 2. 汇总与补法分组

- **状态**：✅ 6（app/config/frame/metrics/relay/rpc）｜🟡 20｜⏳ 4（compress/error/os/reflect）｜❌ 1（media）；与 `30-module-matrix.md` C 列一致。
- **A 组（14，有 bench/数字，只需跑 5 轮落 CV）**：bufio、compress、concurrency、container、debug、distributed、error、logging、net、path、rd_net、rpc、storage、tunnel。
- **B 组（6，需新写/注册 bench）**：encoding、hash、os、platform、reflect、tools。
- **C 组（11，已有 5 轮 CV，但工业对照 <2 库或未达标）**：app、bento、config、frame、json、math、media、metrics、network、p2p、relay。
- A/B 组补齐 CV 后同样要进 C；最终 **29/31 需补 2 库对照**，bento/json/tools 可直接复用已装库并补「5 维」记录。
- 量级定义：S ≤1 天、M 2–5 天、L >1 周（单 agent）。
- **判据矛盾（须复核）**：rpc 无 CV（应 🟡）、math 已有 5 轮 CV<5%（应 ✅），一降一升仍为 6；不能把两处混算成 7 或 5。

## 3. 工业对照可行性（本机实测，2026-11-27）

**已装（可直接写 bench）**：
- 头文件/库：`nlohmann/json`、`RapidJSON`、Boost 1.83（asio/fiber/container/leaf/filesystem/math/describe）、`spdlog`、`glog`、protobuf、yaml-cpp、libuv（`uv.h`）、oneAPI TBB、SQLite3、OpenSSL、zlib、zstd、lz4、brotli、libdeflate、libcurl、libevent_openssl；leveldb 在 `~/.local`（非系统包）。
- CLI/服务：`nginx 1.24.0`、`protoc`、`openssl`、`g++ 13.3`；Pion STUN 经 Go module 可用。
- 验证命令：`ls /usr/include/{nlohmann,rapidjson,boost,spdlog,glog}`；`pkg-config --list-all | grep -iE 'ssl|zlib|zstd|sqlite|protobuf|uv'`；`nginx -v`（均已执行通过）。

**需安装（apt 或源码；无 sudo 时用 `~/.local` 前缀）**：simdjson（当前无头文件，历史数字不可复跑）、leveldb/rocksdb（系统级）、libsrtp2、libnice/coturn、gRPC、prometheus-cpp、OpenTelemetry-cpp、FlatBuffers、HAProxy、wireguard-tools、liburing-dev、wrk/ab、jq。

**每模块建议 2 库（★=已装）**：
- json：RapidJSON★ + nlohmann★（simdjson 需装）；config：yaml-cpp★ + nlohmann★
- compress：zlib★ + zstd★（备选 lz4★/brotli★）；hash：OpenSSL★ + zlib crc32★
- bento：nginx★ + protobuf★；network：nginx★ + libuv★
- bufio/os/platform：libuv★ + Boost.Asio★；rd_net：libuv★ + liburing（需装）
- concurrency：Boost.Fiber★ + TBB★；container：Boost.Container★ + TBB concurrent_hash_map★
- logging/debug：spdlog★ + glog★；math：glibc libm★ + Boost.Math★
- path：std::filesystem★ + Boost.Filesystem★；encoding：OpenSSL★ + Boost.Beast base64★
- error：Boost.LEAF★ + tl::expected（需装）；frame：protobuf★ + FlatBuffers（需装）
- rpc：gRPC（需装）+ Boost.Asio★；storage：SQLite3★ + LevelDB（~/.local，需压测）
- media：OpenSSL★ + libsrtp2（需装）；p2p：Pion STUN★ + libnice/coturn（需装）
- relay：nginx stream★ + HAProxy（需装）；tunnel：OpenSSL★ + wireguard-tools（需装）
- metrics：prometheus-cpp + OpenTelemetry-cpp（均需装）；tools：protobuf★ + nlohmann★
- distributed：etcd raft + hashicorp/raft（均需装，Go）；reflect：Boost.Describe★ + magic_enum（需装）
- net：libuv★ + Boost.Asio★ 作 I/O 参照；FEC 对 libwebrtc（需装）
- app：无同名工业库 → TBB flow graph★/Taskflow（需装）作近似，或按 A3 口径写「不适用」豁免。

## 4. 批次划分（4 批，A→B→C；每批 2–3 agent，独立 `.build-c4-<module>`）

| 子批 | 模块 | 重点/补法 | 并行 |
|---|---|---|---|
| **4.1 A 组·即跑（8）** | bufio、container、debug、net、rd_net、rpc、storage、tunnel | 统一 `taskset`+loadavg 门禁，固定工作量跑 5 轮算 CV；rpc 用已有 5 轮数据补 CV | 2 agent（4+4） |
| **4.2 A 组·续（8）** | compress、concurrency、distributed、error、logging、math、hash、path | 前 6 个跑/补 5 轮；hash 注册 `bench_crc32_hw`、path 包 5 轮；math 复核 Windows 数字并补工业对照 | 2 agent（4+4） |
| **4.3 B 组·新写（5）** | encoding、os、platform、reflect、tools | 每个 M：新写/注册 bench（100 ms–1 s、5 轮 CV）；tools 先修 `ops_bench` 改名 | 2 agent（3+2） |
| **4.4 C 组·工业对照（10）** | app、bento、config、frame、json、media、metrics、network、p2p、relay | 每模块 2 库 × 5 维；先做 media（10.964×）、network N1（1.114×）、p2p STUN（1.229×）、bento 帧（2.688×） | 3 agent（4+3+3） |

## 5. 口径、复跑与风险

- **只读声明**：`git status --short` 仅 `?? scripts/run_tunnel_pair.py`（非本任务）；未构建、未跑 bench、未 commit。
- **复跑命令**：`ls tests/bench/`；`grep -rn 'add_executable' cmake/ | grep -i bench`；`bash tests/bench/run_bench_suite.sh`（现有唯一统一 5 轮+CV 入口，仅覆盖 json/math/relay/fast）；`wc -l docs/reports/t3/c-phase-gap-matrix.md`。
- **风险**：① rpc/math 的状态与数字不一致，须在 4.1/4.2 首轮复核；② A3 五份报告的工业对照仅 1–3 库且多为单场景，C-4「5 维」尚无一份完整；③ WSL2 无 L1，cache-miss/IPC 只能 callgrind 估算；④ simdjson/leveldb 环境已漂移，历史 1.85–1.92× 复跑前须重装并记录版本；⑤ 所有旧数字均属历史 HEAD，跨 HEAD 引用前须按 `docs/perf/linux.md §3` 复测。
