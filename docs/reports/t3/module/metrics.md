# 大任务 3 · 模块 metrics 三阶段审查

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 审查基线：`feat/isolated` @ `2e28b3e`，真树 `/UserData/CodexWorkSpace/Go2cpp`（WSL）。
> 范围：`include/go2cpp/metrics/`、`src/metrics/`、`tests/metrics/`、
> `cmake/Go2CppMetricsPrometheus.cmake`、`docs/modules/metrics*.md`。
> 约束：`src/metrics` / `include/go2cpp/metrics` **只读未改**；未 commit；未跑全量 CMake 构建。

> **时效（2026-11-26）**：本文为 2026-11-18 / `2e28b3e` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 1. 默认配置

- **无 metrics 专属 CMake 开关**：`go2cpp_metrics` 无条件 `add_library`（`cmake/Go2CppModules.cmake:474`），
  `CMakeLists.txt:131` 无条件 include `cmake/Go2CppMetricsPrometheus.cmake`，后者把
  `prometheus.cpp` / `endpoint.cpp` 追加到同一 target 并 PUBLIC 链接 `go2cpp_network`
  （`cmake/Go2CppMetricsPrometheus.cmake:13-16`）。测试受 `GO2CPP_BUILD_TESTS`（默认 ON，
  `cmake/Go2CppOptions.cmake:21`）控制；endpoint 测试额外要求 `GO2CPP_WITH_BENTO=ON`
  （同文件 `:38-46`）。
- **类型默认值**：`Counter()` 无标签，值用 `std::atomic<uint64_t>::fetch_add(relaxed)`
  （`include/go2cpp/metrics/metrics.hpp:193-261`）；`Gauge()` 用 IEEE-754 位模式 +
  `atomic<uint64_t>` CAS，允许 NaN/±Inf（`metrics.hpp:263-327`）；`Histogram()` 默认 22 个桶
  `0.001 … 10000`（`src/metrics/metrics.cpp:382-389`），空 buckets 自动套默认值
  （`metrics.cpp:1082-1085`），每桶一个 atomic、末尾隐式 `+Inf`（`metrics.hpp:455`）。
- **Prometheus 导出默认值**：`ExporterOptions{include_quantiles=true, quantiles={0.5,0.9,0.99}}`
  （`include/go2cpp/metrics/prometheus.hpp:136-141`）；HTTP 端点默认 `path="/metrics"`、
  `Content-Type: text/plain; version=0.0.4; charset=utf-8`（`endpoint.hpp:66-70`）。
  没有「是否启用导出」的编译开关，导出层随 `go2cpp_metrics` 一起构建。

## 2. 扩展性

**新增一种指标类型：至少 6 处**（编译期 4 + 导出/API 2）：

| # | 位置 | 改动 |
|---|---|---|
| 1 | `include/go2cpp/metrics/metrics.hpp:82-86` | 扩展 `MetricType` enum |
| 2 | `include/go2cpp/metrics/metrics.hpp:89-101` | `MetricTypeName` 加 case |
| 3 | `src/metrics/metrics.cpp:1122-1140` | `RegisterImpl` 构造 switch 加分支 |
| 4 | `include/go2cpp/metrics/metrics.hpp:490-504` + `metrics.cpp:1145-1165` | 若要有类型化 getter，加 `GetSummary` 等 |
| 5 | `include/go2cpp/metrics/metrics.hpp:184` | 新类实现 `AppendPrometheus()` 纯虚函数 |
| 6 | `src/metrics/prometheus.cpp:626` | `AppendQuantileFamilies` 只识别 histogram；新类型要分位数/Summary 需扩展 |

**新增一种导出格式（如 OpenMetrics/JSON）：至少 4 处，且没有导出器接口**：
`Metric::AppendPrometheus()` 把文本格式焊在指标类里（`metrics.hpp:184`）；
`prom::Exporter` 是具体类而非接口（`prometheus.hpp:294-300`）；`Render()` 硬编码
「Registry 文本 + 分位数追加」（`src/metrics/prometheus.cpp:836-843`）；端点只接受
一个 `content_type` 字符串、无格式协商（`endpoint.hpp:66-70`、`endpoint.cpp:58`）。
结论：**类型扩展有明确落点（6 处，机械改动）；格式扩展缺扩展点（4 处且需改核心虚函数）**。
当前只有 Prometheus 一种格式，可接受；若要做 OTLP/JSON，应先抽 `Exporter` 接口再加实现。

## 3. 性能

`tests/metrics/bench_prometheus.cpp`（290 行）是**可跑基准**，但按设计不注册 ctest
（`cmake/Go2CppMetricsPrometheus.cmake:26-31` 注释：1e6 系列需数秒，手动执行）。
旧构建目录 `.build-bento-wsl` 已不存在，本次用单文件直编复核：

```bash
g++ -std=c++17 -O3 -DNDEBUG -Iinclude \
  tests/metrics/bench_prometheus.cpp src/metrics/metrics.cpp src/metrics/prometheus.cpp \
  -o /tmp/g2c_metrics_bench -pthread
taskset -c 2 /tmp/g2c_metrics_bench --series=200000 --iterations=2
```

结果（`2e28b3e`，200k 系列，2 次取最小）：

| 项 | ns/指标 | 吞吐 |
|---|---|---|
| writer（纯拼接下限） | **26.09** | 1417.9 MB/s |
| baseline（`Registry::Render`） | 48.75 | 766.7 MB/s |
| registry（`prom::Render`） | 47.98 | 779.1 MB/s |
| quantile（1e4 histogram 系列） | 1262 ns/系列 | 110.8 MB/s |
| memcpy 参照 | — | 9653.8 MB/s（writer 的 6.81×） |

另用 1e7 次单线程、`taskset -c 2` 直编微基准：`Counter::Inc` **1.727 ns/op**
（终值 10,000,000 精确）。`tests/metrics/test_metrics.cpp:4-6` 另含
「8 线程 × 1000 万次 Inc、断言终值 8000 万」的压测，但本次未构建该测试二进制，
故只引用源码设计、不作为实测证据。**结论：导出与计数热路径均有可复现数字，
Counter 单线程 <2 ns/op、导出 ~48 ns/指标，无异常。**

## 4. public API 面

按 `include/go2cpp/metrics` 过滤 `scripts/scan_public_api.py` 的同一套解析
（临时脚本调用其 `public_methods`，统计 src/tests 词频）：

```text
metrics_public_methods=45 tests_only=1
From    include/go2cpp/metrics/prometheus.hpp    test=3
```

- **45 个 public 方法**，自动判定的 tests-only 候选 **1 个**：`LabelView::From`
  （`prometheus.hpp:104`）。判定：**保留**——它是唯一的临时 `initializer_list`
  构造入口（构造函数被刻意禁用），生产方也可用，不属于死代码。
- 人工复核 4 个边界 API：
  - `TextWriter::buffer()` 非 const 重载（`prometheus.hpp:258-262`）：文档明确为
    「追加自定义行」的逃生口，**保留**；建议标注“高级用法，破坏格式自负”。
  - `PrometheusEndpoint::Matches/options/registry`：Attach fallback 与测试/调试需要，**保留**。
  - `MetricTypeName` 的 `untyped` 兜底（`metrics.hpp:89-101`）：防御非法枚举值，**保留**。
  - `Metric::AppendPrometheus`（protected 纯虚，`metrics.hpp:184`）：类型扩展点，非 public，**保留**。
- **扫描器局限**：它把 `src/*.cpp` 中的函数**定义**也算作“使用”，因此
  `Inc/Add/Set/Sum/Observe` 这类定义在 src 的方法永远不会被判为 tests-only；
  真实“仅测试使用”的 API 可能被低估，45/1 应视为**下界**。

## 5. 用法演示

- `tests/metrics/` 共 **4 个文件**：`test_metrics.cpp`（1370 行）、`test_prometheus.cpp`
  （1135 行）、`test_prometheus_endpoint.cpp`（277 行）、`bench_prometheus.cpp`（290 行），
  即 3 个测试 + 1 个基准；测试覆盖面足够，**但都是测试代码，不是可复制的最小示例**。
- `examples/` 有 15 个目录 + README，**没有 `examples/metrics/`**；全仓 `grep metrics examples/`
  无结果。文档（`docs/modules/metrics.md` §1.1、`metrics-prometheus.md` §3）只有片段，
  且 `metrics.md` 示例 `#include "go2cpp/metrics.hpp"` 与实际头文件路径
  `go2cpp/metrics/metrics.hpp` 不一致，直接复制会编译失败。
- **方案**（本次不实施，理由见 §7）：新增 `examples/metrics/metrics_demo.cpp`
  （注册 counter/gauge/histogram → `prom::Render` → 打印），并在 `examples/` 的
  CMake 入口加一个 `GO2CPP_BUILD_EXAMPLES` 下的 target；另把两篇文档示例的 include
  统一为 `go2cpp/metrics/metrics.hpp`。该改动需动 `CMakeLists.txt`/examples 构建脚本，
  超出本任务文件所有权，列为后续 P2。

## 6. 文档时效

核对 `docs/modules/metrics.md`（266 行）与 `metrics-prometheus.md`（272 行）后，
确认并修正 **5 处过期**（`git diff --stat`：2 文件 +40/−21）：

1. **基线过期**：`metrics.md:3` 写 `HEAD 27e892b`、`metrics.hpp` 526 行；实际 `2e28b3e`、534 行。
   → 已更新，并补 `prometheus/endpoint` 源码与「默认构建、无独立开关」。
2. **能力描述过期**：`metrics.md:243-244` 称「模块不内置 HTTP server、端点由业务自己接」；
   实际已有 `PrometheusEndpoint`（`endpoint.hpp`，143 行，200/404/405/HEAD）。
   → 已改为「提供端点，但不拥有/不启动 server」。
3. **测试与 CMake 引用过期**：`metrics.md:246,252` 指向 `cmake/Go2CppTests.cmake:745-754`，
   实际 metrics 测试注册在 `:1052-1062`；且漏了 prometheus/endpoint 两个测试与 bench。
   → 已更正行号并补 2 行测试表 + 基准说明。
4. **状态/构建目录过期**：`metrics-prometheus.md:3,10` 称「未提交」「`.build-bento-wsl`」；
   实际 metrics 文件在 `2e28b3e` 已提交、工作树干净，旧目录不存在。
   → 已改为「已提交于 2e28b3e」「单文件直编或 `.build-p204`」。
5. **断言数与性能数据过期**：`metrics-prometheus.md:202-203` 写 84/38 断言；当前源码为
   `test_prometheus.cpp` 63 处 CHECK + 23 处 CHECK_NEAR、endpoint 39 处 CHECK。性能节
   仍用旧 1e6 数据且构建目录不存在。→ 已改为源码断言规模 + 本次 20 万系列复核数字
   （writer 26.09 ns/指标等），旧表标注为历史趋势。

## 7. public API 测试覆盖矩阵

用 `scripts/scan_public_api.py` 的同一 `public_methods()` 解析（`public:` 区段、
去除噪声名与 <4 字符名）对 `include/go2cpp/metrics/*.hpp` 过滤，得到 **45 条原始条目**；
其中 3 条为解析误报（`Metric` 是 deleted 拷贝构造、`m_data` 是 private 成员、
`fallback` 是 `Attach` 的 lambda 形参），有效 public 符号 **42 个**。
逐项在 `tests/metrics/*.cpp` 搜索 `name(` 直接调用，结果如下（✅ 直接调用/构造，
⚠️ 仅间接或仅被内部路径覆盖，❌ 测试中无任何调用）：

| 方法 | 头文件 | tests/metrics 证据 |
|---|---|---|
| `Attach` | endpoint.hpp | ✅ test_prometheus_endpoint.cpp:146 |
| `Buckets` | metrics.hpp | ✅ test_metrics.cpp:528 |
| `Count` | metrics.hpp | ✅ test_metrics.cpp:526 |
| `Counter` | metrics.hpp | ✅ test_metrics.cpp:456 |
| `CumulativeBucketCounts` | metrics.hpp | ✅ test_metrics.cpp:538 |
| `Default` | metrics.hpp | ✅ test_metrics.cpp:708 |
| `Gauge` | metrics.hpp | ✅ test_metrics.cpp:492 |
| `GetCounter` | metrics.hpp | ✅ test_prometheus_endpoint.cpp:84 |
| `GetGauge` | metrics.hpp | ✅ test_metrics.cpp:654 |
| `GetHistogram` | metrics.hpp | ✅ test_prometheus_endpoint.cpp:139 |
| `Handle` | endpoint.hpp | ✅ test_prometheus_endpoint.cpp:82 |
| `Header` | prometheus.hpp | ✅ test_prometheus.cpp:857 |
| `Help` | metrics.hpp | ❌ 缺失（Name/Type/LabelNames 有测，Help 无） |
| `Histogram` | metrics.hpp | ✅ test_metrics.cpp:525 |
| `LabelNames` | metrics.hpp | ✅ test_metrics.cpp:467 |
| `LabelView` | prometheus.hpp | ✅ bench_prometheus.cpp:90 |
| `Matches` | endpoint.hpp | ❌ 缺失（仅被 `Attach` 内部调用） |
| `Name` | metrics.hpp | ✅ test_metrics.cpp:463 |
| `Observe` | metrics.hpp | ✅ test_prometheus_endpoint.cpp:141 |
| `PrometheusEndpoint` | endpoint.hpp | ✅ test_prometheus_endpoint.cpp:86 |
| `Quantile` | metrics.hpp | ✅ test_metrics.cpp:527 |
| `QuantileHeader` | prometheus.hpp | ❌ 缺失（经 `Exporter` 间接覆盖） |
| `QuantileSample` | prometheus.hpp | ❌ 缺失（经 `Exporter` 间接覆盖） |
| `Register` | metrics.hpp | ✅ test_metrics.cpp:642 |
| `Registry` | metrics.hpp | ✅ test_metrics.cpp:643 |
| `Render` | endpoint.hpp | ✅ test_prometheus_endpoint.cpp:127 |
| `Reserve` | prometheus.hpp | ❌ 缺失 |
| `Sample` | prometheus.hpp | ✅ bench_prometheus.cpp:90 |
| `SeriesCount` | metrics.hpp | ✅ test_metrics.cpp:458 |
| `Size` | metrics.hpp | ✅ test_metrics.cpp:679 |
| `TextWriter` | prometheus.hpp | ✅ bench_prometheus.cpp:84 |
| `Type` | metrics.hpp | ✅ test_metrics.cpp:466 |
| `Value` | metrics.hpp | ✅ test_metrics.cpp:457 |
| `With` | metrics.hpp | ✅ test_prometheus_endpoint.cpp:85 |
| `begin` / `end` / `size` / `empty` | prometheus.hpp | ⚠️ 仅作为 `LabelView` 视图被 `TextWriter`/`Exporter` 内部使用，无直接断言 |
| `From` | prometheus.hpp | ❌ 缺失 |
| `buffer` | prometheus.hpp | ❌ 缺失 |
| `options` | endpoint.hpp | ❌ 缺失 |
| `registry` | prometheus.hpp / endpoint.hpp | ❌ 缺失 |
| `Exporter` | prometheus.hpp | ⚠️ 类构造未直接实例化；自由函数 `prom::Render` 覆盖同一路径 |
| `Metric` / `m_data` / `fallback` | metrics.hpp / prometheus.hpp | 扫描误报（deleted 拷贝构造 / private 成员 / lambda 形参） |

**缺口清单（9 个，按风险排序）**：`TextWriter::Reserve`、`QuantileHeader`、
`QuantileSample`、`buffer`（写入器公开 API 无直接断言）；`EndpointOptions`
的 `options()`/`registry()` 访问器与 `Matches`（可观测性/路由 API 无直接断言）；
`Metric::Help()`（元数据读取无断言）；`LabelView::From`（唯一临时标签工厂无断言）。
按新授权可改 `tests/metrics/`，但补测需要同时注册 CMake/构建，30 分钟窗口内未做，
只列清单；建议在 `test_prometheus.cpp` 补 `TestTextWriterPublicApi`（覆盖前 4 项）、
在 `test_prometheus_endpoint.cpp` 补 `TestEndpointAccessors`（覆盖后 5 项），纯 ASCII。

## 8. 安全审计

| # | 位置 | 检查项 | 结论 |
|---|---|---|---|
| S1 | `src/metrics/metrics.cpp:453-456` | `Counter::Add(uint64)` 无符号回绕 | **已记录**：无 UB（无符号回绕有定义），但计数到 2^64 后归零；Prometheus 允许 counter reset 语义，业务侧不应依赖单调。 |
| S2 | `src/metrics/metrics.cpp:818-829` | Histogram Sum 为 double，超大观测溢出为 `+Inf`；Count/桶计数 uint64 回绕 | **已记录**：无 UB，`+Inf` 会污染后续 `Quantile`/`sum`；建议输入侧限制量级或改用 compensated sum。 |
| S3 | `include/go2cpp/metrics/prometheus.hpp:242-256` + `src/metrics/prometheus.cpp:500-516` | `TextWriter::Histogram` 按 `bound_count` 读 `bounds[0..bound_count-1]` 与 `cumulative[0..bound_count]`，无长度校验 | **需修**：公共 API 只靠文档契约，传入不一致长度会越界读；建议 `assert(bound_count > 0)` + 文档硬约束（Release 下至少保留注释契约）。 |
| S4 | `include/go2cpp/metrics/prometheus.hpp:160-180` + `src/metrics/prometheus.cpp:594-613` | `BucketQuantile` 的 `cumulative[bound_count]`、`bounds[bound_count-1]` 同样信任调用方长度 | **需修**：与 S3 同类的公共契约风险；建议加边界断言/返回 NaN 的防御分支。 |
| S5 | `src/metrics/metrics.cpp:105-140` | 标签名/标签值校验只拒绝 NUL/CR/控制字符，长度与标签基数无上限 | **已记录**：标签值用用户输入可导致内存无界增长（`With` 只增不删，`metrics.hpp:340-345` 已说明）；需业务白名单/基数限制。 |
| S6 | `include/go2cpp/metrics/endpoint.hpp:120-140` | `Attach` 的 lambda 捕获 `this`，端点生命周期未与 server/handler 绑定 | **需修**：端点先于 server 销毁时回调悬空（UAF）；头文件只要求 registry 比 endpoint 活得久，未要求 endpoint 比 server 活得久，应补生命周期契约或改用 `weak_ptr`。 |
| S7 | `src/metrics/prometheus.cpp:236-244` | 解析转义时 `pos += 2` 可能越过 `content.size()` | **无问题**：下一次 `while (pos < size)` 与 `if (pos >= size) return` 都会拦住，无越界解引用。 |
| S8 | `src/metrics/metrics.cpp:370-379, 818-829` | `BucketIndex` 对 NaN/+Inf/-Inf 的下标 | **无问题**：NaN 在 `Observe` 提前返回；`+Inf` 落隐式 `+Inf` 桶（下标 == size），数组长度 `size+1`；`-Inf` 落 0 号桶，均不越界。 |
| S9 | `src/metrics/metrics.cpp:1184-1193` | `Registry::Render` 持注册表锁渲染全部指标 | **已记录**：锁序为 registry→family 单向（`With` 只拿 family 锁），未发现死锁；但长锁会阻塞注册与抓取，端点无缓存（`endpoint.hpp:59-62`），高基数下有尾延迟/放大风险。 |

## 9. 正确性缺陷清单

| # | 位置 | 缺陷/边界 | 影响与建议 |
|---|---|---|---|
| C1 | `prometheus.hpp:242-256` / `prometheus.cpp:500-516` | 公共写入器不校验桶数组长度（同 S3） | 错误长度 → 越界读/崩溃；建议加断言并在 `@param` 写明“必须 `cumulative` 长度 = `bound_count+1`”。 |
| C2 | `endpoint.hpp:120-140` | `Attach` 捕获裸 `this`（同 S6） | 生命周期错配 → UAF；建议文档明确「endpoint 必须比 server 活得久」，或提供 detach/弱引用挂法。 |
| C3 | `src/metrics/metrics.cpp:889-905` | `Quantile` 用 `double rank` 与 `static_cast<double>(cumulative[index])` 比较 | 观测数 >2^53 后整数转 double 丢精度，桶选择可能偏移；极端高流量下建议用整数 `rank` 比较（`q*total` 用 `long double` 或分位点分支）。 |
| C4 | `src/metrics/metrics.cpp:846-862` | `CumulativeBucketCounts` 在并发 `Observe` 下逐桶读，快照不自洽 | 已文档化为近似快照；`Quantile` 依赖它，极端并发下分位数可能略偏；无需修，保持文档。 |
| C5 | `src/metrics/metrics.cpp:1122-1140` | `Register` 传非法 `MetricType`（cast 越界）时先构造 `MetricInfo` 再在 switch 抛异常 | 无泄漏/UB（异常前未 new），但错误信息只有 `invalid metric type`；建议在入口显式校验枚举并给出枚举值。 |
| C6 | `tests/metrics` + §7 矩阵 | 9 个公开方法无直接测试（含 `Help`、`Matches`、`Reserve`、`buffer`） | 回归保护不足；按 §7 建议补两个纯 ASCII 测试函数，优先级 P2。 |

## 10. 结论


- **达标**：默认配置（无开关、默认桶/并发/导出选项）已逐项核实；性能有可复现基准
  （Counter::Inc 1.727 ns/op、导出 26–49 ns/指标）；public API 扫描与 5 条判定完成。
- **已改进**：两篇模块文档的 5 处过期已修正；`docs/reports/t3/module/metrics.md` 为本报告。
- **明确不修**：
  1. `examples/metrics/` 暂不新增——需要改 examples 构建入口，超出「只改 docs/examples」
     中可安全落地的范围（示例目录无独立 CMake），列为 P2；
  2. 不为导出格式抽 `Exporter` 接口——当前只有 Prometheus 一种格式，抽象成本高于收益，
     等第二种格式出现再抽（见 §2 的 4 处改动点）。
- **工业级追加验收**：§7 的 42 个有效 public 符号中 9 个无直接测试（清单与建议已列）；
  §8 安全审计 9 条，其中 S3/S4/S6 **需修**（公共 API 越界契约、`Attach` 生命周期），
  其余为已记录或无问题；§9 正确性 6 条，C1/C2 与 S3/S6 同源、C3 为 >2^53 观测的
  分位精度边界，源码只读故均记录未改。
- **未做/限制**：未跑全量 ctest（硬性 30 分钟约束，且 `.build-p204` 无 metrics 测试二进制）；
  endpoint 的 200/404/405 行为取自源码与既有测试，本次未重新执行；`bench_prometheus`
  为 20 万系列而非文档历史的 1e6 系列，绝对值不可直接与旧表逐项对比；`tests/metrics`
  的 9 个补测未落地（需同时改 CMake/构建，超时）。

## 11. B4 阶段补测（2026-11-27，HEAD `5162afa`）

> 本轮只改 `tests/metrics/**` 与本报告；`src/metrics/metrics.cpp` 仅在变异时临时改并已还原。

| 类别 | 状态 | 证据（命令 + 数字） |
|---|---|---|
| ① 1e6 压测 | ✅ | 新增 `tests/metrics/test_metrics_b4.cpp`：8 线程 × 125,000 次 `Counter::Inc()` 终值精确 **1,000,000**（**35.81–57.07 Mops/s（两次实测）**）；1e6 次 `Histogram::Observe`（**199.76 Mops/s**），Count=1e6、Sum 与桶累计一致。 |
| ② 10 万随机 | ✅ | 固定种子 `0xB4C0FFEE2026` 的 **100,000** 次随机标签操作：1,000 个 `(worker,shard)` 序列、**199,666** 个样本，逐序列求和与总数一致。 |
| ③ ≥3 场景 | ✅ | HTTP 暴露文本（HELP/TYPE/带标签样本/直方图 bucket+count 可解析）、8 写 + 4 读并发多线程采集、Registry 重启后从 0 开始（旧值不泄漏）。 |
| ④ 混合+变异 | ✅ | 3 写线程 60,000 次计数+直方图 + 1 慢 scrape（每 50 次 Render sleep 100µs）+ 1 线程 **1,000** 次非法标签元数（部分失败）；render 错误 0。实测 **checks=29 failures=0，0.06s**。变异：`Counter::Inc()` 改 no-op → **5 条断言红、进程非 0 退出**；还原后绿（checks=29/failures=0）。 |

- 复跑命令：`g++ -O2 -std=c++17 -pthread -Iinclude tests/metrics/test_metrics_b4.cpp src/metrics/metrics.cpp -o .build-b4/metrics_b4 && ./.build-b4/metrics_b4`

## 12. 九阶段重滚 · 阶段 1–4 + ⑤部分（2026-11-29 @`6e17ea6`）

> 基线 `c359751`，分支 `feat/isolated`。文档：`docs/research/metrics-industry.md`（46 行）、
> `metrics-gap.md`（46 行）、`metrics-roll2.md`（52 行）；三件套①：`docs/reports/t3/asm-metrics.md`。
> 本轮未碰 `src/log/**`、`tests/log/**`。

| 阶段 | 产出 | commit |
|---|---|---|
| ① 调研 | client_golang（`counter.go`/`histogram.go`）/ OTel C++（`sdk/src/metrics`）/ statsd（`stats.js`）文件:函数 + 抄/不抄 | `9837b15` |
| ② 差距 | 15 维矩阵，6.5 分 → 逐维根因与补法 | `94b4940` |
| ③ 二次滚动 | 3 波（W1/W2/W3）+ 冻结设计 + 证据计划 | `34b8797` |
| ④ 开发 | D1 无锁 inc、D2 批量观测、D3 零分配导出 | `328026e` / `27472cc` / `6e17ea6` |
| ⑤ 三件套① | `asm-metrics.md`：架构 4+自检 6、objdump 3 符号、L1–L6、18 类前 5 | 本 commit |

**开发三项的验证（同机、`taskset -c 2`、5 轮）**：

| 项 | 改动 | 验证 |
|---|---|---|
| D1 | `Counter::Add` CAS 循环 → 单次 `fetch_add` + 溢出慢路径 | objdump `Inc` **9 指令/1 条 lock**、`Add` **37 指令/1 lock**；5 轮中位 **1.3748 ns/inc**（CV **2.2%**，728 Mops/s）；b4 8 线程 1e6 **183.22 Mops/s** 终值精确；变异红 **failures=8** → 绿 **0** |
| D2 | 新增 `Histogram::ObserveBatch`（本地聚合、栈数组） | 1e6 观测：单条 5.2–5.7 ns、批量(64) 3.9–4.2 ns（**1.36–1.42×**）；等价性 35 checks/0（NaN/±Inf/桶/Quantile）；变异由 D1 承担 |
| D3 | 就地数值格式化 + `Registry::RenderTo` | 渲染输出对 `27472cc` **逐字节相同**（md5 `fc0ebae4…`）；2000 序列 `RenderTo` ×1000 次 **allocs=0**；53.8–54.3 ns/序列、1,160–1,172 MB/s |

**⑤ 覆盖（详见 `asm-metrics.md`）**：L1 `checks=29/0`；L2 1e6（上表）；L3 seed `0x9E75C0DE2026` 10 万、批量/逐条桶逐位相等；
L4 4 场景（文本/1000 序列/重启/并发）；L5 4 线程 1e6 批量 + 并发抓取、8 线程 inc + 4 线程 Render；
L6 变异红 8 → 绿 0；18 类前 5 + 物理下限。

**未做（如实）**：
1. **⑮ 2 库×5 维未达成**——本机无外网（goproxy/proxy.golang.org 全 000），GOMODCACHE 无 client_golang/OTel C++；
   不写影子实现冒充真库（`asm-metrics.md §9`）。
2. **⑤ objdump 无前后对比**（仅后值）；18 类仅前 5。
3. **⑥ 无真 PMU**（WSL2 `perf_event_paranoid=2`），本轮未跑 cachegrind（时间盒）。
4. **D2 未达 2× 预期**：根因是二分落桶主导，RMW 减少不占主导（1.36–1.42× 为真实值）。
5. `examples/metrics/` 未加（需改 examples 构建入口，沿用历史结论 P2）；S6 `Attach` 生命周期未修。


## B 组正确性收尾复核（2026-11-30）

- C1（公共写入器桶数组长度）、C2（`Attach` 生命周期）、C3（>2^53 分位精度）、C5（非法枚举错误信息）**本轮未修**：时间盒外；C4 已文档化为近似快照。
- 验证（本轮 Release）：`go2cpp_metrics_test` **2,313 checks / 0 failures**。

