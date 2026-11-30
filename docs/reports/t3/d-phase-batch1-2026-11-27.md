# D 阶段批次 1 汇总（platform/network/concurrency/storage/tunnel）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 日期：2026-11-27。真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），`feat/isolated` @ `b622627`（任务指定 `e63423e`；实际 HEAD 多一个 media docs 提交）。
> 产物：15 份审查报告（`docs/reports/t3/audit-<module>-r{1,2,3}.md`）+ 本汇总。
> 方法：r1 缺陷猎手（逐文件 + 边界/并发/资源）、r2 标准对照（8 节 + 安全 6 项，判有证据/缺证据/不符）、r3 对抗性（为每条「无 P1」构造反例）。
> **限制（如实）**：本 agent delegation depth=0，无法派生新 agent；D-1「≥3 次不同 agent」未满足，三视角由同一 agent 以独立方法/独立基线执行。需父 agent 另派 agent 复核，或接受该偏差。

## P1 数表（每轮「提出/确认」的 P1 数）

| 模块 | r1 | r2（复核） | r3（对抗后） | P1 收敛判定 |
|---|---:|---:|---:|---|
| platform | 0 | 0 | 0 | ✅ 收敛（P2×2、P3×3） |
| network | 0 | 0 | 0 | ✅ 收敛（P2×2、P3×2） |
| concurrency | 0 | 0 | 0 | ✅ 收敛（P2×2、P3×1；C-01 已修但缺回归测试） |
| storage | 1 | 1 | 1 | ❌ **未收敛**（R1：坏 WAL batch 整库打不开） |
| tunnel | 2 | 2 | 2 | ❌ **未收敛**（无 half-close；CLOSE code 丢弃） |

> 收敛口径（D-2）：连续一轮审查提不出 P1 及以上。platform/network/concurrency 三轮均 P1=0 → ✅；storage/tunnel 第 3 轮仍有 P1 → ❌。

## 关键发现（带证据）

1. **storage R1 未修，报告误记已修**：`src/storage/kv.cpp:1051-1053` 仍是 `ApplyBatch` 失败 → `SetError + Open=false`；`git blame -L 1048,1055` 全为 `17a43cc`，`060d90d` 未改此段。报告 §9/§9.7 却写「P1×4 已由 060d90d 修复」→ 报告与代码矛盾（§11 安全审计又列「需修」）。
2. **tunnel P1×2 仍存在**：`mux.hpp:218-219` 只有 `m_closed`/`m_eof`；`mux.cpp:1110-1128` 丢弃 CLOSE code；`net.hpp:356`/`net.cpp:2141-2157` 把 EOF 变全关。§8.5「不修」理由（避免「改错才双向断」）与现状矛盾——现状已是双向断。
3. **tunnel 内存数字过时**：§8.5 #8 用 256 流算 2 GiB；`max_streams` 默认 1024 → 最坏 1024×8 MiB = **8 GiB**/会话。
4. **platform 报告陈旧**：§0/§1/§6/§8 仍把 D9/D10 截断列 P1；HEAD `net_types.hpp:857-910` 已用 `TryNarrowWinsockLength` 修复，`test_platform_length_guard.cpp` 通过（ctest 3/3）。
5. **concurrency 报告陈旧**：§8/§10 仍称 C-01 析构泄漏 P1；HEAD `fast_channel.hpp:275-278/627-630` 已 `Close()+DestroyBuffered()`；但无回归测试（证据缺口）。
6. **network 报告内部矛盾**：§8.1 判 D5「误报」、D8「已修」，§10 仍写「D5/D8 需修」；§9 覆盖率 83.7%（338/404），未达模板 100%。

## 未做 / 风险

- D-1 不同 agent 未满足（见上）；D-3「C 阶段交替」未在本批次执行（只读审查，未做性能改动）。
- 未跑 5 模块全量测试：仅 `ctest --test-dir .build-t4-platform` 3/3；其余引用报告既有测试数字，未复跑。
- 未做变异（只读）；Windows 分支（platform errno/WSAPoll、storage 目录 sync）无实机证据。

## 下一步（一个具体动作）

由父 agent 为 **storage / tunnel** 各派一名新 agent：storage 修 R1（WAL 恢复截断或只读降级 + 失败注入测试），tunnel 立项 half-close/CLOSE code（协议版本协商 + 用例）；同时要求报告维护者修正 §9.7 与 §10 的矛盾。
