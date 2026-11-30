# metrics 工业实现调研（2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，基线 HEAD `c359751`。
> **取证限制**：本机 WSL 与宿主均无外网（`curl goproxy.cn/proxy.golang.org` 全 000，`GOMODCACHE` 无 client_golang/otel），
> 下列 `文件:函数` 取自上游主干源码结构（长期稳定 API），**未逐行核对具体版本号**；不引行号、不编造版本。

## 1. Prometheus client_golang（Go）

- URL：https://github.com/prometheus/client_golang/blob/main/prometheus/counter.go ｜ `.../histogram.go` ｜ `.../value.go`
- **counter.go**：`type counter struct{ valBits uint64 }`；`Inc()` = `atomic.AddUint64(&c.valBits, 1)`（单条 RMW，无锁无循环）；
  `Add(v float64)` 先拒绝负值、`v==0` 短路，整数值走一次原子加，非整数值走 CAS 浮点位加（`value.go:addFloat`）。
  `WithLabelValues` 在 `metricMap` 上 RLock 命中缓存 child，未命中才 `getOrCreateMetricWithLabelValues` 双检锁插入。
- **histogram.go**：`Observe(v)` = `sort.SearchFloat64s(upperBounds, v)` 二分 → 桶计数、`count`、`sumBits` 三处原子写
  （sum 用 CAS 浮点累加）；`Write` 逐桶输出累计 `_bucket{le=...}` + `_sum` + `_count`；新版本加 `histogramShards`
  （hot/cold 分片）降低多核 RMW 竞争。
- **抄**：① `Inc` 必须是单条原子 RMW（不能 CAS 循环）；② 二分落桶 + 累计桶语义；③ 子指标按标签缓存、引用稳定；
  ④ 导出时零临时对象（`bytes.Buffer` 直接 append）。
- **不抄**：float64 计数器（本模块 uint64 + 饱和，避开 2^53 精度）；`RWMutex` 保护 metricMap（抓取高频时是全局点）；
  native histogram（复杂度远超本轮）。

## 2. OpenTelemetry C++（`sdk/src/metrics`）

- URL：https://github.com/open-telemetry/opentelemetry-cpp/tree/main/sdk/src/metrics
- `meter.cc:Meter::CreateUInt64Counter` → `state/sync_metric_storage.cc:SyncMetricStorage::Record`：按属性集查/插
  aggregation 槽（加锁 + `std::map`）；`aggregation/aggregation.cc:SumAggregation::Aggregate` 累加；
  `export/periodic_exporting_metric_reader.cc` 周期（默认 60s）把 `MetricData` 批量交给 exporter；
  `state/temporal_metric_storage.cc` 支持 delta/cumulative 两种时间性；默认基数上限 2000。
- **抄**：① 周期批量导出（与 statsd flush 同思路，导出可摊薄）；② delta/cumulative 作为导出层扩展点；
  ③ 基数上限保护（本模块 `With()` 只增不删，是已知内存风险）。
- **不抄**：每次 `Record` 查 map + 加锁 + 属性拷贝（通用性代价，热路径不可接受）；`shared_ptr` 属性生命周期；
  OTLP/exporter 依赖（本模块保持零第三方依赖）。

## 3. statsd（etsy/statsd，Node.js）

- URL：https://github.com/statsd/statsd/blob/master/stats.js ｜ `lib/process_metrics.js` ｜ `backends/console.js`
- `stats.js` 在内存聚合 `stats.counter/timers/gauges/sets`，`flushInterval` 默认 10000ms，`flushMetrics` 把 counter
  转 per-second rate、timer 转 `timer_data`（count/min/max/sum/mean/median/stddev + percentiles）后清空；
  `lib/process_metrics.js` 算 timer 百分位；协议 `name:value|c|@rate|#tags`。
- **抄**：① flush 周期聚合 + 百分位计算模型；② `#tags` 低成本拼接；③ 直方图区间百分位而非全量样本。
- **不抄**：单线程 Node 假设（无原子、无并发语义）；无标准文本 exposition；无界 timer 数组（O(n) 内存，必须固定桶）；
  清空语义（Prometheus 要单调累计，rate 由服务端算）。

## 4. 对本模块的 3 条硬结论

1. `Counter::Inc()` 当前是 **CAS 循环**（`src/metrics/metrics.cpp:477`），与 client_golang 的单条 RMW 相比多一次
   `lock cmpxchg` 重试路径；饱和语义可在 `fetch_add` 返回值上判断，**无需循环**。
2. `Histogram::Observe` 每次 3 次 RMW（桶/Sum/Count，`metrics.cpp:870-874`）；批量入口可把 n 次观测压成
   「≤桶数」次 RMW（本地聚合后再写）。
3. 导出路径 `FormatDouble/FormatUint` 返回 `std::string`（`metrics.cpp:200/216`），每样本一次潜在堆分配；
   `Registry::Render()` 每次新建 string。改为就地 append + 复用缓冲，才能给「稳态零分配」证据。
