# concurrency D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `b622627`。范围：`src/concurrency/**`（14 文件 20,562 行）+ `include/go2cpp/concurrency/**`（24 文件 20,492 行），共 41,054 行。
> 方法：优先读 `fast_channel.hpp`（通道语义）、`scheduler.cpp`（唤醒/状态机）、`fiber.cpp`（栈/上下文）、`future.hpp`/`timer.cpp`（生命周期）；边界按 Cap=0/满/空/关闭/析构检查。
> 审查者：batch5-audit（r1）。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| CON-1 | `include/go2cpp/concurrency/fast_channel.hpp:313-357`（`Channel::Send` 阻塞路径） | 值 `move` 进发送节点后若 `Close()` 先发生，`ParkAsSender` 返回 `kClosed`，**值被静默丢弃**，调用方无法区分「已接收」与「被丢弃」 | shutdown 期间批量发送静默丢数据；无计数/日志（历史 C-02） | P2 |
| CON-2 | `src/concurrency/scheduler.cpp:4286/4402/4494/4879/4983/5194` | `WakePolicy` 分派内联在 6+ 处，每处独立 `relaxed` 读取；`set_wake_policy()` 与在途唤醒无同步点 | 切策略瞬间不同路径读到不同策略，A/B 对比与回归定位失真（历史 C-04） | P2 |
| CON-3 | `fast_channel.hpp:313` 注释 | 只写「满/空时 park」，未声明手动 Fiber/无 Scheduler 时返回 `kUnsupported` | 调用方按「一定阻塞到成功」写代码，拿到 kUnsupported 后可能忙等（历史 C-06） | P3 |

## 已核验无问题（重点：历史 P1 C-01）

- **C-01 已修复**：`~FastSpscChannel`（`fast_channel.hpp:275-278`）= `Close()+DestroyBuffered()`；`~Channel`（`:627-630`）同；`Close()`（`:414-420`、`:822-830`）**不清缓冲**，保持 Go「关闭后可排空」语义；`DestroyBuffered` 按 `seq==pos+1`（`:982-1000`）或 `[head, head+count)`（`:2342-2352`）逐槽 `~T()`。
- **Cap==0**：`Index` 的 `if constexpr` 避免 `% 0`；`Cap==0` 走锁内直接交接，无除零。
- **关闭语义**：`TryRecv` 先 `Pop` 再查 closed（`:300-307`），不会丢 Close 前入环值；`Len()` 无符号差在消费者先推进 deq 的前提下不回绕。
- `future.hpp:993-1010`：`~Promise` 未完成时发布 `BrokenPromiseError`，消费者不会永久挂起。
- `timer.cpp:451-481`：`Cancel` 置 `kCancelled` 并 O(1) 摘除，幂等。

## 结论

**P0=0，P1=0，P2=2，P3=1**。C-01（环内非平凡元素泄漏）已在当前代码修复；残留集中在「关闭时静默丢值」与「唤醒策略无同步点」，均无内存安全影响。
