# platform 独立盲复核（D-1 补强）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。复核者：blind-auditor（新 agent，未参与批 1）。方法：先只读批 1 结论摘要，再自行读 `src/platform/**`（5 文件 1,100 行）与 `include/go2cpp/platform/**`，重点核对生命周期、错误域、长度收窄；未跑测试（只读审查）。

## 一、独立清单（P0/P1/P2）

| ID | file:line | 缺陷 | P |
|---|---|---|---|
| PB-1 | `include/go2cpp/platform/socket_compat.hpp:283` | Windows `setsockopt` 失败只留 `WSAGetLastError`，不写 `errno`；同文件 `CreateSocket` 已写 `errno=WsaToErrno(...)`，错误域不一致，调用方按 POSIX 习惯读 errno 得到残留值 | P2 |
| PB-2 | `include/go2cpp/platform/socket_compat.hpp:302` | Windows `getsockopt` 失败同样不写 `errno`；`SO_ERROR` 读取失败会被上层误判为“无错误” | P2 |
| PB-3 | `src/platform/wake_event.cpp:33-50` | `Close()` 先 `exchange(-1)` 再等在途用户归零，但并发 `Open()` 可在摘句柄之后 CAS 成功；`Close()` 返回后新句柄无人关闭，反复触发可泄漏 fd（头文件未声明 Open/Close 不得并发） | P2 |
| PB-4 | `src/platform/atomic_file.cpp:127` | POSIX `AtomicRename` 只 `rename(2)`，不 fsync 父目录；崩溃后可能丢目录项，头文件未声明该持久性限制 | P3 |

P0=0，P1=0。

## 二、与批 1 对比

- **批 1 遗漏：0 条**。PB-1/PB-2 对应批 1 P-1/P-2；PB-3 对应 P-3（批 1 定 P3，我因“可累积泄漏 fd”上调 P2）；PB-4 对应 P-5。无新增 P0/P1。
- **批 1 误报：0 条**。抽核 D9/D10：`net_types.hpp:857-910` 确有 `TryNarrowWinsockLength`，`Send/Recv/SendTo/RecvFrom` 超 `INT_MAX` 返回 -1，`test_platform_length_guard.cpp` 存在。
- **批 1 判 P1=0 是否成立：成立**。逐文件看未发现内存破坏、整数截断、阻塞原语丢失唤醒类缺陷；风险集中在 Windows 错误域与文档契约。

## 三、结论

独立复核也未发现 P1（本模块 D-1 严格性满足）。批 1 的 P1=0 判定可采纳；建议把 PB-3 从 P3 上调为 P2。
