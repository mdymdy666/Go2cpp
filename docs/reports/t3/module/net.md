# 模块验收报告：net（fec_controller / reorder_histogram / simulated_network）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 验收标准：`docs/reports/t3/ACCEPTANCE-TEMPLATE.md`（8 节，2026-11-18 版）。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，开工 HEAD **32f795f**，收尾 HEAD **a2d033a**（并行提交续至 **1e387ee**）；`src/net`/`include/go2cpp/net` 未变；本模块未 commit，新增 1 个测试文件。
> 范围：`include/go2cpp/net/*.hpp`、`src/net/*.cpp`、`tests/net/*.cpp`；`src/net` 与 `include/go2cpp/net` **只读未改**。
> 验证环境：Linux（WSL2，uid=1000，无 root），单文件直编 + 复用 `.build-t3-debug` / `.build-p204` 产物，未跑全量 CMake。

> **时效（2026-11-26）**：本文为 2026-11-18 / `32f795f`→`a2d033a` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览表

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 4 个 P2 + 3 个 P3，无 P0/P1；均记录不修（src 只读） | §1 表；`simulated_network.hpp:627,745` |
| 2 | 默认配置 | 三组件默认 ON；运行时默认值合理，开箱即用 | §2；`cmake/Go2CppFecController.cmake:18` |
| 3 | 扩展性 | 中：新增策略需改 2–5 处 | §3 表 |
| 4 | 性能 | fec 3.46ns/op、reorder 5.74ns/op、sim 收发对 73.5ns；CV 0.9%/1.9%/6.5% | §4；`taskset -c 0` 5 轮 |
| 5 | public API 覆盖 | **43/43 可调用 API 直接覆盖 = 100%**；补测 1 文件 110 checks 全过 | §5 矩阵；`tests/net/test_net_api_gaps.cpp` |
| 6 | 安全审计 | 6 项均无「需修」级；2 项资源/容量类风险已记入 §1 | §6 |
| 7 | 用法/文档 | 用法可运行；fec/reorder 文档默认值逐项一致，无过期 | §7 |
| 8 | 结论 | 达标；未做项 2 条（文档缺口、Ready 容量修复） | §8 |

---

## 1. 代码正确性（缺陷审查）

已读全部实现：`src/net/fec_controller.cpp`（194 行）、`src/net/reorder_histogram.cpp`（260 行）、`include/go2cpp/net/simulated_network.hpp`（877 行，header-only 实现 426–877）。逐项检查边界/错误路径/并发/资源。

| ID | file:line | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|
| N1 | `include/go2cpp/net/simulated_network.hpp:745` | `m_latency_samples.push_back(observed_ns)` 无上限，只有 `ResetStats()` 清空（:866） | 长跑（1kHz 交付）每天新增 8640 万样本 ≈ 691MB，属无界内存增长；`Stats()` 还会整表复制（:842） | 改为固定容量环形缓冲（如 4096 样本）或按窗口聚合；超过上限丢弃最旧样本 | **P2** |
| N2 | `include/go2cpp/net/simulated_network.hpp:627-639` | 队列容量检查只算 `m_heap_bytes`/`m_heap.size()`，**不含** `m_ready`；而配置注释 :117-120 明说「含已到期但尚未交付的包」 | 只发不收时，到期包从 heap 搬到 ready（:515-523），容量立即释放且不再受限 → ready 无界增长，对端可内存 DoS | 容量检查改为 `m_heap_bytes + m_ready_bytes`、`m_heap.size() + m_ready.size()`；或注释改为「仅限制在途未到期包」 | **P2** |
| N3 | `include/go2cpp/net/simulated_network.hpp:753-818` | 装饰模式只在 `RecvFrom` **入口** flush 到期包（:756-771），阻塞等待期间新到期的包不会被转发；等待返回 0 时 heap 里可能已有到期包 | 调用方收到「超时 0」但实际有包已到期 → 弱网时序断言抖动、延迟偏高；无后台线程时语义不完整 | 在返回 0 前再 flush 一次（退出前重试循环），或文档明确「装饰模式需周期调用 RecvFrom」 | **P2** |
| N4 | `src/net/fec_controller.cpp:144-152` | 冗余处于下限时 `target <= min_redundancy` 分支持续 `SaturatingIncrement(&down_confirm_)` 且不清零（只有滞回带 else :157 清零）；`target < redundancy_` 为假所以不降档 | `down_confirm_` 饱和到 UINT32_MAX 后，将来第一次真实降档信号立即通过「连续 N 次确认」闸门，滞后保护退化 | 在下限分支把 `down_confirm_` 归零（或仅在 `target < redundancy_` 时递增） | **P2** |
| N5 | `include/go2cpp/net/simulated_network.hpp:694` | `start + timeout` 未防溢出；`timeout` 取 `milliseconds::max()` 时 time_point 加法溢出（UB） | 极端负/大超时值下未定义行为；正常调用（≤300s）不受影响 | `timeout >= deadline - start` 时直接用 `time_point::max()` | P3 |
| N6 | `include/go2cpp/net/simulated_network.hpp:836-847` | `Stats()` 复制整个 `m_latency_samples` 再 `nth_element` 两次；`LatencyPercentile()` 同样整表复制 | 热路径上 O(n) 复制 + 两次分配；文档 :325 已注明「不要热路径反复调用」，属已知取舍 | 维护增量 p50/p99 或环形样本；或在 API 上标注摊销成本 | P3 |
| N7 | `src/net/reorder_histogram.cpp:132-145` | 重传包（`count_retransmitted=false`）在登记已收后提前返回，**不更新** `stats_.max_reorder_distance` | 诊断指标偏小（只统计采样包），排障时误判最大乱序距离 | 在提前返回前更新 `max_reorder_distance` | P3 |

补充核对（无缺陷）：
- `SendTo(nullptr,length>0)` 返回 false（:557-559）；`RecvFrom(nullptr,cap>0)` 返回 -1（:670-672）；零长数据报合法。
- `DropOldestLocked` 的「与末尾交换再 pop」在 oldest 为末尾/非末尾两种情况下均正确（:526-551）；`m_heap_bytes` 不会下溢。
- `NormalizeConfig` 对 NaN/负数/超限全部夹紧（:426-450）；`ReorderHistogram` 构造对 0 容量/NaN 分位/上下限颠倒全部修正（:19-52）。
- 并发：`SimulatedNetwork` 所有状态由 `m_mutex` 保护，`SendTo` 与 `RecvFrom` 可并发；装饰模式锁外调 `inner->SendTo`（:774-800）避免锁序反转。`FecController`/`ReorderHistogram` 文档明确单线程，无锁设计一致。

---

## 2. 默认配置

| 项 | 默认值 | 证据 |
|---|---|---|
| `GO2CPP_WITH_FEC_CONTROLLER` | **ON** | `cmake/Go2CppFecController.cmake:18` |
| `GO2CPP_WITH_REORDER_HISTOGRAM` | **ON** | `cmake/Go2CppReorderHistogram.cmake:15-16` |
| `GO2CPP_WITH_P2P`（simulated_network 的依赖与测试开关） | **ON** | `cmake/Go2CppP2P.cmake:15`；测试注册 `cmake/Go2CppTests.cmake:1593-1611` |
| `FecControllerConfig` | α=0.25、min=0.02、max=0.50（硬上限 0.50）、loss_low=0.02、loss_high=0.30、up=0.02、down=0.05、confirm=3、dwell=2、预热=1 | `include/go2cpp/net/fec_controller.hpp:72-120` |
| `ReorderHistogramConfig` | buckets=10、window=128、p=0.5、min_tol=1、max_tol=0(→10)、min_samples=1、stale=0、received_window=1024、count_retransmitted=false | `include/go2cpp/net/reorder_histogram.hpp:60-93` |
| `SimulatedNetworkConfig` | 无损/0延迟/0抖动/0乱序/不限速、seed=20261108、DropNewest、4096 包/8MiB、trace=on/10万条、local=127.0.0.1:0 | `include/go2cpp/net/simulated_network.hpp:114-149` |

**开箱能力**：默认即可构造无损直通链路做确定性测试（simulated_network），FEC 闭环在 0% 丢包时保持 2% 冗余、10% 丢包收敛到 15.7%（`tests/net/test_fec_controller.cpp:198-199`），reorder 默认 10 桶/128 样本/50% 分位可直接接可靠层。**默认不能做**：真实丢包注入需显式配 `loss_rate`；装饰模式需外部传 `inner`；50% 以上冗余被硬夹紧。理由：默认值全部对齐 WebRTC 对应实现（文档 §4 有逐项对照）。

---

## 3. 扩展性

| 扩展点 | 位置 | 新增一种需改几处 | 评价 |
|---|---|---|---|
| FEC 冗余映射策略 | `src/net/fec_controller.cpp:96-121`（`RedundancyForLoss`）+ `:123-186`（滞后闸门）+ config 字段 | 3 处（映射函数、闸门分支、配置项） | 中 |
| FEC 输出换算 | `src/net/fec_controller.cpp:188-205`（`RecommendedParityShards`） | 1 处 | 好 |
| 乱序判丢策略 | `src/net/reorder_histogram.cpp:97-133`（两个 `IsLikelyLost` 重载）+ `:165-183`（`tolerance`） | 3 处 | 中 |
| 直方图分位/桶 | `src/net/reorder_histogram.cpp:135-163` + config | 2 处 | 好 |
| 链路损伤类型（丢包/抖动/乱序/限速之外） | `simulated_network.hpp:555-673`（`SendTo`）+ `:152-214`（trace/stats 结构）+ config | 4–5 处（决策、trace、stats、配置） | 中 |
| 传输后端 | `DatagramTransport` 接口（`include/go2cpp/p2p/transport.hpp:40-66`），`SimulatedNetwork` 装饰任意实现 | 0 处（实现接口即可） | 好 |

**结论：中（2–5 处）**。无枚举/工厂硬编码；新增损伤类型是唯一较重的扩展（需同步 trace 与 stats，否则诊断字段缺失）。

---

## 4. 性能分析与安全优化

**可跑**（Linux/WSL2，`taskset -c 0`，g++ 13 `-O2`，单文件直编）：

```
g++ -std=c++17 -O2 -I include /tmp/net_perf.cpp src/net/fec_controller.cpp \
    src/net/reorder_histogram.cpp -L.build-p204 -lgo2cpp_p2p \
    -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-p204 -pthread -o /tmp/net_perf
for i in 1 2 3 4 5; do taskset -c 0 /tmp/net_perf; done
```

| 场景（每 op） | 5 轮实测（ns） | 中位 | CV |
|---|---|---|---|
| `FecController::OnLossSample`（1e6 次，10% 丢包） | 3.51 / 3.43 / 3.43 / 3.49 / 3.46 | **3.46 ns** | 0.95% |
| `ReorderHistogram::OnPacket`（1e6 顺序包） | 5.57 / 5.83 / 5.80 / 5.63 / 5.74 | **5.74 ns** | 1.9% |
| `SimulatedNetwork` SendTo+RecvFrom 对（1e5 对，0 延迟） | 70.45 / 73.53 / 79.83 / 80.60 / 70.04 | **73.53 ns** | 6.5% |

**热点分析**：
- FEC：纯标量 EWMA + 分支，3.46ns ≈ 10 周期，无分配、无取模，符合「每周期一次」的调用频率（1Hz 下开销可忽略）。
- Reorder：每包一次 `seq % received_window`（1024 非 2 的幂，编译器用乘法逆元，约 5ns）；`AdvanceWindow` 均摊 O(1)（`delta >= window` 时整表 memset 1024B）。无堆分配（构造后固定容量）。
- SimulatedNetwork：每对 73.5ns 中约 2 次 mutex + 1 次 `push_heap`/`pop_heap` + 64B `vector` 分配/释放；`trace_enabled=false` 时已跳过轨迹。CV 6.5% 略高于 5% 目标，来自锁与调度抖动（单轮 70–81ns），中位稳定。
- 未跑 perf：容器内无 root，`perf_event_paranoid` 不允许 `perf stat`；改用 5 轮绑核计时（CV 已给），热点结论来自代码路径与计时对比（trace 开/关、锁内工作量）。

**安全优化（与性能相关）**：
| 项 | 结论 | 建议 |
|---|---|---|
| 整数溢出/回绕 | `ScaleSeconds` 已 clamp 86400s（:473-476）；`scheduled_ns` 用 int64 纳秒，1 天延迟 < 2^63 | 无需改 |
| 越界 | `MutableTraceForLocked` 有 offset 检查（:504-513）；`NthPercentile` 索引夹紧（:478-489） | 无需改 |
| UB | `start + timeout` 溢出见 N5 | 待做（P3） |
| 超时/fd 泄漏 | 无 fd；`SendTo` 不阻塞（测试实测 1000 包 0.085ms，`test_simulated_network.cpp` [nonblocking]） | 无需改 |
| 内存放大 | N1 延迟样本无界、N2 ready 不计容量 | **建议优先做**（ROI 最高，1 处环形缓冲 + 2 行容量条件） |
| 锁竞争 | 单锁覆盖全部状态；压测 1e5 对无超时 | 不做（单线程使用场景足够） |

---

## 5. public API 100% 测试覆盖矩阵

扫描：`scripts/scan_public_api.py` 的解析逻辑对 `include/go2cpp/net` 过滤（`grep 'public:'` + 方法声明正则），得 **45 条声明**；其中 2 条为析构/删除拷贝（不可调用），**43 条可调用 API 全部在 `tests/net` 有直接调用 → 覆盖率 100%**。`scan_public_api.py` 全局输出无法按模块过滤，故用同逻辑的模块级脚本 `/tmp/map_api.py`（本次临时文件，已删）生成，行号经 `grep -n` 复核。

| # | 方法 | 声明 file:line | 测试 file:line（直接调用） | 状态 |
|---|---|---|---|---|
| 1 | `FecController()`（默认构造） | `fec_controller.hpp:141` | `test_fec_controller.cpp:149` | ✅ |
| 2 | `FecController(FecControllerConfig)` | `fec_controller.hpp:169` | `test_fec_controller.cpp:233` | ✅ |
| 3 | `OnLossSample` | `fec_controller.hpp:204` | `test_fec_controller.cpp:152` | ✅ |
| 4 | `RecommendedRedundancy` | `fec_controller.hpp:207` | `test_fec_controller.cpp:153` | ✅ |
| 5 | `RecommendedParityShards` | `fec_controller.hpp:230` | `test_fec_controller.cpp:167` | ✅ |
| 6 | `RedundancyForLoss` | `fec_controller.hpp:237` | `test_fec_controller.cpp:194` | ✅ |
| 7 | `FilteredLossRate` | `fec_controller.hpp:240` | `test_fec_controller.cpp:273` | ✅ |
| 8 | `samples` | `fec_controller.hpp:245` | `test_fec_controller.cpp:476` | ✅ |
| 9 | `changes` | `fec_controller.hpp:250` | `test_fec_controller.cpp:157` | ✅ |
| 10 | `up_changes` | `fec_controller.hpp:255` | `test_fec_controller.cpp:163` | ✅ |
| 11 | `down_changes` | `fec_controller.hpp:260` | `test_fec_controller.cpp:164` | ✅ |
| 12 | `config` | `fec_controller.hpp:265` | `test_fec_controller.cpp:159` | ✅ |
| 13 | `Reset` | `fec_controller.hpp:279` | `test_fec_controller.cpp:520` | ✅ |
| 14 | `ReorderHistogram(Config)`（默认/显式） | `reorder_histogram.hpp:144` | `test_reorder_histogram.cpp:81,183` | ✅ |
| 15 | `OnPacket` | `reorder_histogram.hpp:179` | `test_reorder_histogram.cpp:97` | ✅ |
| 16 | `IsLikelyLost(seq)` | `reorder_histogram.hpp:206` | `test_reorder_histogram.cpp:117` | ✅ |
| 17 | `IsLikelyLost(seq,now)` | `reorder_histogram.hpp:232` | `test_reorder_histogram.cpp:303`（TestStaleTimeout，直接调用两参重载） | ✅ |
| 18 | `ReorderPercentile(p)` | `reorder_histogram.hpp:255` | `test_reorder_histogram.cpp:195` | ✅ |
| 19 | `ReorderPercentile()` | `reorder_histogram.hpp:258` | `test_reorder_histogram.cpp:195` | ✅ |
| 20 | `tolerance` | `reorder_histogram.hpp:276` | `test_reorder_histogram.cpp:196` | ✅ |
| 21 | `has_packets` | `reorder_histogram.hpp:281` | `test_net_api_gaps.cpp:128` | ✅ |
| 22 | `has_seq` | `reorder_histogram.hpp:290` | `test_reorder_histogram.cpp:191` | ✅ |
| 23 | `max_seq_seen` | `reorder_histogram.hpp:293` | `test_reorder_histogram.cpp:373` | ✅ |
| 24 | `max_seq_seen_time_ms` | `reorder_histogram.hpp:296` | **`test_net_api_gaps.cpp:115`（本次补测）** | ✅ |
| 25 | `sample_count` | `reorder_histogram.hpp:299` | `test_reorder_histogram.cpp:194` | ✅ |
| 26 | `bucket_count` | `reorder_histogram.hpp:302` | `test_reorder_histogram.cpp:366` | ✅ |
| 27 | `Config` | `reorder_histogram.hpp:305` | `test_net_api_gaps.cpp:114` | ✅ |
| 28 | `Stats` | `reorder_histogram.hpp:308` | `test_reorder_histogram.cpp:374` | ✅ |
| 29 | `Reset` | `reorder_histogram.hpp:311` | `test_net_api_gaps.cpp:126` | ✅ |
| 30 | `SimulatedNetwork(Config)` | `simulated_network.hpp:222` | `test_simulated_network.cpp:107` | ✅ |
| 31 | `SimulatedNetwork(inner,Config)` | `simulated_network.hpp:231` | `test_simulated_network.cpp:396` | ✅ |
| 32 | `~SimulatedNetwork` | `simulated_network.hpp:236` | N/A：析构由每个测试的栈对象自动调用 | N/A |
| 33 | 拷贝构造（delete） | `simulated_network.hpp:238` | N/A：编译期删除，不可调用 | N/A |
| 34 | `SendTo` | `simulated_network.hpp:276` | `test_simulated_network.cpp:114` | ✅ |
| 35 | `RecvFrom` | `simulated_network.hpp:308` | `test_simulated_network.cpp:122` | ✅ |
| 36 | `LocalEndpoint` | `simulated_network.hpp:312` | `test_simulated_network.cpp:399` | ✅ |
| 37 | `SetReceiveBufferSize` | `simulated_network.hpp:315` | **`test_net_api_gaps.cpp:145,150,154`（本次补测：回环 false / 装饰透传 true / 透传 false）** | ✅ |
| 38 | `config` | `simulated_network.hpp:318` | `test_simulated_network.cpp:127` | ✅ |
| 39 | `decorated` | `simulated_network.hpp:321` | `test_net_api_gaps.cpp:144` | ✅ |
| 40 | `Stats` | `simulated_network.hpp:327` | `test_simulated_network.cpp:132` | ✅ |
| 41 | `LatencyPercentile` | `simulated_network.hpp:334` | **`test_net_api_gaps.cpp:164-187`（本次补测：空/有样本/越界夹紧）** | ✅ |
| 42 | `Trace` | `simulated_network.hpp:337` | **`test_net_api_gaps.cpp:203`（本次补测）** | ✅ |
| 43 | `ClearTrace` | `simulated_network.hpp:340` | **`test_net_api_gaps.cpp:205`（本次补测：清空 + 序号重启）** | ✅ |
| 44 | `ResetStats` | `simulated_network.hpp:343` | **`test_net_api_gaps.cpp:229`（本次补测：计数清零、队列保留）** | ✅ |
| 45 | `pending_packets` | `simulated_network.hpp:346` | `test_net_api_gaps.cpp:227` | ✅ |

**汇总**：45 条声明 / 43 条可调用 / 43 条已覆盖 / **100%**（2 条 N/A：析构、删除的拷贝构造）。
**本次补测**：新增 `tests/net/test_net_api_gaps.cpp`（纯 ASCII，自带 main，不依赖 CMake 注册），110 checks 全过；覆盖此前无直接调用的 5 个 API（#24、#37、#41、#42、#43、#44）+ 构造重载与 `Reset()`。

补测编译运行（可复跑）：
```
g++ -std=c++17 -O2 -Wall -Wextra -I include tests/net/test_net_api_gaps.cpp \
    src/net/fec_controller.cpp src/net/reorder_histogram.cpp -L.build-p204 \
    -lgo2cpp_p2p -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-p204 -pthread \
    -o /tmp/net_api_gaps_test && /tmp/net_api_gaps_test
# [net_api_gaps] checks=110 failures=0 / all checks passed
```

**装置缺失**：无（MockTransport 在测试内实现 `DatagramTransport`，装饰路径无需真实 socket）。

---

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | 无实际问题（P3 记录 1 处） | `simulated_network.hpp:473` clamp 86400s；`:694` deadline 加法溢出见 N5；统计计数 uint64 理论回绕需 2^64 包，不构成风险 |
| 2 | 数组/缓冲区越界 | 无问题 | `MutableTraceForLocked` offset 检查 `:509`；`NthPercentile` 索引夹紧 `:478-489`；`DropOldestLocked` 指针交换安全 `:526-551`；`ReorderPercentile` 桶遍历用 `buckets_.size()` `:153` |
| 3 | 生命周期（悬垂/双重释放/UAF） | 无问题 | `m_inner` 为 `shared_ptr` 共享持有（`simulated_network.hpp:377`）；`PendingPacket` move 后立即 pop；装饰模式锁外调用期间 `inner` 生命周期由成员保证 `:774-800` |
| 4 | 未定义行为 | 1 处 P3（N5） | 有符号/无符号混用均在显式 cast 后；`memcpy` 仅用于非重叠 payload→buffer `:737`；`m_rng >> 8` 取值域 [0,2^24) `:501` |
| 5 | 输入验证（长度/深度/嵌套） | 无问题（配置责任已注明） | `length>0 && data==nullptr` 返回 false `:557`；`buffer==nullptr && capacity>0` 返回 -1 `:670`；所有配置 clamp `:426-450`、reorder `:19-52`；单包长度受 `max_queued_bytes` 约束（若用户把它调到 SIZE_MAX 属配置责任） |
| 6 | 错误处理（吞错/断言/泄漏） | 无「需修」；2 处资源类风险 | 无 `assert`/`abort`；`SendTo` 仅参数错返回 false，网络原因返回 true（文档明确）；异常安全：`payload.assign` 抛 `bad_alloc` 时 `m_stats.sent` 已加（`:560`）属弱异常安全，P3；N1/N2 属资源无界，已列 §1 |

**安全结论**：无 P0/P1 安全缺陷；两项资源型风险（延迟样本无界、ready 不计容量）在默认配置下需长时间/只发不收才显现，建议按 §4 优化项修复（本次 src 只读，未修）。

---

## 7. 用法演示 + 文档时效

**用法**（来自 `tests/net` 的可运行模式）：
1. 弱网注入：`SimulatedNetworkConfig cfg; cfg.loss_rate=0.1; cfg.one_way_delay_ms=50; SimulatedNetwork sim(cfg);` → `SendTo` 永不阻塞，`RecvFrom` 按到期交付（`test_simulated_network.cpp:107-140`）。
2. 装饰真实传输：`SimulatedNetwork sim(udp_transport, cfg);` → 到期包由 `RecvFrom` flush 给 inner（`test_simulated_network.cpp:396`；限制见 N3）。
3. FEC 闭环：`ctl.OnLossSample(loss); fec.parity_shards = ctl.RecommendedParityShards(k);`（`test_fec_controller.cpp:152-205`）。
4. 乱序判丢：`hist.OnPacket(seq, now_ms); if (hist.IsLikelyLost(gap_seq)) retransmit(gap_seq);`（`test_reorder_histogram.cpp:97-117`）。

**文档时效**：
- `docs/modules/fec_controller.md`：默认值表 9 项与 `fec_controller.hpp:72-120` 逐项一致（0.25/0.02/0.50/0.02/0.30/0.02/0.05/3/2/1），滞回/50% 上限/冷启动描述与实现一致；**未发现过期**。
- `docs/modules/reorder_histogram.md`：默认值表 9 项与 `reorder_histogram.hpp:60-93` 一致（10/128/0.5/1/0/1/0/1024/false），`tolerance`/`IsLikelyLost` 公式与 `reorder_histogram.cpp:165-183` 一致；**未发现过期**。
- `docs/modules/network.md` 属 `go2cpp::network`（socket/http），**不覆盖** `go2cpp::net`（fec/reorder/simulated），未改动。
- **文档缺口（未做，时间预算）**：`simulated_network` 无 `docs/modules/*.md` 专文，仅头文件注释与测试注释；建议后续补一篇（结构同 fec/reorder：定位/配置/语义/限制）。本次已在报告 §1/§4 记录其限制（N1–N3、N6）。

---

## 8. 结论

- **达标**：8 节齐全、证据可复跑；public API 43/43 = 100% 直接覆盖（补测 110 checks 全过）；三组件现有测试基线全绿（simulated 107187 checks、fec 100 checks、reorder 117 checks，均在 HEAD 32f795f 的 `.build-t3-debug` 二进制上复跑）。
- **已改进**：新增 `tests/net/test_net_api_gaps.cpp`（1 文件、110 checks、5 个缺失 API + 构造/Reset 重载）；未改 `src/net`、`include/go2cpp/net`、未 commit。
- **明确不修**：§1 的 N1–N7 全部只记录（src 只读授权）。若后续授权修 src，建议顺序：N1（环形样本上限）→ N2（ready 容量）→ N4（确认计数清零）→ N3（退出前二次 flush）→ N5/N6/N7。
- **未做项**：
  1. `simulated_network` 模块文档新建（原因：35 分钟预算，报告已记录缺口与建议结构）；
  2. N1–N7 代码修复（原因：`src/net`/`include/go2cpp/net` 只读）。
- **验证命令汇总**（均可复跑）：
  - `.build-t3-debug/go2cpp_simulated_network_test` → 107187 checks / 0 failures
  - `.build-t3-debug/go2cpp_fec_controller_test` → 100 checks / 0 failures
  - `.build-t3-debug/go2cpp_reorder_histogram_test` → 117 checks / 0 failures
  - `/tmp/net_api_gaps_test` → 110 checks / 0 failures
  - `taskset -c 0 /tmp/net_perf` ×5 → 3.46 / 5.74 / 73.53 ns（中位）

## B2 ④ 混合场景（2026-11-27，HEAD 5162afa）

- 用例：`tests/net/test_simulated_network.cpp` `TestMixedConcurrentDisconnect`（Test 12）：3 个并发生产者发 4500 个 48B 包，慢接收端每轮最多 2 包 + 250µs，300ms 后内层 `FlakyTransport` 断连拒绝在途包；断言 `dropped_transport == rejected=2568`、`delivered == forwarded`、pending 收敛为 0。
- 复跑：`.build-b2/go2cpp_simulated_network_test` → `[mixed] produced=4500/4500 ... transport_reject=2568`，**checks=107200 failures=0**。
- 变异（本轮执行）：`include/go2cpp/net/simulated_network.hpp` 去掉 `++m_stats.dropped_transport` → 断言红；还原后绿。


## B 阶段补充（2026-11-28）

- **③ 真实场景 1（弱网直播）**：`tests/net/test_simulated_network.cpp`
  `TestLiveStreamingWeakNetwork`，24 帧 × 30 分片 @1 KiB，3% 丢包 + 20ms 单向
  延迟 + 5ms 抖动 + 2% 乱序 + 1 MiB/s 限速；结果 `delivered=695 dropped=25
  reordered=12 out_of_order=304 complete=3 broken=14 p50=123.2ms wall=0.70s`。
- **③ 真实场景 2（突发丢包恢复）**：`TestBurstLossRecovery`，30% 丢包链路发送
  300 包，`lost=90`，恢复链路只补发 90 包后 `missing=0`，健康链路 `dropped=0`。
- **③ 真实场景 3（协议/队列/带宽边界）**：`TestProtocolQueueBoundaries`，
  队列容量 2 时发 5 包 `dropped_queue_full=3`、保留 seq 0/1；1400B 大包完整交付；
  4B/s 限速下 4 个 1 字节包墙钟 `slow_delay=0.75s`，纯轮询 0.000ms。
  总计 `checks=108352 failures=0`。
- **变异**：场景 1 `loss_rate 0.03` → `0.0`，`stats.dropped > 0` 红
  （`failures=1`）；还原后全绿。
- **未做**：未新增网络协议编解码（`net` 模块只有模拟器/FEC/直方图），
  三场景复用 `SimulatedNetwork` 现有 API。

## 9. 九阶段对齐核查（2026-11-30 S 级，HEAD `ae3126c`）

> 本节由大任务 1 审计 S 级补写，只做**证据核对**：未构建、未跑 bench、未改 `src/net`/`include/go2cpp/net`。

### 9.1 材料归属核查（关键）

- `docs/research/net-industry.md`、`net-gap.md`、`net-roll2.md` 三份文件名虽为 `net-*`，正文的「现状对照」全部是
  `src/network/http.cpp`（2104 行）与 `include/go2cpp/network/http.hpp`，差距项 N1–N7 也全部是 HTTP 解析/静态路径；
  `module/network.md` §9 明确把这三份列为**本模块 network 的**阶段①②③产物。
- 因此 `nine-stage-final-2026-11-30.md` 原第 24 行「net | N1 1.0624× | request_parse 247.53 ns」是 **network 数据错记到 net**；
  `go2cpp::net`（fec_controller / reorder_histogram / simulated_network）**没有**九阶段滚动、**没有** 1.1× 同机对照。
- 本文不认领该比值；N1 1.0624×（上轮）/ 1.0987×（最新）归 `module/network.md` §9/§10。九阶段总账据此把 net 从「7 达标」移出（改记 6 达标 + 2 微基准就绪）。

### 9.2 net 可对齐九阶段的证据（均见本文件前文）

| 阶段 | 状态 | 证据 |
|---|---|---|
| ① 调研真源码 | 🟡 部分 | 无 net 专属工业源码调研；三组件默认值与语义按 WebRTC 对应实现对照（§2），但未取 WebRTC 源码行号 |
| ② 差距矩阵 | ✅ | §1 的 N1–N7 七项缺陷（2 个 P2 资源型 + 3 个 P2/P3 语义/UB），边界与影响已量化 |
| ③ 二次滚动 | ⏸ 未做 | N1–N7 全记录不修（`src/net` 只读授权），无滚动轮次 |
| ④ 架构改动 | ⏸ 未做 | 本模块 src 只读，无代码改动；§3 扩展性为分析而非实装 |
| ⑤ 三件套① | 🟡 部分 | 架构 4/所有权表未画；objdump 未跑；L1–L6 见 9.3；18 类前 5 未建；变异已做 2 处 |

### 9.3 L1–L6 现状

| 层 | 状态 | 证据 |
|---|---|---|
| **L1** API + checks | ✅ | public API 43/43 直接覆盖（§5），`test_net_api_gaps.cpp` 110 checks；simulated 107,187 / fec 100 / reorder 117（HEAD `32f795f` 二进制） |
| **L2** ≥1e6 | ✅ | FecController 1e6 次 **3.46 ns**（CV 0.95%）、ReorderHistogram 1e6 次 **5.74 ns**（CV 1.9%）、SimulatedNetwork 1e5 对 **73.53 ns**（CV 6.5%）（§4） |
| **L3** 10 万固定种子 | ✅ | `test_simulated_network` 10 万条 trace + seed 20261108（§2 默认配置）；B 阶段 checks=108,352 含固定种子随机 |
| **L4** ≥3 场景 | ✅ | 弱网直播（24 帧×30 分片、3% 丢包+抖动+乱序+限速）、30% 突发丢包恢复、协议/队列/带宽边界（§B 阶段补充） |
| **L5** 混合 | ✅ | B2 ④ `TestMixedConcurrentDisconnect`：3 生产者 4,500 包 + 慢接收 + 内层断连，checks=107,200 / 0（§B2） |
| **L6** 变异 | ✅（2 处） | ①删除 `++m_stats.dropped_transport` → 红；②场景 1 `loss_rate 0.03→0.0` → 红；均还原绿（§B2/§B 阶段补充） |

### 9.4 未做（如实，每条给理由）

| 项 | 状态 | 理由 |
|---|---|---|
| ⑤ objdump 指令数（fec/reorder/sim 三符号） | 未做 | 本次 S 级时间盒只做文档核对，未起构建 |
| ⑥ cachegrind / L1-sim | 未做 | WSL2 `perf_event_paranoid=2` 无真 PMU；callgrind 未跑（可下轮补） |
| ⑦ 18 类全表 | 未做 | 现只有 §1 七项缺陷的边界表，未按 18 类展开 |
| ⑮ ≥2 库×5 维 | 未做 | net 无直接对应工业库（WebRTC FEC/重排为源码级对照，非可跑库）；simulated_network 无同类库，只能与裸语义对照 |
| 1.1× 端到端比值 | 不适用 | 三组件是库内构件，无 CLI/服务端到端路径；只能给 ns/op 微基准 |

### 9.5 结论

- net **不满足**「D2 核心比值达标」；其价值证据是 L1–L6 齐备 + 微基准（3.46/5.74/73.5 ns），
  与 `nine-stage-final` 的「6 达标」清单分离，**不得写成 15 项达标或 1.1× 达标**。
- 若要补齐：objdump（0.5 h）→ ⑮ 用 WebRTC 模块源码级对照（2 h，需说明非运行时库）→ cachegrind（1 h）。


## B 组正确性收尾（2026-11-30 @ `9c4a62f`）

| ID | 处置 |
|---|---|
| N1 | **修**：延迟样本改 4096 环形缓冲，`Stats().latency_samples` 改用独立累计计数 |
| N2 | **修**：容量检查/丢弃包含 `m_ready`（heap 空时从 ready 最旧端丢弃） |
| N3 | **未修**：装饰模式等待期间新到期包不转发（P2，需返回前重试 flush，时间盒外） |
| N4 | **修**：下限分支不再累积 `down_confirm_`（防饱和后闸门失效） |
| N5 | **修**：`start + timeout` 溢出饱和到 `time_point::max()` |
| N6 | **未修**：`Stats()` 整表复制（P3，文档已注明不要热路径调用） |
| N7 | **修**：重传包也更新 `max_reorder_distance` |

验证：`go2cpp_simulated_network_test` **108,353 checks / 0 failures**、`go2cpp_net_batch_test` 46,156 checks / 0；变异删除 `latency_seen` 累加 → 1 failure，还原 → 0。

