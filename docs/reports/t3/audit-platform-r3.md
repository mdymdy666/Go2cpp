# platform D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：构造反例挑战 r1「P1=0」与 r2「报告不符但代码已修」的结论。基线 `b622627`。
> 方法：对每个「无 P1」声明找一条可达的失败路径；对每个「已修」声明做边界反推（`SIZE_MAX`/`INT_MAX`/并发/失败注入）。

## 挑战记录

| # | 被挑战的声明 | 反例构造 | 结果 |
|---|---|---|---|
| A1 | r1：`net_types::Send/Recv` 无截断 | 传 `bytes=SIZE_MAX`：`TryNarrowWinsockLength` 返回 false，分支返回 -1 + `WSAEMSGSIZE`/`EINVAL`（`net_types.hpp:889-899`）；`SendTo/RecvFrom` 同（`:927-956`） | **反例不成立**，P1=0 维持 |
| A2 | r1：`SetSockOpt` 长度截断只是 P3 | 找可达调用点：`value_len` 均来自 `sizeof(int)`/`socklen_t`；无 public API 允许调用方传任意长度 | **不成立**，维持 P3 |
| A3 | r1：`AtomicRename` 不 fsync 目录是契约缺口 | 头文件 `atomic_file.hpp:15-20` 明写「数据必须先 FlushFileBuffers」，且 WAL/SST 调用方在 `kv.cpp` 自行 sync；目录项语义属调用方 | **不成立**，维持 P3（文档可补一句） |
| A4 | r1：WakeEvent Open/Close 并发泄漏 | 构造 `Close()`（对象已打开）与 `Open()` 并发：Open 见 handle>=0 直接返回 true，不会重建；只有「Close 先返回、Open 后 CAS」才泄漏，属未定义调用契约 | **部分成立**：文档未声明 Open/Close 不得并发，维持 P3 |
| A5 | r2：报告 D9/D10 仍标 P1 是「陈旧」 | `git log -1 -- include/go2cpp/platform/net_types.hpp` 与 `tests/platform/test_platform_length_guard.cpp` 的 mtime：修复提交在报告 §9（HEAD 46fa9f2）之后；报告 §9 只补测试未改产品码 | **成立**：报告确需更新，但**代码 P1=0** |
| A6 | r1：Windows 错误域 P2 已如实记录 | 反查 `socket_compat.hpp` 全部 `setsockopt/getsockopt` 失败分支：仅 `CreateSocket` 写 errno，其余 2 处不写 | **成立**，P2 维持 |
| A7 | 「测试 3/3 通过 ⇒ 无回归」 | `.build-t4-platform` 未验证是否由 HEAD 源码重建（二进制 mtime/构建日志未核）；测试只覆盖 Linux 分支 | **证据强度不足**：Linux 分支可用，Windows 分支无实机证据（P2 风险） |

## 结论

- 「P1=0」经 4 条反例挑战后**成立**（A1/A2/A3/A4 均未升级为 P1）。
- 但「测试全绿 ⇒ 平台无风险」**不成立**：Windows 专属分支（errno 域、`WSAPoll`、`MoveFileEx`）在 WSL 无实机验证，属证据缺口而非新 P1。
- 最终：**P0=0，P1=0，P2=2（+1 证据缺口），P3=3**；本轮无 P1 → platform **收敛 ✅**（报告需同步更新，另计文档债）。
