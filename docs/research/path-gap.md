# path 差距矩阵（阶段 2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，写作 HEAD `db38983`。
> 口径：**读代码 + 跑当前 HEAD 测试**，不拿旧报告当证据。输入：`three-piece-why-rest24-2026-11-29.md` §4（path 缺口 7.5/9）、
> `docs/reports/t3/module/path.md`、`docs/research/path-industry.md`。工作量：S ≤半天 / M ≈1 天 / L >1 天。

## 1. 十五维逐项（现状 → 差距 → 最小实现）

| # | 维度 | 现状（file:line） | 判定 | 差距 | 本轮最小实现 | 量 |
|---|---|---|---|---|---|---|
| ① | 分层图/依赖 | `path.cpp` 只依赖 `path.hpp`+`match_impl.hpp`；`filepath.cpp` 只依赖 libc；无图无方向表 | ❌ | `docs/modules/` 无 path 文档；报告只有文字 | 在 `path.md` 新增「分层与依赖方向」图（path 词法层→Filepath 平台层→调用方；反向零依赖） | S |
| ② | 所有权/借用 | `LazyBuffer` 的 `string_view` 引用 `Clean` 入参（`path.cpp:67-105`）；`WalkFn` 同步调用不逃逸（`filepath.cpp:508`）；全模块无全局可变状态 | 🟡 | 只有生命周期审计，无所有权/借用契约表 | 补 6 行表：入参视图/返回 `std::string` 所有权/回调借用/线程安全 | S |
| ③ | 拷贝次数 | `Clean`：物化时拷**整串**（`path.cpp:83`）+ 结果串 = 2；`Join`：拼接串+物化+结果 = 3；`Match` 0 | ❌ | 从未量化，且 `Clean` 多拷尾部（Go 只拷前缀） | 栈缓冲改造 + `operator new` 计数探针（见阶段 4），目标 Clean 0 中间/Join 0 中间 | S |
| ④ | 扩展点 | 纯词法函数 4–5 处；新增平台 15+ `#ifdef`（`filepath.cpp` 20+ 分支）；FS 后端无抽象 | 🟡 | 平台/FS 扩展 >5 处，是移植型取舍 | 文档写清「词法层 1 处、平台层 5+ 处」并给判定线 | S |
| ⑤ | objdump | 无 `asm-path`；`path.md` 无任何指令数 | 🟡 | 旧档（11-07）都没有 path 专属前后对比 | 当前 HEAD 对 `Join/Clean/Match` 取 `objdump -d` 函数符号内指令数，改造前后各一组 | S |
| ⑥ | perf/IPC | `/proc/sys/kernel/perf_event_paranoid=2`、无 sudo；`valgrind` 可用 | ❌ | 无 PMU 即放弃，未用 cachegrind 兜底 | `valgrind --tool=cachegrind` 取 Ir/D1/LL，标注「模拟、非 PMU」 | S |
| ⑦ | 18 类+物理下限 | 全项目无「18 类」交付物 | ❌ | 未建立路径工作负载分类与下限 | 建 18 类表（纯扫描/复制/归一/通配/卷名/清单/回调…）+ 前 5 类实测 | L |
| ⑧ | L1 单测 | `.build-path9/go2cpp_path_test` `all checks passed`；`path_cross` 34 checks 0 failures | ✅ | 无失败；报告未写总 checks 数 | 记录两目标输出；补 `ctest -R path` | S |
| ⑨ | L2 1e6 | 内置 1e6 次吞吐（`test_path.cpp:596`），无延迟分位 | ❌ | 没有 1e6 次 Join 的 p50/p99 | bench/path 加 1e6 Join 延迟分位（ns/op，p50/p99） | S |
| ⑩ | L3 10 万固定种子 | 20 万随机 `Clean` 属性 + 1 万 Go 对拍（`test_path.cpp:382` Rng 有 seed） | 🟡 | 有规模，但 report 未写固定种子值；非「10 万步状态机」 | bench 记录 seed + 10 万步 Join/Clean 序列，校验不变量 | S |
| ⑪ | L4 ≥3 场景 | 构建路径/zip-slip/跨平台 3 场景（`test_path.cpp:772-905`，B 阶段） | ✅ | 已有 3 场景，缺报告行号 | `path.md` 更新行号与判定 | S |
| ⑫ | L5 混合 | `TestMixedPathPipeline` 3 生产者+慢消费者，仅 410 条 | 🟡 | 强度低（410 条、无随机） | bench/path 加 1 万条混合流水线（Join/Clean/Match + 非法模式） | S |
| ⑬ | L6 变异 | 历史 2 次（`IsLocal` 收窄、`MatchChecked` 不报错） | 🟡 | 本轮未在当前 HEAD 重放 | 栈缓冲改造点做 1 次新变异（红→还原绿） | S |
| ⑭ | CV+同窗口 | 2026-11-27 `c42-bench-runs` Join/Clean/Match CV 3.66/3.88/4.65%（n=5，load1 1.22 非空载） | 🟡 | 报告仍写 35–40%；无同窗口 Boost/Go 对照 | 当前 HEAD 5 轮 + Boost/Go 同窗口交替，报中位/CV | M |
| ⑮ | 2 库×5 维 | 无 bench/path，无对照 | ❌ | 只有 std::filesystem 语句（未测） | bench/path：Boost.Filesystem + Go `filepath` 各 5 维（Join/Clean/Match/ToSlash/IsAbs） | M |

## 2. 二次滚动：报告/盘点过时项（阶段 3 输入）

| # | 旧说法（file:line） | 当前代码/实测事实 | 修正 |
|---|---|---|---|
| R1 | `path.md:20`「P2 D1 EvalSymlinks 越过根，待修」 | `filepath.cpp:472` 注释与 `:373-379` 已把 `vol_len` 与绝对链接重置绑定；本轮 `path_test` 全绿 | **D1 已修，报告过时**；本轮补回归断言 |
| R2 | `path.md:23`「CV 35–40% 未达标」 | `c42-bench-runs-2026-11-27.md` 实测 CV 3.66/3.88/4.65%（n=5，非空载） | ⑭ 从 ❌ 升 🟡；本轮当前 HEAD 复测后定稿 |
| R3 | `path.md:44`「src/path 未注册主 CMake / 不进 go2cpp_runtime」 | `cmake/Go2CppModules.cmake:362` 已 `add_library(go2cpp_path ...)`；`cmake/Go2CppCoreTests.cmake:107` 注册 3 个测试 | **报告过时**；构建/测试走 `.build-path9` |
| R4 | 盘点 §4「path bench=0」 | 现在仍无 `bench/path/**`，只有测试内置 1e6 计时 | 本轮新建 `bench/path/bench_path.cpp`（独立目标，手动直编） |
| R5 | 盘点 §4「⑤ 无 asm、⑥ 无 perf」 | `objdump`/`valgrind` 均可用；`perf_event_paranoid=2` 只挡 PMU | ⑤⑥ 用 objdump+cachegrind 兜底，报告标注模拟 |
| R6 | 任务建议「Windows 长路径前缀」放进 path | Go 上游在 `os/path_windows.go:100 fixLongPath`，`filepath` 不碰；本项目 `src/os/**` 只读且他人负责 | **不在 path 做**；记为跨模块项（归 os），拒绝造假抽象 |
| R7 | `path.md:132`「Match 无堆分配」 | 算法层确实无分配，但每条 `Match` 重扫模式；`CompiledPattern` 可复用解析结果 | 本轮加预编译 API，原 API 语义不变 |

## 3. 本轮范围与验收（阶段 4–5 部分）

1. **Clean/Join 栈缓冲**：512B 栈输出，物化只拷前缀（对齐 Go `lazybuf`）；`Join` 拼接也走栈。验收：`operator new` 计数 Clean 中间 0、Join 中间 0；行为对拍 1 万条 0 不一致。
2. **Match 预编译**：`CompiledPattern`（字面量/`*.ext` 快路径 + 通用回退），`Match()` 不变。验收：新增 20 条断言 + 1e6 次复用吞吐。
3. **bench/path**：Boost.Filesystem + Go filepath 2 库 × 5 维；5 轮中位/CV ≤1.1×。
4. **证据**：objdump 改造前后指令数；cachegrind Ir/D1/LL；L1–L6 与 18 类前 5 写进 `path.md`。
5. **不做**：Windows 真机（无工具链）、长路径前缀（归 os，R6）、⑦ 全 18 类只做前 5（本轮预算）。
