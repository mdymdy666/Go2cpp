# metrics 差距矩阵（九阶段 · 阶段 2，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），`feat/isolated` @ `c359751`。
> 口径：15 维（①分层/②所有权/③拷贝/④扩展点/⑤objdump/⑥perf-IPC/⑦18类/⑧L1/⑨L2/⑩L3/⑪L4/⑫L5/⑬L6/⑭CV/⑮2库×5维）；
> ✅=0／🟡=0.5／❌=1。输入：`docs/reports/t3/three-piece-audit-2026-11-29.md:41`（metrics 6.5 分）、`docs/reports/t3/module/metrics.md`、本轮回代码核对。

## 1. 逐维差距（现状 → 本轮目标）

| # | 维 | 判定 | 类型 | 证据 / 根因 | 本轮补什么 | 验收 |
|---|---|---|---|---|---|---|
| ① | 分层图 | ❌ | A | `module/metrics.md` 无分层图/依赖方向；`docs/modules/metrics.md` 只有 API 用法 | 画「API(Registry/Counter/…) → 存储(atomic/Family) → 导出(AppendPrometheus/Render/Exporter) → 端点(endpoint)」+ 方向表 | `asm-metrics.md §1` 4 层 + 单向依赖 |
| ② | 所有权 | 🟡 | D | 现报告把「生命周期」当所有权（S6 捕获 `this`） | 补所有权/借用表：Registry 拥有 Metric，Family 拥有 children，LabelView 借用 | §1 表 6 行 |
| ③ | 拷贝次数 | 🟡 | B | 导出每样本 `FormatDouble→std::string`（`metrics.cpp:200/216`）1 次堆分配；渲染整串 1 次分配 | 就地 append 数值 + `RenderTo(std::string&)` 复用缓冲 | 稳态分配计数 = 0（1e3 次渲染） |
| ④ | 扩展点 | 🟡 | B | 新增指标类型 6 处、新增导出格式 4 处且无 `Exporter` 接口（`module/metrics.md §2` 已量化） | 本轮不改核心，只需把「新增观测入口」成本量化为 1 处（`ObserveBatch` 旁路） | §1 扩展点表 |
| ⑤ | objdump | 🟡 | D | 无 `asm-metrics.md`；旧数据只散落在 `bench_prometheus` | 当前 HEAD 反汇编 `Counter::Inc`/`Counter::Add`/`Render`，给前后指令数 | 3 符号指令数 + `.text` 段大小 |
| ⑥ | perf/IPC | ❌ | E | WSL2 `perf_event_paranoid=2` 无 CAP_PERFMON；全仓 metrics 无 cachegrind | `valgrind --tool=callgrind` 取 Ir（1e6 inc + 1e3 渲染），标注「模拟」 | Ir/op 数字落 `asm-metrics.md §2` |
| ⑦ | 18 类 | 🟡 | D | 只有 writer/baseline/registry 3 个「纯拼接下限」（`module/metrics.md §3`），非 18 类 | 给 18 类里 metrics 可映射的前 5 类 + 物理下限 | §6 表 5 行 |
| ⑧ | L1 | ✅ | — | 既有 2,313 checks（quick_regression guardrail）+ ctest 全绿 | 复跑并给新数字 | `checks=N failures=0` |
| ⑨ | L2 | ✅ | — | `test_metrics_b4.cpp` 8×125k=1e6 终值精确 | 复跑 1e6（单线程 + 8 线程） | 1e6 精确、ns/inc |
| ⑩ | L3 | ✅ | — | seed `0xB4C0FFEE2026` 10 万随机标签 | 本轮补 10 万固定种子「观测批 + 导出」随机 | seed 记录、0 失配 |
| ⑪ | L4 | ✅ | — | 3 场景（文本/并发采集/重启） | 本轮加「批量 vs 单条等价」「高基数导出」共 ≥4 场景 | 场景表 |
| ⑫ | L5 | ✅ | — | 3 写 + 慢 scrape + 非法标签 | 本轮改「多线程 inc + 并发 Render」压测 | 0 错误、终值精确 |
| ⑬ | L6 | ✅ | — | `Inc` 改 no-op 红 5 条 | 对**新代码**重做变异（fetch_add 屏蔽/批量落桶错位） | 红→绿记录 |
| ⑭ | CV | ❌ | C | `module/metrics.md:249-252` 无 5 轮 CV；只有单次微基准 | 5 轮 `taskset -c 2` 中位 + CV，同窗口对照基线 | CV <5%，比值 ≤1.1× |
| ⑮ | 2 库×5 维 | ❌ | A+E | 从未引入工业库；本机无网络、GOMODCACHE 无 client_golang/otel | 用**离线可得的 go-ethereum/metrics 源码快照**（真库）+ Go 标准库 atomic 影子实现，同机同口径 5 维 | 比值 ≤1.1×；非真 client_golang 需如实标注 |

## 2. 缺口归因（按可补性排序）

1. **A 类（⑤⑦⑮）**：三件套第二件整体缺位——与本轮「一次建标准」目标一致，⑤ 本轮必做；⑦ 只做前 5 类；⑮ 受 **E（无网络）** 限制，降级为「真库快照 + 影子实现」，报告如实标「非上游真库」。
2. **C 类（⑭）**：不是没测，是没按 5 轮 + CV + 同窗口口径测；本轮 ⑤ 的 bench 全部按该口径出数。
3. **D 类（②）**：口径纠正，补表即可。
4. **B 类（③④）**：③ 由本轮「导出零分配」直接消掉；④ 只量化不改核心（避免动公共头引发全量重编外的风险）。

## 3. 本轮开发项（与 ④ 开发对应，1 项 1 commit）

| # | 项 | 落点 | 预期收益 | 风险 |
|---|---|---|---|---|
| D1 | 原子计数器无锁快路径 | `src/metrics/metrics.cpp:477-497` `Counter::Add` | 单次 `lock xadd`，去掉 CAS 重试；1e6 inc 期望 ≤1.2 ns/op | 饱和语义必须保持（溢出仍饱和到 UINT64_MAX） |
| D2 | histogram 桶批量 | `include/.../metrics.hpp` + `metrics.cpp` 新增 `ObserveBatch` | n 次观测 RMW 从 3n 降到 ≤(桶数+2)；1e6 批量期望 ≥2× 单条 | 语义必须与逐条 `Observe` 等价（含 NaN 忽略、±Inf 落桶、Count/Sum 一致） |
| D3 | 导出零分配 | `metrics.cpp` `FormatUint/FormatDouble` → 就地 append；`Registry::RenderTo` | 稳态每样本 0 次堆分配；渲染吞吐 ≥1.2× | 输出字节必须与旧实现逐字节一致（用 1e4 序列对拍） |

## 4. 明确不做（附理由）

- **不改 `Metric`/`Exporter` 抽象**：只有 Prometheus 一种格式，抽接口的收益低于全量重编与 API 破坏风险（沿用 `module/metrics.md §10` 结论）。
- **不修 S6（`Attach` 捕获裸 `this`）**：属端点生命周期契约，改 `endpoint.hpp` 会动公共头且需 server 侧配合；本轮只记录。
- **不做 native histogram / OTLP**：超出 60 分钟预算，且无第二格式需求。
