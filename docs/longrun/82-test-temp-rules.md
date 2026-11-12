# 测试临时目录规范（避免 %TEMP% 类低级错误）

> 起因：2026-11-12 Windows 本机运行验证发现 7 个崩溃，根因之一是 DSH 沙箱把工作区标为
> Low 完整性、`%TEMP%`（Medium）对低 IL 进程不可写；而测试各自拼 `%TEMP%`/`temp_directory_path`。
> `scripts/check_test_temp.sh` 当前发现 **109 处**（排除 bench）——不是个别疏忽，是系统性问题。

## 1. 四层防线（从强到弱）

| 层 | 措施 | 强制程度 |
|---|---|---|
| **静态检查** | `bash scripts/check_test_temp.sh`：`tests/` 下出现 `temp_directory_path`/`getenv("TEMP")`/`"/tmp/"` 即失败（`tests/common/temp_dir.hpp` 与 `bench_*` 豁免） | **每轮必跑**，违规不提交 |
| **唯一入口** | 测试只能用 `go2cpp_test::TempDir` / `MakeTempDir`：`GO2CPP_TEST_TMP` → 当前工作目录 → `GetTempPathA` 回退链 | API 层收口 |
| **环境负向** | 新测试必须跑一次 `GO2CPP_TEST_TMP=<不可写目录>`（如 `C:\Windows\System32`），期望 **rc=0 + `[skip]`**，不能 FAILED | 新增测试的验收项 |
| **流程早发现** | Windows 本机冒烟纳入常规（每轮筛选 `*test*.exe` 跑一轮）；失败**三分类**：环境（→skip）/ 平台差异（→能力位+文档）/ 真 bug（→修） | 每轮 |

## 2. 为什么「lint」比「记性」可靠

这次错误的模式是：**同一个坑被 13+ 个测试各踩一次**（历史上收口到 `temp_dir.hpp`，新测试又散写）。
只靠 code review 抓不住，靠 CI 的 grep 一秒抓住。**能自动化的规则不要靠自觉**。

## 3. 迁移计划（109 → 0）

1. 优先改 `tests/**/test_*.cpp`（有断言、会 FAILED 的）；
2. `bench_*` 豁免（固定路径是测量设置，不参与断言）；
3. 每轮迁移 5–10 处，`check_test_temp.sh` 的违规数作为进度指标，直到为 0；
4. 迁移时保留原有用例语义：目录拿不到 → `[skip]` + `return`，**不要**用空路径继续断言（那是把环境问题伪装成逻辑失败）。

## 4. 与 Windows 运行验证的关系

`docs/reports/windows-test-run*.md` 的失败必须按三分类标注后再修：
- **环境**（`%TEMP%`/socket/pipe 被沙箱限制）→ 测试改回退链 + skip，**不算产品 bug**；
- **平台差异**（dlopen/路径大小写/时序）→ 显式能力位 + 文档，**不静默降级**；
- **真 bug**（空指针、越界）→ 修产品/测试代码 + 回归用例。

## 5. 已修案例（可作为迁移模板）

| 文件 | 改法 |
|---|---|
| `tests/common/temp_dir.hpp` | 回退链本体 |
| `tests/hash/test_hash_scenarios.cpp` | `TempFile` 接收目录 + 场景 `[skip]` |
| `tests/encoding/test_scenarios.cpp` | 删 `TempPath(%TEMP%)`，改 `TempDir` |
| `tests/logging/test_log_rotate.cpp` | 8 场景统一 `[skip]` + `error_code` 重载 |
| `tests/config/test_config_reflect.cpp` / `tests/bufio/test_bufio.cpp` | 改 `MakeTempDir` + skip |
| `tests/path/test_path_cross.cpp` / `test_path_filepath.cpp` | 非 ASCII 用例保留、根目录换可写 |
| `tests/platform/test_platform*.cpp` | `MakeTempDir` + `SKIP_IF_NO_TEMP_DIR` + Windows 适配 |
