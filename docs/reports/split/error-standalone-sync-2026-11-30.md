# error-standalone 同步报告：主仓 error 九阶段改动

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 主仓：`/UserData/CodexWorkSpace/Go2cpp` @ `feat/isolated` / `13385f4`（同步时；复核 `dfaf577`，error 目录仍 `fe3a17e`，≥ `b73272a`）
- 目标：`/UserData/CodexWorkSpace/error-standalone`（非 git）；来源 commit：`5463341` / `876adb5` / `3bc792d` / `fe3a17e`

## 1. 同步内容

| 主仓 | standalone | 处理 |
|---|---|---|
| `error/context.hpp`（新增 295 行） | `include/error/context.hpp` | 整文件；`go2cpp::error`→`g2cerror::error`，`go2cpp.`→`g2cerror.` |
| `WrappedError::Message` 迭代展平 | `include/error/error.hpp` | 删除 32 层截断，单循环，栈深 O(1) |
| `CollectDescendants` 单链快路径 | 同上 | `WrappedError` 只 `Unwrap()`，避免每层 vector 分配 |
| `FindFirstError` / `HasErrorCode` 根命中 | 同上 | 根/起点先判，命中零堆分配；否则预置 children + `reserve` visited |
| `ErrorScope::Merge` / `JoinEntries` | `include/error/error_scope.hpp`（新增） | 精简版：保留 `Entry`/`Add`/`TakeAll`/`Clear`/`Merge`/`JoinEntries`/`Current`/`TryCurrent` |
| 4 个新测试 | `tests/test_error_{context,as_fastpath,deep_expand,scope_merge}.cpp` | include/命名空间归一；CMake `foreach` 注册 |
| `src/error/legacy.cpp` | 无需改动 | 归一后差异仅 1 处注释（10 行 diff） |

**闭包裁剪（如实）**：主仓 `error_scope.hpp` 的自动抽干（`DrainErrorScopeOnFiberExit`/`LoggingUsable`/`LogScopeEntry`）依赖 Fiber trampoline 与 `go2cpp/logging`，本副本不链接这两个库，故未纳入；收集器在普通线程退化为 `thread_local`，`TakeAll()`→`Merge()` 传播协议完整保留。

## 2. 验证（可复跑）

```bash
cd /UserData/CodexWorkSpace/error-standalone
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DERROR_BUILD_TESTS=ON -DERROR_BUILD_EXAMPLES=ON
cmake --build build -j4 && ctest --test-dir build --output-on-failure
```

- 构建：0 error / 0 warning（`-Wall -Wextra -Wpedantic`，测试/示例 `-Werror`）；ctest **6/6 passed**（0.81 s）。
- checks：`error_test` 21 tests/68,724；`error_deep_join` 16；`error_context` 39/0；`error_as_fastpath` 12/0；`error_deep_expand` 6/0；`error_scope_merge` 26/0；合计 **68,823 / 0 failures**。
  - 基线说明：standalone 68,724 比主仓 68,799 少 75，是切割时删除 Bento 桥测试的历史差异，非本次回退。
- 示例：`error_chain` / `join_unwrap` / `error_code_mapping` 3/3 rc=0；`#include "go2cpp/` 门禁 = 0。

## 3. 变异（红 → 绿）

`context.hpp` 同 key 覆盖改坏（`if (context.key == key)` → `if (false && ...)`）：`error_context_test` **39 checks / 4 failures**（`test_error_context.cpp:99-101`）；还原后 **39/0**。

## 4. 风险 / 回滚 / 下一步

- 风险：`Message()` 不再截断 32 层，深层文本变长（更正确）；回滚：删除两个新头，`error.hpp` 三块可逐块还原。
- 下一步：主仓收集器核心若再变，同步到本副本精简版（裁剪点在文件头标注）。
