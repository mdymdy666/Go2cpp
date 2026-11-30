# debug D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。目标：推翻或确认 r1 的 D-1（P1）；挑战 r2 的「4 处矛盾」；找未覆盖分支。

## 对 D-1（P1）的对抗验证

**命题**：线程暂存槽 `owner` 在采集器析构后悬垂，后续同线程另一采集器 `OnEvent` 解引用它 → UAF。

逐步核对 HEAD 代码：

| 步骤 | 代码 | 结论 |
|---|---|---|
| 槽的生命周期 | `Staging()` 内 `static thread_local StagingSlot* slot_slot = new (std::nothrow) StagingSlot()`（`debug_events.hpp:483-490`）——堆分配、线程退出也不释放 | 槽比任何采集器活得久 ✔ |
| owner 何时清空 | 仅在 `OnEvent` 的 `staging.owner != this` 分支里赋新值；**没有析构函数/`Unregister` 清槽** | A 析构后槽仍指向 A ✔ |
| 解引用路径 | `:295-297`：`if (staging.owner != nullptr && !staging.events.empty()) staging.owner->m_buffer.PushBatch(...)` | 条件满足即解引用 A ✔ |
| 触发条件 | 同线程先 `A.OnEvent(e)` 1 条（< batch 32，未 Flush）→ `A` 析构 → 同线程 `B.OnEvent(e)` | events 非空 → 必走解引用 ✔ |
| 逃逸条件 | A 析构前调用过 `A.Flush()/Drain()/Pending()`（会清空本线程暂存） | 库不保证调用方这么做；类无析构清理 ✔ |
| 现有测试 | 未在 `tests/debug` 找到「A 销毁后同线程 B 复用」用例（未逐一 grep，按报告 §9 矩阵无此场景） | 无回归保护 ✔ |

**结论：D-1 确认成立，维持 P1**。是否升 P0？影响是 UB/崩溃，但触发需要「同线程多实例 + A 析构时暂存非空」的非默认路径，且进程级单例用法（`DebugServer::Instance()`）不会触发 → 维持 **P1**（不升 P0）。

## 对 r2「4 处矛盾」的挑战

逐条重读报告原文，4 处（§8 开头只读、§10 #2/#3、§10 #8、§10.1 #1）**全部成立**；补一处：§8.4 汇总「修 8 条，其中 5 条带测试+变异」与 §10.2「本轮未做 TSAN/ASAN」不冲突（不同维度）。

## 未覆盖分支（如实）

1. `GO2CPP_DEBUG_DUMP=ON` 构建未编译/未跑：`debug_server.cpp` 的 socket/订阅路径在本轮零证据（#2/#6 正是该路径）。
2. 未跑 ASan 复现 D-1；未写最小复现程序（只读约束 + 预算）。
3. `diagnostic_agent.cpp`（3,718 行）与 `debug_dump.cpp`（3,022 行）只抽读，未逐函数审。
4. 未跑 `ctest -R debug`（历史 5/5，连续 3 次）。

## 结论

**P1=1（D-1 确认），未收敛**。D-2/D-3（P2）维持；r2 的 4 处矛盾维持。建议父 agent 派可写 agent：① 修 D-1（析构时无法跨线程清槽 → 改为「槽内只存 weak 标识或按实例 ID 校验」；最简：`StagingSlot` 不存 owner 指针，改为存 `std::weak_ptr`/实例 ID + 注册表，或要求 `OnEvent` 不跨实例复用槽——切实例时直接丢弃旧暂存并计数）；② 补 ON 构建的 #2/#6 用例。
