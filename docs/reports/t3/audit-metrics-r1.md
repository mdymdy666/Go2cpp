# metrics 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/metrics/metrics.cpp`（1252）、`prometheus.cpp`（899）、`endpoint.cpp`（95）、`include/go2cpp/metrics/*.hpp`。
- 历史 C19 三修（`f00b281`）本轮逐点复核，见 R3。

## 缺陷

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| T1 | P3 | `src/metrics/metrics.cpp:860-862` | `Histogram::Observe` 对 NaN 直接 return：不增 Count、不落桶、**也不增 DroppedNonFinite** | `DroppedNonFinite` 名字暗示统计所有非有限值，实际只统计 ±Inf（:872-874）；NaN 静默丢弃，诊断口径不一致 |
| T2 | P3 | `src/metrics/metrics.cpp:1138` + `:436/613/785` | `Registry::Render` 持 registry 锁后调用各指标 `AppendPrometheus`，后者再取 family mutex；锁序 registry→family | 若存在 family→registry 的路径会 ABBA；本轮未找到反向路径，标「待核」 |
| T3 | P3 | `src/metrics/metrics.cpp:1186-1193` | `RegisterImpl` 的 default 分支能给出带值/名的错误，但 `static_cast<unsigned>(type)` 对负数 enum 基类型未定义 | 当前 MetricType 底层为无符号，实际安全；防御性 P3 |

## 已确认正确

- `Counter::Add` 饱和 CAS（:481-495）正确：失败时 `current` 被 CAS 更新，无丢更新、无回绕。
- `Histogram` 桶为 `le` 语义（:866-868），±Inf 落末桶并计数（:872-879）。

## 未覆盖

- `prometheus.cpp`（899 行）与 `endpoint.cpp`（95 行）未读；转义/HTTP 状态码未核。

## R1 结论

0 P0/P1/P2 新发现；3 个 P3，其中 T1 是真实诊断口径缺陷。
