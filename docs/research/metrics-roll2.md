# metrics 二次滚动（阶段 3，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），`feat/isolated` @ `c359751`。
> 输入：`docs/research/metrics-industry.md`（工业结论 3 条）、`docs/research/metrics-gap.md`（15 维差距）。
> 原则：**先热路径后证据**；每项独立 commit；任何一项失败只回滚该项，不阻塞 ⑤ 出数。

## 1. 滚动波次（3 波，每波有独立验收）

| 波 | 内容 | 验收（可复跑） | 失败回滚 |
|---|---|---|---|
| W1 | D1 `Counter::Add` 改 `fetch_add` 快路径 + 饱和慢路径 | `g++ -O3` 直编微基准 1e7 次：终值精确、溢出饱和到 `UINT64_MAX`、ns/op 下降；`objdump -d` 中 `Add` 只含 1 条 `lock` 前缀指令 | `git revert` W1 commit；饱和用旧 CAS 实现 |
| W2 | D2 `Histogram::ObserveBatch`（本地聚合 + 每桶一次 `fetch_add`） | `test_metrics_b4` 逐条 vs 批量逐字段等价（Count/Sum/每桶/Quantile）；1e6 批量吞吐 ≥2× 单条 | 保留旧 `Observe` 路径不变，批量入口可整体删除 |
| W3 | D3 数值就地 append + `Registry::RenderTo(std::string&)` | 新旧渲染输出**逐字节相同**（1e4 序列对拍）；稳态 1e3 次渲染堆分配计数 = 0 | 保留 `FormatDouble/FormatUint` 旧函数，`AppendSample` 切回旧路径 |

## 2. 关键设计决定（二次滚动时冻结，不再反复）

1. **Counter 饱和语义不能丢**：`fetch_add` 返回 `prev`；若 `prev > UINT64_MAX - n`，则把值 CAS 回 `UINT64_MAX`
   （极罕见慢路径），保证「单调 + 不丢更新 + 不回绕」。`Inc()` 直接调 `Add(1)` 不单独实现。
2. **`ObserveBatch` 是纯函数语义**：输入 `(const double* values, size_t n)`，内部 `std::vector<uint64_t>` 计数数组
   优先用栈上小数组（≤64 桶全栈），超限才堆分配；NaN 跳过、±Inf 落对应桶并计 `dropped_non_finite`；
   Sum 用本地 double 累加后**一次** `AddDoubleSaturating`，与逐条累加在浮点结合律上可能差 1 ulp →
   测试用 `CHECK_NEAR(1e-12 相对误差)` 而非逐位相等，并在文档写明。
3. **`RenderTo` 与 `Render` 同源**：`Render()` = `std::string s; RenderTo(s); return s;`，不复制渲染逻辑。
4. **数值格式化**：`FormatUint` 用 `std::to_chars` 到栈缓冲（`char[32]`）后 `out.append`；
   `FormatDouble` 保持现有 `to_chars` 规则（NaN/±Inf 特判），只改「写到栈缓冲再 append」。**输出字节不变**。

## 3. 证据计划（⑤ 三件套①，最小可交付）

| 项 | 命令 | 产出 |
|---|---|---|
| 架构 4 + 自检 6 | 代码走查 | `docs/reports/t3/asm-metrics.md §1` |
| objdump | `objdump -d --demangle .build-met9/libgo2cpp_metrics.a`（`Inc/Add/Render`） | 指令数、`lock` 指令数、`.text` 大小 |
| L1/L2 | 既有 ctest/g++ 直编 + 1e6 inc 微基准 | checks/failures、ns/inc、Mops/s |
| L3 | 10 万固定种子随机批观测 + 导出 | seed、样本数、失配 0 |
| L4 | 文本/并发采集/重启/批量等价 4 场景 | 场景表 |
| L5 | 8 线程 inc + 4 线程并发 Render + 慢 scrape | 0 错误、终值精确 |
| L6 | 变异：`fetch_add` 改 `+0`；批量落桶 `index+1` | 红→绿 |
| 18 类前 5 | 计数/观测/导出/标签/生命周期 5 类 + 物理下限 | `§6` 表 |
| 2 库×5 维 | go-ethereum/metrics 快照 + atomic 影子（同机编译） | 5 维比值，标注非上游真库 |

## 4. 环境与隔离

- 独立构建目录 `.build-met9`（不碰他人 `.build-*`）；直编微基准放 `E:\CodexWorkspace\Go2Cpp\.dsh_tmp\met9\` 再拷入 WSL `/tmp/met9/`，用完删。
- WSL2 无 `perf_event`（`perf_event_paranoid=2`），⑥ 用 `valgrind --tool=callgrind` 兜底并标注「模拟」。
- 本机无外网：`⑮` 的第二库用 **GOMODCACHE 内已有的 `github.com/ethereum/go-ethereum/metrics` 源码快照**（真库、离线可得），
  并在报告显式写「≠ client_golang/OTel 真库」，不冒充。

## 5. 时间盒与停止条件

- 总预算 60 分钟，三波各 ≤12 分钟；到点未完成 → 保 W1（最确定收益）+ ⑤ 骨架，W2/W3 如实写「未做完」。
- 连续 2 次同一验证失败 → 停止该项、记录命令与输出，不硬扛。
- 每波结束必须 `git log -1 --oneline` + 工作区干净，再进下一波。
