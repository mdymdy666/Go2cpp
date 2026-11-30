# bufio 差距矩阵（阶段②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，
> HEAD `2e06105`（阶段①提交后）。基线：`docs/reports/t3/three-piece-why-rest24-2026-11-29.md:80`
> （bufio 6.5/9，`1❌2🟡3🟡5🟡6❌7❌10🟡14🟡15❌`）。
> 读法：只读 `include/go2cpp/bufio/**`、`src/bufio/**`、`tests/bufio/**`、`module/bufio.md`、`asm*`；
> 行号为当前 HEAD；判定口径同 `three-piece-audit-2026-11-29.md §1`（A 没做/B 证据不足/C 超线/D 口径/E 环境）。

## 1. 逐维矩阵（15 维）

| # | 维度 | 判定 | 证据（file:line / 命令+数字） | 根因 | 本轮动作 |
|---|---|---|---|---|---|
| ① | 分层图+依赖方向 | ❌ | `docs/modules/bufio.md` 不存在；`module/bufio.md` 无分层节；全仓无 bufio 依赖图 | A：从未画 | ⑤ 补 4 层图（应用→Reader/Writer/Scanner→底层 streams→OS fd；池/批量旁支） |
| ② | 所有权/生命周期 | 🟡 | `reader.hpp:750` source 非拥有、`m_buffer` 拥有；`writer.hpp:176-180` 析构**不** flush；`reset` 丢弃未刷数据 `writer.hpp:477-487`；无契约表 | D：把生命周期当所有权 | ⑤ 补 8 行所有权表（谁拥有/借用/失效点） |
| ③ | 热路径拷贝次数 | 🟡 | `Read` 快路径 0 拷贝（`reader.hpp:250-256`）、缓冲路径 1 次 `memcpy`（`:274`）、`Peek` 0 拷贝（`:606`）、`ReadLine` 每行 ≥1 次分配 + 1 次 `append`（`:418-441`）；无量化表 | B：未量化 | ④ 新增批量行 API 并给 4 路径计数表（⑤） |
| ④ | 扩展点计数 | 🟡 | `ReaderT`/`WriterT` 模板（`reader.hpp:204`、`writer.hpp:156`）、`Scanner` 的 `SplitFunc`（`scanner.hpp:110`）、`BatchConfig`（`batch.hpp:82`）、缓冲尺寸构造（`:210/:165`）、可选 `WriteBatch` SFINAE（`writer.hpp:106`）= **5 处**；无账 | B：缺计数账 | ⑤ 写 5 行表 + 「换后端 0 处源码改动」 |
| ⑤ | objdump 指令数 | ❌ | `docs/reports/t3/asm-bufio.md` **不存在**（`ls` 无此文件）；全仓 `objdump` × bufio 0 命中；rest24 记「11-07 旧档」不成立 | A：从未做 | ⑤ 对 Read/Peek 路径各出前/后指令数 |
| ⑥ | perf/IPC/cachegrind | 🟡 | `perf_event_paranoid=2`、无 `CAP_PERFMON`（`module/bufio.md:181` 已记）；`valgrind 3.22.0` 可用 → cachegrind 兜底 | E：无 PMU | ⑤ cachegrind 记录 Read/Peek 的 Ir/Dr/Dw |
| ⑦ | 18 类对照+物理下限 | ❌ | 全仓「18 类」0 命中；`module/bufio.md` 无对照表 | A：从未做 | ⑤ 前 5 类（顺序读/随机读/逐行/逐字节/批量）实测 + 下限 |
| ⑧ | L1 测试量 | ✅ | `go2cpp_bufio_test` **252,801 checks / 0 failures / 1.34 s**（`module/bufio.md` B3 节） | — | 复跑记录 |
| ⑨ | L2 1e6 | ✅ | 1e6 行写 + 1e6 行读、逐行校验（`tests/bufio/test_bufio.cpp:2312`） | — | 复跑 |
| ⑩ | L3 10 万固定种子 | ✅ | 10 万组固定种子 `20261127`、随机源分块 1–97 B / Reader 缓冲 1–64 B（`test_bufio.cpp:2366`） | — | 复跑；rest24「无种子」为旧结论 |
| ⑪ | L4 ≥3 场景 | ✅ | 6 场景：配置/HTTP/日志/10 万行/分块传输/慢 sink（`test_bufio.cpp` Scenario*） | — | — |
| ⑫ | L5 混合 | ✅ | 慢消费者 1 B + 断连 500 B + 部分写失败 1000 B + 4 线程（`test_bufio.cpp:2402`） | — | — |
| ⑬ | L6 变异 | 🟡 | 已有 1 条：`writer.hpp:232` Flush 短写循环忽略 count → 红 4 条 → 还原绿（`module/bufio.md` B3 节）；新 API 无变异 | B：覆盖不足 | ④ 对 `ReadLinesView` 做变异（红→绿） |
| ⑭ | 5 轮 CV+同窗口 | ✅ | batch-128 **6.07 Mmsg/s、5 轮、CV 3.55%**（`c-phase-gap-matrix.md:14`，C4.1 2026-11-27）；内嵌 20,492 MiB/s（5 轮中位） | — | 本轮同窗口复测新 API |
| ⑮ | ≥2 库×5 维 | ❌ | 无 Go/Rust 对照产物；`valgrind` 有、`rustc` **未安装**（`command -v rustc` 空） | A：从未做 | ⑤ Go bufio + glibc stdio（Rust 替代）各 5 维 |

## 2. 缺口聚类（A/B/C/D/E）

| 类型 | 维度 | 数量 | 本轮可消 |
|---|---|---|---|
| A 完全没做 | ①⑤⑦⑮ | 4 | ①⑤⑦ 本轮补；⑮ 用 Go + glibc stdio（Rust 缺工具链，如实记录） |
| B 证据不足 | ③④⑬ | 3 | ④③ 补表；⑬ 补新 API 变异 |
| D 口径偏差 | ② | 1 | ⑤ 补所有权表后消 |
| E 环境 | ⑥ | 1 | PMU 无权限；cachegrind 给 Ir/Dr/Dw |
| 已达标 | ⑧⑨⑩⑪⑫⑭ | 6 | 无需动作（复跑即可） |

## 3. 本轮范围与验收（阶段 1–4 + ⑤部分）

- **做**：①`bufio-industry.md`（已提交 `2e06105`）②本文件 ③`bufio-roll2.md` ④批量行 API + 缓冲池
  ⑤objdump（Read/Peek）+ cachegrind + 18 类前 5 + L1/L2 复跑 + 2 库×5 维 + 变异。
- **不做**：⑥ 真 PMU（E：`perf_event_paranoid=2`）；⑮ 真 Rust（无 `rustc`/`cargo`，且 WSL 内 GitHub DNS 被劫持；
  以 glibc `getline`/`fread` 为第二库，并在报告注明替代关系）；链式 IOBuf 改造（见 industry §4）。
- **验收**：`go2cpp_bufio_test` failures=0 且 checks ≥ 252,801；新增 API 测试全绿；`ReadLinesView` 变异红→还原绿；
  objdump 两组指令数；5 维对照表两库齐全。

## 4. 判定修正（相对 rest24）

1. ⑩ 不是 🟡：B3 已有固定种子 10 万组（`test_bufio.cpp:2366`）→ ✅。
2. ⑬ 不是 ❌：B3 已有 1 条变异（`module/bufio.md` B3 表）→ 🟡（覆盖不足）。
3. ⑤ 不是「旧档」：`asm-bufio.md` 根本不存在 → ❌ A（比 rest24 更差，不是更轻）。
4. ⑭ 有 5 轮 CV（3.55%），但缺与 Go 的同窗口 A/B → 判 ✅ 维持，⑤ 补同窗口。
