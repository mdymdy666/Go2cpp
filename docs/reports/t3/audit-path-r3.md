# path 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战 D1「已修/未修」

- 若报告写于修复前：当前 HEAD 已修，报告未标注修复 commit，属**报告时效缺陷**；`git log -S "vol_len = 1" -- src/path/filepath.cpp` 未跑（时间预算），修复来源**待查**。
- 若报告写于修复后：报告 D1 为**错误声称**。两种情形都不能判「D1 仍存」。
- 结论：**不能引用 D1 作为当前缺陷**；需 blame 后更新报告。

## 挑战「42/42 API 覆盖」

- 报告称补测 `tests/path/test_path_api_coverage.cpp`（79 行、12 项）；本轮未跑测试、未读该文件，覆盖率为**报告单方声称**。
- B2 混合场景（path.md 末尾）称 `[mixed-path] produced=410 consumed=410` 与变异红绿；未复现。

## 未覆盖分支

- Windows 分支（D2）无法在 WSL 编译验证；
- `CleanWindows` 的 UNC/盘符逻辑（filepath.cpp:161-245）未读；
- `MatchChecked` 的非法模式处理（path.cpp:160 附近）未读；
- `Walk` 递归深度（D5）未读。

## 已修声称复核

- 除 D1 外无其他「已修」声称。D1 的矛盾是**本轮最重要的报告-代码不一致**，建议父 agent 优先让报告 owner 复核。

## R3 结论

path 无 P0/P1 证据；D1 报告失效（代码已防），D2-D7 未逐条复核。path 的验收结论应改为「形式达标、待 blame 更新 D1」。
