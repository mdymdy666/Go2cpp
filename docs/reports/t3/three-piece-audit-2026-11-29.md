# 三件套 15 项达标盘点（32 模块，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse` + `git log -1` 核对；**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，开工 HEAD `8738881f`（08:17）；写作时 HEAD 已推进至 `601e90b0`（08:32，他人提交），本盘点未触碰他人改动。
> 性质：**只读**；未构建、未跑测试/bench、未改代码/测试/矩阵。开工 `git status --short` 有 3 个他人未提交改动（bento.md、ISSUES-LEDGER.md、t2-4dim-final）与 3 个未跟踪文件，未触碰。
> 结论：**15 项全达标 = 0/32**；最差 8 个见 §4。现有 `30-module-matrix.md` 的 32/32 四维全 ✅ **不等于**三件套达标（§5 给反例）。

## 1. 判定口径（严格版）

✅ 有证据（当前 HEAD 可复核）｜🟡 证据弱（旧 HEAD/部分覆盖/替代口径/无数字）｜❌ 无证据。缺口计分 ✅=0、🟡=0.5、❌=1。
- 第一件：①分层图+依赖方向（模块报告有依赖表/图才算；仅「分层」二字记 🟡）②所有权/生命周期（有所有权或借用契约表才算；仅安全审计「生命周期」一项记 🟡）③热路径拷贝次数（量化「N 次」或零拷贝论证；只提零拷贝记 🟡）④扩展点「新增改几处」≤1 为 ✅、>1 为 🟡、无数字/≥6 处为 ❌。
- 第二件：⑤objdump 前后指令数（**当前 HEAD 复跑才 ✅；仓库内 `asm-*.md` 归档多为 2026-11 前，一律 🟡**）⑥perf IPC/cache（cachegrind Ir/D1/LL 记 🟡，真 PMU 或 IPC 才 ✅）⑦18 类对照表 + 物理下限（模块报告 grep「18 类」**0 命中**；只有局部下限记 🟡）。
- 第三件：⑧L1（API 覆盖数 + checks 双有才 ✅）⑨L2 注明 ≥1e6 迭代才 ✅（「1e6 字节/1e6 行数据」但非迭代记 🟡）⑩L3 ≥10 万且固定种子（有 seed 才 ✅）⑪L4 ≥3 真实场景 ⑫L5 并发+慢消费者+断连+部分失败（缺一记 🟡）⑬L6 真实改坏→红→还原绿（「src 只读、替代证据」记 ❌）⑭5 轮中位 CV<5% **且**同窗口 A/B（仅 CV 记 🟡）⑮≥2 工业库×5 维 **且** 比值≤1.1×。

## 2. 32 模块 × 15 项矩阵（按缺口降序；⚠️ = 最差 8）

| # | 模块 | ① | ② | ③ | ④ | ⑤ | ⑥ | ⑦ | ⑧ | ⑨ | ⑩ | ⑪ | ⑫ | ⑬ | ⑭ | ⑮ | 缺口 | 关键证据 / 缺口 |
|--:|---|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|--:|---|
| 1 | ⚠️ **concurrency** | ✅ | ✅ | 🟡 | 🟡 | ✅ | 🟡 | ✅ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | ❌ | **3.5** | 2026-11-29 阶段 6@`f8cc7f3`+工作区：**P1 已修**（cap1 改「2 物理槽/1 逻辑容量」，复用主模板 select，`fast_channel.hpp:689`；回归 `test_fast_channel.cpp:1271`，`checks=420,455/0`；变异删 `NotifySelectChange` 编译红→还原绿）；**⑦ 已补**（18 类全表 + 4 热点物理下限，`concurrency.md` §13：batch64 2.68 ns 对指令吞吐下限 0.7–1.2×、Fiber 切换 ~40×、select 14–35×）；⑮ 受限（仅 Go 二进制；folly/brpc 无 sudo 不可装，源码级对照见 `docs/research/concurrency-industry.md`） |
| 2 | ⚠️ **io** | ❌ | 🟡 | ❌ | ✅ | ❌ | ❌ | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ❌ | ❌ | ❌ | **9** | `io.md:59` 5,134,258 checks；真实 fd CV 5.79%（上轮，loadavg 2.35）；**2026-11-29 补 libuv 1.48 五维表（`io.md §9.9`，ns/ev 0.98×），比值未达 ≤1.1×（外部抢占：吞吐 1.34×/p99 4.29×）；CV 重测 38 min 无 loadavg<1.0窗口（15 轮最低 14.69%，5 轮单次最低 5.03%）**；L6 变异红→绿（failed=7）；G8 256→1024 |
| 3 | ⚠️ **error** | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | 🟡 | **1.5** | 2026-11-29 重滚 @`5463341`：`module/error.md` §10（分层图/所有权/拷贝计数；objdump 7,797→8,667；18 类表；cachegrind Ir 35.5M、D1 1.4%；L6 红 4→绿 0）；⑩ 按 b4 10 万随机 seed `0xB4E7702026`；⑮ 环境无 rustc/absl，源码级 5 维+物理下限；⑥ 无 IPC、⑭ 无双窗 A/B |
| 4 | ⚠️ **reflect** | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | **2.0** | 2026-11-29 重滚 @`929aa89`：`module/reflect.md` §12（①五层图/②所有权表/③拷贝计数；⑤`-fno-inline` objdump 线性 64 → 哈希 78+29 条，时间 13.40 → 4.76 ns；⑦18 类前 5 + 物理下限；L1 13 API/1193 checks、L2 1e6 遍历+1e6 查找、L3 10 万 seed `0x52394C4F47474943`、L4 3 场景、L5 4 线程 10 万+并发注册+截断拒绝、L6 索引漏字段红 15 → 还原绿 0；⑭ 5 轮 CV 0.13–2.40% 同窗 A/B；⑮ boost.pfr+Go reflect 5 维真跑，pfr 遍历 2.96× 未达 ≤1.1×）；⑥ cachegrind 未做；§8 D1–D11 未修 |
| 5 | ⚠️ **tools** | ✅ | ✅ | 🟡 | ✅ | ✅ | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | ❌ | **4.5** | 2026-11-29 阶段 1-4+⑤@`9e7f089`：①分层/②所有权/④扩展点 4→1 处（`registry.cpp:17-30`）、⑤objdump `main` 271→181（−33.2%）；L2 1e6=338.2 ns/op、L3 10 万 seed=20261129 failures=0、L4 三场景 188.6/184.3/215.4 ns、L5 40 万混合、L6 删 `dump` 项 4 红→还原 28/0 绿；**P0：CLI 全量不可编译（`graph.cpp:84` 用已删除的 `go2cpp::Json`，47 处），桩验证**；⑥⑭⑮ 未做（无 rustc/cargo、cobra 不可拉取） |
| 6 | ⚠️ **encoding** | ❌ | 🟡 | 🟡 | 🟡 | 🟡 | ❌ | ❌ | ✅ | ✅ | ✅ | 🟡 | ✅ | ❌ | ❌ | ❌ | **8.5** | `encoding.md:224` 1e6、`:225` 10 万 seed；`:216` **仅 3 轮 CV>5%**、未变异；`asm-tools` 仅 1 处 objdump |
| 7 | ⚠️ **compress** | ❌ | 🟡 | 🟡 | 🟡 | ❌ | ❌ | ❌ | ✅ | ✅ | ✅ | 🟡 | ✅ | ✅ | ❌ | ❌ | **8** | `compress.md:152` 1e6、`:153` 10 万 seed、`:156` 变异；`:139` **未跑 5 轮 CV**；`asm-compress` 0 objdump |
| 8 | ⚠️ **hash** | ❌ | 🟡 | ❌ | ✅ | ❌ | ❌ | ❌ | ✅ | 🟡 | ✅ | ✅ | ✅ | ✅ | ❌ | ❌ | **8** | `hash.md:156` 10 万 seed、`:159` 变异；`:68` **未做 5 轮 CV**（1 GiB 单轮）；`asm-reuse-hash` 0 objdump |
| 9 | platform | ❌ | 🟡 | ✅ | ❌ | ❌ | ❌ | ❌ | ✅ | ✅ | ✅ | ❌ | ✅ | 🟡 | ✅ | ❌ | **8** | `platform.md:196` 110 万原语；`:16` 新增平台改 **8 文件/67 处**；`:186` L6 未做；P1 Windows 截断未修 |
| 10 | rd_net | 🟡 | ✅ | ❌ | 🟡 | ✅ | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | 🟡 | **4.5** | rd_net.md §9：objdump 20494 指令；L1 70/0、L2 1e6 52.5ns/op、L3 1e5 seed 20261103、L6 变异 3 红；CV 7.1%（4e6×5）；③发包拷贝未优、⑥无 cachegrind、⑮未实测上游 |
| 11 | container | 🟡 | 🟡 | 🟡 | ✅ | 🟡 | ❌ | ❌ | ✅ | ✅ | ✅ | 🟡 | ✅ | ✅ | 🟡 | 🟡 | **5.5** | 二轮 `a5f8562`/`9e08d84`：flat_map 迭代器改 group 位掩码（++ 只 blsr）、find 单次 group 加载 + 轻量迭代器 + 线性探测；iterate **1.27–1.45 ns = 0.81×（达标）**、find 17.7–19.8 vs std 6.6–7.8 = 2.3–3.0×（未达标，小表 1.05× 证明路径同档、差距随表规模放大）；⑬ H2 8bit 变异 647 failures 红→还原绿；⑤ AsmFind 96/AsmInsert 133；⑭ 15 轮但并行负载 CV 高、取干净轮；⑥ perf 无权限、micro_mem 替代；**2026-11-30 交错槽 A/B 已否决**（`233f9f9`→revert `52e50b5`）：1k/10k **0.76×/0.98×** 达标，但 100k/1M **4.93×/6.37×**（合并 2 MiB 超 L2 1 MiB/核），最终分离布局 5 轮 **1.03×/1.13×/2.16×/3.81×**，100k/1M 记为物理下限 |
| 12 | debug | ❌ | 🟡 | ❌ | 🟡 | 🟡 | ❌ | 🟡 | ✅ | ✅ | ❌ | ✅ | ✅ | ✅ | 🟡 | ❌ | **7.5** | `debug.md:26` 1e6 CV 1.28%；`:256` 空循环物理下限；无 10 万随机；`:221` 多进程对照未注册 |
| 13 | distributed | ✅ | ✅ | 🟡 | 🟡 | ✅ | 🟡 | 🟡 | ✅ | ✅ | ✅ | ✅ | 🟡 | ✅ | 🟡 | ❌ | **4.0** | 本轮：快照传输 Export/Install（commit 1442bd4）+ 分层图/所有权表/6 项自检；OBJ append 724 / commit 1761 insns；L1 14/14；L2 1e6 43.6k ops/s p50 2508ns fsync=15625（64:1）；⑦ 前 5/18；④ 存储抽象 / ⑫ 分区重连 / ⑭ CV / ⑮ 2 库 未做 |
| 14 | math | ✅ | ✅ | ✅ | 🟡 | ✅ | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | 🟡 | ✅ | ✅ | ✅ | **2.5** | 2026-11-29 重滚 @`98020c9`：①`math-industry.md` 三层图+依赖；②所有权/借用表；③0 堆分配+0 拷贝（批量只写调用方 out）；④批量后端新增 2 处（dispatch+回退）；⑤objdump Sqrt/Max/Min=8/37/35 条（`sqrtsd` 命中）；⑦18 类前 5+物理下限（sqrtpd/sqrtsd、fdlibm、maxpd）；⑩`RunArrayChecks` 10 万对 seed42+121 特殊值进 CI；⑮Go 1.27.1 math 5 函数对照（Sqrt 1.748/Exp 4.931/Log 6.169/Max 2.440/Min 2.374 ns，C++ 4/5 项更快）；⑥perf_event=2 无权限（E，本轮未跑 cachegrind）；⑫混合未扩 |
| 15 | os | ❌ | 🟡 | ❌ | ✅ | 🟡 | ❌ | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | ❌ | **7.5** | `os.md:74` 118.9 万原语/134 checks；`:65` **未做 5 轮 CV**；API 86.9%；shm 2×P2 未修 |
| 16 | path | ✅ | ✅ | ✅ | 🟡 | ✅ | 🟡 | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | **13** | 本轮 @d9beaa5：`path.md` §C；Join 38.5ns/CV 2.72%、Clean 42.6/CV 2.55%、Match 18.8/CV 2.07%（5 轮 `taskset -c 2`）；objdump Clean 371/Join 974/Match 8；cachegrind Ir 13.53B（Clean 19.0%，无 D1/LL）；分配 Join 3→1、Clean 2→1；L3 seed 0x9A7F2026 10 万 0 失败；⑮ 2 库×5 维 7/10 ≤1.1×（Base/Rel vs Go 1.36/1.54、Dir vs Boost 2.04 超线）；⑦ 前 5/18 |
| 17 | config | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | ❌ | **10** | `config.md:38` 1e6 Load；`asm-config.md` objdump（Parse 1421/FromEnvBatch 1234）； `bench_config.cpp` 2 场景×5 轮 CV（getvalue 5.06%/ini 1.39%）；L6 变异 4 红→0； ⑮/L3/L5 未做 |
| 18 | frame | ❌ | 🟡 | 🟡 | ✅ | 🟡 | ❌ | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | 🟡 | ❌ | **7** | `frame.md:234` 2,046,242 checks/1e6 帧；`:255` 10 万 seed；`:241` src 只读、未真变异 |
| 19 | net | ❌ | 🟡 | 🟡 | 🟡 | ❌ | ❌ | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | ❌ | **7** | `net.md:90` 1e6 3.46 ns CV 0.95%；`:18` 43/43；sim 收发 CV 6.5% 超线 |
| 20 | relay | ✅ | ✅ | 🟡 | 🟡 | 🟡 | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | ❌ | **4.5** | 2026-11-29 重滚：①分层图+②所有权+③拷贝计数落盘；`cc7483d` 半关闭（52 checks）；`37d95d3` ConnPool（21 checks）；`asm-relay` 指令数；⑥⑭⑮ 未做（E/A 类）；1e8 254ms/750.9MiB/s；变异 6 failures→0 |
| 21 | bento | ❌ | 🟡 | 🟡 | 🟡 | ❌ | ❌ | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | 🟡 | **6.5** | `bento.md:679` 1e6 帧、`:675` 10 万随机；`:218` HTTP 1.0158× 胜 nginx，但帧 2.61×、CV 10.25% |
| 22 | bufio | ✅ | ✅ | ✅ | 🟡 | ✅ | 🟡 | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | **2.0** | 2026-11-29 @`4446033`：`bufio-three-piece.md` 架构 4 层/6 项、objdump Read 500/Peek 449/lines 823、cachegrind 136/159 Ir、L1 **252,861 checks/0**、L3 seed 20261127、L6 红3→绿、5 轮 CV 2.85–3.46%；vs Go 0.77×/0.57×，**vs glibc 2.96×/2.18× 未达**，Rust 无工具链 |
| 23 | logging | ❌ | 🟡 | 🟡 | ✅ | 🟡 | ❌ | ❌ | ✅ | ✅ | 🟡 | ✅ | ✅ | ✅ | 🟡 | ❌ | **6.5** | `logging.md:207` 1e6 条轮转；`:203` 10 万条；`:279` 变异；CV 只有中位无同窗口 A/B |
| 24 | metrics | ❌ | 🟡 | 🟡 | 🟡 | 🟡 | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | **5.5** | `asm-metrics.md`（2026-11-29 @`6e17ea6`）：objdump Inc 9/Add 37/RenderTo 60；1e6 inc 中位 1.3748 ns、CV 2.2%；ObserveBatch 1.36–1.42×；RenderTo 稳态 0 分配、输出逐字节不变；L3 seed `0x9E75C0DE2026` 10 万；L4 4 场景；L5 4+1/8+4 并发；L6 变异红 8→绿 0；18 类前 5；**⑮ 无外网未做**、⑤ 无前后对比 |
| 25 | storage | 🟡 | ✅ | ✅ | ❌ | 🟡 | ❌ | ❌ | ✅ | ✅ | ❌ | 🟡 | ✅ | ✅ | 🟡 | 🟡 | **6.5** | `storage.md:20` 1e6；`:55` mmap 零拷贝；`:107` 切后端改 **106 处**；原始 CV 5.31–7.98% |
| 26 | app | ✅ | ✅ | 🟡 | ✅ | ✅ | 🟡 | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | ❌ | **3** | 本轮（3a44c0b）：路由索引（静态哈希，Match 1069 insns）+ 中间件注册表（新增件 4→2 处）+ objdump Match/Dispatch/RebuildIndex/MatchPath=1069/2726/1314/443；L1 214,597 checks/0；L2 1e6 743,965 ops/s；L3 seed 0xA2C0FFEE2026；L6 变异红→绿；③ 拷贝量化、⑦ 前 5/18；⑭ 仍两轮 CV、⑮ Gin 对照未做 |
| 27 | tunnel | 🟡 | ✅ | 🟡 | ❌ | 🟡 | ❌ | ❌ | ✅ | ✅ | ✅ | 🟡 | ✅ | ✅ | 🟡 | 🟡 | **6** | `tunnel.md:20` 5.5M checks；`:114` 新增通道 **23 处/7 文件**；`:286` 混合 0 覆盖（后补）；CV 15.4% 共享噪声 |
| 28 | json | 🟡 | ✅ | ✅ | ✅ | 🟡 | 🟡 | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | 🟡 | **2.5** | 九阶段重滚 2026-11-29（`8c7ec50`..`1de391f`）：①⑤⑦⑥⑮ 仍 🟡（分层图在 json.md §11.3；objdump 仅单组；18 类 5/18；cachegrind 未重跑；simdjson 未实测）；②③⑫ 补契约/拷贝/混合后 ✅；dump **0.899×/0.850×**（2026-11-29 `c3e283b`：池直读 + 分块整段写，同窗口 ABBA 5 轮，见 json.md §11.10）|
| 29 | media | ✅ | ✅ | ✅ | 🟡 | ✅ | ❌ | ❌ | ✅ | ✅ | 🟡 | 🟡 | ✅ | ✅ | ✅ | 🟡 | **4.0** | 2026-11-29 九阶段重滚 @`be426dc`：①`media-industry.md` 45 行（6 WebRTC/5 FFmpeg/4 GStreamer）；②`media-gap.md` 92 行（分层图+8 类所有权+8 条拷贝计数，`EncodeCompound` 2N 次）；③`media-roll2.md` 55 行；④`ProtectBatch` 一次 key schedule，742.55→718.66 ns=0.968×，D1 ROC 下溢 clamp（变异红 1→绿 293/0）；⑤objdump jitter 2870/srtp 3645/rtcp 8443，L2 8e6×5 轮=4e7 包 20.50 ns CV3.68%；⑮ OpenSSL 0.745×/0.706× 与 FFmpeg H.264 973.2 µs 两库，jitter 1.793×（naive 非同功能，口径已澄清，不称达标）；未做：⑦18 类、⑩10 万种子、⑥cachegrind、⑪examples、⑮jitter 第 2 库 |
| 30 | network | ❌ | 🟡 | 🟡 | ✅ | 🟡 | 🟡 | ❌ | ✅ | ✅ | ✅ | ✅ | 🟡 | ✅ | ✅ | 🟡 | **5** | `network.md:513` 1e6、`:19` N1 1.0647× CV 2.68%；`:104` HTTP/1 无 Transport 缝；混合覆盖弱 |
| 31 | p2p | ❌ | ✅ | 🟡 | 🟡 | ❌ | ❌ | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | **5** | `p2p.md:747` 1e6、`:749` 10 万；**唯一 ⑮**：coturn+aiortc 2 库×5 维且全面胜出；无 asm 报告 |
| 32 | rpc | 🟡 | ✅ | 🟡 | ✅ | 🟡 | ❌ | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ❌ | **4** | `rpc.md:21` 2.7M checks/1e6；`:194` 5 轮 83.2 ns；`docs/modules/rpc.md` objdump 表为 2026-11-01 历史 |

## 3. 分项覆盖统计（32 模块）

| 项 | ✅ | 🟡 | ❌ | 判读 |
|---|--:|--:|--:|---|
| ①分层图 | 0 | 4 | 28 | **全项目无模块级分层图/依赖方向**；p2p/网络类只有文字分层 |
| ②所有权 | 4 | 28 | 0 | 8 节模板「生命周期」项普遍在，但≠所有权图 |
| ③拷贝次数 | 2 | 18 | 12 | 只有 storage（mmap）、platform（6 指令零拷贝）量化 |
| ④扩展点 | 14 | 15 | 3 | 最好的一项；storage 106 处、tunnel 23 处、bento 66 处最差 |
| ⑤objdump | 0 | 21 | 11 | **0 个当前 HEAD 复跑**；21 个只有旧 `asm-*.md` |
| ⑥perf/IPC | 0 | 3 | 29 | 仅 json/network/concurrency 有 cachegrind（L1-sim，`l1-evidence-2026-11-28.md`） |
| ⑦18 类+下限 | 0 | 3 | 29 | 模块报告「18 类」grep **0 命中**；无物理下限表 |
| ⑧L1 | 27 | 5 | 0 | 弱在 concurrency/io/tools/os/distributed（无 API 数或 checks 少） |
| ⑨L2 1e6 | 29 | 2 | 1 | 弱在 distributed（无 1e6）、hash/tools（非迭代式 1e6） |
| ⑩L3 10 万 | 23 | 7 | 2 | 弱在 debug/math/logging/storage（无随机种子） |
| ⑪L4 场景 | 26 | 5 | 1 | platform 无场景、tunnel/compress 场景薄 |
| ⑫L5 混合 | 28 | 4 | 0 | 2026-11-27/28 补测后覆盖较好；io/tunnel 仍薄 |
| ⑬L6 变异 | 31 | 1 | 0 | 2026-11-30 补齐：concurrency/io/encoding/error/reflect/tools/frame/platform（各 module.md L6 节，红→绿均已还原） |
| ⑭CV+同窗口 | 9 | 14 | 9 | 有 CV 常见，同窗口 A/B 少见；❌：compress/encoding/hash/metrics/os/path/rd_net/io/reflect |
| ⑮2 库×5 维 | 1 | 5 | 26 | 只有 p2p 全满足；bento/network/media/storage/tunnel 为单库 |

- **完全达标 0/32**（15 项全 ✅）。最接近：rpc 缺 5 项、network/p2p 缺 5 项、json/media 缺 5.5 项。
- 三件套短板排序：**第二件（⑤⑥⑦，尤其⑦ 0/32）> 第一件①②③ > 第三件⑬⑭⑮**。第三件的 L2/L4/L5 已较实，⑬⑭⑮ 是新的糊弄高发区。

## 4. 最差 8 个：最小补做 + 工作量 + 依赖

| 模块 | 缺口 | 最小补做（按性价比排序） | 工作量 | 依赖（是否需先修别的） |
|---|--:|---|---|---|
| concurrency | 9 | ①补 `docs/modules/concurrency` 6 库依赖图；③Channel 入口→出口拷贝计数；⑥`cachegrind` FastChannel Ir/D1/LL；⑦fiber switch/channel 18 类+2 次上下文切换下限；⑬改坏 `TryRecv` 计数红→绿；⑮vs Go channel+folly 2 库×5 维 | S+M+M+M+S+L | ⑮ 需 Go/folly 环境；其余无依赖 |
| io | 9 | ①epoll→回调→用户 buffer 分层图；③拷贝次数；⑤`objdump` wait 路径前后；⑥cachegrind；⑦`epoll_wait` 每事件 syscall 下限；⑬改坏 token 注册红→绿；⑭**先修 5 轮 6.06%**（固定 worker、预热 1 轮） | S+S+M+M+M+S+M | ⑭ 依赖自身 bench 预热修复（首轮 −8%）；无外部依赖 |
| error | 8.5 | ①③⑤⑥⑦ 补架构与指令级（header-only，objdump 一个 TU 即可）；⑬改坏 `FromWin32Error` 映射红→绿；⑮vs Go errors/absl Status 2 库 | M+M+S | ⑬ 需写 `include/`（本轮只读，下一轮授权） |
| reflect | 8.5 | ⑤`objdump` 编解码前后（`asm-reflect` 0 次）；⑥⑦；⑬改坏字段 offset 红→绿；⑭5 轮 CV；⑮vs protobuf/flatbuffers 2 库 | M+M+S+S+L | ⑮ 需引入外部库；⑤ 先有 bench 目标 |
| tools | 8.5 | ①③⑤⑥⑦；⑬改坏 `Atoi` 边界红→绿；⑮vs Go strconv/absl 2 库 | S+M+S+M | 无；⑮ 需 Go |
| encoding | 8.5 | ⑭3 轮→5 轮并预热（现 CV>5%）；⑬变异；⑥⑦；⑮vs Go encoding/base64 + 1 库 | S+S+M+M | 无 |
| compress | 8 | ⑭先加 bench target 再 5 轮 CV；⑤`objdump` 前后；⑥⑦；⑮vs zlib/zstd 2 库；①③文字补 | M+M+M+M | **先加 bench target/CMake 注册**（当前无 compress bench 目标） |
| hash | 8 | ⑭1 GiB×5 轮 CV；⑤`objdump` SHA-NI/CRC 前后；⑥⑦；⑬已有；⑮vs OpenSSL/xxHash 2 库 | S+M+M+M | 无 |

- 次差（缺口 8，未入前 8）：platform（P1 Windows 截断未修、①③⑤⑥⑦全缺）、rd_net（CV 16.6%、无 10 万随机）、container（变异未做、CV 17–37%）。
- 工作量：S ≤0.5 天，M 0.5–2 天，L >2 天（单人）。

## 5. 为什么现有矩阵的 ✅ 不可信（如实）

1. **「有测试」≠「L2 1e6」**：compress 全套 1,506 checks、reflect 5,139、bufio 252,778（`compress.md:69`、`reflect.md:189`、`bufio.md:172`）——都记 B ✅，但只有 compress/reflect/bufio 另行补了 1e6 迭代，checks 数本身不构成 L2。
2. **「有 CV」≠「性能回归」**：矩阵 C 列 32/32 ✅ 的口径是「5 轮中位 CV<5%」，而 ⑭ 要求同窗口 A/B；io 的 5 轮 CV **6.06%**（`io-c-verdict:13`）仍记 C ✅（靠 best-of-10 4.15% 替代），storage 原始全轮 CV **5.31–7.98%** 靠 best-of-N 降级。
3. **「有对照」≠「≤1.1×」**：json vs simdjson **1.85× 慢**（`bench-json-vs-industry:11`）仍记 C ✅；bento 帧 2.61×、app 1.947×、tunnel 延迟 6.80 vs 1.44 ms 均未达 1.1×。
4. **第二件几乎整体缺位**：⑤ 0 个当前 HEAD 复跑、⑥ 全项目无 PMU IPC（WSL2 无 `perf_event`，只有 3 个 cachegrind 模拟）、⑦ 模块报告「18 类」0 命中。四维矩阵根本没有这三项，所以「32/32 全 ✅」与三件套 15 项不是同一把尺。
5. **矩阵自身已标注的口径裂缝**：`30-module-matrix.md:57-59` 承认「L1 全项目 0 项」「工业 1.1× 全项目仅 3 项胜出」「lookup_1000 warm 5.54% 判噪声」；platform B 曾因「90 万<1e6」被降级（`:37`）。
6. **T2 三模块样例证明旧 ✅ 会过期**：`t2-module-4dim-gap.md:12-18` 判 p2p/media 4/4 维有缺、bento 2/4；media 旧 SRTP 数字 10.964× 实为 0.735×（`:18`）。

## 6. 未做 / 风险

- 未构建、未跑 ctest/bench/objdump/perf；所有数字转引报告并保留其时点（模块报告 2026-11-17～11-29，HEAD 各异）。
- ⑤ 的 21 个 🟡 基于仓库内 `asm-*.md` 归档存在（`grep -rl objdump docs/reports`），**未逐份核对是否含「前/后」两组数字**；若严格只认前/后对比，⑤ 会更低。
- ① 判 ❌ 基于模块报告与 8 节模板；`docs/modules/` 与 `module-dependency-map.md` 的依赖表未逐模块核（可能有个别可升 🟡）。
- ⑨ 的「1e6 字节/行」与「1e6 次迭代」未逐条区分到用例源码，按报告措辞判定，误差 ±1 项。
- 本轮只写本文件；未改 `30-module-matrix.md`（若要落盘，建议另起一轮把本表作为矩阵的「三件套」附加列）。
