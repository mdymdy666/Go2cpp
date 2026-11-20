# 05-PERF：MinGW GCC 13.2 vs MSVC 14.44 同测试性能对比（5 轮中位，≤10% 判据）

> 判据：同一测试程序每平台跑 5 轮、取中位；`相对差 = (MSVC 中位 − MinGW 中位) / MinGW 中位`，`|相对差| ≤10%` 视为达标。
> 方向：ns/op、ns/iter、ns/msg、latency 类**负值 = MSVC 更快**；Mops/s、MiB/s 类**正值 = MSVC 更快**。
> CV = 5 轮总体标准差 / 均值；CV >15% 的项标注「不可用」，不参与归因。

## 1. 结论

**未达标。** 4 个 benchmark（relay / math / bufio / fast_channel）共 26 项可解析指标，仅 4 项 `|相对差| ≤10%`：
math sqrt +2.2%、math bench2 Sqrt -0.3%、relay Hub 8 线程共享 key +4.4%、心跳抖动 P50 0.0%。
**最大项：math `[bench] exp` +941.2%**（MinGW 28.84 vs MSVC 300.28 Mops/s，MinGW 慢 9.4 倍）。
按 benchmark：relay / bufio / fast_channel 主指标全部超 10%（未达标）；math 仅 sqrt 达标，exp / log / Max / Min 严重超差。

## 2. 环境与口径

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

| bench | 主指标 | MinGW 中位 | MSVC 中位 | 相对差 | CV(MinGW) | CV(MSVC) | 结论 |
|---|---|---:|---:|---:|---:|---:|---|
| relay | Hub 单线程 Register+Lookup+Unregister（ns/iter） | 173.400 | 214.700 | +23.8% | 2.0% | 4.7% | 未达标 |
| math | `[bench]` sqrt（Mops/s） | 393.24 | 401.80 | +2.2% | 5.5% | 4.9% | 达标 |
| math | `[bench]` exp（Mops/s） | 28.84 | 300.28 | +941.2% | 4.6% | 2.3% | **未达标** |
| math | `[bench]` log（Mops/s） | 34.49 | 272.12 | +689.0% | 2.9% | 1.3% | **未达标** |
| bufio | bufio Read(128B,4096) 吞吐（MiB/s） | 1099.4 | 877.6 | -20.2% | 13.2% | 15.6% | 未达标 |
| fast_channel | FastChannel cap1024 1P1C（ns/msg） | 11.70 | 15.69 | +34.1% | 15.2% | 7.0% | 未达标 |

## 4. 全量指标（26 项，含子项与 CV）

| bench | 指标 | MinGW 中位 | MSVC 中位 | 相对差 | CV(M) | CV(S) | 结论 |
|---|---|---:|---:|---:|---:|---:|---|
| relay | Hub 单线程 R+L+U（ns/iter） | 173.400 | 214.700 | +23.8% | 2.0% | 4.7% | 未达标 |
| relay | Hub 8 线程独立 key（ns/iter） | 609.100 | 498.000 | -18.2% | 7.1% | 8.2% | 未达标 |
| relay | Hub 8 线程共享 key（ns/iter） | 746.600 | 779.400 | +4.4% | 7.5% | 6.4% | 达标 |
| relay | Hub 8 线程只读 Lookup（ns/lookup） | 244.100 | 310.200 | +27.1% | 4.3% | 9.2% | 未达标 |
| relay | CloseKey 批量（ns/conn） | 136.200 | 110.800 | -18.6% | 10.4% | 8.9% | 未达标 |
| relay | Lease Renew 热路径（ns/renew） | 103.400 | 30.200 | -70.8% | 6.8% | 7.9% | 未达标 |
| relay | Lease 50ms 触发迟到 P50（ms） | 15.000 | 8.000 | -46.7% | 32.6% | 50.8% | 不可用 |
| relay | 心跳 10ms 抖动 P50（ms） | 6.000 | 6.000 | +0.0% | 0.0% | 0.0% | 达标 |
| math | `[bench]` sqrt（Mops/s） | 393.24 | 401.80 | +2.2% | 5.5% | 4.9% | 达标 |
| math | `[bench]` exp（Mops/s） | 28.84 | 300.28 | +941.2% | 4.6% | 2.3% | 未达标 |
| math | `[bench]` log（Mops/s） | 34.49 | 272.12 | +689.0% | 2.9% | 1.3% | 未达标 |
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
| fast_channel | FastChannel cap64 1P1C（ns/msg） | 8.78 | 22.91 | +160.9% | 90.0% | 73.3% | 不可用 |
| fast_channel | FastChannel cap1024 1P1C（ns/msg） | 11.70 | 15.69 | +34.1% | 15.2% | 7.0% | 未达标 |
| fast_channel | FastSpsc cap64 1P1C（ns/msg） | 17.28 | 22.38 | +29.5% | 3.5% | 8.4% | 未达标 |
| fast_channel | FastSpsc cap1024 1P1C（ns/msg） | 15.95 | 22.85 | +43.3% | 50.8% | 33.9% | 不可用 |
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
21. **relay lease_p50 -46.7%（CV 32.6%/50.8%）、fast cap64 +160.9%（CV 90.0%/73.3%）、fast spsc_cap1024 +43.3%（CV 50.8%/33.9%）**：5 轮双峰（如 fast cap64 MinGW 5.65–58.64），**指标不可用**，不据此归因；若需结论须绑核重测。
22. 其余未列项（relay hub_8t_shared、hb_p50、math sqrt/Sqrt、bufio bare）均为达标或伪差项。

## 6. 附注与限制

- **math_test 两侧 rc=1（bench 数值仍完整）**：MinGW 每轮 3 项 bit-level 随机对比失败（`Max mismatches=7`、`Min mismatches=9`、`Modf mismatches=754`）；MSVC 每轮 2–3 项门禁失败（`Max/ref 1.31x`、`Min/ref 1.34x`、`Max vs std::fmax 2.80x`）。这是正确性/门禁问题，不是性能判据，但会影响 math 结果的解释力度，建议单独处理。
- **MSVC 全量构建 rc=1**：仅 `tests/platform/test_compiler_layer.cpp` 的 4 个 target 编译失败（C2143/C2660/C2059/C3861 `__builtin_cpu_supports`）；4 个 benchmark target 均成功重建（mtime 16:22–16:23），本报告对比不受影响。
- 未绑核，多线程与定时类指标（lease_p50、fast cap64、spsc_cap1024）CV 偏高，已标「不可用」；达标判定只采用 CV≤15% 或方向 5 轮一致的项。
- 原始输出：`.dsh_tmp/perf_raw/r{0..4}_{mingw,msvc}_{bench}.stdout.txt`；原始数据：`.dsh_tmp/perf_data.json`（临时，未提交）。
- 本报告只写本文件；未改 src/include/cmake，未 commit。
