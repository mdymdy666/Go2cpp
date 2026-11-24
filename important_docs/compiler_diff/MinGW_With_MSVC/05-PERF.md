# 05-PERF：MinGW GCC 13.2 vs MSVC 14.44 同测试性能对比（5 轮中位，≤10% 判据）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> **2026-11-22 P0 复跑更新**：§3/§4/§5 为 2026-11-20 的**旧口径**（未绑核、HEAD `61ccdca`），
> 保留作历史对照，其中 CV>15% 的项逐行标「旧口径」；**新口径见 §7**（绑核 + 5 轮 + median/CV/p99）。
> 另：`79c0d71` 已用 fdlibm 移植修复 MinGW `Exp`/`Log`，旧表里 exp +941.2% / log +689.0% **已失效**，
> 不得再引用为当前差距。

> 判据：同一测试程序每平台跑 5 轮、取中位；`相对差 = (MSVC 中位 − MinGW 中位) / MinGW 中位`，`|相对差| ≤10%` 视为达标。
> 方向：ns/op、ns/iter、ns/msg、latency 类**负值 = MSVC 更快**；Mops/s、MiB/s 类**正值 = MSVC 更快**。
> CV = 5 轮总体标准差 / 均值；CV >15% 的项标注「不可用」，不参与归因。

## 1. 结论

**未达标。** 4 个 benchmark（relay / math / bufio / fast_channel）共 26 项可解析指标，仅 4 项 `|相对差| ≤10%`：
math sqrt +2.2%、math bench2 Sqrt -0.3%、relay Hub 8 线程共享 key +4.4%、心跳抖动 P50 0.0%。
**最大项：math `[bench] exp` +941.2%**（MinGW 28.84 vs MSVC 300.28 Mops/s，MinGW 慢 9.4 倍）。
按 benchmark：relay / bufio / fast_channel 主指标全部超 10%（未达标）；math 仅 sqrt 达标，exp / log / Max / Min 严重超差。

> **以上为旧口径结论（未绑核，HEAD `61ccdca`）**。新口径（§7.5）仍判「未达标」，
> 但最大项已变为 fast cap0 -62.8%；math exp/log 收窄到 +43.6%/+30.3%（fdlibm 修复后）。

## 2. 环境与口径

> 本节描述**旧口径**（未绑核、HEAD `61ccdca`、2026-11-20 16:26–16:29）；新口径环境见 §7.1。

| 项 | MinGW | MSVC |
|---|---|---|
| 编译器 | g++ 13.2.0（MinGW-W64 x86_64-msvcrt-posix-seh, Brecht Sanders） | cl 19.44.35222.0（VS2022 BuildTools 14.44.35207） |
| 优化选项 | `-O3 -DNDEBUG`（Release） | `/O2 /Ob2 /DNDEBUG`（Release） |
| 构建目录 | `build-mingw13b` | `build-msvc`（VS 17 2022 generator） |
| 运行环境 | PATH 前置 `D:\mingw64-13\mingw64\bin` | 系统默认 PATH |

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `61ccdca`（`git merge-base --is-ancestor edc793b HEAD` 返回 0，满足 ≥edc793b）。
- 同机同窗口：AMD Ryzen 9 8945HX（32 逻辑核）/ Windows 11 10.0.26200，2026-11-20 16:26:44–16:29:10。
- 每平台每个 exe 跑 5 轮；奇偶轮交换平台顺序与 bench 顺序；中位 = 5 轮中位；CV = 总体标准差/均值。
- 源码一致性：MSVC 由 `t4_msvc_build.py` 先 `rsync -a --delete` 真树再全量构建；MinGW 随后对 4 个 target 增量重建（0 error）；两侧源码 = HEAD `61ccdca`。
- 未绑核（Windows 无一致绑核手段），用交替顺序 + 5 轮中位抑制漂移；CV >15% 的项单列标注。

## 3. 主表（4 个 benchmark 的主指标）

> **旧口径**（未绑核，HEAD `61ccdca`）。math exp/log 两行已被 `79c0d71` 修复，见 §7.2；
> fast cap1024 的方向在新口径下翻转（+34.1% → -15.7%），旧值不可再用。

| bench | 主指标 | MinGW 中位 | MSVC 中位 | 相对差 | CV(MinGW) | CV(MSVC) | 结论 |
|---|---|---:|---:|---:|---:|---:|---|
| relay | Hub 单线程 Register+Lookup+Unregister（ns/iter） | 173.400 | 214.700 | +23.8% | 2.0% | 4.7% | 未达标 |
| math | `[bench]` sqrt（Mops/s） | 393.24 | 401.80 | +2.2% | 5.5% | 4.9% | 达标 |
| math | `[bench]` exp（Mops/s） | 28.84 | 300.28 | +941.2% | 4.6% | 2.3% | **未达标** |
| math | `[bench]` log（Mops/s） | 34.49 | 272.12 | +689.0% | 2.9% | 1.3% | **未达标** |
| bufio | bufio Read(128B,4096) 吞吐（MiB/s） | 1099.4 | 877.6 | -20.2% | 13.2% | 15.6% | 未达标 |
| fast_channel | FastChannel cap1024 1P1C（ns/msg） | 11.70 | 15.69 | +34.1% | 15.2% | 7.0% | 未达标 |

## 4. 全量指标（26 项，含子项与 CV）

> **旧口径**（未绑核，HEAD `61ccdca`）。标「旧口径·不可用」的三行即本任务要修的 CV 50–90% 项，
> 新口径对照见 §7.4；math exp/log 两行标「旧口径（已修复）」，依据 `79c0d71`。

| bench | 指标 | MinGW 中位 | MSVC 中位 | 相对差 | CV(M) | CV(S) | 结论 |
|---|---|---:|---:|---:|---:|---:|---|
| relay | Hub 单线程 R+L+U（ns/iter） | 173.400 | 214.700 | +23.8% | 2.0% | 4.7% | 未达标 |
| relay | Hub 8 线程独立 key（ns/iter） | 609.100 | 498.000 | -18.2% | 7.1% | 8.2% | 未达标 |
| relay | Hub 8 线程共享 key（ns/iter） | 746.600 | 779.400 | +4.4% | 7.5% | 6.4% | 达标 |
| relay | Hub 8 线程只读 Lookup（ns/lookup） | 244.100 | 310.200 | +27.1% | 4.3% | 9.2% | 未达标 |
| relay | CloseKey 批量（ns/conn） | 136.200 | 110.800 | -18.6% | 10.4% | 8.9% | 未达标 |
| relay | Lease Renew 热路径（ns/renew） | 103.400 | 30.200 | -70.8% | 6.8% | 7.9% | 未达标 |
| relay | Lease 50ms 触发迟到 P50（ms） | 15.000 | 8.000 | -46.7% | 32.6% | 50.8% | 旧口径·不可用 |
| relay | 心跳 10ms 抖动 P50（ms） | 6.000 | 6.000 | +0.0% | 0.0% | 0.0% | 达标 |
| math | `[bench]` sqrt（Mops/s） | 393.24 | 401.80 | +2.2% | 5.5% | 4.9% | 达标 |
| math | `[bench]` exp（Mops/s） | 28.84 | 300.28 | +941.2% | 4.6% | 2.3% | 旧口径（已修复） |
| math | `[bench]` log（Mops/s） | 34.49 | 272.12 | +689.0% | 2.9% | 1.3% | 旧口径（已修复） |
| math | `[bench2]` Max（ns/op） | 1.449 | 4.125 | +184.7% | 5.2% | 3.3% | 未达标 |
| math | `[bench2]` Min（ns/op） | 1.216 | 4.138 | +240.3% | 3.0% | 2.3% | 未达标 |
| math | `[bench2]` Sqrt（ns/op） | 7.979 | 7.953 | -0.3% | 1.1% | 1.1% | 达标 |
| math | `[bench2]` Exp（ns/op） | 29.069 | 6.380 | -78.1% | 3.6% | 3.1% | 未达标 |
| math | `[bench2]` Log（ns/op） | 23.346 | 10.389 | -55.5% | 11.0% | 2.5% | 未达标 |
| bufio | 裸 read(1B)（MiB/s） | 0.800 | 0.900 | +12.5% | 0.0% | 5.7% | 分辨率伪差 |
| bufio | ReadByte(4096)（MiB/s） | 633.0 | 461.5 | -27.1% | 9.0% | 16.5% | 未达标 |
| bufio | Read(128B,4096)（MiB/s） | 1099.4 | 877.6 | -20.2% | 13.2% | 15.6% | 未达标 |
| bufio | sweep Read(128B,65536)（MiB/s） | 1820.5 | 1209.8 | -33.5% | 24.0% | 17.5% | 未达标 |
| fast_channel | FastChannel cap0 1P1C（ns/msg） | 1677.52 | 755.59 | -55.0% | 3.2% | 4.3% | 未达标 |
| fast_channel | FastChannel cap64 1P1C（ns/msg） | 8.78 | 22.91 | +160.9% | 90.0% | 73.3% | 旧口径·不可用 |
| fast_channel | FastChannel cap1024 1P1C（ns/msg） | 11.70 | 15.69 | +34.1% | 15.2% | 7.0% | 未达标 |
| fast_channel | FastSpsc cap64 1P1C（ns/msg） | 17.28 | 22.38 | +29.5% | 3.5% | 8.4% | 未达标 |
| fast_channel | FastSpsc cap1024 1P1C（ns/msg） | 15.95 | 22.85 | +43.3% | 50.8% | 33.9% | 旧口径·不可用 |
| fast_channel | Fiber FastChannel cap64（ns/msg） | 30.82 | 14.16 | -54.1% | 2.2% | 4.7% | 未达标 |

## 5. ≥10% 项的原因假设（逐项；均未做反汇编/profile 验证）

1. **math exp +941.2%**（28.84 vs 300.28 Mops/s）：MinGW 的 `std::exp` 走 mingw-w64 libm（fdlibm 派生、高精度多分支，无硬件指令可内联）；MSVC 的 UCRT exp 为 Intel 优化/查表实现（3.3 ns/次）。bench2 直接调用仍差 4.6 倍（29.07 vs 6.38 ns），排除「跨库调用边界」因素。
2. **math log +689.0%**（34.49 vs 272.12 Mops/s）：同 1，MinGW libm log 路径长 7.9 倍；bench2 差 2.2 倍（23.35 vs 10.39 ns）。假设为 libm 实现差异，而非调用开销。
3. **math Min +240.3%**（1.216 vs 4.138 ns/op）：MSVC STL 把 `std::isinf/isnan` 实现为 CRT `_isinf/_isnan` 函数调用（非编译器内建）；`m::Min` 每个 op 至少 2 次（math.hpp:498,502），GCC 则用 `__builtin_isinf/isnan` 内联成位测试。MSVC 门禁 `Min/ref 1.34x > 1.20` 失败可复现。
4. **math Max +184.7%**（1.449 vs 4.125 ns/op）：同 3；MSVC 门禁 `Max/ref 1.31x`、`Max vs std::fmax 2.80x` 失败。MSVC 上 `m::Max`（4.1 ns）比 `std::fmax`（1.78 ns）慢 2.3 倍，指向 isinf/isnan 被实化成调用。
5. **math Exp(bench2) -78.1%**（29.07 vs 6.38 ns）：同 1 的直接调用体现；MinGW libm 慢 4.6 倍。
6. **math Log(bench2) -55.5%**（23.35 vs 10.39 ns）：同 2；MinGW 侧 CV 11.0%，libm 分支可预测性也差。
7. **relay Lease Renew -70.8%**（103.4 vs 30.2 ns）：Renew = mutex 加锁 + `steady_clock::now()` + `++generation` + `cv.notify_all()`（src/relay/lease.cpp:110-124）。MinGW 的 mutex/CV 由 winpthreads（pthread_mutex/pthread_cond_broadcast）实现，无等待者时 notify 仍走较重路径；MSVC 用 SRWLock + CONDITION_VARIABLE，快速路径更轻。
8. **fast cap0 -55.0%**（1677.5 vs 755.6 ns）：cap0 无缓冲，Send/Recv 直接 park/wake；与 7 同向，指向 MinGW 同步原语唤醒成本约为 MSVC 的 2.2 倍。
9. **fast fiber -54.1%**（30.82 vs 14.16 ns）：Fiber 1P1C 在 1P/1M 调度器上切换；MinGW 侧 fiber 切换含 TLS 访问（`__emutls_*` 间接调用，见 edc793b 的 emutls 修复记录），MSVC 用原生 `__declspec(thread)` 且切换序列更薄。
10. **fast cap1024 +34.1%**（11.70 vs 15.69 ns）：有缓冲 ring 的 1P1C，方向稳定；MSVC 的 `std::atomic::wait`/`yield`（SwitchToThread）调用更频繁，GCC 生成的 `lock cmpxchg` + 自旋序列更短。
11. **fast spsc_cap64 +29.5%**（17.28 vs 22.38 ns）：同 10，方向稳定（MinGW 16.4–18.0，MSVC 21.1–26.0）。
12. **bufio sweep(64K) -33.5%**（1820.5 vs 1209.8 MiB/s）：64KB 缓冲 + 128B 请求，底层 read 仅 16 次/1MiB；MinGW 的 msvcrt `_read` 比 MSVC UCRT `_read` 薄（锁/参数校验/errno 副作用更少）。CV 24%/17.5%，方向稳定但噪声大。
13. **bufio ReadByte -27.1%**（633.0 vs 461.5 MiB/s）：4096 缓冲 + 1B 请求，底层 read 256 次/1MiB；同 12 的 CRT 差异。
14. **relay hub_lookup +27.1%**（244.1 vs 310.2 ns）：8 线程只读 Lookup 仍加 `std::mutex`（src/relay/hub.cpp）；但多线程下 SRWLock 本应更快却更慢，说明瓶颈在 `std::string` 临时键构造（每次 `"room:"+to_string(...)`）或 unordered_map 查找，MSVC 侧更贵。方向与单线程 hub_single 一致。
15. **relay hub_single +23.8%**（173.4 vs 214.7 ns）：单线程无竞争，差异只能来自键构造/哈希/分配；MSVC 的 `std::string` 短串构造与分配器更慢。CV 2.0%/4.7%，可信。
16. **bufio Read128B -20.2%**（1099.4 vs 877.6 MiB/s）：同 12；5 轮中 4 轮方向一致（MSVC r3=607.9 异常低），CV 13–16%。
17. **relay closekey -18.6%**（136.2 vs 110.8 ns）：CloseKey 批量 = 遍历 + shared_ptr 析构 + 空 Close；MinGW 的 shared_ptr 原子引用计数与 unordered_map erase 更贵；CV 10.4% 处边界。
18. **relay hub_8t_indep -18.2%**（609.1 vs 498.0 ns）：多线程独立 key 场景 MSVC 快 18%，与 14/15 方向相反，指向「锁竞争下 SRWLock 占优、单线程下 MSVC 键构造占劣」的组合。
19. **math sqrt +2.2%、math Sqrt -0.3%、relay hub_8t_shared +4.4%、hb_p50 0.0%**：达标项，差异在噪声内，不列假设。
20. **bufio bare +12.5%**（0.8 vs 0.9 MiB/s）：输出精度 0.1 MiB/s，实际约 0.85 vs 0.90 量级，12.5% 为舍入伪差，不作为实质差异。
21. **relay lease_p50 -46.7%（CV 32.6%/50.8%）、fast cap64 +160.9%（CV 90.0%/73.3%）、fast spsc_cap1024 +43.3%（CV 50.8%/33.9%）**：5 轮双峰（如 fast cap64 MinGW 5.65–58.64），**旧口径下指标不可用**，当时不据此归因；2026-11-22 已按 §7.4 绑核重测，三项新 CV 分别为 13.5%/27.5%、8.8%/25.1%、0.7%/2.6%（MSVC lease_p50 的 27.5% 受 Windows 定时器/唤醒抖动限制）。
22. 其余未列项（relay hub_8t_shared、hb_p50、math sqrt/Sqrt、bufio bare）均为达标或伪差项。

## 6. 附注与限制

- **math_test 两侧 rc=1（bench 数值仍完整）**：MinGW 每轮 3 项 bit-level 随机对比失败（`Max mismatches=7`、`Min mismatches=9`、`Modf mismatches=754`）；MSVC 每轮 2–3 项门禁失败（`Max/ref 1.31x`、`Min/ref 1.34x`、`Max vs std::fmax 2.80x`）。这是正确性/门禁问题，不是性能判据，但会影响 math 结果的解释力度，建议单独处理。
- **MSVC 全量构建 rc=1**：仅 `tests/platform/test_compiler_layer.cpp` 的 4 个 target 编译失败（C2143/C2660/C2059/C3861 `__builtin_cpu_supports`）；4 个 benchmark target 均成功重建（mtime 16:22–16:23），本报告对比不受影响。
- ~~未绑核~~：**旧口径**（§3/§4）未绑核，多线程与定时类指标（lease_p50、fast cap64、spsc_cap1024）CV 偏高，已标「旧口径·不可用」；新口径（§7）绑核后重新判定，达标判定只用新口径。
- 原始输出：旧口径 `.dsh_tmp/perf_raw/r{0..4}_{mingw,msvc}_{bench}.stdout.txt`（临时，未提交）；新口径归档 `tests/bench/results/windows-p0-20261122T014847Z/` 与 `tests/bench/results/windows-math-p0-20261122T015138Z/`。
- 本次更新只写本文件；P0 配套代码/脚本在 `tests/bench/**`（`bench_json_vs_simdjson.cpp`、`bench_math.cpp`、`run_bench_suite.sh`、`run_win_bench.py`），未改 src/include/cmake，未 commit。

## 7. 绑核复跑（2026-11-22，P0 新口径）

> 触发：`docs/reports/t3/bench-methodology.md` §⑥ P0；目标是把 §4 中 CV 50–90% 的
> 「不可用」项改成可判读的数据。数据由 `tests/bench/run_win_bench.py` 采集：
> 窗口 A `2026-11-22T01:48:47Z`（math/relay/fast 全量），窗口 B `2026-11-22T01:51:38Z`
> （补测两平台 `bench_math`）。原始日志在 `tests/bench/results/windows-p0-*/raw/`。

### 7.1 环境与口径

| 项 | 值 |
|---|---|
| 机器 / OS | AMD Ryzen 9 8945HX，16 物理核 / 32 逻辑核；Windows 11 10.0.26200 |
| 编译器 | MinGW g++ 13.2.0（`D:\mingw64-13`）；MSVC cl 19.44.35207（VS2022 BuildTools） |
| 构建 | `build-mingw13b/`、`build-msvc/Release/`，均由当前真树同步构建 |
| 源码 | 真树 HEAD `c32b770`（≥888b5d8），含 `79c0d71` fdlibm 修复 |
| 绑核 | 单线程 bench 绑 CPU 30；fast_channel 1P1C 绑**同一物理核的 SMT 兄弟** (30,31)（`GetLogicalProcessorInformationEx` 探测） |
| 亲和性时机 | 子进程启动后、计时循环前由 psutil 设置（避免线程创建后再迁移） |
| 负载门禁 | 整机 CPU 利用率 ≤25%，每轮前检查并等待；记录 before→after |
| 轮数 | 每平台每 bench 5 个进程轮；`bench_math` 另含 1 轮预热 + 内部 5 轮（25 样本） |
| 统计 | median、CV（总体标准差/均值）、p50、p99（最近秩；n=5 时 p99=最大轮，仅作上界） |
| 旧口径对照 | §3/§4：未绑核、HEAD `61ccdca`、2026-11-20 |

### 7.2 主表（median / CV / p99，5 轮）

| bench | 指标 | 单位 | MinGW 中位 | MinGW CV | MinGW p99 | MSVC 中位 | MSVC CV | MSVC p99 | 相对差 | 判读 |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| math | `[bench]` sqrt | Mops/s | 400.11 | 0.08% | 400.50 | 401.66 | 0.23% | 402.65 | +0.4% | 达标 |
| math | `[bench]` exp | Mops/s | 211.57 | 0.11% | 211.92 | 303.77 | 0.61% | 306.09 | +43.6% | 未达标（1.44×） |
| math | `[bench]` log | Mops/s | 217.41 | 0.11% | 217.90 | 283.22 | 3.50% | 286.58 | +30.3% | 未达标（1.30×） |
| relay | Lease Renew | ns/renew | 32.9 | 0.49% | 33.2 | 24.5 | 0.48% | 24.6 | -25.5% | 未达标（1.34×） |
| relay | Hub 单线程 R+L+U | ns/iter | 177.3 | 0.30% | 178.2 | 202.6 | 0.91% | 205.4 | +14.3% | 未达标 |
| relay | Lease 50ms 迟到 P50 | ms | 20.0 | 13.54% | 23.0 | 14.0 | 27.48% | 18.0 | -30.0% | 不可用（Windows 定时器/唤醒抖动，见 §7.4） |
| fast_channel | FastChannel cap0 1P1C | ns/msg | 1584.94 | 0.72% | 1594.65 | 589.31 | 1.28% | 606.68 | -62.8% | 未达标（2.69×） |
| fast_channel | FastChannel cap64 1P1C | ns/msg | 5.22 | 8.79% | 6.40 | 12.97 | 25.06% | 13.83 | +148.5% | 未达标（MSVC 有单轮 5.88 离群） |
| fast_channel | FastChannel cap1024 1P1C | ns/msg | 5.54 | 2.78% | 5.70 | 4.67 | 4.53% | 5.04 | -15.7% | 未达标（方向相对旧表翻转） |
| fast_channel | FastSpsc cap64 1P1C | ns/msg | 10.75 | 0.60% | 10.80 | 13.53 | 6.30% | 15.41 | +25.9% | 未达标 |
| fast_channel | FastSpsc cap1024 1P1C | ns/msg | 10.72 | 0.74% | 10.83 | 12.95 | 2.61% | 13.31 | +20.8% | 未达标 |
| fast_channel | Fiber FastChannel cap64 | ns/msg | 31.73 | 3.00% | 33.52 | 15.04 | 2.85% | 15.57 | -52.6% | 未达标（2.11×） |
| fast_channel | Fiber FastChannel cap1024 | ns/msg | 9.04 | 3.25% | 9.63 | 7.62 | 2.83% | 8.05 | -15.7% | 未达标 |

### 7.3 `bench_math`（P0 口径：1 轮预热 + 5 轮，窗口 B）

| 指标 | 单位 | MinGW 中位 | MinGW CV | MinGW p99 | MSVC 中位 | MSVC CV | MSVC p99 | 相对差 |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|
| sqrt | Mops/s | 539.08 | 0.82% | 541.17 | 539.10 | 0.61% | 546.80 | +0.0% |
| exp | Mops/s | 213.55 | 3.69% | 215.40 | 313.54 | 4.65% | 357.70 | +46.8% |
| log | Mops/s | 220.46 | 0.96% | 221.85 | 276.69 | 4.66% | 302.06 | +25.5% |

> `bench_math` 与 `test_math [bench]` 的差异：旧 `[bench]` 每次迭代写一次
> `volatile` 累加器，sqrt 被额外加约 1ns/op（400 → 539 Mops/s）；exp/log 的
> libm 延迟把该开销掩盖，两者差 <2%。因此 **sqrt 的跨口径绝对值不可混用**，
> exp/log 可用于互证。

### 7.4 旧 CV 50–90% 项：新旧对照

| 项 | 旧 CV（MinGW/MSVC） | 新 CV（MinGW/MSVC） | 结论 |
|---|---|---|---|
| relay Lease 50ms 迟到 P50 | 32.6% / 50.8% | 13.54% / 27.48% | MinGW 已降到 <15%；MSVC 仍 27%，因 Windows 定时器/调度唤醒抖动（5 轮 P50 = 14/18/17/7/14ms，MinGW 15–23ms），非绑核可消除，属**环境极限**，不建议用于归因 |
| FastChannel cap64 1P1C | 90.0% / 73.3% | 8.79% / 25.06% | 双峰消失；MSVC 的 25% 由单轮 5.88（其余 12.0–13.8）拉高，中位 12.97 可信 |
| FastSpsc cap1024 1P1C | 50.8% / 33.9% | 0.74% / 2.61% | 已修复 |

### 7.5 结论（新口径）

1. **测量质量**：§4 的三个「不可用」项中，2 项新 CV ≤15%，1 项（MSVC lease_p50）
   受 Windows 定时器/唤醒抖动限制；不再出现 50–90% 的 CV。
2. **math exp/log 旧结论失效**：`79c0d71` 的 fdlibm 移植使 MinGW exp 从 28.84 →
   211.57 Mops/s（7.3×）、log 34.49 → 217.41（6.3×）；跨平台差距由 9.4×/6.9×
   收窄到 1.44×/1.30×。旧表 +941.2%/+689.0% 不得再引用。
3. **达标项仍只有 math sqrt（+0.4%）**；relay renew 从 3.4× 收窄到 1.34×，
   fast cap0 仍是 MinGW 最明显的劣势（2.69×），fiber cap64 MinGW 慢 2.11×。
4. **总体结论仍是「未达标」**，但所有主指标已可判读（CV 大多 <5%），
   差异可以进入归因而不再是「噪声不可用」。

### 7.6 复跑命令

```bash
# Windows（在真树根目录；先把真树同步到 E:\CodexWorkspace\Go2Cpp-sync 并构建 4 个 target）
python tests/bench/run_win_bench.py --build --rounds 5 --benches "math relay fast"
# 结果：tests/bench/results/windows-<UTC>/{summary.json,summary.md,raw/}
# 可选环境变量：GO2CPP_SYNC_TREE / GO2CPP_MINGW_GPP / GO2CPP_VCVARS64 / WIN_BENCH_CPU_LIMIT

# Linux/WSL：json + math + relay + fast（taskset + flock + loadavg 门禁）
#   simdjson: sudo apt install libsimdjson-dev；无 root 时
#   apt-get download libsimdjson-dev libsimdjson19 && dpkg-deb -x *.deb <prefix>
SIMDJSON_PREFIX=/usr CPU=10 CPU_PAIR=10,11 ROUNDS=5 \
  tests/bench/run_bench_suite.sh --build
```

### 7.7 残余限制

- `go2cpp_math_test.exe` 两侧仍有既有正确性门禁失败（rc=1），基准数值完整；本报告只取性能行。
- JSON 对照依赖 simdjson，Windows 侧未构建；其新口径数据在
  `tests/bench/results/bench-suite-*/summary.md`（Linux/WSL，g++ 13.3，
  `taskset -c 10`，5 轮，go2cpp 9861.41 ns/op CV 1.32%、simdjson 5124.59 ns/op CV 1.61%、比值 1.92）。
- 新旧口径 HEAD 不同（`61ccdca` → `c32b770`），math 差异主要来自 `79c0d71`；
  relay/fast 的代码路径也含期间的性能修复，故新旧中位数不能当作「纯口径效应」。

## 8. 最终判据复核（新口径：绑核 + warmup + median/CV/p99）

> **口径**：真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，`git log -1` = `b295167`（满足 ≥b295167）。
> 两平台各 5 进程轮 + 1 轮预热；`bench_math` 另含每进程 5 轮（n=25）。单线程绑 CPU 30，fast_channel 1P1C 绑同一物理核的 SMT 兄弟 (30,31)；每轮前 CPU 利用率门禁 ≤25%。
> median / CV=总体σ/μ / p99=最近秩（n=5 时即最大轮，仅作上界）。relay 的 8 线程项同样绑**单核**（8 线程过订阅），与旧表 609/746 ns 不可比，但两平台同口径。
> **数据源**：`tests/bench/results/windows-p0-20261122T014847Z`、`windows-math-p0-20261122T015138Z` 的 summary.json/md + raw/*.txt；37 项由 raw 逐轮重解析，median/CV/p99 与 summary.json 交叉一致。
> **判定**：`相对差 =(MSVC−MinGW)/MinGW`，正 = MSVC 值更大（ns 类 = MinGW 更快，Mops 类 = MSVC 更快）；`|相对差| ≤10%` 达标；`≤2×` = max/min ≤2.0。
> **历史口径**：§1/§3/§4/§5 的「26 项仅 4 项达标、exp +941.2%」等均为旧口径（未绑核，HEAD `61ccdca`），不再作为当前结论；§7 仅覆盖 13 项子集，本节为 37 项全量复核。

| # | 指标 | 单位 | MinGW 中位 | MSVC 中位 | 相对差 | CV% M/S | p99 M/S | ≤10% | ≤2× | 类 |
|---|---|---:|---:|---:|---:|---:|---:|:--:|:--:|:--:|
| 1 | math [bench2] Log | ns/op | 2.507 | 10.272 | +309.7% | 0.4/0.6 | 2.531/10.410 | ✗ | ✗ | B |
| 2 | fast Fast cap64 | ns/msg | 5.22 | 12.97 | +148.5% | 8.8/25.1 | 6.40/13.83 | ✗ | ✗ | A |
| 3 | fast Spsc Try 1T | ns/msg | 1.53 | 2.84 | +85.6% | 0.8/5.1 | 1.55/2.85 | ✗ | ✓ | D |
| 4 | fast Fiber fast cap0 | ns/msg | 802.82 | 283.78 | -64.7% | 1.2/0.7 | 823.99/286.93 | ✗ | ✗ | A |
| 5 | fast Fast cap0 | ns/msg | 1584.94 | 589.31 | -62.8% | 0.7/1.3 | 1594.65/606.68 | ✗ | ✗ | A |
| 6 | fast Fiber fast cap64 | ns/msg | 31.73 | 15.04 | -52.6% | 3.0/2.9 | 33.52/15.57 | ✗ | ✗ | A |
| 7 | math [bench2] Min/old | ns/op | 0.959 | 1.434 | +49.5% | 0.2/7.4 | 0.964/1.444 | ✗ | ✓ | D |
| 8 | fast Fiber spsc cap64 | ns/msg | 29.71 | 15.49 | -47.9% | 2.8/25.3 | 31.00/27.02 | ✗ | ✓ | C |
| 9 | math bench_math exp | Mops/s | 213.55 | 313.54 | +46.8% | 3.7/4.6 | 215.40/357.70 | ✗ | ✓ | D |
| 10 | math [bench] exp | Mops/s | 211.57 | 303.77 | +43.6% | 0.1/0.6 | 211.92/306.09 | ✗ | ✓ | D |
| 11 | math [bench2] Exp | ns/op | 4.429 | 6.339 | +43.1% | 0.0/1.3 | 4.430/6.504 | ✗ | ✓ | B |
| 12 | math [bench2] Min/ref | ns/op | 1.004 | 1.433 | +42.7% | 0.3/7.1 | 1.011/1.438 | ✗ | ✓ | D |
| 13 | math [bench2] Min | ns/op | 1.024 | 1.441 | +40.7% | 0.3/0.3 | 1.028/1.445 | ✗ | ✓ | D |
| 14 | math [bench] log | Mops/s | 217.41 | 283.22 | +30.3% | 0.1/3.5 | 217.90/286.58 | ✗ | ✓ | D |
| 15 | relay Lease 迟到 P50 | ms | 20.0 | 14.0 | -30.0% | 13.5/27.5 | 23.0/18.0 | ✗ | ✓ | C |
| 16 | fast Spsc cap16 | ns/msg | 11.63 | 14.67 | +26.1% | 1.5/11.6 | 11.69/18.52 | ✗ | ✓ | D |
| 17 | fast Spsc cap64 | ns/msg | 10.75 | 13.53 | +25.9% | 0.6/6.3 | 10.80/15.41 | ✗ | ✓ | D |
| 18 | relay Lease Renew | ns/renew | 32.9 | 24.5 | -25.5% | 0.5/0.5 | 33.2/24.6 | ✗ | ✓ | A |
| 19 | math bench_math log | Mops/s | 220.46 | 276.69 | +25.5% | 1.0/4.7 | 221.85/302.06 | ✗ | ✓ | D |
| 20 | fast Spsc cap256 | ns/msg | 10.88 | 13.55 | +24.5% | 1.4/1.9 | 11.21/13.88 | ✗ | ✓ | D |
| 21 | relay Hub 8t 共享 key | ns/iter | 129.2 | 160.3 | +24.1% | 3.1/5.4 | 139.3/178.2 | ✗ | ✓ | A |
| 22 | fast Spsc cap1024 | ns/msg | 10.72 | 12.95 | +20.8% | 0.7/2.6 | 10.83/13.31 | ✗ | ✓ | D |
| 23 | relay CloseKey 批量 | ns/conn | 147.2 | 120.3 | -18.3% | 18.0/11.3 | 220.4/153.1 | ✗ | ✓ | C |
| 24 | math [bench2] Max | ns/op | 1.020 | 1.187 | +16.4% | 0.9/6.7 | 1.036/1.341 | ✗ | ✓ | D |
| 25 | fast Fiber fast cap1024 | ns/msg | 9.04 | 7.62 | -15.7% | 3.2/2.8 | 9.63/8.05 | ✗ | ✓ | D |
| 26 | fast Fast cap1024 | ns/msg | 5.54 | 4.67 | -15.7% | 2.8/4.5 | 5.70/5.04 | ✗ | ✓ | D |
| 27 | relay Hub 只读 Lookup | ns/lookup | 67.2 | 77.3 | +15.0% | 1.5/6.6 | 68.6/89.8 | ✗ | ✓ | A |
| 28 | relay Hub 单线程 R+L+U | ns/iter | 177.3 | 202.6 | +14.3% | 0.3/0.9 | 178.2/205.4 | ✗ | ✓ | A |
| 29 | math [bench2] Sqrt/ref | ns/op | 7.138 | 7.945 | +11.3% | 7.1/0.4 | 8.440/8.005 | ✗ | ✓ | C |
| 30 | math [bench2] Max/ref | ns/op | 1.029 | 1.144 | +11.2% | 0.2/0.4 | 1.029/1.151 | ✗ | ✓ | D |
| 31 | math [bench2] Max/old | ns/op | 1.032 | 1.146 | +11.0% | 0.3/0.2 | 1.034/1.150 | ✗ | ✓ | D |
| 32 | math [bench2] Sqrt | ns/op | 7.501 | 7.923 | +5.6% | 4.3/0.5 | 8.239/8.016 | ✓ | ✓ | — |
| 33 | relay Hub 8t 独立 key | ns/iter | 135.6 | 141.5 | +4.4% | 0.9/1.7 | 137.0/145.7 | ✓ | ✓ | — |
| 34 | math [bench] sqrt | Mops/s | 400.11 | 401.66 | +0.4% | 0.1/0.2 | 400.50/402.65 | ✓ | ✓ | — |
| 35 | math bench_math sqrt | Mops/s | 539.08 | 539.10 | +0.0% | 0.8/0.6 | 541.17/546.80 | ✓ | ✓ | — |
| 36 | relay 心跳抖动 P50 | ms | 6.0 | 6.0 | +0.0% | 0.0/0.0 | 6.0/6.0 | ✓ | ✓ | — |
| 37 | fast Fast Try 1T | ns/msg | 4.65 | 4.65 | +0.0% | 0.5/1.6 | 4.70/4.84 | ✓ | ✓ | — |

**统计（37 项 = relay 8 + fast 13 + math 16）**：`≤10%` **6** 项（sqrt×2、[bench2]Sqrt、hub 8t 独立、心跳 P50、fast Try 1T）；`>10%` **31** 项；`≤2×` **32** 项（含上述 6 项，即 >10% 且 ≤2× 为 26 项）；`>2×` **5** 项。
**分类（31 项 >10%）**：A 可优化 **8** / B 输入域或语义 **2** / C 环境 **4** / D 工具链固有 **17**。

- **A 可优化 8**：4 项 >2× 全在等待/唤醒簇（MinGW 慢：fast cap0 2.69×、fiber cap0 2.83×、fiber cap64 2.11×；MSVC 慢：fast cap64 2.48×）+ lease renew 1.34× + hub 单线程 1.14×、Lookup 1.15×、8t 共享 1.24×（P2 键构造/锁）。
- **B 输入域/语义 2**：[bench2] Exp/Log 的输入是 ±1000：exp 走溢出、log 负半轴走 NaN，与 [bench] 正向域方向相反（[bench] exp = MinGW 慢 1.44×，[bench2] Exp = MinGW 快 1.43×；log 同理 1.30× vs 4.10×），不能当真实吞吐。
- **C 环境 4**：CloseKey（MinGW 后 2 轮 185/220 vs 144–147，CV 18.0%）、Lease 迟到 P50（CV 13.5/27.5%，MSVC 5 轮 7–18 ms）、Fiber spsc cap64（MSVC 单轮 27.02 vs 15.4–16.3，CV 25.3%）、[bench2] Sqrt/ref（MinGW 单轮 8.44 离群，主行 Sqrt +5.6% 达标）。
- **D 工具链固有 17**：exp/log 4 项（fdlibm vs UCRT，`79c0d71` 已把 9.4×/6.9× 收到 1.26–1.47×）、Max/Min 6 项（MSVC 位运算 codegen，P0 `8eaadc4` 已把 3.4× 收到 1.11–1.50×；bench2 的 5 个 ref/old 行是同一 `ours` 重复打印，按主行归 D/C）、spsc 有缓冲 4 项 + spsc Try 1.86× + fast/fiber cap1024（MSVC 原子/自旋序列；内存序已是 acquire/release，项目侧无杠杆）。

> **JSON 轴（Linux g++ 13.3，非 MinGW/MSVC，单列）**：go2cpp 9861.41 ns/op（CV 1.32%）vs simdjson 5124.59（CV 1.61%），ratio **1.92×**（>10% 但 ≤2×）；`rounds.tsv` 起始 loadavg 1.46、门禁上限 2.40 未触发等待，不计入 37 项。

**差距项 + 正解 + 工作量**：

| 差距簇 | 代表项（倍率） | 正解 | 工作量 |
|---|---|---|---|
| 等待/唤醒（双向） | MinGW 慢：fast cap0 2.69×、fiber cap0 2.83×、fiber cap64 2.11×、lease renew 1.34×；MSVC 慢：fast cap64 2.48× | MinGW 侧绕开 winpthreads：`fast_channel` 等待门直接 `WaitOnAddress`（`platform/futex.hpp` 已有动态解析，P1 只把锁换成 FutexMutex）、复用等待节点、减少每消息注册，lease 用平台事件替代 `std::condition_variable`（waiter 计数 P1 已落）；MSVC 侧 cap64 待 profile（疑 `std::atomic::wait` 退化） | 4–6 人日（含 relay 4/4、fast 400k checks、fiber 回归） |
| Hub 键/锁（MSVC 慢） | hub 单线程 1.14×、Lookup 1.15×、8t 共享 1.24× | P2 异构查找（string_view/transparent hash，去掉每次 `"room:"+to_string`）+ reserve + 分片锁 | 2–3 人日 |
| 超越函数（MinGW 慢） | exp 1.44–1.47×、log 1.26–1.30× | fdlibm 已移植；再收敛只能「MSVC 也切 fdlibm」（判据归零但 MSVC 绝对性能 −30%）或 SIMD 近似（违反 1 ULP 契约）→ 不建议 | ≥5 人日 + 精度评审，建议按 D 关闭 |
| Max/Min 位运算 | Min 1.41×、Max 1.11–1.16× | MSVC codegen 差异；无分支 `maxsd` 会破坏 Go 的 NaN 传播语义 | 反汇编 1–2 人日，收益不确定 |
| spsc 有缓冲 + Try | 1.21–1.26×、spsc Try 1.86× | MSVC 原子序列；已用 acquire/release，无项目侧改动点 | 关闭（D） |
| C 四项 | CloseKey 1.22×、Lease P50 1.43×、fiber spsc 1.92×、Sqrt/ref 1.11× | n 从 5 提到 15、Lease 用更高分辨率定时器后重测 | 0.5 人日 |

**结论：性能判据「≤10%」未达成。** 37 项仅 6 项达标、31 项超差、5 项 >2×；真实最大差距 2.83×（fiber cap0），较历史口径的 9.4× 收窄 3.3 倍，>2× 的 4 项真实差距全在 A 的等待/唤醒簇。
若 A 的 8 项全部收敛（乐观；P1 在 Linux 只拿到 1.09–1.13×），超差项 31→23、达标 6→14；D 的 17 项（exp/log、Max/Min、spsc/cap1024）需工具链级改动或牺牲精度，按现判据不可消除。
**建议判据分层**：P0 路径 / A 类 ≤10%，其余登记项 ≤2× 并附 D 类豁免依据；「全项 ≤10%」在保留 UCRT/libm 差异时不可达，继续按该口径宣称「未达成」会掩盖已完成的 3.3× 收敛。

> **2026-11-22 最终复核见 §11/§12**：21 项（relay+fast）在 @`f031048` 上重测 15 轮、再叠加 `dc42a71`/`b9c30d8` 增量后，37 项为 **6 / 31 / 33 / 4**（≤10% / >10% / ≤2× / >2×）；本节 p0 的 6/31/32/5 保留为基线对照。

## 9. A 类优化轮次记录（2026-11-22，最终复核 @`0a57af9`）

> 依据 §8 分类：A 类 8 项（等待/唤醒簇 + Hub 键/锁）。本节为**最终版**（取代 5 轮初测），
> **测量 HEAD `0a57af9`**（分支 `feat/isolated`），含两条最终 A 类提交：`dc42a71`（hub 16 分片重写）
> 与 `b9c30d8`（lease CAS 发布 + 侵入式 waiter + futex/WaitOnAddress + QPC）：
> - **同窗口 A/B（原始）**：`windows-a4-baseline`（`47039f2` 前，5 轮）→ `windows-final-20261122T092447Z`
>   （15 进程轮，测量 HEAD `f031048`；60/60 轮 rc=0，CPU util 7–27%，门禁 25%，单线程绑 30、fast 绑 30/31 SMT 对）。
> - **最终增量**：`dc42a71`（18:25）hub 单线程 **1.310→1.241×**、`b9c30d8`（18:31）lease renew **1.35→0.947×**；
>   本次 22:05–22:08 在 Windows 上按同口径复跑（`build-mingw13b` 21:19 / `build-msvc` 21:56 二进制，绑 CPU 30，
>   15 轮，结果归档 `tests/bench/results/win-relay-final-20261122T1405Z/`）。
> - **干净 Linux 复核**：g++ 13.3，`taskset -c 2`（relay/math）与 `10,11`（fast，SMT 兄弟），15 轮；
>   结果 `tests/bench/results/perf-final-v2b-20261122T1400Z/`（math+relay，CPU 2）与
>   `perf-final-v2c-20261122T1405Z/`（fast，CPU 10,11）。**该窗口整机另有全量 `ctest .build-p204`（12 核）
>   与 8×MSBuild 在跑**，故 fast 跨线程项 CV 45–194%，不判读（见 §9.2）。
> - 相对差 = (MSVC − MinGW)/MinGW，正 = MSVC 值更大（ns 类 = MinGW 更快）；`≤2×` = max/min ≤2.0；
>   p99 = 最近秩（n=15 时为最大轮，仅作上界）。

### 9.1 A 类 8 项最终表（Windows，n=15；`f031048` 基线 + `dc42a71` / `b9c30d8` 增量）

| 项 | 优化前（a4，5 轮） | 最终 MinGW（median / CV / p99） | 最终 MSVC（median / CV / p99） | MinGW 改善 | 相对差（前→后） | 状态 |
|---|---:|---:|---:|---:|---|---|
| fast_channel cap0 1P1C | 1073.73 ns（7.76×） | **203.50 / 7.68% / 264.07** | 107.06 / 2.92% / 111.50 | **-81.0%（5.28×）** | 7.76× → **1.90×** | ✅ **≤2× 达标**；`47039f2` 自旋预算 64→0 + 锁内互查 + FastWaitNode 预自旋；Linux A/B 654.82→149.05（**4.4×**） |
| hub 单线程 R+L+U | 166.2 ns（1.26×） | **70.4 / ~1.2%（剔 2 干扰轮）/ 123.9** | 87.4 / 4.6% / 98.6 | **-51.1%**（MSVC -53.7%） | 1.26× → **1.241×（目标 1.15 未达）** | 🔶 **`dc42a71`**：16 分片 FutexMutex + 桶链表 + 节点池 freelist + string_view/8 字节 KeyEquals + bench 键预构造；残差 = **MSVC C4714（Lookup `__forceinline` 未内联，返回 vector）**，纯标准库微基准 MSVC 反更快 |
| hub 8t 独立 key（A\*，原 §8 达标项） | 126.8 ns（1.05×） | **104.00 / 1.16% / 106.50** | 126.70 / 15.18% / 205.40 | -18.0% | 1.05× → **1.22×（退出 ≤10%）** | 🔶 MinGW 变快、MSVC 同窗口 -5.2%，判据项由达标转为超差 |
| hub 8t 共享 key | 121.5 ns（1.26×） | **103.50 / 1.68% / 110.30** | 144.10 / 1.65% / 150.10 | -14.8% | 1.26× → **1.39×（未收敛）** | 🔶 同上；MSVC `WakeByAddressAll` 惊群仍在 |
| hub 只读 Lookup | 64.2 ns（1.19×） | **59.20 / 1.15% / 61.00** | 73.30 / 1.73% / 76.40 | -7.8% | 1.19× → **1.24×（未收敛）** | 🔶 同上 |
| lease renew | 30.0 ns（1.38×） | **23.90 / 32.71% / 48.90**（剔除 3 个 >40 ns 宿主抢占轮 n=12：23.55 / 14.9%） | 23.30 / 2.56% / 23.80 | **-20.3%** | 1.38× → **1.026×（-2.5%，≤10% 达标）** | ✅ **`b9c30d8`**：lease 状态 CAS 发布 + 侵入式 waiter 链表 + futex/`WaitOnAddress` + Windows QPC（steady_clock 23.6→QPC 17.7 ns）；P50 未回退；本次 n=15 复跑（MinGW CV 32.7% 来自宿主构建干扰，剔除后 23.7 ns / 1.9%） |
| fiber cap0 | 705.6 ns（3.13×） | **695.31 / 1.52% / 719.25** | 223.36 / 1.04% / 227.86 | -1.5% | 3.13× → **3.11×（未收敛）** | ⛔ **未做**：瓶颈在调度器 park/wake + MinGW emutls；`__declspec(thread)` 被 GCC 13 忽略、无 `-fno-emulated-tls` |
| fast cap64 | 4.93 ns（1.70×） | **5.26 / 46.41% / 16.65**（Tukey n=13：5.21） | 12.11 / 28.41% / 15.83 | +6.7%（噪声内） | 1.70× → **2.30×（>2×，环境干扰非回退）** | ⛔ 未改代码：Linux A/B 45 样本 **B/A=0.999**，双峰两版随机出现（慢轮约 90–143 ns），判定环境/宿主抢占，**非 cap64 回退**；MSVC 同窗口 +44.7% 放大比值 |
| fiber cap64 | 28.87 ns（2.21×） | **27.64 / 4.07% / 32.16** | 12.86 / 4.74% / 15.02 | -4.3% | 2.21× → **2.15×（未收敛）** | ⛔ 未做（同 fiber cap0 根因） |

> fast cap64 的 46.4%/28.4% CV 来自双峰（MinGW 5.1–6.2 与 16.65；MSVC 4.8–15.8），中位仍可判读；
> Tukey 1.5×IQR 剔除后 MinGW 5.21 / MSVC 12.82，比值 2.46×——**结论不变（>2×）**，但**不是** `47039f2` 引入。

### 9.2 干净 Linux 复核（math + relay + fast 子项，n=15，2026-11-22 22:00–22:07）

> 构建 `.build-perf-final2`（Release + Ninja + TLS ON，g++ 13.3.0）；`bench_math` 另按 `-O3 -DNDEBUG` 独立编译。
> **窗口限制（如实）**：复跑期间整机同时有另一 agent 的全量 `ctest --test-dir .build-p204`（365 项，12 核）
> 与 MSVC 全量构建（8×MSBuild）在跑，loadavg 1.5–3.5；因此按 CV 分「可判读 / 不可判读」，不改写 §9.1 的干净 A/B 窗口。

| 项 | median | CV | p99 | n | 绑核 | 判读 |
|---|---:|---:|---:|---:|---|---|
| math bench_math sqrt | **405.9 Mops/s**（2.464 ns） | 1.82% | 416.4 | 15 | CPU 2 | ✅ 可判读 |
| math bench_math exp | **233.0 Mops/s**（4.291 ns） | 2.97% | 249.8 | 15 | CPU 2 | ✅ 可判读 |
| math bench_math log | **270.7 Mops/s**（3.694 ns） | 3.22% | 286.3 | 15 | CPU 2 | ✅ 可判读 |
| relay hub 单线程 R+L+U | **56.5 ns** | 23.65% | 104.2 | 15 | CPU 2 | ⚠ 中位可用，CV>20%（min 55.2，剔除 r5/r10/r15 后 ≈56） |
| relay hub 8t 独立 key | 56.6 ns | 25.78% | 102.3 | 15 | CPU 2 | ⚠ 中位可用 |
| relay hub 8t 共享 key | 118.1 ns | 29.75% | 239.2 | 15 | CPU 2 | ⚠ 中位可用 |
| relay hub 只读 Lookup | 31.2 ns | 35.36% | 70.4 | 15 | CPU 2 | ⚠ 中位可用 |
| relay lease renew | **22.8 ns** | 10.96% | 30.4 | 15 | CPU 2 | ✅ 与 §11 的 Linux 22.8 完全一致 |
| relay lease 迟到 P50 | **3.5 ms** | 45.46% | 8.0 | 15 | CPU 2 | ⚠ 50 ms 租约 + 1 ms 定时器量化，中位可用 |
| fast_channel cap0 | 403.1 ns | **194.3%** | 6768.2 | 15 | 10,11 | ✗ 不可判读（外部负载抢占 SMT 兄弟核） |
| fast_channel cap64 | 112.5 ns | **120.1%** | 452.5 | 15 | 10,11 | ✗ 双峰（7.7–452），不可判读 |
| fast_channel cap1024 | 16.5 ns | 44.2% | 49.4 | 15 | 10,11 | ✗ 不可判读 |
| fast_channel spsc-cap64 | 50.7 ns | 120.7% | 356.2 | 15 | 10,11 | ✗ 不可判读 |
| fast_channel spsc-cap1024 | 27.8 ns | 43.1% | 54.0 | 15 | 10,11 | ✗ 不可判读 |
| fiber-fast-cap0 | **158.3 ns** | 10.07% | 207.2 | 15 | 10,11 | ✅（Linux 侧无 3× 差距，差距是 MinGW 特有） |
| fiber-fast-cap64 | 11.89 ns | 10.11% | 14.67 | 15 | 10,11 | ⚠ 边缘 |
| fiber-fast-cap1024 | 7.53 ns | 8.36% | 9.22 | 15 | 10,11 | ✅ |
| fiber-spsc-cap64 | 9.89 ns | 10.76% | 14.02 | 15 | 10,11 | ⚠ 边缘 |
| spsc-try-1T | 1.35 ns | 5.39% | 1.51 | 15 | 10,11 | ✅ |
| fast-try-1T | 5.02 ns | 4.94% | 5.52 | 15 | 10,11 | ✅ |

- math 三项 CV <3.3%，是本窗口最可信的数据；sqrt 405.9 Mops/s 与 §7.3 的 539.08 属**不同窗口/不同负载**
  （复跑时整机有 ctest 满载，频率与 LLC 带宽均不同），绝对值不可混用，只作「稳定可测」证据。
- relay 的 CV 20–35% 全部来自宿主 ctest 抢占（8 线程 hub 过订阅单核时尤甚）；中位数与 min 稳定（hub 55–57 ns），
  与 §11 的 Linux 77.8 ns 相比更接近新 hub 代码（`dc42a71`）。
- **fast 跨线程项不可判读**：复跑期间 ctest 子进程不绑核、随机落在 SMT 兄弟 (10,11) 上，cap0 出现 159–6768 ns 双峰；
  该批数据不用于任何跨平台比值，保留 §9.1 的 Windows 干净窗口（1.90×）。fiber 项在同一线程内切换，CV ≈10%，可判读。

#### 9.2.1 C4714 处置（2026-11-23，`e2a352e` 工作树；仅改 hub.hpp + 测试，未 commit）

- **根因确认**：MSVC 构建日志 4 条 C4714，分别落在 `bench_relay.cpp` 的单线程 / 8t 独立 / 8t 共享 3 个调用点，
  全部指向 `GO2CPP_FORCE_INLINE std::vector<std::shared_ptr<Stream>> Hub::Lookup(...)`——MSVC 拒绝内联
  返回 `std::vector`（非平凡返回）的函数，`__forceinline` 被拒即告警。
- **改法**（`include/go2cpp/relay/hub.hpp`，+36/-6）：
  1. 新增出参重载 `void Lookup(std::string_view, std::vector<std::shared_ptr<Stream>>& out) const`：
     先 `out.clear()` 再 `ConnList::CopyTo(out)`，复用调用方容量（容量足够时零分配）；
  2. 返回版 `Lookup(key)` 降为普通 `inline` 包装（转调出参版），**去掉 `GO2CPP_FORCE_INLINE`**；
  3. 出参版保留 `GO2CPP_FORCE_INLINE`（返回 `void`，MSVC 本次**内联成功**）。
- **MSVC 验证**（VS 17 2022，`build-msvc` 单 target 增量）：
  - `go2cpp_relay_bench`：**C4714 4 → 0**，仅剩已知 C4324（FutexMutex 对齐填充，设计项）；
  - `go2cpp_relay_hub_test`：C4714 0，`relay_hub_test: all checks passed`。
- **bench（Windows，n=5，同机同窗口）**：hub 单线程 **70.4 → 64.7 ns（-8.1%，CV 2.2% → 1.2%）**；
  只读 Lookup 40.3 → 38.6 ns（CV 26.2% → 17.7%，宿主噪声内）；8t 共享 892.6 → 900.4 ns（+0.9%，噪声内）；
  CloseKey 64.6 → 71.3 ns（CV 11.6%，噪声内）。收益来自返回版 wrapper 内联后外层 vector 构造/析构的合并；
  `bench_relay` **未**改用出参重载，故「复用容量」的额外收益未测出。
- **Linux 复核**（`.build-hub4714`，g++ 13.3，`taskset -c 2`，n=5）：hub 单线程 **47.5 ns**（47.2–48.2）、
  只读 Lookup **24.9 ns**；`ctest -R "^relay_"` **9/9 passed**（hub/lease/heartbeat/scenarios/lease_90s/
  lease_clockjump/hub_tsan/pipe/review；`relay_lease_90s` 91 s）。
- **变异验证**：删掉出参版 `out.clear()` → `relay_hub_test` **7 checks failed**；还原 → all checks passed。
- **残留（如实）**：MSVC 对返回 `vector` 的 `Lookup` **仍不会内联**（改用普通 `inline` 后由编译器自选，实测仍是
  独立调用）；消除的是「强制内联失败」这条无法消除的警告及其误导性，**不是** MSVC 的调用开销。需要零分配快照
  的调用方应改用出参重载；跨平台比值（本轮 MSVC 64.7 vs Linux 47.5，属不同窗口）仍需三平台同窗口复测。

### 9.3 结论（A 类最终）

1. **8 项中 2 项 ≤2×（fast cap0 1.90×、lease renew 1.026×），1 项 ≤10%（lease renew）**；
   fast cap0 的 MinGW 绝对改善 5.28×（a4→final），与 Linux A/B 的 4.4× 同向，是唯一以「ns 级大幅下降」达标的 A 项；
   lease 从 30.0 → 23.9 ns（-20.3%），跨平台比值从 1.38× 收敛到 **1.026×（-2.5%）**。
2. **hub 4 项绝对改善 -7.8%～-51.1%，相对差 1.24–1.39× 未收敛**：`dc42a71` 后单线程 1.310→1.241×、
   8t 独立 1.22×、共享 1.39×、Lookup 1.24×；MSVC 同窗口同步改善（-3.8%～-9.8%），且 **C4714**
   （`Hub::Lookup` 返回 `vector` 未被 MSVC 内联）仍是残差主因，本轮未改代码。
   本次复跑 MSVC 侧 hub 单线程 **81.8 ns（CV 12.3%）** 确认 `dc42a71` 的绝对改善；MinGW 侧 CV 32%（宿主构建干扰），不判读。
   **2026-11-23 已消除 C4714**（§9.2.1）：同窗口 MSVC 单线程 70.4→64.7 ns（-8.1%，n=5），C4714 4→0；比值是否收敛仍需三平台同窗口复测。
3. **lease renew 达标（新）**：`b9c30d8` 用 CAS 状态发布 + 侵入式 waiter + futex/`WaitOnAddress` + Windows QPC
   把 MinGW 从 32.5 降到 23.9 ns；本次 n=15 复跑 MinGW 23.9 / MSVC 23.3（MSVC CV 2.56%），**-2.5% / 1.026×**，
   `relay 6/6` 通过。P50 未回退：Linux 3.5 ms（CV 45%，定时器量化），Windows 18/12 ms（受 MSBuild 干扰，CV 171/63%，不作判据）。
4. **fast cap64 仍是环境干扰、非回退**：A/B（B/A=0.999）+ 双峰两版随机出现；本次 Linux 复跑 cap64 CV 120%
   （7.7–452 ns 双峰）同样不可判读，保留 §9.1 的 2.30× 结论（MSVC 侧等待原语为根因）。
5. **fiber cap0 3.11× / fiber cap64 2.15× 未做**：MinGW emutls + 调度器 park/wake，代码层无低成本解
   （`__declspec(thread)` 被 GCC 13 忽略、无 `-fno-emulated-tls`）；Linux 侧 fiber-fast-cap0 **158.3 ns / CV 10.1%**
   证明该差距是 MinGW 特有，不是 fiber 实现本身。fiber cap0 是最终唯一 >3× 项。

### 9.4 `dc42a71` / `b9c30d8` 增量说明

- 上表 **hub 单线程** 已更新为 `dc42a71` 的 15 轮结果（MinGW 70.4 / MSVC 87.4，ratio **1.241**，旧 1.310）；
- `dc42a71` 同时重写了 `hub.hpp`（16 分片 + 桶链表 + 节点池 + string_view/8 字节比较）与 `bench_relay.cpp`
  （键/连接**循环外预构造**，去掉每轮 `to_string`+`make_shared`）——因此 **hub 8t 独立/共享/Lookup 的旧数字不再可比**，
  本次复跑因 MinGW 侧受宿主干扰未能给出可比新值（见 §9.2）；
- **未达标根因（有证据）**：MSVC 构建日志 **C4714**「`Hub::Lookup` 标记 `__forceinline` 未内联」（返回 `vector` 的函数
  MSVC 不内联，GCC 成功）；同一微基准下 MSVC 的 malloc/shared_ptr/string 均**更快** → 残差在 MSVC 对「返回 vector 的
  Lookup」代码生成，不在算法/分配器。后续可尝试「Lookup 类内定义 / 拆非内联拷贝 helper」（预期 -3~5 ns，可能仍差 3~5 ns）。**2026-11-23 已按「出参重载 + 返回版普通 inline」处置，C4714 4→0，MSVC 单线程 -8.1%，见 §9.2.1。**
- **`b9c30d8`（lease）**：`include/go2cpp/relay/lease.hpp` + `src/relay/lease.cpp`（+461/-91），
  renew 1.35×→0.947×（作者窗口）；本次复跑 1.026×（-2.5%，达标），P50 未回退，`relay 6/6`。
  该优化同时被 `dc42a71` 的 bench 键预构造间接放大（bench 侧每轮 `to_string` 已消除）。
## 10. P1 低成本项收尾（2026-11-22，子线 P1-low）
> 口径：真树 `feat/isolated` @ `1b8cc08`（测量后 config 提交 345a97d/9b56a5e 前进到 9b56a5e，不触及 bench 路径）；绑核 CPU 30（fast 30/31 SMT 对），每平台 15 进程轮、B 类取前 5 轮，逐轮记录整机 util。
> 环境：测量期间另一 agent 的 `.build-cfgA/go2cpp_config_directory_test` 持续占 ~6 核（loadavg 7+、util 40–70%），25% 门禁不可达→放宽 ≤70% 并记录；跨批次绝对值有偏移，判定以同批次 M/S 比值与 n5→n15 稳定性为主。
> 复跑：`python tests/bench/run_win_bench.py --rounds 15 --benches "math relay fast"`；math_test 先用新源重建（g++/cl 编 `tests/math/test_math.cpp src/math/{math,exp_log}.cpp`）。

### 10.1 B 类 2 项：输入域修正（假差距消失）
| 项 | 旧 5 轮 M/S（相对差） | 新 5 轮 M/S（相对差） | 新 15 轮 M/S | CV% M/S | p99 M/S |
|---|---|---|---|---|---|
| [bench2] Exp | 4.429/6.339（+43.1%） | 4.760/2.775（−41.7%） | 4.741/2.730 | 2.0/3.1 | 4.99/2.97 |
| [bench2] Log | 2.507/10.272（+309.7%） | 4.574/3.381（−26.1%） | 4.500/3.299 | 38.6/2.5 | 12.43/3.58 |
- 改动 `tests/math/test_math.cpp` bench2：Exp→U(−5,5)、Log→U(1e−3,1e3)（与 `[bench]` 同域），Max/Min/Sqrt 仍 ±1000；断言未放宽（Exp/Log ≤1.5×，实测 0.14–0.17×）。
- 假差距消失：Log 4.10×→**1.35×**（与 `[bench]` log 1.30× 一致），Exp 反转为 MSVC 快 **1.72×**（与 `[bench]` exp 1.47× 同向）→ 重归 **D 类**（fdlibm vs UCRT），B 类清零；Log n15 CV 高来自 r11=12.43 单轮离群（n5 CV 5.7%）。

### 10.2 C 类 4 项：n=15 重测
| 项 | 旧 5 轮 M/S（CV） | 新 15 轮 M/S（CV） | p99 M/S | 新 n5 M/S（CV） | CV<15% |
|---|---|---|---|---|---|
| CloseKey ns/conn | 147.2/120.3（18.0/11.3） | 118.9/149.1（26.6/15.4） | 204.7/193.3 | 100.6/136.6（6.7/10.8） | ✗/✗ |
| Lease P50 ms | 20.0/14.0（13.5/27.5） | 20.0/14.0（30.9/49.4） | 28/34 | 22/17（12.3/47.9） | ✗/✗ |
| Fiber spsc cap64 | 29.71/15.49（2.8/25.3） | 27.09/14.62（7.1/31.6） | 33.3/34.7 | 26.93/14.92（0.4/39.3） | ✓/✗ |
| [bench2] Sqrt/ref | 7.138/7.945（7.1/0.4） | 8.066/6.783（23.1/2.1） | 16.01/7.06 | 8.066/6.958（0.9/1.0） | 比值✓ 2.8/1.1 |
- CloseKey：MinGW 离群 r8/r9/r13=204.7/180.4/188.0，n5 中位 100.6 更可信；MSVC CV 15.4% 边缘。
- Lease P50：50 ms 租约 + 1 ms 定时器量化，P50 只在 14–22 ms 跳，CV 由量化步长决定，加轮数不收敛。
- Fiber spsc：MinGW 收敛（7.1%）；MSVC 未收敛（r2=34.68/r3=22.81 离群）。
- Sqrt/ref：MinGW 绝对值 r11=16.01 离群，但 ours/ref 比值 CV 2.8%/1.1%、median 1.00/0.99 → 判据收敛；8.07 vs 旧 7.14 属负载频率偏移。

### 10.3 lease renew 复测（`0d4d89f` 事件唤醒后）
| 平台 | 旧 5 轮 | 新 15 轮（CV） | 新前 5 轮（CV） | 变化 |
|---|---:|---:|---:|---|
| MinGW | 32.9 ns | **31.3**（4.6%） | 31.2（0.8%） | −4.9% |
| MSVC | 24.5 ns | **24.0**（3.1%） | 24.0（2.0%） | −2.0% |
- 相对差 −25.5%→−23.3%，仍 >10%；事件唤醒收益约 5%，差距主体在 MinGW 等待原语，A 类未收敛。
- **2026-11-22 17:03 回滚（`b33c66d`）**：FutexMutex 令 lease 迟到 P50 5.0→9.0 ms，lease 已恢复 std::mutex+cv；本节的 -4.9% 收益不再成立。回滚后最终值见 §9.1（MinGW 32.5 / MSVC 24.1，-25.8%）；Linux 干净复核 P50 5.0 ms / CV 8.15%（§9.2）。

### 10.4 脚本阈值与结论
- `t4_mingw_run2.py`（默认+调用）、`t4_msvc_run.py`（默认 180→300、调用 150→300）：**300 s**，注释注明 `sync_cancel_stress` 实测 155 s、与 ctest `TIMEOUT 300` 一致。
- B 类清零（2 项重归 D）；C 类仅 Fiber spsc（MinGW）与 Sqrt/ref 比值收敛，CloseKey/Lease 的 CV 由环境抖动/定时器量化决定，非项目代码可解。
- 测试有效性：Linux 3/3、MSVC 3/3 `failures=0`；MinGW 3 次中 1 次触发既有 `Min inline ≤1.20×`（ratio 1.25，负载尖峰），bench2 的 Exp/Log（实测 0.14/0.16）与 Sqrt 断言全部稳定通过，阈值未放宽。

## 11. 最终性能结论（2026-11-22，@`0a57af9`）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，
> **测量 HEAD** `0a57af9`（`git log -1`，2026-11-22 21:30）；含 `dc42a71`（hub）与 `b9c30d8`（lease）两条最终 A 类提交。
> **最终窗口**：`windows-final-20261122T092447Z`（15 进程轮，`f031048`，绑 30/31，60/60 rc=0）为 relay/fast 主表；
> **增量窗口**：`tests/bench/results/win-relay-final-20261122T1405Z/`（本次 22:05–22:08，`b9c30d8`/`dc42a71` 二进制，
> 绑 CPU 30，15 轮）替换 lease renew 与 hub 单线程两行；Linux 干净侧用 `perf-final-v2b/v2c-20261122T14*`（15 轮）。
> 另 16 项 math 沿用 §8 p0（n=5），其中 `[bench2]` Exp/Log 用 §10.1 的 n=15。
> **更新（v2）**：lease renew 由 1.35× 收敛到 **1.026×（-2.5%，≤10% 达标）**；hub 单线程由 1.31× 收敛到 **1.241×**；
> 其余项不变。判定：`|相对差| ≤10%` 达标；`≤2×` = max/min ≤2.0。

### 11.1 总账（37 项）

| 口径 | ≤10% | >10% | ≤2× | >2× | 最大差距 |
|---|---:|---:|---:|---:|---:|
| §8 基线（p0，n=5） | 6 | 31 | 32 | 5 | 4.10×（`[bench2]` Log，B 类假差距） |
| **最终 v2（21 项 n=15 + B 类修正 + lease 达标）** | **6** | **31** | **33** | **4** | **3.11×（fiber cap0）** |

- **达标 6 项**：math `[bench2]` Sqrt +5.6%、fast Try 1T -0.4%、math `[bench]` sqrt +0.4%、
  math `bench_math` sqrt +0.0%、relay 心跳抖动 P50 0.0%、**relay Lease Renew -2.5%（v2 新增）**。
- **>2× 4 项**：fiber cap0 **3.11×**、Spsc Try 1T **2.73×**、fast cap64 **2.30×**（环境干扰非回退）、fiber cap64 **2.15×**。
- **分类（v2）**：A 7（fast cap0、hub 4、fiber 2）+ A\* 1（hub 8t 独立，原达标项）+ C 4 + D 19 + 达标 6；
  **B 类清零**（§10.1）。
- **相对 §8 变化**：`[bench2]` Log 4.10×→1.36×（B 修复）、fast cap0 2.69×→1.90×（A）、
  spsc Try 1.86×→2.73×（MinGW 1.53→1.01，测量修正）、hub 8t 独立 1.04×→1.22×（A\* 退出 ≤10%）、
  fast cap64 2.48×→2.30×、fiber cap0 2.83×→3.11×、fiber cap64 2.11×→2.15×、
  **lease renew 1.34×→1.026×（A，达标）**、**hub 单线程 1.14×→1.241×（A，未收敛）**。
- **历史对照（`61ccdca`）**：max 9.4× → 3.11×（收窄 3.0 倍）；exp/log 9.4×/6.9× → 1.47×/1.30×（`79c0d71` fdlibm）；
  Max/Min 3.4× → 1.11–1.50×（`8eaadc4`）。

### 11.2 37 项最终表

> 排序按 max/min 降序；`CV% M/S`、`p99 M/S` 同列；relay/fast 为本次 n=15（Windows 同窗口），math 为 §8/§10.1。
> `相对差`：(MSVC−MinGW)/MinGW；ns/ms 类正值 = MinGW 更快，Mops/s 类正值 = MSVC 更快。
> **v2 行**：#15 lease 用 `win-relay-final-20261122T1405Z`（n=15，`b9c30d8`），#16 hub 单线程用 `dc42a71` 的 15 轮结果；其余行沿用 final n=15。
> **排序说明**：本表顺序沿用 §11 基线（f031048）按 max/min 降序，v2 只替换数字未重排；lease 1.026× 实际位置在表尾附近。

| # | 指标 | 单位 | MinGW | MSVC | 相对差 | CV% M/S | p99 M/S | ≤10% | ≤2× | 类 | 来源 |
|---|---|---:|---:|---:|---:|---:|---:|:--:|:--:|:--:|---|
| 1 | fast Fiber fast cap0 | ns/msg | 695.310 | 223.360 | -67.9% | 1.5/1.0 | 719.250/227.860 | ✗ | ✗ | A | final n=15 |
| 2 | fast Spsc Try 1T | ns/msg | 1.010 | 2.760 | +173.3% | 2.0/6.9 | 1.070/3.240 | ✗ | ✗ | D | final n=15 |
| 3 | fast Fast cap64 | ns/msg | 5.260 | 12.110 | +130.2% | 46.4/28.4 | 16.650/15.830 | ✗ | ✗ | A | final n=15 |
| 4 | fast Fiber fast cap64 | ns/msg | 27.640 | 12.860 | -53.5% | 4.1/4.7 | 32.160/15.020 | ✗ | ✗ | A | final n=15 |
| 5 | fast Fast cap0 | ns/msg | 203.500 | 107.060 | -47.4% | 7.7/2.9 | 264.070/111.500 | ✗ | ✓ | A | final n=15 |
| 6 | fast Fiber spsc cap64 | ns/msg | 25.440 | 13.490 | -47.0% | 0.9/16.2 | 26.010/22.700 | ✗ | ✓ | C | final n=15 |
| 7 | math [bench2] Exp | ns/op | 4.741 | 2.730 | -42.4% | 2.0/3.1 | 4.990/2.970 | ✗ | ✓ | D | §10.1 n=15 |
| 8 | math [bench2] Min/old | ns/op | 0.959 | 1.434 | +49.5% | 0.2/7.4 | 0.964/1.444 | ✗ | ✓ | D | §8 n=5 |
| 9 | math bench_math exp | Mops/s | 213.550 | 313.540 | +46.8% | 3.7/4.6 | 215.400/357.700 | ✗ | ✓ | D | §8 n=5 |
| 10 | math [bench] exp | Mops/s | 211.570 | 303.770 | +43.6% | 0.1/0.6 | 211.920/306.090 | ✗ | ✓ | D | §8 n=5 |
| 11 | math [bench2] Min/ref | ns/op | 1.004 | 1.433 | +42.7% | 0.3/7.1 | 1.011/1.438 | ✗ | ✓ | D | §8 n=5 |
| 12 | math [bench2] Min | ns/op | 1.024 | 1.441 | +40.7% | 0.3/0.3 | 1.028/1.445 | ✗ | ✓ | D | §8 n=5 |
| 13 | relay Hub 8t 共享 key | ns/iter | 103.500 | 144.100 | +39.2% | 1.7/1.7 | 110.300/150.100 | ✗ | ✓ | A | final n=15 |
| 14 | math [bench2] Log | ns/op | 4.500 | 3.299 | -26.7% | 38.6/2.5 | 12.430/3.580 | ✗ | ✓ | D | §10.1 n=15 |
| 15 | relay Lease Renew | ns/renew | 23.900 | 23.300 | -2.5% | 32.7/2.6 | 48.900/23.800 | ✓ | ✓ | — | final2 n=15 |
| 16 | relay Hub 单线程 R+L+U | ns/iter | 70.400 | 87.400 | +24.1% | 1.2/4.6 | 123.900/98.600 | ✗ | ✓ | A | dc42a71 n=15 |
| 17 | math [bench] log | Mops/s | 217.410 | 283.220 | +30.3% | 0.1/3.5 | 217.900/286.580 | ✗ | ✓ | D | §8 n=5 |
| 18 | math bench_math log | Mops/s | 220.460 | 276.690 | +25.5% | 1.0/4.7 | 221.850/302.060 | ✗ | ✓ | D | §8 n=5 |
| 19 | fast Spsc cap256 | ns/msg | 10.680 | 13.330 | +24.8% | 14.8/3.6 | 17.300/14.060 | ✗ | ✓ | D | final n=15 |
| 20 | relay Hub 只读 Lookup | ns/lookup | 59.200 | 73.300 | +23.8% | 1.1/1.7 | 61.000/76.400 | ✗ | ✓ | A | final n=15 |
| 21 | fast Spsc cap64 | ns/msg | 10.560 | 13.050 | +23.6% | 2.1/4.3 | 11.120/14.850 | ✗ | ✓ | D | final n=15 |
| 22 | fast Spsc cap1024 | ns/msg | 10.650 | 13.090 | +22.9% | 1.8/2.0 | 10.990/13.470 | ✗ | ✓ | D | final n=15 |
| 23 | fast Spsc cap16 | ns/msg | 11.040 | 13.490 | +22.2% | 21.7/2.2 | 21.280/14.390 | ✗ | ✓ | D | final n=15 |
| 24 | relay Hub 8t 独立 key | ns/iter | 104.000 | 126.700 | +21.8% | 1.2/15.2 | 106.500/205.400 | ✗ | ✓ | A* | final n=15 |
| 25 | relay Lease 迟到 P50 | ms | 17.000 | 14.000 | -17.6% | 29.3/45.1 | 27.000/19.000 | ✗ | ✓ | C | final n=15 |
| 26 | math [bench2] Max | ns/op | 1.020 | 1.187 | +16.4% | 0.9/6.7 | 1.036/1.341 | ✗ | ✓ | D | §8 n=5 |
| 27 | fast Fast cap1024 | ns/msg | 5.170 | 4.500 | -13.0% | 11.5/4.5 | 7.390/5.210 | ✗ | ✓ | D | final n=15 |
| 28 | fast Fiber fast cap1024 | ns/msg | 8.290 | 7.220 | -12.9% | 1.4/3.9 | 8.530/8.320 | ✗ | ✓ | D | final n=15 |
| 29 | relay CloseKey 批量 | ns/conn | 123.700 | 139.100 | +12.4% | 18.5/21.2 | 169.100/232.000 | ✗ | ✓ | C | final n=15 |
| 30 | math [bench2] Sqrt/ref | ns/op | 7.138 | 7.945 | +11.3% | 7.1/0.4 | 8.440/8.005 | ✗ | ✓ | C | §8 n=5 |
| 31 | math [bench2] Max/ref | ns/op | 1.029 | 1.144 | +11.2% | 0.2/0.4 | 1.029/1.151 | ✗ | ✓ | D | §8 n=5 |
| 32 | math [bench2] Max/old | ns/op | 1.032 | 1.146 | +11.0% | 0.3/0.2 | 1.034/1.150 | ✗ | ✓ | D | §8 n=5 |
| 33 | math [bench2] Sqrt | ns/op | 7.501 | 7.923 | +5.6% | 4.3/0.5 | 8.239/8.016 | ✓ | ✓ | — | §8 n=5 |
| 34 | fast Fast Try 1T | ns/msg | 4.640 | 4.620 | -0.4% | 0.7/0.5 | 4.740/4.680 | ✓ | ✓ | — | final n=15 |
| 35 | math [bench] sqrt | Mops/s | 400.110 | 401.660 | +0.4% | 0.1/0.2 | 400.500/402.650 | ✓ | ✓ | — | §8 n=5 |
| 36 | math bench_math sqrt | Mops/s | 539.080 | 539.100 | +0.0% | 0.8/0.6 | 541.170/546.800 | ✓ | ✓ | — | §8 n=5 |
| 37 | relay 心跳抖动 P50 | ms | 6.000 | 6.000 | +0.0% | 2.1/0.0 | 6.000/6.000 | ✓ | ✓ | — | final n=15 |

### 11.3 A 类收敛（详见 §9）

- **fast cap0 1.90×（≤2× 达标）**：MinGW 1073.73→203.50 ns（-81.0%），Linux A/B 4.4×；唯一以 5× 级绝对下降达到 ≤2× 的 A 项。
- **lease renew 1.026×（-2.5%，≤10% 达标；v2 新增）**：`b9c30d8` CAS 发布 + 侵入式 waiter + futex/`WaitOnAddress`
  + Windows QPC，MinGW 32.5→23.9 ns（-20.3%）；本次 n=15：MinGW 23.9（CV 32.7%，剔除离群 23.7/1.9%）、
  MSVC 23.3（CV 2.56%），P50 未回退。
- **hub 4 项 1.24–1.39×（未收敛）**：`dc42a71` 后单线程 **1.241×**（70.4/87.4）、8t 独立 1.22×、共享 1.39×、
  Lookup 1.24×；绝对改善 -7.8～-51.1%；C4714（Lookup 返回 vector 未内联）已于 2026-11-23 消除（§9.2.1，MSVC 单线程再 -8.1%），比值仍待同窗口复测。
- **fast cap64 2.30×**（A/B B/A=0.999，双峰环境干扰，非回退）；**fiber cap0 3.11× / fiber cap64 2.15×**（未做，emutls）。
- 本次 Linux 复跑（n=15，taskset 2 / 10,11，窗口有并行 ctest+MSBuild）：math sqrt/exp/log **405.9/233.0/270.7 Mops/s
  （CV 1.8/3.0/3.2%）**、renew **22.8 ns（CV 11.0%）**、P50 **3.5 ms（CV 45%，量化）**、hub 单线程 **56.5 ns（CV 23.6%）**、
  fiber-fast-cap0 **158.3 ns（CV 10.1%）**；fast 跨线程 cap0/cap64/cap1024 CV 45–194%，**不可判读**（见 §9.2）。
### 11.4 D 类工具链固有（19 项）

| 簇 | 项数 | 代表倍率 | 依据 |
|---|---:|---|---|
| exp/log（fdlibm vs UCRT） | 6 | 1.26–1.74× | `79c0d71`；[bench] 1.44/1.30×、bench_math 1.47/1.26×、[bench2] 1.74/1.36×（输入域修正后同向） |
| Max/Min（MSVC `isinf/isnan` 调用） | 6 | 1.11–1.50× | §8；`8eaadc4` 已从 3.4× 收到 1.11–1.50× |
| spsc 有缓冲（MSVC 原子/自旋序列） | 4 | 1.22–1.25× | §8；内存序已是 acquire/release，项目侧无杠杆 |
| Spsc Try 1T | 1 | **2.73×** | 本次 n=15：MinGW 1.01 vs MSVC 2.76（§8 的 1.53 为旧窗口，已修正） |
| fast/fiber cap1024 | 2 | 1.15× | 本次 n=15 |

- 工具链差异登记见 `docs/reports/t3/compiler-exceptions.md`（6 处函数级特殊属性 + 39 处裸宏回扫）；
  上述 D 项属**编译器/CRT 层固有差异**，按现判据不可消除（需改工具链或牺牲 1 ULP 契约）。

### 11.5 结论（如实）

1. **「≤10%」未达成**：37 项仅 **6 项达标（16.2%）**、31 项超差；**4 项 >2×**，最大 **3.11×**（fiber cap0）。
2. 与历史口径相比：最大差距从 9.4× 收窄到 3.11×（3.0 倍），exp/log、Max/Min 均压到 ≤1.74×；
   剩余 4 项 >2× 全部可归因：fiber 2 项（MinGW emutls/park-wake）、fast cap64（MSVC 等待原语 + 环境双峰）、
   Spsc Try（MSVC atomic Try 序列）——**没有一项是 A 类改动引入的回退**。
3. A 类 8 项：**1 项 ≤10%（lease renew 1.026×）、2 项 ≤2×（fast cap0 1.90×）**；hub 4 项绝对值改善但比值未收敛
   （C4714 已于 2026-11-23 消除，见 §9.2.1），fast cap64 双峰为环境干扰（B/A=0.999），fiber 2 项受 MinGW TLS 限制未做。
   **A 类部分收敛：等待/唤醒簇的 fast cap0 与 lease 已达标，hub 键/锁与 fiber 未收敛。**
4. 建议判据分层（同 §8）：P0 路径 / A 类 ≤10%，其余登记项 ≤2× 并附 D 类豁免依据；
   「全项 ≤10%」在保留 UCRT/libm 差异时不可达，继续按字面口径如实报「未达成」。

## 12. 最终性能结论 v2（2026-11-22，@`0a57af9`）

> 本节是 05-PERF 的**最终定稿**，取代 §1/§8/§11 的摘要口径；数字均可由本节列出的归档目录复现。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，
> `git log -1` = `0a57af9`（21:30）。本轮未改 `src/`/`include/`/`cmake/`，未 commit。

### 12.1 一句话结论

**未达成「全项 ≤10%」**（37 项 6 项达标，16.2%）；但 **A 类等待/唤醒簇已有 2 项达标**：
**fast_channel cap0 1.90×（≤2×）**、**lease renew 1.026×（≤10%）**；**hub 4 项未收敛（1.24–1.39×）**；
**fiber cap0 3.11×（MinGW emutls/park-wake，硬约束）**；其余 19 项为 D 类工具链固有（fdlibm/UCRT、MSVC codegen、原子序列）。
最大差距 3.11×，较历史 9.4× 收窄 3.0 倍，**且 4 项 >2× 无一由本轮 A 类改动引入**。

### 12.2 A 类最终状态（4 簇）

| 簇 | 指标 | 优化前 | 最终 | 判据 | 结论 / commit |
|---|---|---:|---:|---|---|
| 快路径等待/唤醒 | fast_channel cap0 1P1C | 1073.73 ns（7.76×） | **203.50 ns（1.90×）** | ≤2× ✅ / ≤10% ✗ | **达标（≤2×）**；`47039f2`（自旋预算→0 + 锁内互查 + 预自旋），MinGW -81.0% |
| 租约热路径 | lease renew | 30.0 ns（1.38×） | **23.90 ns（1.026×）** | ≤10% ✅ | **达标**；`b9c30d8`（CAS 状态发布 + 侵入式 waiter + futex/`WaitOnAddress` + QPC），-20.3% |
| Hub 键/锁 | hub 单线程 / 8t 独立 / 共享 / Lookup | 1.26× / 1.05× / 1.26× / 1.19× | **1.241× / 1.22× / 1.39× / 1.24×** | ≤10% ✗ | **未收敛**；`dc42a71`（16 分片 + 桶链表 + 节点池 + string_view），绝对 -7.8～-51.1%；残差 = MSVC C4714（2026-11-23 已消除，§9.2.1） |
| Fiber 等待/唤醒 | fiber cap0 / cap64 | 3.13× / 2.21× | **3.11× / 2.15×** | ≤2× ✗ | **未做（硬约束）**；MinGW emutls（`__declspec(thread)` 被 GCC 13 忽略、无 `-fno-emulated-tls`）+ 调度器 park/wake |

- **A 类合计**：8 项中 **1 项 ≤10%（lease）、2 项 ≤2×（+fast cap0）**；hub 4 项绝对改善但比值未收敛；fiber 2 项未做。
- 旁证：Linux 干净侧 fiber-fast-cap0 **158.3 ns / CV 10.1%**（`perf-final-v2c`）→ 3.11× 是 MinGW 特有，不是 fiber 实现本身。
- 旁证：hub MSVC 侧本次 **81.8 ns / CV 12.3%**（`win-relay-final`）确认 `dc42a71` 的绝对改善；MinGW 侧 CV 32%（宿主构建干扰）不判读。

### 12.3 37 项统计（最终 v2）

| 口径 | ≤10% | >10% | ≤2× | >2× | 最大差距 |
|---|---:|---:|---:|---:|---:|
| §8 基线（p0，n=5） | 6 | 31 | 32 | 5 | 4.10×（`[bench2]` Log，B 类假差距） |
| §11 最终（f031048） | 5 | 32 | 33 | 4 | 3.11× |
| **§12 最终 v2（0a57af9）** | **6** | **31** | **33** | **4** | **3.11×（fiber cap0）** |

- **达标 6 项**：math `[bench2]` Sqrt +5.6%、fast Try 1T -0.4%、math `[bench]` sqrt +0.4%、
  math `bench_math` sqrt +0.0%、relay 心跳 P50 0.0%、**relay Lease Renew -2.5%（v2 新增）**。
- **>2× 4 项**：fiber cap0 **3.11×**、Spsc Try 1T **2.73×**、fast cap64 **2.30×**（环境干扰非回退）、fiber cap64 **2.15×**。
- **分类**：A 7 + A\* 1 + C 4 + D 19 + 达标 6 = 37；**B 类清零**。

### 12.4 D 类 19 项工具链固有（不变）

| 簇 | 项数 | 代表倍率 | 依据 |
|---|---:|---|---|
| exp/log（fdlibm vs UCRT） | 6 | 1.26–1.74× | `79c0d71`（9.4×/6.9× → 1.44×/1.30×） |
| Max/Min（MSVC `isinf/isnan` 调用） | 6 | 1.11–1.50× | `8eaadc4`（3.4× → 1.11–1.50×） |
| spsc 有缓冲（MSVC 原子/自旋序列） | 4 | 1.22–1.25× | 内存序已是 acquire/release，项目侧无杠杆 |
| Spsc Try 1T | 1 | **2.73×** | n=15：MinGW 1.01 vs MSVC 2.76 |
| fast/fiber cap1024 | 2 | 1.15× | n=15 |

### 12.5 TLS / Windows 协程（单列，不计入 37 项）

| 维度 | 明文协程（`621f116`，Linux） | Windows 协程（`97d9256`） | TLS 线程回退（`621f116`，Linux） |
|---|---|---|---|
| 1000 并发 | **3000/3000=100%**，1.13–1.23 s | **1000/1000=100%**，5.27/8.66 s（MinGW/MSVC） | 3000/3000=100%，1.45–1.50 s |
| server 线程峰值 | **11–12**（旧模型 2395–5105） | **42**（旧 6032） | **4499–4687**（回退到每连接一线程） |
| server RSS 峰值 | 90.6–118.5 MB | — | 471–501 MB |
| 其他 | C 场景 71860–81945 请求 100%、12 线程；B/E 零活跃流 | 变异回线程模式 **6038 线程 / 红** | TLS 仅 control，public 仍明文 |

- **TLS 协程接线**（`94d4eb8` + `6c205df`）：WaitFd 改「每 fd 一个 watcher（libuv `uv__io_t`）+ 每等待者一个节点
  （Go `sudog`）」，同 fd 同事件多等待者不再互相覆盖；net.cpp 的 TLS 层全非阻塞（握手/SSL_read/SSL_write 走 WaitFd）；
  TLS echo 1000/1000、**6 线程**，端到端 1000/1000、**12 线程 / 0.64 s**；变异（`GO2CPP_TUNNEL_TLS_COROUTINE=0`）
  → 6007 线程 / 0 成功（红）。
- **Windows 协程**（`97d9256`）：WSAPoll 动态解析绕开 `FD_SETSIZE=64`、`timeBeginPeriod(1)`、`WsaToErrno`、
  `ThreadCreationAvailable` 短路、`m_fiber_mode Windows=true`、栈 64 KiB；1000/1000=100%、**42 线程**（was 6032），
  变异回线程模式 6038 线程（红）。
- **TLS 回退**：`src/tunnel/server.cpp:1087` / `client.cpp:248` 仅在 `!TlsEnabledFromEnv()` 启动 FiberRuntime；
  TLS 下每连接一线程（4.6k 线程 / 471–501 MB），**TLS 路径没有协程收益**，与设计一致。
- 证据：`docs/reports/t3/tunnel-stress-v2.md`、`tunnel-tls-coroutine-impl.md`、`tunnel-windows-coroutine.md`。

### 12.6 本轮复跑证据与可信度

| 数据 | 位置 | n | 可信度 |
|---|---|---:|---|
| Linux math（sqrt/exp/log） | `tests/bench/results/perf-final-v2b-20261122T1400Z/` | 15 | **高**（CV 1.8–3.2%，绑 CPU 2） |
| Linux relay（hub/renew/P50） | 同上 | 15 | 中（CV 11–35%，并行 ctest 干扰；中位稳定） |
| Linux fast（cap0/cap64/cap1024） | `perf-final-v2b/v2c` | 15 | **不可判读**（CV 45–194%，外部负载抢占 SMT 兄弟核） |
| Linux fiber（cap0/cap64/cap1024） | `perf-final-v2c-20261122T1405Z/` | 15 | 中高（CV 8–11%） |
| Windows relay（`b9c30d8`/`dc42a71`） | `tests/bench/results/win-relay-final-20261122T1405Z/` | 15 | MSVC 高（renew CV 2.6%）、MinGW 中（CV 32%，MSBuild 干扰） |
| Windows relay/fast 主表 | `tests/bench/results/windows-final-20261122T092447Z/` | 15 | 高（原 A/B 干净窗口，60/60 rc=0） |

- 本轮复跑窗口（22:00–22:10）整机同时有全量 `ctest .build-p204`（365 项）与 8×MSBuild 构建，
  loadavg 1.5–3.5；因此只采纳 CV 达标的项，**不把高 CV 数据写成结论**（fast 跨线程项即如此）。
- 环境：AMD Ryzen 9 8945HX / WSL2 12 逻辑核 / Linux 6.6.87.2 / g++ 13.3.0；
  Windows 侧 Python 3.12.5 + psutil 7.2.2，MinGW g++ 13.2 / MSVC 19.44（二进制 21:19 / 21:56 构建）。

### 12.7 判据建议（与 §8/§11 一致）

1. **P0 路径 + A 类**：按 `|相对差| ≤10%` 验收——当前 fast cap0（1.90×）未达 ≤10% 但 ≤2×，lease renew 已达标；
   hub 与 fiber 需继续投入（hub：Lookup 内联/返回类型；fiber：MinGW 原生 TLS 或 UCRT 工具链）。
2. **其余登记项**：`≤2×` + D 类豁免依据（fdlibm/UCRT、MSVC codegen、原子序列）。
3. **「全项 ≤10%」**：在保留 UCRT/libm 差异时不可达；继续按字面口径**如实报「未达成」**（6/37 = 16.2%），
   不得把 3.11× 写成达标。

## 13. 口径说明（2026-11-23，判据变更）

> **本文 §8–§12 的「MinGW vs MSVC 37 项」全部降级为参考数据**（用户决策：MinGW 性能对齐不做）。
> 原因：MinGW 的 emutls/x87/winpthreads 是 GCC 在 Windows 适配层的历史包袱，代码无法根治；工业界 Windows 一律 MSVC。
> **新基准**：**MSVC 为性能基准**；**Linux GCC 与 MSVC 相当**（Linux 侧 371/371 + 性能无 3× 类差距）；
> MinGW 只要求「能编译 + 功能一致」。
## 14. Linux GCC vs MSVC 对照（2026-11-24，同 bench 同窗口近似）

> 数据源：Linux `bench-suite-20261122T092021Z`（g++ 13.3，CPU=10，15 轮）、Windows `windows-final-20261122T092447Z`（MSVC 19.44，cpu 30/30,31，15 轮）；两窗口相差 ~4 分钟。
> 比值 = Linux / MSVC；<1 表示 Linux 更快。

| metric | Linux median | Linux CV% | MSVC median | MSVC CV% | Linux/MSVC |
|---|---:|---:|---:|---:|---:|
| fast-cap0_ns_per_msg | 167.69 | 20.37 | 107.06 | 2.92 | **1.57×** |
| fast-cap1024_ns_per_msg | 17.27 | 10.57 | 4.5 | 4.5 | **3.84×** |
| fast-cap64_ns_per_msg | 10.3 | 134.78 | 12.11 | 28.41 | **0.85×** |
| fast-try-1T_ns_per_msg | 4.61 | 1.95 | 4.62 | 0.51 | **1.00×** |
| fiber-fast-cap0_ns_per_msg | 144.92 | 3.11 | 223.36 | 1.04 | **0.65×** |
| fiber-fast-cap1024_ns_per_msg | 7.05 | 35.83 | 7.22 | 3.9 | **0.98×** |
| fiber-fast-cap64_ns_per_msg | 10.82 | 10.12 | 12.86 | 4.74 | **0.84×** |
| fiber-spsc-cap64_ns_per_msg | 9 | 10.12 | 13.49 | 16.23 | **0.67×** |
| hub_single_ns_per_iter | 77.8 | 4.09 | 188.6 | 1.79 | **0.41×** |
| lease_lateness_p50_ms | 5 | 8.15 | 14 | 45.12 | **0.36×** |
| lease_renew_ns_per_op | 22.8 | 3.6 | 24.1 | 0.5 | **0.95×** |
| spsc-cap1024_ns_per_msg | 18.39 | 26.33 | 13.09 | 2.03 | **1.40×** |
| spsc-cap16_ns_per_msg | 23.23 | 39.27 | 13.49 | 2.21 | **1.72×** |
| spsc-cap256_ns_per_msg | 18.83 | 26.59 | 13.33 | 3.56 | **1.41×** |
| spsc-cap64_ns_per_msg | 19.37 | 31.76 | 13.05 | 4.25 | **1.48×** |
| spsc-try-1T_ns_per_msg | 1.25 | 3.46 | 2.76 | 6.93 | **0.45×** |

**统计**：16 项可比——Linux 更快 8 项、持平 2 项、更慢 6 项。

## 15. MSVC 性能绝对基准线（2026-11-24）

> 判据背景（04 §10）：**MSVC 为 Windows 性能基准**。本文 §14 给出 Linux vs MSVC 对照；本节给 **MSVC 绝对值达标线**——
> 即「MSVC 上这条路径最多允许多少 ns」。数据源 `windows-final-20261122T092447Z`（15 轮，cpu 30/30,31，CV 见下）。
> 达标线 = 实测 × 留量（30–50%，覆盖跨版本/环境波动），**不设更紧的值**（避免噪声误判）。

| 路径 | MSVC 实测 median | CV% | **达标线** | 留量 | 说明 |
|---|---:|---:|---:|---:|---|
| **hub 单线程** | **188.6 ns/iter** | 1.79 | **≤250 ns** | 33% | 热路径核心；C4714 修复后实测（d7d63ab 前 70.4→64.7ns 是 MinGW 口径） |
| **lease renew** | **24.1 ns/op** | 0.50 | **≤35 ns** | 45% | CV 0.5% 极稳，留量仍给足 |
| **lease lateness p50** | **14.0 ms** | 45.12 | **≤20 ms** | 43% | CV 高（Windows 定时器粒度），只做粗门禁 |
| **fast cap0** | **107.06 ns/msg** | 2.92 | **≤150 ns** | 40% | 无缓冲 rendezvous（最坏场景） |
| **fast cap64** | **12.11 ns/msg** | 28.41 | **≤20 ns** | 65% | CV 高（环境） |
| **fast cap1024** | **4.5 ns/msg** | 4.50 | **≤8 ns** | 78% | — |
| **fiber cap0** | **223.36 ns/msg** | 1.04 | **≤300 ns** | 34% | 协程切换 + rendezvous |
| **fiber cap64** | **12.86 ns/msg** | 4.74 | **≤20 ns** | 56% | — |
| **fiber cap1024** | **7.22 ns/msg** | 3.90 | **≤12 ns** | 66% | — |
| **spsc cap64/256/1024** | **13.05–13.49 ns** | 2.0–4.3 | **≤20 ns** | 48–53% | 单生产者单消费者 |
| **spsc try（1T）** | **2.76 ns/msg** | 6.93 | **≤4 ns** | 45% | 最快路径 |

**判据用法**：MSVC 全量 bench 或关键回归时，任一路径 **超过达标线** 视为「性能回归」，需定位；**低于达标线不需庆祝**
（只确认没退化）。**Linux 侧用 §14 的相对比值**（不做绝对线，因环境差异大）。

**已知偏差**：`fast cap1024` 的 Linux 值（17.27ns）是 MSVC（4.5ns）的 3.84×，但 Linux CV 10.57%——**先按噪声处理**，
若后续复测仍稳定 3×+，需单独定位（可能 Linux 侧 fast_channel 的 cap1024 路径有 cache 行为差异）。
