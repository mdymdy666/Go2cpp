# P2-13 platform 六条 P2 关闭报告（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 来源：L55（2026-11-13 01:10）platform 第 3 次 A4 审查「连续两轮无 P1 → 收敛」时
> 转 backlog 的 6 条 P2。基线 HEAD `4fb922c`，修复后 `b44d0b4`。
> 独立构建：Linux `.build-p204`（Ninja/Release）；Windows
> `E:\CodexWorkspace\Go2Cpp-sync-build`（MSVC Release，BENTO=OFF/TLS=OFF）。

## 1. 逐条判定

| # | 子项 | 判定 | 证据 / 提交 |
|---|---|---|---|
| 1 | CreateSocket 失败不写 errno | ✅ 已修 `bf1881b` | Windows 失败时 `errno = WsaToErrno(WSAGetLastError())`；既有 WSA 错误域保留。用例 `TestPlatformErrorCodeContracts`（非法 family → 失败且 errno != 0） |
| 2 | `int` 垫片（`socket_option.hpp:91`、`p2p/transport.cpp:89`） | ⚠️ 明确不修（设计债，记 P3） | 见 §2 |
| 3 | WaitFd 的 fd=-1 假超时 | ✅ 已修 `dda27d7` | 负 fd / POLLNVAL → `EBADF`；用例 `TestWaitFdContract` |
| 4 | ftruncate 未同步 errno | ✅ 已修 `bf1881b` + `b44d0b4` | `_chsize_s` 返回码写入 errno；负 fd 在进 CRT 前拦下。用例 `ftruncate(-1,16) → -1 + EBADF` |
| 5 | dirent ANSI 代码页 | ✅ 不适用（已被重构覆盖） | 生产代码无 ANSI 目录枚举：`platform/dirent_compat.hpp` 用 `std::filesystem`（Win32 宽字符 API），`os/dir.cpp` 的 Windows 分支是显式 `ENOSYS` 占位。全库 grep `_findfirst`/`FindFirstFileA`/`CP_ACP` 仅命中注释 |
| 6 | SetCloExec fastfail | ✅ 已修（范围收窄）`bf1881b` + `b44d0b4` | 负 fd → `false + EBADF`；**平台限制**：非负但未打开的 fd 会让 `_get_osfhandle` 走 `_invalid_parameter_noinfo_noreturn`（0xC0000409），线程局部/进程级 handler 均拦不住。函数注释写明「调用方必须传已打开 fd」 |

## 2. `int` 垫片为什么明确不修

1. `socket_option.hpp:91` 的 `SetReuseAddr(int)` 是**向后兼容垫片**，注释已写明
   「Windows 的 SOCKET 是 64 位，经 int 传入会截断成错误句柄；新代码请用
   SocketHandle 重载」；
2. `p2p/transport.cpp:89` 的 `static_cast<int>(platform::CreateSocket(...))` 是
   `UdpTransport` 的历史 `int m_fd` 接口，注释已标「Windows 下句柄模型迁移不在
   本次范围」；
3. Windows 的 `SOCKET` 值是内核句柄表索引（实际远小于 `INT_MAX`），截断是理论
   边界而非现实路径；彻底迁移要改 `UdpTransport` 成员类型 + read/write/recvfrom/
   poll 全部包装 + 调用点，改动面大于收益；
4. 已作为 **P3 观察项**（API 迁移到 SocketHandle），不阻塞收尾。

## 3. 验证

| 环境 | 命令 | 结果 |
|---|---|---|
| Linux | `./.build-p204/go2cpp_platform_test` | **1,026,923 checks / 0 failures / 0 skips** |
| Windows | 第十八轮 C（`cb7a733`）全量 | 120/122：`go2cpp_platform_test` rc=0xC0000409（新增用例触发 CRT 终止）→ 促成 `b44d0b4` 修复 |
| Windows | 第十八轮 D（`b44d0b4`）单跑 | `windows-test-run18d.md`（见该报告） |

**18C 的失败是价值**：它证明「Windows 编译/运行门禁」能抓住只在 `_WIN32`
分支执行的代码——`bf1881b` 的两处实现改动在 Linux 上只验证了编译。

## 4. 结论

- P2-13：**关闭**——6 条中 4 条已修（含 1 条范围收窄并写明平台限制）、1 条判定
  不适用、1 条明确不修并记 P3。
- 新增提交：`bf1881b`（3 条实现 + 用例）、`cb7a733`（用例命名空间）、
  `b44d0b4`（CRT fastfail 收窄）。
