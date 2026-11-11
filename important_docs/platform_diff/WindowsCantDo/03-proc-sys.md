# 03 · `/proc/sys/*`（内核参数调优）

> **决策**：**返回错误**（不做空接口）。`SysctlGet/SysctlSet` 在 Windows 上返回 `kPlatformUnsupported` + log，
> **不做注册表模拟**、**不返回编造值**。
> **关联**：[Q06](../../platform_diff_P0_questions/Q06-proc-sys.md)、`../09-diagnostics.md` §8、`../15-win7-compat.md`
## 1. 能力是什么（Linux 语义）

`/proc/sys` 是 sysctl 的**虚拟文件系统视图**：`read()` 返回十进制文本；`write()`（root，受 netns/utsns 约束）
**立即生效、不持久化**（持久化靠 `/etc/sysctl.d/*.conf` 启动时重放）。

| 项 | 语义 | 可写测试 |
|---|---|---|
| `net/core/somaxconn` | `listen(fd, backlog)` 的 backlog 被内核 **clamp** 到该值（5.4+ 默认 4096） | 写 1 后 `listen(fd,1024)`，`ss -lnt` 的 `Send-Q` 显示 1，第 2 个半连接被丢 |
| `net/ipv4/tcp_rmem` | 三值 min/default/max：接收缓冲自动调优的下限/初始/上限 | 改 max 后新建连接 `getsockopt(SO_RCVBUF)` 上限变化 |
| `vm/swappiness` | 0–100，匿名页回收相对文件页的倾向 | 写 100 后 `vmstat` 观察 anon 回收上升 |

边界：写入只对**之后创建**的对象生效（`tcp_rmem` 不影响已建立 socket）；`somaxconn` 是全局量，**没有 per-socket 版本**。
## 2. 为什么 Windows 没有（API 层证据）

- **没有 `/proc` 文件系统**，Win32 也没有「内核参数命名空间」抽象。`NtQuerySystemInformation`（ntdll，未文档化）
  返回只读结构体快照，**不能写回**。
- 逐项对应只有部分，且没有一项能一一映射：`somaxconn` 无对应（`SOMAXCONN` 只是 winsock2.h 的编译期常量
  `0x7fffffff`，backlog 由 AFD 内部截断）；`tcp_rmem/tcp_wmem` 只剩注册表 `Tcp1323Opts`（Vista 前有效）
  + per-socket `SO_RCVBUF/SO_SNDBUF`，而 Vista 起窗口自动调优、**显式设 `SO_RCVBUF` 反而关闭调优**；
  `vm/swappiness` 完全无对应；TCP ACK/拥塞只有 `WSAIoctl(SIO_TCP_SET_ACK_FREQUENCY)`（Win10+，build 待核实）或 cmdlet，
  **Win7 两者都没有**。
- 注册表这条路硬伤：写 HKLM 要**管理员**、多数项**重启生效**、键名随版本迁移——与 `15-win7-compat.md`
  「钉 `_WIN32_WINNT=0x0601`、一个二进制跑 Win7–Win11」直接冲突。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/tcp.c:uv__tcp_listen`（L611）把 backlog 原样交给 `listen(handle->socket, backlog)`（**L649**），**不 clamp、不读任何系统参数** | 库层完全不调参——队列上限在 AFD 内部，库改写不了 |
| **curl** | 8.5.0 | `lib/cf-socket.c:set_ipv6_v6only`（**L92**）注释（L86–90）写明「Linux 由 `/proc/sys/net/ipv6/bindv6only` 控制，Windows Vista+ 默认 on」，代码只 `setsockopt(IPV6_V6ONLY)`；`Curl_sndbufset`（L364）在 Vista+（**L380**）**直接 return**，不改 `SO_SNDBUF` | 两个独立动作：**参数透传**、**主动放弃手调缓冲**——正是「不做全局调参」的工业结论 |
| **CPython** | 3.8.2 | `Modules/socketmodule.c:sock_listen`（L3365）`int backlog = Py_MIN(SOMAXCONN, 128)`（**L3369**），纯编译期常量 | 无运行时探测；`SOMAXCONN` 在 Windows 是 `0x7fffffff`，不能当调参手段 |
| **libevent** | 2.1.8-stable | `evutil.c:evutil_make_listen_socket_reuseable`（**L360**）用 `#if defined(SO_REUSEADDR) && !defined(_WIN32)`（**L362**）把该选项排除在 Windows 之外 | 同名选项在 Windows 语义危险（可强绑已占用端口）——跨平台不能按名字映射 |
## 4. 本项目的处理（用户最终决策：**返回错误**——`kPlatformUnsupported` + log，**不做空接口**）

1. **接口尚未落地（2026-11-11 核对）**：全树 grep `SysctlGet` / `SysctlSet` **0 命中**，`src/` 也没有 `/proc/sys` 读写封装。本条是「补接口 + 定口径」；落地时在 Windows 上 `LOG_ERROR` + 返回 `kPlatformUnsupported`；
   **不读注册表冒充** `/proc/sys`，**不返回默认值**（「读不到就返回 4096」= 编造）；
2. 接口保留是为了**可移植代码**：业务写 `SysctlSet("net.core.somaxconn", "4096")` 在 Linux 生效、
   在 Windows 得到明确错误，而不是「静默 no-op」；
3. **per-socket 调参是另一条显式 API**（`SocketOptions`），不塞进 `SysctlSet`：`SO_RCVBUF` 不等于 `tcp_rmem`
   （一个是单 socket、一个是全局自动调优上限），混用会让调用方以为改的是全局；
4. 能力位 `supports_kernel_tuning()` **尚未存在**（2026-11-11 核对）；部署文档写明「Windows 无 sysctl 等价，容量参数按默认值规划」；
5. `src/os/monitor/fileio_monitor.cpp:159` 读 `/proc/sys/kernel/io_uring_disabled` 属**不适用**（Windows 无 io_uring），
   走「不适用」分支，不要报成 `kPlatformUnsupported`——「不需要」与「做不到」语义不同。
## 5. 上层怎么感知

- 目标契约（接口待补）：返回值 `ErrorCode::kPlatformUnsupported`，`PlatformAbilityError("proc_sys")`；能力位 `supports_kernel_tuning()` 尚未存在；
- 日志：每次 get/set 一条 `LOG_ERROR`，含参数名（如 `net.core.somaxconn`）与 `platform=win32`；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1`：log 后继续（get 返回空、set 视为已忽略），**仍打 error 日志**。
## 6. 对用户的影响

- Linux 上调过 `somaxconn` 的部署迁到 Windows：高并发 accept 会丢连接，且**没有任何配置项能恢复**；
- `tcp_rmem` 调优过的长肥管道吞吐退化（Windows 靠自动调优，改不了上限）；
- 用户可见：运维文档里「调 sysctl」这一步在 Windows 上**直接删除**，不是「换个键名」——
  必须显式写「该平台不支持」，否则运维会照着 Linux 文档改注册表然后以为生效了。
## 7. 验证方式（证明「确实不支持」，不是「实现错了」）

- **`SysctlGet("net/core/somaxconn")`**：Windows 返回 `kPlatformUnsupported`；Linux 返回十进制串（两平台对照，Linux 失败说明测试写错）。
- **返回值内容**：**不是** `"4096"`/`"128"` 等编造值，也不是空串当成功——抓「读不到就给默认值」的实现错误。
- **`SysctlSet` 后 `listen(1024)`**：Windows 的 backlog **不被 clamp**（行为测）；Linux 写 1 后被 clamp——证明「没有全局上限」而非「没接上」。
- **注册表快照对比**：调用前后 `HKLM\...\Tcpip\Parameters` 无变化——证明没有偷偷走注册表。
- **能力位**：`supports_kernel_tuning()==false` 且 UI/文档引用它——防「代码返回错误但 UI 仍宣称可调」。
- **`fileio_monitor` 的 io_uring 项**：走「不适用」分支，**不是** `kPlatformUnsupported`——区分「不需要」与「做不到」。
