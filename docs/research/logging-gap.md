# logging 九阶段差距矩阵（② 差距）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 2026-11-29，HEAD `966fc43`，分支 `feat/isolated`。输入：`docs/reports/t3/module/logging.md`（§0-§10）、
> `docs/research/logging-industry.md`、`docs/reports/t3/three-piece-audit-2026-11-29.md` 的 15 项口径。
> 打分：✅=1、🟡=0.5、❌=0；**本模块缺 6.5 项**（下方逐项给出证据与缺口）。

## 1. 15 项 × 现状

| # | 项 | 分 | 证据（file:line / 数字） | 缺什么 | 归因 |
|---|---|---:|---|---|---|
| ① | 分层图 + 依赖方向 | 0.5 | `log.cpp:1-24` 文件头有分层说明；`log.hpp` 每类有「定位」段 | **无一张分层图**（Filter→Formatter→Sink→Worker→Logger→Manager 的箭头图），依赖方向散落在文字里 | D 文档类型错位 |
| ② | 所有权 / 生命周期 | 1 | `log.hpp:430-470` Sink 契约；`log.cpp:1046-1061` 锁外调用 + 重入守卫；`log.cpp:1249-1266` 共享 FileSink（D-04） | 无（`BufferedSink`/`AsyncSink` 类需在 ④ 中补「跨线程所有权」段） | — |
| ③ | 热路径拷贝次数（>2 需解释） | 0.5 | `log.cpp:703-727` 512 B 栈缓冲 + 一次 `assign`；`log.cpp:1075-1080` 线程局部 `std::string` 复用 | **没有逐跳拷贝计数表**（LogLine→LogRecord→formatted→Sink→内核，每跳几次） | B 证据不足 |
| ④ | 扩展点（新增后端改几处） | 0.5 | `log.hpp:502/584/646/678/697/717/742` 7 个具体 Sink 派生；`log.hpp:301-350` 格式项注册表 | **有格式项注册表，没有 Sink 注册表**：新增后端要改调用点手工 new，不能按名字从配置创建；「改 0 处库代码」只在格式项侧成立 | A 缺件 |
| ⑤ | objdump 指令数（前/后） | 0 | `docs/reports/t3/c-phase-gap-matrix.md:26` logging 行指令列 = **无** | 格式化路径与写 Sink 路径的指令数、函数体积、前/后对比 | A 没做 |
| ⑥ | perf / cachegrind IPC + cache | 0 | 同上「无」 | 1e6 次日志写的 Ir / I1 / LL 缺失率；WSL2 无 perf → 用 cachegrind 替代 | A/E |
| ⑦ | 18 类优化对照 + 物理下限 | 0 | 全项目 0 份（`three-piece-why-all-2026-11-29.md:28`） | 18 类逐类（查表/预分配/零拷贝/批量/内联/分支/缓存行/系统调用/…）+ 前 5 类物理下限 | A |
| ⑧ | L1 API 覆盖 | 1 | `logging.md:§9` 114 条 API 全表，逐条 `tests/logging/*.cpp:line` | 无（本轮新增 `AsyncSink` 后需补 8 条 API 覆盖） | — |
| ⑨ | L2 ≥1e6 | 1 | `test_log_rotate.cpp` 1e6 行/轮；`test_logging_a2.cpp:99` 10 万种子 | 无（管线 1e6 见 ⑤/⑥ 本轮补） | — |
| ⑩ | L3 ≥10 万固定种子 | 1 | `test_logging_a2.cpp:99` `kDefaultSeed`，10 万条随机 | 无 | — |
| ⑪ | L4 ≥3 真实场景 | 1 | `test_logging_a2.cpp` 场景 A/B/C；`test_log_rotate.cpp` 8 场景；`examples/logging` | 无 | — |
| ⑫ | L5 混合（多线程+慢 sink+磁盘满） | 0.5 | `test_logging_a2.cpp` 8×2 万并发；`logging.md:472` D-01 跨进程 rename 未复现 | **慢 Sink + 队列满 + 写失败（ENOSPC）组合**没有；异步化后必须重做 | A |
| ⑬ | L6 变异（红→绿） | 0.5 | `b-phase-gap-matrix.md:26` 记录 D-05/D-06 两处变异 | 变异点是**断言级**（审计 D 类判定），缺「改实现 → 红」的完整命令/输出 | D 理解偏差 |
| ⑭ | 性能回归 5 轮 CV | 1 | 23.24 ns/行，CV **3.08%**，n=5（`c42-bench-runs-2026-11-27.md` §1） | 无（本轮加异步路径后需重跑） | — |
| ⑮ | ≥2 工业库 × 5 维 + ≤1.1× | 0 | `c-phase-gap-matrix.md:26` 工业对照 = **无**；本机已装 spdlog 1.12 / glog 0.6 | spdlog + glog ×（吞吐/CPU/RSS/指令/正确性），且比值 ≤1.1× | A/E |

**合计**：✅ 6（②⑧⑨⑩⑪⑭）、🟡 4（①③④⑫⑬ 中 5 项各 0.5→2.5）、❌ 3（⑤⑥⑦⑮）。
按 0.5 粒度：**缺 6.5 项** = ①0.5 + ③0.5 + ④0.5 + ⑤1 + ⑥1 + ⑦1 + ⑫0.5 + ⑬0.5 + ⑮1。

## 2. 缺口归因（按可关闭性）

| 类 | 项 | 本轮能关？ | 理由 |
|---|---|---|---|
| **纯测量** | ⑤⑥⑦⑮ | ⑤⑥ 可关；⑦ 本轮补前 5 类；⑮ 可关 | objdump/cachegrind/spdlog/glog 均已装；⑦ 后 13 类只做定性 |
| **架构缺件** | ④ | 可关一半 | ④ 的 0.5 来自 Sink 无注册表；本轮优先补**异步批量写**（更影响 ⑫/⑮），SinkRegistry 落 backlog |
| **文档缺件** | ①③ | 可关 | 本轮在 `logging.md` §11 补分层图与拷贝计数表 |
| **测试缺件** | ⑫⑬ | 可关 | AsyncSink 测试天然覆盖慢 Sink/队列满；变异改实现 |

## 3. 现有强项（本轮不重做，避免破坏）

1. **格式化**：构造期编译 + 512 B 栈缓冲 + 线程局部缓冲，`Submit` 23.24 ns/条、CV 3.08%；
2. **同步批量**：`BufferedSink` 已有 `WriteRaw` 批量契约（`log.hpp:445-468`）；
3. **安全**：A4 已修 UAF/析构不 Flush 等 P1（`logging.md` §8）；
4. **覆盖**：114 条 public API 100% 有测试证据（§9）。

## 4. 本轮边界（与 ③ 一致）

- 做：① 调研（已）、② 本表、③ 二次滚动、④ `AsyncSink`（异步批量写）、⑤ 的 objdump/cachegrind/L1-L6 前 5 类/2 库 5 维；
- 不做：⑦ 后 13 类物理下限、SinkRegistry、跨进程 rename 竞态（D-01）、信号处理器；
- **不碰** `src/rpc/**`、`tests/rpc/**`（另一 agent 在改）。
