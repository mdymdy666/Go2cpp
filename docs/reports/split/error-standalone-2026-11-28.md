# error-standalone（S4 第二模块切割）报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-28；产出：/UserData/CodexWorkSpace/error-standalone（非 git 仓库，18 个文件）
- 真树：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 复制基准：`b66bf2198c3d1be8a6e7afbc205910e3fe696bd7`（`feat/isolated`）
- 验证时主仓 HEAD：`f5876fa533a14313b0a36534e5bf52e0bfb22d7d`；
  `git diff b66bf21 f5876fa5 -- include/go2cpp/error src/error tests/error` = 空

## 1. 结构

| 目录 | 内容 |
|---|---|
| `include/error/` | code / error / error_local / legacy / legacy_code / registry / all.hpp（`go2cpp::error`；legacy 保持 `go2cpp`） |
| `src/error/` | legacy.cpp（旧错误值层非模板实现） |
| `tests/` | test_error_enhanced.cpp（21 用例：随机/压测/场景/并发/深链）、test_error_deep_join.cpp（10 万 + 100 万层） |
| `examples/` | error_chain / join_unwrap / error_code_mapping |
| 文档与根 | docs（README/API/GUIDE）+ CMakeLists.txt（C++17；`error` STATIC + `error_header_only` INTERFACE）+ PROGRESS.md |

## 2. 裁剪

- **无闭包**（`module-split-plan.md §2.0.1`）：删除全部 3 处外部依赖：
  `config/env.hpp` → 内联 `detail::GetEnvCompat`（`std::getenv`，布尔解析规则不变）；
  `error_scope.hpp`（依赖 logging）与 `error_fiber.hpp`（依赖 concurrency/fiber_local）
  为 Fiber 运行时可选后端，未纳入。
- 测试删除 Bento 跨体系部分（1 个函数 + 1 个场景 + 2 个 include），保留 4 类 + 深 Join。
- 门禁：`#include "go2cpp/` = **0**。严格 `grep 'go2cpp::' | grep -v 'go2cpp::error'`
  = **18 行**，全部为 legacy 层 `namespace go2cpp` 自引用（`errors::Wrap` 必须限定外层
  以防自递归）与注释，非跨模块依赖；详见 PROGRESS.md §3。

## 3. 验证（干净目录，WSL2 GCC 13.3.0，Release）

- 构建 + ctest：0 error / 0 warning；**2/2 passed**（0.29 s）。
- `error_test`：**21 tests / 68724 checks / 0 failures**；注册表 200k ops 6 ms（30 ns/op）。
- `error_deep_join_test`：**16 checks**（100k 7.60ms；1m 77.24ms）。
- examples：**3/3 rc=0**（3 层错误链树；Join 2 子节点 + Walk 4 节点；16 码映射 0 mismatch）。

## 4. 主仓

- 源码未改，仅新增本报告；工作区干净（仅历史未跟踪 `scripts/run_tunnel_pair.py`）。
- 同步策略：主仓 error 变更后重新复制并重跑 §3 命令；本副本非 git 仓库，不做回滚。
