# 05-PERF-ANALYSIS：MinGW GCC 13.2 vs MSVC 14.44 未达标 22 项归因

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 依据：`05-PERF.md`（4 bench × 5 轮中位，基准 HEAD `61ccdca`）。
> 本次复核：真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，
> `git log -1` = `7662b40476f3c02f89081d7d9b04f7d97f82219d`。`61ccdca..HEAD` 的 3 个提交只改
> `src/network/socket.cpp`、`tests/go_api/test_go_net.cpp`、`tests/platform/test_compiler_layer.cpp` 与 05-PERF 文档本身，
> **未触及 math/relay/bufio/concurrency** → 05-PERF 数据在当前 HEAD 仍有效。
> 只读分析 + 本报告；未改 src/include/cmake，未 commit。反汇编对象为 05-PERF 同批产物：`Go2Cpp-sync/build-{mingw13b,msvc}`。

## 1. 结论速览

26 项仅 4 项达标（math sqrt +2.2%、bench2 Sqrt -0.3%、hub 8t shared +4.4%、hb P50 0.0%），**22 项未达标**：
真差距 18 项 + 3 项 CV>15% 不可用（lease_p50、fast cap64、spsc1024）+ 1 项分辨率伪差（bufio bare）。
- **可代码优化 5 项**：`Max`、`Min`（P0）、`Lease::Renew`、`FastChannel cap0`（P1）、`Hub::Lookup`（P2）。
- **工具链固有 13 项**：exp/log/Exp/Log（libmingwex 的 x87 long double 内核）、bufio 3 项（msvcrt `_read` 反而更薄）、
  fast cap1024/spsc64（MinGW 的 ring 自旋更短）、fiber、hub #1/#2/#4 的 STL/锁/分配器成分。
- **待重测 4 项**：3 项 CV 50–90% 双峰 + 1 项 0.1 MiB/s 分辨率伪差。
- 最大 5 项判断：exp +941%、log +689% = **MinGW libm 用 x87 80 位超越指令**（固有，无法在不破坏精度契约下修）；
  Min +240%、Max +185% = **MSVC 把 `std::isinf/isnan` 降级成 CRT 调用**（可修）；
  Lease Renew -70.8% = **winpthreads 的 pthread mutex/cond vs SRWLock+ConditionVariable**（部分可修）。

## 2. 差距表与逐项归因（相对差 = (MSVC−MinGW)/MinGW，正 = MSVC 慢）

| # | bench | 指标 | MinGW | MSVC | 相对差 | 组 | 归因（证据见 §3） |
|---|---|---|---:|---:|---:|:--:|---|
| 1 | relay | Hub 单线程 R+L+U | 173.4 ns/it | 214.7 ns/it | +23.8% | D | MSVC 分配/STL 更贵（make_shared + 哈希 + 锁） |
| 2 | relay | Hub 8t 独立 key | 609.1 | 498.0 | -18.2% | D+C | 锁竞争弱化后 SRWLock 胜 winpthreads mutex |
| 3 | relay | Hub 8t 只读 Lookup | 244.1 | 310.2 | +27.1% | D | 每次 `"room:"+to_string` 临时 string + 哈希，MSVC 更贵 |
| 4 | relay | CloseKey 批量 | 136.2 ns/conn | 110.8 | -18.6% | D | MSVC shared_ptr 原子计数/unordered_map erase 更快 |
| 5 | relay | Lease Renew 热路径 | 103.4 ns | 30.2 | **-70.8%** | C | `notify_all`：pthread_cond_broadcast vs WakeAllCV |
| 6 | relay | Lease 50ms 迟到 P50 | 15.0 ms | 8.0 | -46.7% | N | CV 32.6%/50.8%，**不可用**，不归因 |
| 7 | math | `[bench]` exp | 28.84 Mops | 300.28 | **+941.2%** | A | libmingwex `exp` = fpclassify+matherr+x87 `__expl_internal` |
| 8 | math | `[bench]` log | 34.49 | 272.12 | **+689.0%** | A | 同上，内核用 x87 `fyl2x/fyl2xp1` |
| 9 | math | `[bench2]` Max | 1.449 ns | 4.125 | +184.7% | B | MSVC `std::isinf/isnan` → 2+1 次 CRT 调用/op |
| 10 | math | `[bench2]` Min | 1.216 | 4.138 | +240.3% | B | 同上（min 对称） |
| 11 | math | `[bench2]` Exp | 29.069 | 6.380 | -78.1% | A | 直接调用，排除跨库边界；仍是 libm 差 4.6× |
| 12 | math | `[bench2]` Log | 23.346 | 10.389 | -55.5% | A | 同上；MinGW 侧 CV 11% 来自 x87 分支/取整 |
| 13 | bufio | 裸 read(1B) | 0.8 MiB/s | 0.9 | +12.5% | P | 输出精度 0.1 MiB/s，**舍入伪差** |
| 14 | bufio | ReadByte(4096) | 633.0 | 461.5 | -27.1% | E | MinGW `_read`(msvcrt) 比 ucrtbase `_read` 更薄 |
| 15 | bufio | Read(128B,4096) | 1099.4 | 877.6 | -20.2% | E | 同上（256 次/1MiB，系统调用占比高） |
| 16 | bufio | sweep Read(128B,65536) | 1820.5 | 1209.8 | -33.5% | E | 同上；CV 24%/17.5%，方向 5 轮稳定 |
| 17 | fast | FastChannel cap0 | 1677.5 ns/msg | 755.6 | -55.0% | C | 每消息注册/park/wake：winpthreads mutex vs SRWLock |
| 18 | fast | FastChannel cap64 | 8.78 | 22.91 | +160.9% | N | CV 90.0%/73.3% 双峰，**不可用** |
| 19 | fast | FastChannel cap1024 | 11.70 | 15.69 | +34.1% | F | 有缓冲路径：Vyukov ring + `lock cmpxchg` 自旋，MinGW 更短 |
| 20 | fast | FastSpsc cap64 | 17.28 | 22.38 | +29.5% | F | 同上，单生产者/消费者自旋 |
| 21 | fast | FastSpsc cap1024 | 15.95 | 22.85 | +43.3% | N | CV 50.8%/33.9%，**不可用** |
| 22 | fast | Fiber FastChannel cap64 | 30.82 | 14.16 | -54.1% | C | 调度器 park/wake 走 winpthreads；fiber 切换本身已非 emutls |

> 4 项达标（sqrt +2.2%、Sqrt -0.3%、hub 8t shared +4.4%、hb P50 0.0%）不列归因；其中 hub_8t_shared 的 +4.4%
> 与 #2 的 -18.2% 方向相反，正说明 relay 是「锁原语」与「STL/分配器」两股力相互抵消（见 §3.D）。

## 3. 分组归因与证据

### A. 超越函数 exp/log/Exp/Log（4 项，工具链固有）

- 源码：`include/go2cpp/math/math.hpp:534` `inline double Exp(double x) { return std::exp(x); }`、
  `:538` `Log → std::log`，无自定义多项式/SIMD；bench 输入是 4096 个均匀随机 double（`tests/math/test_math.cpp:913-960`）。
- MinGW 反汇编（`build-mingw13b/go2cpp_math_test.exe`）：
  - `go2cpp::math::Exp` = `jmp exp`（0x1400122b0）；`exp`（0x14000a43d，419 B）每次先 `call __fpclassify`，
    再走 errno/matherr 分支；正常值 `fldl` → `call __expl_internal`（0x14000a3b0，141 B / 52 条）：
    `fldt/fldl2e/fmul/frndint/fldcw`——**用 x87 80 位 long double 算 double exp**；
  - `log`（0x14000a920）同构 → `__logl_internal`（0x14000e340，80 B）用 `fyl2x/fyl2xp1`，每次 23.3 ns；
  - exe 内 `T exp`/`T log`（libmingwex 静态链接），导入表无 exp/log。
- MSVC：`go2cpp_math_test.exe` 从 `api-ms-win-crt-math-l1-1-0!exp/log` 导入（ucrtbase，SSE2 查表+多项式），
  无 matherr/fpclassify 包装；bench2 Exp 6.38 ns、Log 10.39 ns。
- 判断：9.4×/7.9× 全部来自 libm 实现，**工具链固有**。SSE2 近似会破坏 `math.hpp` 的 1 ULP 契约
  （文件头注 + `tests/math/test_math.cpp` 的随机对拍），不可取。

### B. isinf/isnan 内联（Max/Min，2 项，可修）

- 源码：`math.hpp:472-490`（Max）与 `:496-512`（Min），每 op 2 次 `std::isinf` + 2 次 `std::isnan`；
  `IsInf` 本身又拆成 `isinf` + 符号比较（`:445`）。
- MinGW 反汇编（0x1400122d0，240 B）：`andpd` 取绝对值 + `ucomisd` 判 Inf + `ucomisd` 判 NaN + `maxsd`，
  **整段无 call**；bench2 1.216–1.449 ns。
- MSVC 反汇编（bench2 内联体，0x140001cfb 起）：`call 0x14000e740`（IAT thunk，isinf）**每 op 2 次**，
  再 `call *0x14000f3d0`（isnan）至少 1 次，分支链 6+；bench2 4.125–4.138 ns。
- 判断：**可修**，用 `Float64bits` 位运算：`Inf = (b & 0x7ff0000000000000)==0x7ff0000000000000`，
  `NaN = (b & 0x7fffffffffffffff) > 0x7ff0000000000000`。P0，语义等价，现有 ±0/NaN/Inf 测试
  （`test_math.cpp:503-532`）可覆盖。

### C. 同步原语（Lease #5、fast cap0 #17、fiber #22，部分可修）

- 导入表：MinGW `go2cpp_relay_bench.exe` / `go2cpp_fast_channel_bench.exe` 从 `libwinpthread-1.dll`
  导入 `pthread_mutex_lock/pthread_cond_timedwait`；MSVC 同名产物从 `KERNEL32.dll` 导入
  `AcquireSRWLockExclusive/ReleaseSRWLockExclusive/SleepConditionVariableSRW/WakeAllConditionVariable`。
- 源码：`src/relay/lease.cpp:110-124`（Renew = `lock_guard` + `steady_clock::now()` + `++generation` + `notify_all`）；
  `fast_channel.hpp:314/364/398`（`m_wait_mutex` 注册/唤醒）、`:187-200`（自旋后 `ChannelWaitNative`）、
  `src/concurrency/channel.cpp:347`（→ `platform/futex.hpp:266` 动态解析 WaitOnAddress）。
- 判断：Lease 与 cap0 是「每 op 必 notify/park」，winpthreads 的 cond/mutex 明显重于 SRWLock+CV；
  fiber #22 主要也是调度器 park/wake。**部分可修**：见 §4 P1。注意 `fiber.cpp:196-215` 已用
  `tls_model("initial-exec")` 修过 emutls，05-PERF 的 emutls 假设对当前代码已不成立。

### D. Relay Hub（#1/#2/#3/#4，混合）

- 源码：`src/relay/hub.cpp:27/44/55/77`（Register/Lookup/Unregister/CloseKey 均 `lock_guard` + unordered_map）；
  bench `tests/relay/bench_relay.cpp:56/74/118`（单线程、8t 独立 key、8t 只读 Lookup）。
- 证据：单线程 MSVC 慢 24%（每迭代 `make_shared` + 插入/查找/erase + 哈希 + string 键）；8t 独立 key MSVC 快 18%
  （锁竞争弱，SRWLock 胜）；8t 共享 key 仅 +4.4%（锁竞争主导两边抵消）；只读 Lookup MSVC 慢 27%（每次构造
  `"room:"+to_string` 临时键，MSVC 的 string/分配更贵）。
- 判断：**混合**。锁原语部分固有；键构造/容器部分可 P2 优化（异构查找，避免临时 string）。

### E. bufio（#14/#15/#16，工具链固有，MinGW 胜）

- 源码：`tests/bufio/test_bufio_stress.cpp:90-110`（`FileSource::Read` 直接 `::read`），真实文件 1 MiB。
- 导入表：MinGW `_read` 来自 `msvcrt.dll`；MSVC `_read` 来自 `api-ms-win-crt-stdio`（ucrtbase）。
- 判断：msvcrt 的 `_read` 比 UCRT 更薄（锁/参数校验/errno 副作用少），MinGW 快 20–33% 是**优势项**，不是缺陷；
  不建议为「对齐」改代码。若只提升 MSVC，可改用 `ReadFile` 直读（P2，平台耦合）。

### F. FastChannel 有缓冲自旋（#19/#20，工具链固有，MinGW 胜）

- 源码：`include/go2cpp/concurrency/fast_channel.hpp:9-20`（Vyukov ring + 冷路径 park）。
- 判断：cap1024/spsc64 的满/空概率低，热路径是 ring 的 `lock cmpxchg` 自旋；MinGW 生成的序列比 MSVC 的
  `std::atomic::wait`/yield 更短，MinGW 快 29–34%，固有优势，不改。

### G. 不可用/伪差（#6/#13/#18/#21）

- #6/#18/#21 的 CV 为 32.6–90.0%（双峰，如 cap64 MinGW 5.65–58.64 ns），按 05-PERF 判据不可用；未绑核是主因，
  需 `SetThreadAffinityMask`/`start /affinity` 重测后再归因（P2）。
- #13 是 0.1 MiB/s 输出精度的舍入伪差（0.8 vs 0.9），不构成实质差异。

## 4. 优化建议（优先级 P0–P2）

| 优先级 | 动作 | 位置 | 预期收益 | 风险 |
|:--:|---|---|---|---|
| **P0** | Max/Min 的 Inf/NaN 判断改 `Float64bits` 位运算 | `math.hpp:472-512` | MSVC 4.13→约 1.5 ns（-63%）；#9/#10 从 +185%/+240% 收敛到 <10% | 低：与现有语义等价，`test_math.cpp:503-532` 覆盖 ±0/NaN/Inf |
| **P1** | `Lease::Renew` 增加 waiter 计数，无等待者时跳过 `notify_all`（**已实施，见 §7**） | `src/relay/lease.cpp:110-124` | MinGW 103→约 55–65 ns；#5 从 -70.8% 收敛到约 -20% | 中：计数须在锁内维护，防止丢唤醒；relay 测试可回归 |
| **P1** | FastChannel 的 `m_wait_mutex` 换 `FutexMutex`（项目已有 `concurrency/core/futex_mutex.hpp`）或 per-waiter 原子注册（**已实施，见 §7**） | `fast_channel.hpp:314/364/398` | MinGW cap0 1677→约 900–1100 ns；#17 从 -55% 收敛到约 -10% | 中：Fiber 语义要求非所有权锁；需跑 relay/concurrency 全量 |
| **P2** | Hub::Lookup 异构查找（string_view，不再构造临时 string） | `src/relay/hub.cpp:44` | 两侧受益；#3 从 +27% 降到约 +10% | 低–中：需 C++20 transparent hash 或等价方案 |
| **P2** | 3 项不可用指标绑核重测 | 05-PERF 驱动脚本 | 消除 CV 50–90% 的双峰 | 低：只影响测量口径 |
| **P2（不建议）** | SSE2 近似 exp 或改链 msvcrt 的 exp | `math.hpp:534` | 唯一能追平 9.4× 的方向 | **高**：违反 1 ULP 契约/精度与许可风险，拒绝 |

## 5. 结论

- **可修（代码层，5 项）**：#9 Max、#10 Min（P0，预计回 10% 内）；#5 Lease、#17 cap0（P1，预计把 -70.8%/-55.0%
  压到 -20%/-10% 量级，但难完全归零；P1 两条**已实施**，见 §7：Linux 口径 Lease 3.85×、FastChannel cap0
  1.09–1.13×，MinGW 待复测）；#3 Hub Lookup（P2，两侧同改）。合计可把 22 项中的 5 项拉回或显著改善。
- **工具链固有（13 项，不建议改代码）**：#7/#8/#11/#12 四种超越函数（libmingwex 的 x87 long double 内核，
  在不牺牲 1 ULP 的前提下无解）；#14/#15/#16 bufio（msvcrt `_read` 更薄，MinGW 反而快）；#19/#20 fast 自旋
  （MinGW 反而快）；#22 fiber、#2/#4 hub 的锁/分配器成分、#1 的 MSVC STL 成分。
- **待重测（4 项）**：#6/#18/#21 需绑核重测；#13 为伪差。
- **总体**：MinGW 的短板集中在「libm 超越函数 + winpthreads 同步原语」两处，都是工具链提供、而非项目代码；
  MSVC 的短板在「STL 的 isinf/isnan 未内联 + 部分容器/分配器路径」。P0 一项即可消掉两个最大可修项。
  本轮未改代码、未重跑基准；所有数值来自 05-PERF（HEAD `61ccdca`，当前 `7662b40` 无相关源码变更）。

## 7. P1 优化结果（5475690）

> 编号说明：本节按 P1 任务单编号为 §7（本文此前止于 §5，§6 留给后续分析），§1–§5 的既有结论与数字不变。
> 口径：**Linux g++ 13.3 单机实测（本机无 MinGW 交叉工具链）**，5 轮中位，同一 Linux 环境前后对照；
> 与 §2 的 MinGW/MSVC 交叉对比**不同源**，绝对数不可直接对齐。**Linux 口径，MinGW 待复测**。
> 依据提交 `5475690`（分支 `feat/isolated`，`git log -1` 复核）；仅改 `src/relay/lease.cpp`、
> `include/go2cpp/relay/lease.hpp`、`include/go2cpp/concurrency/fast_channel.hpp`；未改 cmake；本文档未 commit。

### 7.1 前后对照

| 项 | 基线 | 优化后 | 加速比 | CV | 变异退化 |
|---|---:|---:|---:|---:|---|
| `Lease::Renew`（热路径，无等待者） | 90.4 ns | 23.5 ns | **3.85×** | 11.2% → 2.0% | 无条件 `notify_all`：98.2 ns（相对 23.5 ns 退化 4.2×）→ 还原 23.5 ns |
| FastChannel cap0（等待门） | 788.8 ns/msg | 696.8–728.3 ns/msg | **1.09–1.13×** | 3.2%（基线；优化后未单列） | 换回 `ChannelSpinLock` 自旋门：790.7 ns（打回基线）→ 还原复稳 |
| FastChannel cap1024（有缓冲路径） | 16.54 ns/msg | 15.42 ns/msg | **1.07×** | 未单列 | 同 cap0 变异路径（等待门回退同时覆盖冷路径） |
| FastSpscChannel（`m_wait_mutex` → `FutexMutex`，5 处） | — | — | **无可测收益** | 12–50% | 不适用（差异落在噪声内，如实记录，不宣称收益） |

### 7.2 机制与验证

- **Lease Renew**：`lease.hpp:139/147` 新增 `m_waiters`（等待者计数）与 `m_wait_wake`（等待者本次
  `wait_until` 的唤醒时刻）两个原子；`lease.cpp:110-137` 在锁内取一致快照，仅当「有等待者且唤醒点
  晚于新 deadline」（当前实现不会发生）才 `notify_all`，否则跳过。等待者先发布唤醒点再 `fetch_add`
  计数（release/acquire 配对），因此最坏只是多一次无害唤醒，不会漏唤醒；`m_generation` 语义未变。
- **FastChannel 等待门**：`fast_channel.hpp:1218` 的 `m_wait_lock` 由 `ChannelSpinLock` 换成
  `core::FutexMutex`（字段 + 9 处加锁点，覆盖关闭/直交/唤醒/注册路径）；FastSpscChannel 的
  `m_wait_mutex` 同步换 `core::FutexMutex`（5 处使用点 + 字段 `:551`）。cap0 每消息都要走
  注册/park/wake，无竞争时自旋门反而更贵，FutexMutex 的「先自旋后睡眠」把这段压下来；cap1024 只在
  小概率满/空时进等待门，故收益仅 1.07×。
- **变异验证**（证明收益来自改动点而非噪声）：Lease 改回无条件 `notify_all` → 98.2 ns（4.2× 退化），
  还原后 23.5 ns；FastChannel 换回 `ChannelSpinLock` → 790.7 ns（打回基线），还原后复稳。
- **回归**：ctest **8/8 全绿**——`relay_lease`、`relay_lease_90s`（91.0 s）、`relay_lease_clockjump`、
  `relay_hub`、`relay_heartbeat`、`relay_scenarios`、`relay_hub_tsan`、
  `go2cpp_fast_channel_test`（**400,361 checks / 0 failures**）。

### 7.3 与 §2/§4 的关系与限制

- §2 #5 的 **-70.8%**（MinGW 103.4 ns vs MSVC 30.2 ns）是 **MinGW/MSVC 相对差**；本节 **3.85×**
  是 Linux 上「优化前 vs 优化后」的绝对加速，两者不能直接换算。若 winpthreads 的条件变量唤醒比
  Linux futex 更贵，MinGW 侧收益应不低于此，但**本轮未实测**。
- §2 #17 的 **-55.0%** 同理；Linux 上 cap0 只拿到 1.09–1.13×，说明等待门不是 cap0 的全部成本，
  剩余部分（等待节点注册/park/wake 的固定开销）未消。**P1 两条建议均已实施**，但「MinGW 追平」
  仍需交叉工具链复测后才能下结论。
- FastSpscChannel 的 5 处 FutexMutex 替换在 spsc 基准上 CV 12–50%，差异落在噪声内，**无可测收益**；
  保留是为与 FastChannel 语义/实现一致，不作为性能成果。
- 本轮只读 §1–§5 并追加本节，未改已有数字/结论；未改 src/include/cmake，未 commit。
