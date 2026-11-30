# json D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。挑战 r1/r2、复核「恢复模式已修」、找未覆盖分支。**未跑定向恢复用例**（无现成开关；如实记录）。

## 挑战

| # | 挑战 | 检验 | 结果 |
|---|---|---|---|
| A1 | 恢复模式 P2 到底修没修？ | 代码有 `RecoveryPoint`（`parser.hpp:128-139`）、`IsRecoverableFailure`（`:172`）、`ParseRecoverLimits<true>`（`parser.cpp:476-496`）；但 D1 根因（`try_recover` 需 `active`）未见对应补丁痕迹（未读到 §8.5 diff） | **不能证实已修**；也不能证伪（无定向输入） |
| A2 | 「恢复模式」P2 是否只是尾逗号一个分支？ | `IsRecoverableFailure` 只列部分失败码；缺逗号在 `kArrayAfterValue` 态（`parser.hpp:1979-1997`） | 即使尾逗号修好，缺逗号仍需单独处置 → **至少 2 条路径** |
| A3 | 深度守卫能否被 `max_depth=0` 绕过？ | `parser.hpp:1860-1866`：0 → 按输入长度计算上限，非无限 | **不能绕过**；但自动公式未读，未证上界合理性 |
| A4 | `GrowPools` 深嵌套是否会自覆盖？ | `document.hpp:618-625` 先 `std::move(m_arena)` 保留旧堆；`AllocatePools(...,false)` 禁内联；旧内联区数据在新堆分配后拷贝（旧内联未被覆写） | **无自覆盖**；`test_deep_nesting` 通过 |
| A5 | `Document::m_inline_arena` 未初始化是否 UB？ | 首次 `AllocatePools` 写指针后才读写该区；`m_node_count=0` 时 `GrowPools` 也不读 | **误报**，P3 仅建议 `= {}` 消警 |
| A6 | 20/20 测试能否证明恢复模式？ | `test_error_paths.cpp` 锁的是 `kAbort` 下错误偏移（报告 §8）；恢复模式用例未见 | **覆盖缺口**：`error_policy=kCollect/kSkipValue` 无独立二进制证据 |

## 未覆盖分支

- `error_policy=kCollect` / `kSkipValue` 的尾逗号、缺逗号、值内坏 token 三类输入。
- `duplicate_key=kLast/kError`（快路径绕过，报告 D4）。
- `timeout_ms`、`max_input_bytes`、`allow_bom`、`validate_utf8=true`。
- Decimal 池：`1e400`/`1e-400`/`1e999999999` 的 `AsDouble` 语义未逐项验证。

## 复核「已修」声称

- 「恢复模式 P2 已修」**未获证据**：报告 §8.1 仍列 D1/D2，§8.5 未列，任务书单方面声称；三处不一致。
- D5（`kNumberOutOfRange`）有代码痕迹（`parser.cpp:428`），D6（`row_view` throw）未复核。
- 无 P0/P1 证据；默认路径（`kAbort`）由 20 个测试二进制覆盖。

## 结论

**P1=0（三轮）→ 有条件收敛**；P2=1（J-1 状态不可判定）、P3=5。建议父 agent 派可写 agent 用 `kCollect` 跑 `{"a":[1,],"b":2}` 做红绿判定。
