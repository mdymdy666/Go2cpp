# json D 阶段审查 r2（标准对照）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。对照 `docs/reports/t3/module/json.md`：§1 默认配置、§2 扩展性、§3 性能、§4 API 面、§5 用法、§6 文档时效、§7 结论、§8 缺陷、§9 覆盖矩阵、§10 安全 6 项。

## 对照结果

| 报告节 | 主张 | HEAD 核验 | 判定 |
|---|---|---|---|
| §1.1 | json 无 CMake 开关、核心依赖 | 未发现 `GO2CPP_JSON_*` 开关（配置在 `config.hpp` 运行期） | ✅ |
| §1.2 | 默认 `max_depth=1024` 等 | `config.hpp:93/95/97/101/118/131/135` 逐项吻合 | ✅ |
| §1.3 | 默认深度不爆栈 | 显式栈 + `parser.hpp:2159` 守卫 | ✅（未做 1024 层实测） |
| §3.3 | 数组快路径 A/B 复测 | `parser.hpp:1747-1761` 快路径仍在；本轮未跑 bench | ⚠️ 未复核数字 |
| §5.1 | 「19 个用例全过」 | 本轮 20 个 json 二进制全过（多出 `test_number_dense`） | ⚠️ 计数口径变 |
| §7.3 | 遗留项 | 未逐条对应 | ⚠️ |
| §8.1 D5/D6 | D5 错误码、D6 `row_view` 异常 | 报告 §8.5 称「D5/D6 已修」；`parser.cpp:428` 有 `kNumberOutOfRange` 痕迹；`row_view.hpp:42` 未复核 | ⚠️ 部分可证 |
| §8.1 D1/D2 | 恢复模式（尾逗号/缺逗号）**P2** | §8.5 处置表**未列** D1/D2；prompt 称「恢复模式 P2 已修」 | ❌ **三方矛盾**（报告/任务书/代码状态） |
| §9 | API 矩阵 16 行、100% 口径 | 未逐 API 重放 | ⚠️ |
| §10 | 安全 6 项、无 P0/P1 | 与代码抽样一致（见下） | ✅ |

## 安全 6 项（HEAD）

1. **整数溢出**：数字解析 `mantissa` 用 int64、`total_exponent` 限 [-22,22]（`parser.cpp:410-419`）；超界走 `StringToDouble`/Decimal → 未见溢出。
2. **越界**：`document.hpp:592-646` 每池按旧计数拷贝，容量先扩后拷 → 无越界（代码级）。
3. **生命周期**：`GrowPools` 用 `old_arena` 持有旧堆区至拷贝完（`:622-625`），内联→堆迁移禁 `allow_inline`，避免自覆盖；`Document` 禁拷贝/移动（`:200-203`）。
4. **UB**：`memcpy` 作用于 trivially copyable `Node/Member`（J-4 误报）；无未初始化读。
5. **输入验证**：`max_input_bytes`、`max_string_bytes`、`validate_utf8`、`duplicate_key`、`timeout_ms` 均有默认与检查点（`config.hpp:95-141`）。
6. **错误处理**：`error_policy=kAbort` 默认；`max_errors=16`；`RecoverValue`/`RecoverSeparator` 冷路径独立 TU（`parser.cpp:476-496`）。

## 矛盾（3 处）

1. 任务书称「恢复模式 P2 已修」，但 `module/json.md §8.1` 仍把 D1/D2 列为 P2，§8.5 处置表又未列它们 → **无任何一节声明已修**。
2. §5.1 称 19 个用例，HEAD 有 20 个 json 测试二进制 → 计数过期（非缺陷）。
3. §8.5 称 D5/D6 已修，但 `row_view.hpp:42` 的 `throw` 状态本轮未复核 → 证据链不完整。

## 结论

P1=0；P2=1（J-1，恢复模式状态**无法判定已修**）。报告存在「任务书 vs §8.1 vs §8.5」三方矛盾，需维护者补一行明确处置。
