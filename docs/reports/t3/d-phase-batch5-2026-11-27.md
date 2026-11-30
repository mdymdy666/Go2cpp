# D 阶段第 5 批（9 模块）审计汇总

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `d26f29c`，分支 `feat/isolated`；只读审查，未改代码/测试/CMake，未 commit。
- 时间：2026-11-27 23:31–00:2x；共 27 份审计报告（9 模块 × 3 轮）+ 本汇总。

## 收敛判定

| 模块 | R1 | R2 | R3 | 收敛 | 关键结论 |
|---|---|---|---|---|---|
| io | 4×P3 | **8 节缺失** | 1 误报撤销 | **不收敛（文档）** | `module/io.md` 不存在；代码无 P0/P1 |
| media | 2×P2+2×P3 | 形式达标、证据过期 | 0.735× 有条件成立 | **有条件收敛** | AES-NI 路径 0.735–0.754×；回退路径无数据；认证比较未核 |
| metrics | 3×P3 | C19 与代码一致 | C19 三修真修 | **收敛（验证待复跑）** | 新增 T1：NaN 不计数 DroppedNonFinite |
| net | N7 确认、N4 降 P3 | 行号漂移 | N1/N2/N3/N5/N6 未复核 | **条件收敛** | 无 P0/P1；报告行号需按符号引用 |
| os | 3×P3（仅 shm 桩） | 仅 shm 对照 | <3% 覆盖 | **未收敛（覆盖不足）** | 只审 Windows shm 桩，不能代表模块 |
| path | D1 与代码矛盾 | D1 失效 | 待 blame | **不收敛（报告失效）** | 当前代码已防 D1；报告未更新 |
| rd_net | P1-1 已修、P1-2 部分修 | 报告与代码矛盾 | 测试可能变红 | **不收敛（报告过期）** | 报告称 2×P1 未修，实际已修/部分修 |
| reflect | 浅审 | 浅审 | **未审** | **未审** | 3 处待核转换，无结论 |
| relay | C7 真修 + L1 | 三方一致 | 复核通过 | **收敛（仅 Hub）** | pipe/lease 未覆盖 |

- 收敛口径（D-2：连续一轮无 P1+）：io/relay/metrics 无 P1；media/net 无 P1 但证据条件性；os/path/rd_net/reflect **未达收敛**（文档/覆盖/报告脱节）。
- 本轮**未发现新的 P0/P1**；最重要发现是 **rd_net 报告称未修的 2×P1 已被代码修复**、**path D1 与代码矛盾**、**io 模块报告缺失**。

## 证据抽查（P1 复核）

1. rd_net P1-1：`src/rd_net/event_loop.cpp:160-168` 替换 handler 时回调 `OnAttached`；注释直接点名「先 AttachDatagram 再 AttachProtocol」。
2. rd_net P1-2：`src/rd_net/event_loop.cpp:588-600` 局部 socket 快照；`DispatchReadyEvents:566-580` generation 校验。
3. path D1：`src/path/filepath.cpp:470-478` 明确 `vol_len = 1;` 并注释「必须一起重置」。
4. media 0.735×：`c44-industry-compare-2026-11-27.md:76-77` + `src/media/srtp.cpp:183-217/313-400`。
5. metrics C19：`metrics.cpp:1186-1193/481-495/870-881` 三处均真修。

## 未做（如实）

- 未跑任何测试/bench（父 agent 全量 ctest 进行中，避免争用）；所有测试数字均为报告引用。
- os 仅审 shm Windows 桩（<3%）；reflect 未完成 R2/R3；media 22/26 cpp 未读；rd_net socket.cpp 未读。
- 未执行 git blame/log 确认 rd_net P1 与 path D1 的修复 commit。

## 风险与下一步

- **风险**：rd_net 的 `test_api_coverage.cpp:246` 若仍断言缺陷行为，全量 ctest 会红；path 报告 D1 若被引用会误导；io 无报告会导致矩阵缺项。
- **下一步**：① 跑 `test_api_coverage` 与 path 测试确认断言；② `git log -S vol_len -- src/path/filepath.cpp` 定位 D1 修复；③ 补 `module/io.md` 或并入 network；④ rd_net 报告 §1/§8 按当前 HEAD 重写；⑤ os/reflect 专项补审。
