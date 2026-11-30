# T1.3 性能热点（4）：JSON 小对象解析/序列化（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：与 `docs/metrics-ledger.md` M24（2026-11-05：反序列化 873.1 ns、序列化 261.8 ns）
> 对照，验证 JSON 重写（自研引擎替代 nlohmann DOM）后的实际收益。
> 基准：`tests/bench/perf_uncovered/bench_json.cpp`（`.build-bench` target `go2cpp_bench_perf_json`）。
> 命令：`taskset -c 3 ./.build-bench/go2cpp_bench_perf_json`，5 轮。
> 平台：WSL2 Linux，`.build-bench` Release；5 字段小对象（id/name/ok/score/tags）。

## 1. 本轮 5 轮结果

| 轮 | deserialize ns/op | serialize ns/op |
|---|---:|---:|
| 1 | 137.48 | 226.91 |
| 2 | 142.78 | 234.37 |
| 3 | 135.32 | 221.45 |
| 4 | 138.22 | 231.95 |
| 5 | 138.88 | 234.15 |
| **中位** | **138.22** | **231.95** |
| CV | ~2.0% | ~2.2% |

（每轮 ~1.2M 反序列化 / ~0.7M 序列化；ops/s：反序列化 ~7.2M、序列化 ~4.3M。）

## 2. 与历史对照（2026-11-05，M24）

| 指标 | 历史 | 本轮 | 变化 |
|---|---:|---:|---|
| 反序列化 | 873.1 ns/op | **138.22 ns/op** | **6.3× 改善** |
| 序列化 | 261.8 ns/op | **231.95 ns/op** | 1.13× 改善 |

## 3. 归因（代码级证据）

JSON 模块在 2026-11-05 之后被完全重写：
- `deb5061` **删除旧 `Json` DOM 树（1193 行）**，全项目迁到 `json/` 新实现；
- `81930de` 值类型改用**自研引擎**（Parser 解析 + JsonBuilder 序列化）；
- `ce6564d` 极简 JsonBuilder（替代 nlohmann `to_json` 写法）；`755214f` ParseJsonView 复用同一路径。

历史 873 ns 的主体是 **nlohmann DOM 的堆分配**（M24 备注原文）；自研 Parser + 视图路径把分配降到
接近零 → **6.3× 改善是重构成果，不是环境差异**。

## 4. 诚实标注

- 历史基准在 `taskset -c 1`，本轮 `-c 3`；机器负载不同——环境差异可能贡献一部分，但**代码级证据**
  （DOM 树删除 + 自研引擎）足以解释量级差异；
- 本轮未做 objdump/指令数对比（历史报告也未留 JSON 指令数）；如需汇编级证据，下一轮可补
  `Parser::Parse` 的 objdump 片段与 Ir 计数。

## 5. 结论

- JSON 解析 138 ns/op（CV 2%）已进入「小对象解析」的合理区间（对比 simdjson 的 ~100 ns 量级）；
- 序列化 232 ns 仍有优化空间（JsonBuilder 写入路径），但非瓶颈（用户场景多为解析）；
- **本热点无需进一步优化**，作为 T1.3 基线记录。
