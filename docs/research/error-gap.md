# error 差距矩阵（阶段 2 + 阶段 3 二次滚动）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `9e7f089`，分支 `feat/isolated`。口径：**读代码**，不拿旧报告当证据。
> 输入：`docs/reports/t3/three-piece-why-worst8-2026-11-29.md` §3（缺口 8.5）、`docs/reports/t3/module/error.md`、
> `docs/research/error-industry.md`。工作量：S ≤半天 / M ≈1 天 / L >1 天。

## 0. 二次滚动：先修盘点/报告的误判与过时（阶段 3）

| # | 盘点/报告说法 | 代码事实（file:line） | 修正 |
|---|---|---|---|
| 1 | C-01 静态析构 P1「未修」（`error.md:30`） | `include/go2cpp/error/error.hpp:792` 已是 leaky singleton：`static auto* const table = new ErrorLocal<DestroyWorkTable>();`，注释 `:786-791` 明说「故意泄漏」；`test_error_p1_regression.cpp` 已覆盖 | **已修，报告过时**；C-01 关闭 |
| 2 | C-02 深 Join 递归 P1（`error.md:31`） | `error.hpp:1003-1038` 显式工作表（`std::vector<const Error*> pending`）迭代；`test_error_deep_join.cpp` 10 万/100 万层 | **已修**；C-02 关闭 |
| 3 | ⑩ L3「10 万深链≠随机」（盘点 `:68`） | `tests/error/test_error_b4.cpp:163` `kSeed=0xB4E7702026`、100,000 随机链形状、628,112 节点、0 失配 | **随机已存在**；10 万深链是旧报告 §4 的口径，b4 才是 L3 主口径 |
| 4 | 任务描述把 ⑫ L5 列为最差 | `test_error_b4.cpp:233` 4 worker×5,000 + reporter 慢格式化 + partial-failure 线程；但只 23 checks | 混合存在、**强度不足**（本轮如实记 🟡，不伪造 ✅） |
| 5 | ⑥「WSL2 无 perf」（`error.md:90`） | `/usr/bin/valgrind` 存在；`perf` 存在但 `perf_event` 受限 | **cachegrind 可做**（本轮做），IPC 仍不可得 → 如实标注 |
| 6 | ②所有权「模板段当表」（盘点 `:60`） | `error_scope.hpp:124-147` 有 `Add` 的所有权注释；`ErrorPtr` 无统一表 | 依然缺表（本轮补报告表），但非「完全无注释」 |
| 7 | ③拷贝「无量化」 | `Wrap` 路径：`MakeError<WrappedError>` 1 次堆分配 + 1 次 `shared_ptr` 构造；`Message()` 每层 1 次 `dynamic_cast`；`UnwrapAll(0)` 每节点 1 次 `vector` 复制（`error.hpp:1089`） | 成立，本轮补计数与优化 |

## 1. 机制 × 现状 × 差距 × 最小实现（读代码得出）

| 机制 | 现状（file:line） | 差距 | 最小实现（本轮） | 量 |
|---|---|---|---|---|
| **结构化上下文/span** | `Error` 仅 `Message()`（`error.hpp:111`）；`Wrap` 只加字符串前缀（`:1160`）；`ErrorScope::Entry.context` 只是收集标签（`error_scope.hpp:113`） | 无 key/value 上下文；无跨层聚合；无格式化开关；工业 anyhow `ContextError`/absl payload 均无对应物 | 新增 `include/go2cpp/error/context.hpp`：`ErrorContext{key,value}`、`ContextError`（`Unwrap` 穿透）、`WithContext`、`ErrorContexts`、`ContextString`；**不改 `Error` 接口** | M |
| **Is/As O(1)** | `As<T>` 每次分配 `vector` + `unordered_set`，根命中也要分配（`error.hpp:1236-1257`）；`IsA` 宏递归字符串比较（`:204-214`） | 常见路径有堆分配；无最坏复杂度说明 | `As<T>` 三段零分配快路径：root→单 cause→Join 首元素，未命中才回退 BFS；补 1e6 基准 + 最坏 O(n) 声明 | S |
| **JoinError 批量展开** | `JoinError::Message` 已迭代（`:1003`）；`CollectDescendants` 每节点复制 `vector<ErrorPtr>` + 地址哈希（`:1069-1097`）；`WrappedError::Message` 每 32 层递归调 `Message()`（`:925`，C-03） | 深链 O(n) 次堆复制；C-03 递归 3,125 层（10 万层） | ① `WrappedError::Message` 尾部改迭代（不递归、不截断）；② `ExpandAll` 对内置 `WrappedError` 单链零复制；③ Join 子树复用 | M |
| **error_scope 跨 fiber 传播** | 基于 `ErrorLocal`（`error_scope.hpp:76`），Fiber 内共享、结束自动抽干（`:292`）；`test_error_scope.cpp:152` 已测 10 Fiber 隔离 | **无父子合并 / 批量聚合 API**；fiber 结果只能手工搬运 | `ErrorScope::Merge(std::vector<Entry>)` + `JoinEntries(entries)`；测试子 fiber `TakeAll` → 父 `Merge`（shared_ptr 跨线程安全） | S |
| **C-04 整数溢出** | `code.hpp:181/216` 无入参校验，`FromWin32Error(INT_MAX)` 有符号溢出 UB | 工业接口不应把 UB 留给调用方 | 范围校验，越界返回 `kUnknown` | S |

## 2. 盘点 10 项逐项落位（本轮范围）

| 项 | 现状 | 本轮动作 |
|---|---|---|
| ① 分层图 | 报告无图 | 报告 §10 画 error/code/registry/local 四层依赖图 |
| ② 所有权 | 仅零散注释 | 报告 §10 补 `ErrorPtr`/`WrappedError`/`ContextError`/`ErrorScope::Entry` 所有权表 |
| ③ 拷贝次数 | 无量化 | 报告 §10 给 Wrap/Join/Unwrap/Context 四次路径计数 |
| ⑤ objdump | 无 | 单 TU 编 bench，`objdump -d` 统计构造/Join/Unwrap 前后指令数 |
| ⑥ cachegrind | 无 | `valgrind --tool=cachegrind` 跑 error 测试，记 Ir / D1 miss |
| ⑦ 18 类 | 0 | 报告 §13 填前 5 类（SIMD/SWAR/分支消除/指令替换/位运算）+ 其余给结构性理由 |
| ⑩ L3 | 已有 b4 随机 | 复跑并记 seed/次数/节点数 |
| ⑬ L6 变异 | 未做 | 改坏 `WithContext` 合并分支 → 测试红 → 还原绿，留 patch+日志 |
| ⑭ CV | 旧 3.0%/2.3%、首轮 15% | 5 轮 + 预热 + 同窗口 A/B（改动前后） |
| ⑮ 2 库×5 维 | 无 | 环境无 rustc/absl 库：用 **同接口参照实现**（anyhow chain / absl payload 结构）+ 工业源码行号对照，5 维表 + 物理下限；如实标「非真库链接」 |

## 3. 本轮 commit 计划（一项一 commit）

1. `feat(error): structured context/span chain`（context.hpp + test_error_context.cpp）
2. `perf(error): zero-alloc fast path for As<T>`（error.hpp + test_error_as_fastpath.cpp）
3. `perf(error): iterative deep-chain flatten + batch expand`（error.hpp + 扩展 deep_join/b4 断言）
4. `feat(error): cross-fiber ErrorScope merge`（error_scope.hpp + test_error_scope 扩展）
5. `fix(error): validate Win32/WinSock code range`（code.hpp + p1_regression 扩展，若时间允许）

## 4. 明确不做 / 物理限制

- **真 Rust anyhow / absl::Status 链接对照**：`which rustc/cargo` 均无、无 `libabsl_status`（仅 time_zone），WSL 到 GitHub 不通；不伪造库名，改源码级 + 参照实现，报告如实标注。
- **perf stat IPC**：WSL2 `perf_event` 受限，用 cachegrind Ir 替代（机器无关）。
- **全量主库构建**：error.hpp 是核心头，本轮只编 `tests/error` 独立工程全部 8 target + 主库 `error` 相关 TU；全量构建时间超预算，列入未做。
