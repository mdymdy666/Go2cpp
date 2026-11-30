# concurrency D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：挑战 r1「C-01 已修、P1=0」与 r2「报告过期但代码已修」。基线 `b622627`。
> 方法：对 `DestroyBuffered` 的每个槽位判定做「构造/发布/析构」时序反推，并检查 T 的异常/移动约束。

## 挑战记录

| # | 被挑战的声明 | 反例构造 | 结果 |
|---|---|---|---|
| C1 | `FastChannel` 析构回收完整 | 生产者 CAS 占槽成功但未发布 `seq` 时析构：`DestroyBuffered` 判 `seq==pos+1` 不成立 → 跳过；该槽值未构造，跳过正确 | **反例不成立** |
| C2 | `FastSpscChannel` 析构回收完整 | `Push` 先构造值、后发布 `tail`；`Pop` 先析构、后推进 `head`。析构时 `[head,tail)` 均为活对象；`Close()` 不清 head/tail | **不成立**，`fast_channel.hpp:460-468` 正确 |
| C3 | 单锁版 `Channel` 析构回收完整 | `DestroyBuffered` 按 `m_count` 循环并置 `m_count=0`；`Close()` 不清 count；析构要求无并发 | **不成立**，`:2342-2352` 正确 |
| C4 | 非平凡 T 的析构被覆盖 | `static_assert(std::is_nothrow_destructible<T>::value)` 在 `:270`/`:620` 拦住抛异常析构；`Destroy()` 调 `~T()` | **约束成立**，但无 `std::string`/fd 计数的运行期用例 |
| C5 | C-01 有回归测试 | 检索 `tests/concurrency/`：`stress_matrix.cpp`/`test_tsan_smoke.cpp` 等使用 `Channel<...>`，但无「析构后对象计数=0」断言 | **不成立**：修复无测试锁，回归可能无声复发（P2 证据缺口） |
| C6 | 关闭后不再丢值 | `Close()` 唤醒等待者并置 `sender->closed`；已 move 进节点的值无人取 → 丢弃（C-02） | **成立**：CON-1 仍有效，P2 |
| C7 | 唤醒策略竞态非 P1 | 6 处独立 relaxed 读取只影响策略选择（性能/唤醒方式），不破坏状态机或内存安全 | **成立**：维持 P2，不升级 |
| C8 | `~Promise` 一定完成状态 | `~Promise` 若 state 已被 move/共享，仍需发布 broken promise；`future.hpp:993-1010` 检查 `m_state` 后 `SetError` | **反例不成立** |

## 结论

- C-01 的修复在三个通道实现上均**成立**，且由 `static_assert` 保证析构不抛；但**缺少运行期回归用例**（C5），属证据缺口（P2）。
- CON-1（关闭时静默丢值）与 CON-2（唤醒策略竞态）经反例检验仍为 P2，不升级 P1。
- 最终：**P0=0，P1=0，P2=2（+1 测试缺口），P3=1**；连续三轮无 P1 → concurrency **收敛 ✅**（建议补 C-01 回归测试后再归档）。
