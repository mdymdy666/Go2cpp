# bufio 三件套①证据（⑤，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，代码 HEAD `4446033`（阶段④两项提交后）。
> 独立构建 `.build-buf9`（Release，`GO2CPP_BUILD_TESTS=ON`，g++ 13.3.0）；`taskset -c 2`；loadavg 1.2–3.1。
> 基准源码：`bench/bufio/bench_bufio_paths.cpp`（objdump/cachegrind 入口）、
> `bench/bufio/bench_bufio_industry.cpp`（ours/glibc）、`bench/bufio/bench_bufio_industry.go`（Go 1.27.1）。
> 复跑：见 `docs/reports/t3/module/bufio.md §11`。

## 1. 架构 4 层 + 依赖方向（①）

```
L4 调用方        http / log / rpc / 配置解析（按行/按块消费）
                 │ 只依赖 public API（Reader/Writer/Scanner）
L3 装饰器层      Reader<ReaderT>  Writer<WriterT>  Scanner<ReaderT>  BufferPool
                 │ 组合：Reader+Writer 可互相嵌套；Scanner 复用 Reader；Pool 旁支
L2 契约层        streams::ReadResult/WriteResult  ByteSpan  Result<T>  ErrorPtr
                 │ 依赖 go2cpp/streams.hpp、go2cpp/error.hpp（不反向）
L1 数据源/汇      fd / pipe / socket / 内存桩（测试 MemorySource/MemorySink）
```

**依赖方向**：L4→L3→L2→L1，单向；`bufio` 不反向依赖 http/log/rpc；`BufferPool` 只被 L3 引用，属旁支。
**扩展点 5 处**：`ReaderT`/`WriterT` 模板（换数据源 0 处源码改动）、`Scanner::SplitFunc`、
`BatchConfig`（策略/批大小/水位/间隔）、缓冲尺寸构造、`WriteBatch` SFINAE（可选批量下沉）。

## 2. 架构自检 6 项（②③）

| # | 检查项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 分层是否清晰 | ✅ 4 层，无跨层直调 | 上图；`reader.hpp:204`、`writer.hpp:156`、`scanner.hpp:110` |
| 2 | 依赖是否单向 | ✅ 只依赖 streams/error/platform | `reader.hpp:80-82`、`writer.hpp:80-84`；无反向 include |
| 3 | 所有权/生命周期 | ✅ source/dest **借用**（不拥有）；缓冲 **拥有**（或池借用）；视图 **借用**缓冲 | `reader.hpp:750`、`writer.hpp:657`；`BufferPool` 必须比 Reader/Writer 活得久（`buffer_pool.hpp` 文件头） |
| 4 | 热路径拷贝次数 | ✅ 量化：Read 快路径 0、缓冲路径 1 memcpy；Peek/ReadLinesView 0；ReadLine 1 分配+1 append；Writer 1 拷入+1 写出 | `reader.hpp:250-256/274/606`、`reader.hpp` 批量行、`writer.hpp:203-267` |
| 5 | 失效边界是否写死 | ✅ 视图在下一次读操作后失效（同 Peek/ReadSlice）；`m_err` 粘性；Writer 析构不 flush | `reader.hpp` ReadLinesView @warning；`writer.hpp:176-180` 语义保留 |
| 6 | 扩展点计数 | ✅ 5 处（见 §1），新增数据源/汇 0 处源码改动 | 模板 + SFINAE + SplitFunc + BatchConfig + 尺寸构造 |

## 3. objdump 指令数（⑤，当前 HEAD）

命令：`objdump -d --no-show-raw-insn --disassemble=<fn> /tmp/bufio_ev/bench_paths | grep -cE '^ +[0-9a-f]+:'`
（noinline 入口，含内联的 fill/分支；只统计当前 HEAD 一组，无有效前后对比 → ⑤ 记 ✅ 仅「有当前数」）。

| 路径 | 入口 | 指令数 | 每次工作量 |
|---|---|---|---|
| Read 512 B | `bufio_read_path` | **500** | 512 B/次 → 0.98 Ir/B |
| Peek 512 B | `bufio_peek_path` | **449** | 512 B/次（不消费） |
| ReadLinesView×64 | `bufio_lines_path` | **823** | 64 行/次 → **12.9 Ir/行** |

## 4. cachegrind（⑥，替代 PMU）

`valgrind --tool=cachegrind --cache-sim=yes --branch-sim=no`（valgrind 3.22.0；WSL2 `perf_event_paranoid=2`，无 CAP_PERFMON）。

| 路径 | 轮数 | Ir/op | Dr/op | D1 miss/op | LLd miss/op |
|---|--:|--:|--:|--:|--:|
| Read 512 B | 200,000 | **136.4** | 87.8 | 1.60 | 0.55 |
| ReadLinesView | 100,000 行 | **159.0** | 83.7 | 1.70 | 0.61 |

## 5. L1–L6（⑧–⑬）

| 项 | 命令/证据 | 结果 |
|---|---|---|
| L1 | `./.build-buf9/go2cpp_bufio_test` | **checks=252,861 failures=0**，1.41 s |
| L2 1e6 | `test_bufio.cpp:2312` B3-1 | 1e6 行写 + 1e6 行读，checksum 一致 |
| L3 10 万固定种子 | `test_bufio.cpp:2366`，seed `20261127` | 100,000 轮，mismatches=0 |
| L4 ≥3 场景 | 配置/HTTP/日志/10 万行/分块/慢 sink | 6 场景全绿 |
| L5 混合 | `test_bufio.cpp:2402` | 慢读 1 B + 断连 500 B + 部分写 1000 B + 4 线程全绿 |
| L6 变异 | `ReadLinesView` 不剥 CRLF 的 `\r` | **红 3 条**（`test_bufio.cpp:2548-2550`）→ 还原 → **绿 252,861/0** |

## 6. 18 类前 5（⑦，本项目路径分类）

| # | 类别 | 规模 | 实测（5 轮中位） | 物理下限/对照 |
|---|---|---|---|---|
| 1 | 顺序块读（Read 1 MiB） | 2 GiB/轮 | **18,839.6 MiB/s**（CV≈2.0%） | 内存 memcpy 带宽下限，已接近 |
| 2 | 逐行读（ReadLine） | 1e6 行/16 MB | **18.62 ns/行（819.3 MiB/s）** | glibc getline 6.28 ns/行 → 下限≈6 ns |
| 3 | 批量行（ReadLinesView×64） | 1e6 行/16 MB | **13.70 ns/行（1,113.5 MiB/s）** | 同上；仍 2.18× glibc |
| 4 | 大块直读（1 MiB 单次） | 对照场景 | **10,942.7 MiB/s** | 低于 1 MiB 分块，说明快路径受缓存/调用开销影响 |
| 5 | 部分写/短写（≤512 B/次） | 256 KiB | 162 次短写、平均 410.4 B/次、66490 B 全部落地 | 无丢失；短写循环下限=1 次系统调用/段 |

## 7. ≥2 库 × 5 维（⑮，Go bufio + glibc getline；Rust 缺工具链）

> `rustc`/`cargo` 未安装（`command -v rustc` 空），WSL 内 GitHub DNS 被劫持无法装；以
> **glibc stdio `getline`** 作第二库替代 Rust `BufReader`，不是「Rust 已对照」。
> 同一进程/同一份 1e6 行×16 B 数据、同窗口 5 轮；比值 = ours / 对照（时间，越小越快）。

| 维度 | ours ReadLine | ours ReadLinesView | Go bufio | glibc getline | 比值 vs Go | 比值 vs glibc |
|---|--:|--:|--:|--:|--:|--:|
| 吞吐 MiB/s | 819.3 | **1,113.5** | 629.1 | **2,430.7** | 0.77× / 0.57× | 2.96× / 2.18× |
| ns/行 | 18.62 | **13.70** | 24.25 | **6.28** | 0.77× / 0.57× | 2.96× / 2.18× |
| 5 轮 CV | 2.85% | 3.17% | 3.16% | 3.31% | 均 <5% | 均 <5% |
| 底层读次数/1e6 行 | 246 | 246 | 246 | 1,955 | 1.0× | 0.13×（64 KiB vs 8 KiB） |
| 峰值 RSS KiB | 35,060 | 35,072 | 34,304 | 19,328 | 1.02× | 1.81×（含 16 MB 源串） |

**判定（如实）**：vs Go 两条路径都 **≤1.1× 达标**（0.77×/0.57×）；vs glibc **不达标**（2.96×/2.18×）。
故 ⑮ 只能记 🟡：2 库×5 维已齐、Go 维度过线，glibc 维度超线且 Rust 未实测。
根因：`ReadLine` 每行一次 `std::string` 分配（1e6 次 malloc）；`ReadLinesView` 虽零拷贝，但每行一次
`memchr` + `ByteSpan` 构造/vector 写入（cachegrind 159 Ir/行），glibc 在 libc 内用更紧的循环摊掉调用开销。
下一步（未做）：①`ReadLinesView` 批量 `memchr` 后一次填 vector（预算内未实施）；②Rust 真库对照需装工具链。
