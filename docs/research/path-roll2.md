# path 二次滚动（阶段 3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，HEAD `db38983`。
> 目的：把「盘点/旧报告」与当前代码对齐，只保留**代码能证明**的缺口；每条给 file:line 或命令输出。

## 1. 关闭项（旧报告说缺，实际已有/已修）

| 项 | 旧结论 | 当前证据 | 处置 |
|---|---|---|---|
| D1 EvalSymlinks 越根 | `path.md:20` P2 未修 | `src/path/filepath.cpp:472-476` 绝对链接处 `vol/vol_len` 一起重置；`.build-path9/go2cpp_path_test` 全绿（含 `link/../../..` 族） | 关闭，补 1 条显式回归 |
| 主构建未注册 | `path.md:44`「不进 go2cpp_runtime」 | `cmake/Go2CppModules.cmake:362-364` + `cmake/Go2CppCoreTests.cmake:107-114` | 关闭，报告改口径 |
| L4 真实场景 | 盘点判缺 | `tests/path/test_path.cpp:772-905` 构建/zip-slip/跨平台 3 场景 | 保留 ✅，补行号 |
| CV 35–40% | `path.md:23` | `docs/reports/t3/c42-bench-runs-2026-11-27.md` §1：3.66/3.88/4.65%（n=5） | 降级为「需当前 HEAD 复测」，不直接判 ✅（非空载） |

## 2. 仍然成立的真缺口（本轮动手）

| 缺口 | 代码事实 | 为什么旧证据不算 | 本轮动作 |
|---|---|---|---|
| ③ 拷贝未量化、Clean 多拷尾部 | `path.cpp:83` `m_buffer.assign(m_source.begin(), m_source.end())` 把**整串**拷入；Go `lazybuf.append` 只 `copy(buf, s[:w])`（`path.go:41`） | 报告只写「LazyBuffer 惰性物化」，无分配计数、无前缀/整串对比 | 512B 栈缓冲 + 只拷前缀；`operator new` 计数 |
| ⑨ L2 无 1e6 延迟 | `test_path.cpp:596` 只有 1e6 次吞吐，无分位 | 「1e6 次」≠「1e6 延迟样本」 | bench 加 1e6 次 Join 的 p50/p99 |
| ⑤ 无 asm | `find docs/reports -name "asm-path*"` = 0 | 旧 `asm-*` 是 11-07 其它模块 | 当前 HEAD objdump 取指令数 |
| ⑥ 无 Ir/D1/LL | `perf_event_paranoid=2`，但 `valgrind` 存在 | 把「无 PMU」当成「无任何计数器」 | cachegrind 跑 bench，标注模拟 |
| ⑦ 无 18 类 | 全仓 grep「18 类」只命中审计自身 | 局部下限（Clean 单函数）不能替代分类 | 建 18 类表 + 前 5 类实测 |
| ⑮ 无 2 库×5 维 | `bench/path/` 不存在 | 报告只有 std::filesystem 文字对比，未测 | Boost 1.83 + Go 1.27 同窗口 5 维 |
| ② 无所有权表 | 只有生命周期审计 | 生命周期 ≠ 所有权/借用 | 报告补 6 行表 |

## 3. 口径纠正（不做事，但必须写清）

1. **Windows 长路径前缀不做**：Go 归 `os.fixLongPath`（`/usr/local/go/src/os/path_windows.go:100`），`filepath` 零涉及；本项目 `src/os/**` 只读且由另一 agent 负责。path 层做 `\\?\` 会破坏「纯词法、平台无关」边界，记为跨模块项。
2. **Rust `Path::join` 语义不抄**：右侧绝对路径会替换左侧（`path.rs:1316`）；Go 是拼接后 `Clean`。本项目已有 API 以 Go 为准，预编译 Pattern 只借「解析一次、借用复用」结构。
3. **Boost `lexically_normal` 尾随 `.` 不抄**：`src/path.cpp:256-261` 保留 `a/.`，Go 删除；以 Go 为准。
4. **⑭ 不把 3.66% 直接当达标**：n=5 且 load1 1.22 非空载，本轮必须在当前 HEAD、同一窗口与对照交替后重报。

## 4. 开发顺序（1 项 1 commit）

1. `perf(path): stack-buffer Clean/Join`——先改 `LazyBuffer` 与 `JoinElements`，跑对拍 + 分配计数；
2. `feat(path): compiled Match pattern`——新增 `CompiledPattern`，`Match` 原路径不动；
3. `test/bench(path): 2-library 5-dim + L1–L6`——bench/path + 证据；
4. `docs(path): report`——path.md 8 节增量 + 矩阵仅 path 行。

变异：第 1 项用「物化改回整串拷贝」做红/绿；第 2 项用「后缀快路径去掉分隔符检查」做红/绿。
