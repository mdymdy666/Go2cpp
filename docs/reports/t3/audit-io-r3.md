# io 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战 R1/R2 结论

| 挑战 | 结果 |
|---|---|
| R1 曾疑 `notify_close` 自死锁（`DescriptorGuard guard(fd)` 后 `Invalidate(fd)` 再锁同一条带） | **误报撤销**：`DescriptorGuard::m_lock` 是 `std::unique_lock<std::recursive_mutex>`（io.hpp:88-89），`Stripe::mutex` 为递归锁（io.cpp:207-209），注释明写同线程可重复构造 |
| 「io 无公开 API」 | 错：`include/go2cpp/io.hpp` 只有 1 行转发，但 `network/io.hpp` 暴露完整 IOManager API；准确说法是「io 无独立报告」 |
| I1 是否无界增长 | 不会无界：map 键为 fd，上限=历史 fd 数；Linux 默认 1024（可调）故实际有界 |

## 未覆盖分支

- `wait_many` 注册失败后的回滚（io.cpp:3164-3577）未读；
- `process_event` 的 EPOLLHUP/ERR 与 pending_read/write 交互未读；
- Windows 后端 `io_backend_wsa_poll.cpp` 未在 WSL 编译/审查。

## 已修声称复核

- io 无专属「已修」声称；network 报告的修复项不在本批范围。

## R3 结论

R1 的 4 个 P3 中 I1/I3/I4 复核成立，I2 降为「设计取舍」。无 P0/P1。io 的验收缺口是文档（R2），不是代码。
