# metrics 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 复核 C19「已修」声称

| 声称 | 代码证据 | 判定 |
|---|---|---|
| 非法 MetricType 错误带值+名 | `metrics.cpp:1186-1193`：`std::to_string(static_cast<unsigned>(type))` + `name` | **真修** |
| Counter::Add 饱和到 UINT64_MAX | `metrics.cpp:481-495`：`n > max - current ? max : current + n` 的 CAS 循环 | **真修** |
| Histogram Sum 饱和 + DroppedNonFinite | `metrics.cpp:870-881`：`AddDoubleSaturating` + `m_dropped_non_finite.fetch_add` | **真修** |

## 挑战 R2 的「达标」

| 挑战 | 结果 |
|---|---|
| 修复是否有回归测试 | 台账称 `test_metrics.cpp:642`，本轮**未跑**（父 agent 全量 ctest 进行中）；变异 M2/M3 未复现，证据为历史记录 |
| `DroppedNonFinite` 是否真的覆盖非有限值 | **否**：NaN 在 :860-862 提前 return，不计数；只有 ±Inf 计入（:872-874）。名字与行为不符，R1 T1 成立 |
| Sum 饱和是否影响 Prometheus 语义 | 饱和到 ±DBL_MAX 使 rate 可能失真但不会出现 Inf；可接受，属设计取舍 |

## 未覆盖分支

- `prometheus.cpp` 的 label 转义、HELP/TYPE 输出、并发 Render 未读；
- `endpoint.cpp` 的 HTTP 方法/状态码未读；
- `Histogram::With` 子指标与父指标 Sum 聚合未核。

## R3 结论

C19 三项**全部真修**，非文档粉饰；但验证证据是历史测试记录，本轮未复跑。新增 T1（NaN 不计数）成立。metrics 可判「修复真实、验证待复跑」。
