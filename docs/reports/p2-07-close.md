# P2-07 concurrency 两条 P2 关闭报告（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 来源：L35（2026-11-12）concurrency A4 第 2 轮转 backlog 的 2 条 P2。
> 基线 HEAD `2c9acd6`；修复后见提交哈希。

## 1. P2-2：Channel 在 watchers==0 时漏看变化 → **已修**

**缺陷**：`PublishChangeLocked()` 在 `m_generation_watchers == 0` 时不推进
`m_generation`（性能优化，省跨核 RMW）。调用方先 `Generation()` 取快照、再
`WaitForChange(old)` 注册，两者之间若发生 send/recv/close，通知方看到
watchers==0 跳过推进；注册者随后检查 generation 未变 → **等到超时**，
把「已变化」误判为「无变化」。

**修复**（`include/go2cpp/concurrency/channel.hpp`，3 处）：
1. `PublishChangeLocked()`：watchers==0 时置 `m_change_pending`（只在 0→1
   时写一次，稳态快路径仍是一次 relaxed load）；
2. `WaitForChange()` 注册：在自旋锁内 `m_change_pending.exchange(false)`，
   若为 true 则补推一次 `m_generation`（多个注册者只有第一个消费）；
3. `m_generation` 改 `mutable`（const 方法内补推需要）；新增
   `mutable std::atomic<bool> m_change_pending{false}`。

**用例**（`tests/concurrency/test_channel.cpp`，`run_channel_tests`）：
```
auto ch = MakeChannel<int>(4);
const auto before = ch->Generation();
ch->TrySend(7);                        // 无观察者：快路径不推进代际
GO2CPP_CHECK(ch->Generation() == before);
GO2CPP_CHECK(ch->WaitForChange(before, 200ms));   // 修复前：超时返回 false
```

**验证**（`.build-p204`，`GO2CPP_TEST_FILTER=channel`）：
- 修复后：`[test] all checks passed`；
- **变异**：把补推改为 `if (false && m_change_pending.exchange(...))` →
  `[test] failures=2`（红）；还原 + touch 强制重编 → `all checks passed`（绿）。

## 2. P2-1：`notify_all` 的 TLS vector 在锁内 reserve/push_back（noexcept）→ **明确不修**

**现状**：`ParkingCondition::notify_all()`（`src/concurrency/parking_condition.cpp:1064`）
是 `noexcept`，但在队列锁内 `t_wake_list.reserve()/push_back()`（TLS vector），
OOM 时 `std::bad_alloc` → `std::terminate`。

**不修理由**：
1. OOM 时进程已无法可靠继续分配内存，`terminate` 与 Go runtime 的 OOM
   panic 语义一致；「可恢复」需要预留应急内存池，收益远低于复杂度；
2. `notify_all` 是唤醒热路径（每次广播），加 `try/catch` 会阻止编译器把
   锁内循环优化成无异常路径，且 catch 后仍需保证「已摘链节点必须唤醒」，
   分支会让热路径变复杂、易引入丢唤醒；
3. 记录为 **P3 观察项**：若要彻底消除，应把 TLS vector 换成 intrusive
   链表（节点自带 next，锁内只摘链、锁外遍历），但需重新审计节点复用
   与 `Reset` 的竞态（现有注释明确指出锁外沿 next 遍历不安全）。

## 3. 残余风险（如实）

- `SendUntil`/`RecvUntil` 的原生自旋路径（`channel.hpp:3129`/`:3507`）同样
  存在「读 sequence → watchers++」窗口；但自旋超时后会 `goto retry_fast_path`
  重检快路径，**不丢正确性**，只可能多空转一次，本轮未改；
- 本修复不改变 `NotifyChange()` 的 `m_change_waiters` 门控语义（cv 广播
  仍只在有等待者时发生），谓词检查在 `wait_for` 内完成。

## 4. 结论

- P2-07：**关闭**——P2-2 已修（用例 + 变异绿-红-绿），P2-1 明确不修并记 P3；
- 新增用例加入 `go2cpp_tests` 的 channel 模块（`GO2CPP_TEST_FILTER=channel`）。
