# platform D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `b622627`（任务指定 `e63423e`；实际 HEAD 多一个 media docs 提交）。
> 范围：`src/platform/**`（5 文件 1,100 行）+ `include/go2cpp/platform/**`（14 文件 3,339 行），共 4,439 行，逐文件扫描。
> 方法：读实现 + 检索收窄/错误域/生命周期模式；跑现有测试 `ctest --test-dir .build-t4-platform` → **3/3 passed（1.84 s）**。
> 审查者：batch5-audit（视角 r1）。如实：本 agent 无法派生新 agent（delegation depth=0），三视角由同一 agent 以独立方法执行。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| P-1 | `include/go2cpp/platform/socket_compat.hpp:283` `SetSocketOptionInt` | Windows 分支 `::setsockopt` 失败只留 `WSAGetLastError`，**不写 errno**；同文件 `CreateSocket:150` 已写 `errno=WsaToErrno(...)`，二者不一致 | 调用方按 POSIX 习惯 `SocketErrorText("setsockopt", errno)` 得到 0/残留，诊断失真 | P2 |
| P-2 | `socket_compat.hpp:302` `GetSocketOptionInt` | 同上；仅 `value==nullptr` 写 `EINVAL`，系统调用失败不写 errno | 同上；`SO_ERROR` 读取失败被误报为「无错误」 | P2 |
| P-3 | `src/platform/wake_event.cpp:38-54` `WakeEvent::Close` | 先 `exchange(-1)` 再 `while(m_users!=0) yield()` 忙等；`Open`/`Close` 并发时 CAS 赢家可在 Close 返回后创建句柄，无二次关闭 | 极端抢占下 Close 空转；并发 Open/Close 泄漏一个 eventfd/Event（文档未声明不得并发） | P3 |
| P-4 | `include/go2cpp/platform/net_types.hpp:967` `SetSockOpt`/`GetSockOpt` | `socklen_t value_len` → `static_cast<int>` 无上界检查（Send/Recv 已用 `TryNarrowWinsockLength`，此处漏） | 当前调用点长度均 ≤ `sizeof(sockaddr_storage)`，实际不可达；契约不严 | P3 |
| P-5 | `src/platform/atomic_file.cpp:102` `AtomicRename`（POSIX） | 仅 `rename(2)`，不 fsync 父目录；头文件只声明「数据先 FlushFileBuffers」，未声明目录项持久性 | 改名后崩溃可能丢目录项（POSIX 需 fsync(dir)）；契约缺口而非实现错误 | P3 |

## 已核验无问题（含历史 P1 复核）

- **D9/D10 历史 P1 已消除**：`net_types.hpp:857-874` 新增 `TryNarrowWinsockLength`，`Send:889`/`Recv:910`/`SendTo:927`/`RecvFrom:946` Windows 分支超 `INT_MAX` 返回 -1 + `WSAEMSGSIZE`/`EINVAL`，不再截断；`tests/platform/test_platform_length_guard.cpp` 存在且通过。
- `wake_event.cpp` 句柄生命周期：Notify/Drain 先登记 `m_users` 再读句柄，与 Close 配对正确，无 UAF。
- `atomic_file.cpp` 目录/只读错误归一（Windows `ERROR_DIRECTORY` ↔ POSIX `EISDIR`）有注释与实现，跨平台语义一致。
- `file_io.hpp` 的 `WaitFd` Windows 恒 `ENOTSUP`、`readv/writev` 返回 `ENOSYS` 均为显式能力缺口，非静默失败。

## 结论

**P0=0，P1=0，P2=2，P3=3**。无内存安全/整数截断类 P1；风险集中在 Windows 错误域（errno 未统一）与生命周期契约（Open/Close 并发、目录 fsync）。P-1/P-2 与历史 D1/D2 同源，至今未修。
