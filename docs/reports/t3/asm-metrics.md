# metrics 三件套①：架构/objdump/六类验证（2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），`feat/isolated`，
> 基线 `c359751`，验证 HEAD `6e17ea6`（+ 本轮 `bench/metrics/`）。WSL2，`g++ 13.3`，`taskset -c 2`，`/proc/loadavg` 0.27–0.61。
> ⑥ perf 无权限（`perf_event_paranoid=2`）；⑮ 无外网（见 §9），**不冒充真库**。

## 1. 架构 4 项 + 自检 6 项

| 层 | 组成 | 只允许依赖 |
|---|---|---|
| L1 API | `Registry`、`Counter`、`Gauge`、`Histogram`、`Metric` | L2 |
| L2 存储 | `Family`（label 元数据 + children map）、`std::atomic` 计数、`AddDoubleSaturating` | C++ 标准库 |
| L3 导出 | `AppendPrometheus`/`AppendSample`、`RenderTo`、`TextWriter`、`Exporter` | L1/L2 只读 |
| L4 端点 | `PrometheusEndpoint`（200/404/405/HEAD） | L3 + `network` |

**方向**：L1→L2→L3→L4 单向；`metrics.cpp` 不依赖 `network`；`endpoint.cpp` 不反向依赖 `metrics` 内部实现（只用公共头）。

**自检 6 项**（✅/❌）：

1. ✅ 层间无反向依赖：`grep -n "network" src/metrics/metrics.cpp src/metrics/prometheus.cpp` = 0；仅 `endpoint.cpp` 引用 `go2cpp/network`。
2. ✅ 无环：头文件互相 include 仅 `endpoint.hpp → prometheus.hpp → metrics.hpp`。
3. ✅ 公共头不暴露实现细节：`Family`、`AddDoubleSaturating`、`AppendSample` 均在 `.cpp` 匿名/私有区。
4. ✅ 零第三方依赖：`grep -n "#include <" src/metrics/*.cpp` 只有标准库。
5. ✅ 存储与格式解耦：`Metric::AppendPrometheus(std::string&)` 是唯一导出钩子，`Exporter` 只做分位数追加。
6. ⚠️ 端点生命周期契约不完整：`Attach` 捕获裸 `this`（S6，历史记录未修，`endpoint.hpp:120-140`）。

**所有权/借用表**（② 维口径纠正）：

| 对象 | 拥有 | 借用 | 生命周期契约 |
|---|---|---|---|
| `Registry` | 全部 `Metric`（`unique_ptr`，注册后指针稳定） | — | 必须活过所有 `Metric&` 引用 |
| `Family` | children（`unique_ptr`）、标签元数据 | 父 `Metric*` | 随根 `Metric` 析构 |
| `Counter/Gauge/Histogram`（子序列） | — | `Family*`、`label_values` 拷贝 | 不得比根对象活得久 |
| `LabelView` | — | 调用方标签数组 | 仅调用期间有效 |
| `PrometheusEndpoint` | `Exporter` | `Registry&` | registry 必须活过 endpoint |

## 2. objdump（`g++ -O3 -DNDEBUG`，`objdump -d --demangle`）

| 符号 | 指令数 | `lock` 前缀 | 说明 |
|---|--:|--:|---|
| `Counter::Inc()` | **9** | **1** | 单条 `fetch_add` + 溢出判断（本轮 328026e 去 CAS 循环） |
| `Counter::Add(uint64)` | **37** | **1** | 含 `EnsureSeries` 分支；热路径 1 条 `lock` |
| `Registry::RenderTo(std::string&)` | **60** | 0 | 导出主循环（含 `reserve`/`clear`） |
| `.text` | 80,967 B（整对象 81,327 B） | — | `src/metrics/metrics.cpp` 单编译单元 |

- **未做前后对比**：优化前 CAS 版本未留反汇编（`git show 328026e^:src/metrics/metrics.cpp` 可复现，但本轮未跑）——如实标「只有后值」。

## 3. L1 / L2（1e6 与 5 轮 CV）

- **L1 回归**：`tests/metrics/test_metrics_b4.cpp` → `checks=29 failures=0`（0.06 s）；`test_metrics_met9.cpp` → `checks=35 failures=0`。
- **L2 counter inc 1e6**：5 轮独立进程（每轮 5×1e7 次，`taskset -c 2`）：

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | CV |
|---|--:|--:|--:|--:|--:|--:|--:|
| ns/inc | 1.4020 | 1.3501 | 1.4274 | 1.3748 | 1.3645 | **1.3748** | **2.2%** |

吞吐 **728 Mops/s**（单线程）；优化前历史值 **1.727 ns/op**（`module/metrics.md §3`，非本轮同机）→ **1.26×**。
8 线程 1e6（b4）：**183.22 Mops/s**，终值精确 1,000,000。

## 4. L3（10 万固定种子）

`test_metrics_met9.cpp:TestRandom100k`：seed **`0x9E75C0DE2026`**，`lognormal(2.0,1.1)` **100,000** 样本；
批量 vs 逐条桶计数**逐位相等**、`Count=100000`、23 桶、`Sum` 相对误差 <1e-12；同种子重跑桶快照逐位相同。

## 5. L4（4 场景）

| 场景 | 断言 | 结果 |
|---|---|---|
| HTTP 文本暴露 | `# HELP`/`# TYPE`/`_bucket{le="0.005"}`/`_count 2`/counter 值 | ✅ |
| 1000 序列高基数 | `SeriesCount=1000`，渲染行数 1002 | ✅ |
| Registry 重启 | 新对象从 0 开始，旧值不泄漏 | ✅ |
| 8 写线程 1e6 + 4 线程并发 Render | 终值 1,000,000，渲染 14,068–15,099 次非空 | ✅ |

## 6. L5（混合：多线程 inc + 导出并发）

- 4 线程 × `ObserveBatch`（100/块）共 **1,000,000** + 1 抓取线程并发 `Render`：`count=1000000`，桶累计末项 == Count，scrapes 1,201–1,238，0 错误。
- 8 线程 × 125k `Inc` 同时 4 线程 `Render`：终值精确 1e6，`renders>0`，无崩溃/无脏读断言失败。

## 7. L6 变异

| 步骤 | 操作 | 输出 |
|---|---|---|
| 改坏 | `Counter::Inc()` 的 `m_value.fetch_add(1, relaxed)` → `m_value.load(relaxed)` | — |
| 红 | 编译 `test_metrics_b4` 并运行 | **`checks=29 failures=8`**（8 条终值/精确计数断言失败） |
| 还原 | `git checkout -- src/metrics/metrics.cpp`，`grep -c MUTATION` = 0 | **`checks=29 failures=0`** |

## 8. 18 类对照前 5 类 + 物理下限

| # | 类 | metrics 入口 | 实测 | 物理下限（推导） |
|---|---|---|---|---|
| 1 | 计数自增 | `Counter::Inc` | 1.37 ns/inc，9 指令 | **1×`lock xadd`**；不可再少（无锁计数器下限） |
| 2 | 直方图观测 | `Histogram::Observe` | 5.2–5.7 ns/条 | ≥1×二分（`log2(23)≈5` 次比较）+ 3×RMW（桶/Sum/Count） |
| 3 | 批量观测 | `Histogram::ObserveBatch` | 3.9–4.2 ns/条（64/块，1.36–1.42×） | ≥1×二分/条 + ≤(桶数+2)×RMW/批 |
| 4 | 标签序列取用 | `With({...})` | 首取 = map 查找 + 构造；命中仅 `std::map` O(log n) | ≥1 次 O(log n) 查找（引用稳定要求容器） |
| 5 | 全量导出 | `RenderTo` | 53.8–54.3 ns/序列，1,160–1,172 MB/s，稳态 0 分配 | ≥输出字节/内存带宽；2000 序列 126,010 B → 下限 ~0.11 µs（实测 108 µs，格式化主导） |

**未给指令数的类**：18 类中 6–18（端点路由、HTTP 解析、转义、分位数、注册表锁、生命周期等）本轮未做，不编造。

## 9. ⑮ 2 库 × 5 维——**未达成（E 类：无外网）**

- 尝试：`curl https://goproxy.cn|goproxy.io|proxy.golang.org` 全部 **000**；`GOMODCACHE`（`/home/ubunturoot/go/pkg/mod`）只有 davecgh/decred/ethereum/fatih/pion 等，**无 `prometheus/client_golang`、无 OTel C++**。
- 因此**没有**任何「vs 真库」的 5 维比值可报；不用自写影子实现冒充 `client_golang`/OTel。
- 可用替代（若有网/有预置缓存）：用 `github.com/ethereum/go-ethereum/metrics`（GOMODCACHE 内已有源码）作第 2 库 + Go 侧 `testing.Benchmark` 同机对照。

## 10. 结论

- ⑤ 部分达成：架构 4+自检 6、objdump 3 符号、L1–L6 全有数字、18 类前 5；**缺**：objdump 前后对比、18 类后 13、⑮ 真库 5 维、⑥ 真 PMU（无权限）。
- 本轮代码改动 3 项均带变异/对拍证据：`328026e`（无锁 inc）、`27472cc`（批量观测）、`6e17ea6`（零分配导出）。
