# encoding 差距矩阵（阶段 2 + 阶段 3 二次滚动）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `2c6b4f9`，分支 `feat/isolated`。口径：**读代码 + 跑产物**，
> 不拿旧报告当证据。输入：`docs/reports/t3/three-piece-why-worst8-2026-11-29.md` §4（缺口 8.5）、
> `docs/reports/t3/module/encoding.md`（2026-11-18 @`f558473`）、`docs/research/encoding-industry.md`。
> 工作量：S ≤半天 / M ≈1 天 / L >1 天。

## 0. 二次滚动：先修盘点/报告的误判与过时（阶段 3）

| # | 盘点/报告说法 | 代码事实（file:line @`2c6b4f9`） | 修正 |
|---|---|---|---|
| 1 | ⑤「encoding 无当前 HEAD objdump」 | `docs/reports/` 下无 encoding 汇编归档；`src/encoding/base64.cpp` 已含 SIMD 前无对照 | 成立；本轮编新/旧两版 `-fno-inline` 数指令 |
| 2 | ⑤「汇编/工具/18 类最差」 | 旧报告只给 MiB/s，无指令数、无 18 类 | 成立；本轮补 objdump + 18 类前 5 + 物理下限 |
| 3 | ⑬「src 只读，无可变异」 | 旧报告是审查期（`module/encoding.md:6`「src/include 只读」）；本轮已授权 | 本轮真变异：改坏 SIMD `pshufb` 掩码 → 测试红 → 还原绿 |
| 4 | ⑭「bench 有 CV」 | `tests/bench/bench_encoding.cpp` 已注册为 `go2cpp_bench_encoding`（`cmake/Go2CppTests.cmake` C43 段），但**不注册 ctest**；`c43-bench-runs-2026-11-27.md:12-14` 有 5 轮 CV 2.83–3.32% | 成立但只覆盖 32B 小负载；本轮新增 SIMD 基准（5 轮 + 大缓冲 MiB/s + 同窗口 OpenSSL 对照） |
| 5 | ⑮「2 库对照缺失」 | 旧报告 §4 只有自测 MiB/s，无第二实现 | 本轮 Go 1.27.1 + OpenSSL 3.0.13 真跑 5 维；simdjson/Rust 源码不可得（见 industry §3），如实标 🟡 |
| 6 | ⑫「L5 混合」 | `test_stress.cpp` 的 B3-4 已是「4 MiB + 慢块 + 非法输入 + 4 线程」 | 成立，已有；本轮补 `DecodeTo` 混合断言并给出复跑命令 |
| 7 | ⑨ L2「1e6 编解码」 | `test_stress.cpp` B3-1 正是 1e6 次 base64/hex 编+解（实测 0.065 s、mismatches=0） | 成立；数字本轮复跑 |
| 8 | ⑩ L3「10 万固定种子」 | `test_stress.cpp` B3-2 = 100,000 次固定种子随机往返 | 成立；seed 与 mismatches 记录在报告 |
| 9 | ④ 扩展点「2 处」 | 新增编码 = 构造实例 + 暴露常量（`base64.hpp:225-239`）；新增输出形态（零拷贝）= 1 个方法 | 成立；本轮新增 1 个 API 不增加字母表扩展点 |
| 10 | ⑥「WSL2 无 perf」 | `/usr/bin/perf` 存在但 `perf_event_paranoid` 受限；valgrind 未验证 | 本轮不做 PMU IPC，记 ❌（不粉饰） |

## 1. 十五项 × 现状 × 差距 × 本轮动作（读代码得出）

| # | 项 | 现状（file:line @`2c6b4f9`） | 差距 | 本轮动作 | 量 |
|---|---|---|---|---|---|
| ① | 分层图 | `encoding` 内 base64/hex/binary/csv 四子模块互不依赖，只依赖 `error/legacy`（`base64.cpp:83`、`hex.cpp`、`binary.cpp`、`csv.cpp` 的 include 均为 error + 自身头） | 无图 | 报告 §9.1 画两层图（encoding 子模块 → error） | S |
| ② | 所有权/生命周期 | `Base64Encoding` 持 `string_view m_alphabet`（非拥有，`base64.hpp:210`）；scratch 是 `thread_local std::string*`（`base64.cpp:470`）；`DecodeTo` 不持有调用方缓冲 | 无表 | 报告 §9.2 所有权表 + 有效期契约 | S |
| ③ | 热路径拷贝次数 | Encode：1 次 `resize` + 逐 quantum 写；Decode：scratch 写 1 次 + `dst.append` 1 次；DecodeTo：**1 次**（直接写调用方缓冲） | 无量化 | 报告 §9.3 计数（Encode 1 / Decode 2 / DecodeTo 1） | S |
| ④ | 扩展点 | 新编码 2 处；新输出形态 1 处（新方法） | 可接受 | 不新增必改点 | — |
| ⑤ | objdump 前后 | 0（无归档） | 无指令数 | 新/旧 `Encode`/`Decode` 指令数对照（`-fno-inline`） | M |
| ⑥ | perf/cachegrind | 无 | 无 Ir/IPC | 本轮不做（WSL2 PMU 受限），记 ❌ | — |
| ⑦ | 18 类 + 物理下限 | 0 | 无对照 | 报告 §9.4 前 5 类（SIMD/查表/分支消除/对齐/指令级并行）+ 编码/解码物理下限 | M |
| ⑧ | L1 API 覆盖 | 旧矩阵 61/61；新增 `DecodeTo` 未测 | 新 API 无断言 | `test_base64.cpp` 新增 4 编码 ×（正常/容量不足/非法输入）+ 边界尺寸 | S |
| ⑨ | L2 ≥1e6 | B3-1 = 1e6 次编+解 | 已有 | 复跑记录 ops/s | S |
| ⑩ | L3 ≥10 万固定种子 | B3-2 = 100,000 次固定种子往返 | 已有 | 复跑记录 mismatches | S |
| ⑪ | L4 ≥3 场景 | `test_scenarios.cpp` 6 场景（JWT/CSV/varint 等） | 已有 | 引用 + 复跑 | S |
| ⑫ | L5 混合 | B3-4 = 4 MiB + 慢块 + 非法输入 + 4 线程 | 已有 | 复用并补 DecodeTo 断言 | S |
| ⑬ | L6 变异 | 未做 | 无红→绿 | 改坏 SIMD `shuf` 一项 → 红 → 还原绿 | S |
| ⑭ | CV + 同窗口 A/B | 旧 bench 5 轮 CV 2.83%（32B） | 无大负载、无同窗口对照 | 新 bench：5 轮中位/CV + 16 MiB MiB/s + 同进程 OpenSSL | M |
| ⑮ | 2 库 ×5 维 + ≤1.1× | 无 | 无同类库 | Go 1.27.1（真跑）+ OpenSSL 3.0.13（真库）5 维；simdjson/Rust 源码不可得标 🟡 | L |

## 2. 缺口 8.5 的构成与本轮覆盖

- 旧账 8.5 = ①1 + ②0.5 + ③1 + ⑤1 + ⑥1 + ⑦1 + ⑬1 + ⑭0.5 + ⑮1（⑨/⑩/⑫ 旧报告 ✅）。
- 本轮目标：① ② ③ ⑤ ⑦ ⑬ ⑭ ✅；⑧ 新 API 覆盖 ✅；⑮ 做到 Go+OpenSSL 真跑并给比值，simdjson/Rust 不可得标 🟡；⑥ 不做（记 ❌）。
- **不做**：全量主库构建（公共头改动只影响 encoding 目标 + 直编测试）；Windows 侧复跑；perf IPC；simdjson/Rust 源码取证（外网不可达）。

## 3. 本轮 commit 计划（一项一 commit，指名文件）

1. `docs(encoding): industry research and fifteen-item gap matrix`（两份 `encoding-*.md`）
2. `feat(encoding): SSSE3 base64 encoder and batched decoder`（`include/go2cpp/encoding/base64.hpp` + `src/encoding/base64.cpp`）
3. `feat(encoding): zero-copy DecodeTo API`（同上，与 2 合并为一次重构，commit 仍指名文件）
4. `test(encoding): DecodeTo and SIMD boundary assertions`（`tests/encoding/test_base64.cpp`）
5. `bench(encoding): SIMD/zero-copy bench vs OpenSSL`（`bench/encoding/bench_base64_simd.cpp`）
6. `docs(encoding): refresh module report and matrix row after reroll`
