# Q06 · `/proc/sys/*`（内核参数调优）

> 索引见 [README](README.md)。`platform_diff/09-diagnostics.md` §8 已判「不可能」；
> 本文把它拆成**可决策的选项**，并补齐工业实现证据。

## Linux 语义（精确定义）

- `/proc/sys` 是 sysctl 的**虚拟文件系统视图**：`read()` 返回十进制文本；`write()`（root，且受 netns/utsns 限制）**立即生效**、不持久化（持久化由 `/etc/sysctl.d/*.conf` 在启动时重放）。
- 三个典型项与可测语义：

  | 项 | 语义 | 可写测试（能在 CI 里做成断言） |
  |---|---|---|
  | `net/core/somaxconn` | `listen(fd, backlog)` 的 backlog **被内核 clamp 到该值**；5.4+ 默认 4096，更早 128 | 写 1 后 `listen(fd, 1024)`，`ss -lnt` 的 `Send-Q` 显示 1，第 2 个半连接被丢 |
  | `net/ipv4/tcp_rmem` | 三值 min/default/max：接收缓冲自动调优的下限/初始/上限 | 改 max 后新建连接 `getsockopt(SO_RCVBUF)` 的上限变化 |
  | `vm/swappiness` | 0–100，匿名页回收相对文件页的倾向 | 写 100 后 `vmstat` 观察 anon 回收上升 |

- 边界：写入只对**之后创建**的对象生效（`tcp_rmem` 不影响已建立 socket 的 rcvbuf）；`somaxconn` 是全局量，没有 per-socket 版本。

## Windows 为什么没有（API 层证据）

- **没有 `/proc` 文件系统**，Win32 也没有「内核参数命名空间」抽象。`NtQuerySystemInformation`（ntdll，未文档化）返回只读结构体快照，**不能写回**。
- 逐项对应只有**部分**，且没有一项能一一映射：

  | Linux 项 | Windows 最近的东西 | 差在哪 |
  |---|---|---|
  | `somaxconn` | 无。`listen()` 的 backlog 由 AFD 内部截断；`SOMAXCONN` 是 winsock2.h 的编译期常量 `0x7fffffff` | 没有可写的队列上限 |
  | `tcp_rmem` / `tcp_wmem` | 注册表 `HKLM\SYSTEM\CurrentControlSet\Services\Tcpip\Parameters\Tcp1323Opts`（Vista 前有效）+ per-socket `SO_RCVBUF/SO_SNDBUF` | Vista 起接收窗口**自动调优**；显式设 `SO_RCVBUF` 反而**关闭**调优 |
  | `vm/swappiness` | 无 | 内存管理器不暴露页面回收倾向；`SetSystemFileCacheSize` 需 `SeIncreaseQuotaPrivilege`，且只管文件缓存 |
  | TCP ACK/拥塞 | `WSAIoctl(SIO_TCP_SET_ACK_FREQUENCY)`（Windows 10，具体 build **待核实**）或 PowerShell `Set-NetTCPSetting` | 前者是 per-socket ioctl；后者无 Win32 API；**Win7 两者都没有** |

- 注册表这条路的硬伤：写 HKLM 要**管理员**、多数项**重启生效**、键名随版本迁移 —— 与 `15-win7-compat.md` 选定的「钉 `_WIN32_WINNT=0x0601`、一个二进制跑 Win7–Win11」直接冲突。
- 版本锚点：`SO_RCVBUF/SO_SNDBUF`/`listen` 自 Winsock 1.1（Win95/NT4）起可用，Win7 ✅；`WSAIoctl(SIO_TCP_SET_ACK_FREQUENCY)` 仅 Win10+；注册表 `Tcp1323Opts` 只在 Vista 之前生效。**Win7 上唯一可用的是 socket 级选项。**

## 查过的工业实现（版本 + 文件:函数，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 为什么不能用于本项目 |
|---|---|---|---|
| libuv | 1.53.0（快照 `b2f1760`） | `src/win/tcp.c:uv__tcp_listen`（L611）把 backlog 原样交给 `listen(handle->socket, backlog)`（L649），**不 clamp、不读任何系统参数**；`src/win/tcp.c:1314` 只在内部 retry 用 `SOMAXCONN` 常量 | 库层完全不调参。队列上限在 AFD 内部，库改写不了 |
| curl | 8.5.0 | `lib/cf-socket.c:set_ipv6_v6only`（L92）注释（L86–90）写明「Linux 由 `/proc/sys/net/ipv6/bindv6only` 控制，Windows Vista+ 默认 on」，但代码只 `setsockopt(IPV6_V6ONLY)`；`lib/cf-socket.c:Curl_sndbufset`（L364）在 Vista+（L380）**直接 return**，不改 `SO_SNDBUF` | 它证明正确做法是「socket 级选项 + 版本探测」，且主动放弃在 Vista+ 手调缓冲（手调会更慢） |
| CPython | 3.8.2 | `Modules/socketmodule.c:sock_listen`（L3365）`int backlog = Py_MIN(SOMAXCONN, 128)`（L3369），纯编译期常量 | 无运行时探测；`SOMAXCONN` 在 Windows 是 `0x7fffffff`，不能当调参手段 |
| libevent | 2.1.8-stable | `evutil.c:evutil_make_listen_socket_reuseable`（L360）用 `#if defined(SO_REUSEADDR) && !defined(_WIN32)`（L362）把该选项**排除**在 Windows 之外 | 同一个「端口复用」选项在 Windows 语义危险（可强绑已占用端口），说明跨平台不能按名字映射 |

## 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| 读注册表模拟「读 `/proc/sys`」 | 读到 `Tcp1323Opts`、`MaxUserPort`、`LargeSystemCache` 等少数值 | 键名与 sysctl 不成体系；大量项根本不存在；HKLM 部分键要提权读 | 不能做通用抽象 |
| 写注册表调参 | 少数项生效 | 需管理员；多数要重启；Win7/Win10 键名不同；与第三方软件冲突 | 只能进部署文档 |
| 只调 socket 级 | `SO_RCVBUF/SO_SNDBUF`、`listen` 的 backlog、`TCP_NODELAY`、`IPV6_V6ONLY` | 只影响显式设置的 socket；Vista+ 设 `SO_RCVBUF` 会关闭自动调优 | **可行**（见推荐） |

## 产品影响

- `src/os/monitor/fileio_monitor.cpp:159` 读 `/proc/sys/kernel/io_uring_disabled` → Windows 无 io_uring，属**不适用**，不是「需要等价」。
- `include/go2cpp/os/mq.hpp:37` 注释「`max_message_size` 不能超过 `/proc/sys/fs/mqueue/msgsize_max`」→ Windows 无 mqueue 限制，该约束应改为「无上限 + 文档说明」。
- 已设缓冲的位置：`src/bento/net/link.cpp:348`、`src/bento/net/udp_batch.cpp:198`、`src/rd_net/socket.cpp:344/837/1514/1893` —— 在 Windows 上这些调用会**关闭接收窗口自动调优**，现有阈值是按 Linux 调的，需重测。
- 用户可见：Linux 上调过 `somaxconn` 的部署迁到 Windows 后，高并发 accept 会丢连接，且**没有任何配置项能恢复**；`tcp_rmem` 调优过的长肥管道吞吐会退化。

## 需要决策的点

| 选项 | 代价 | 影响面 |
|---|---|---|
| ① **不调参**，用系统默认 | 失去 Linux 的调优手段；极端高并发容量不同；零代码、零权限、零维护 | 全平台默认路径 |
| ② **只调 socket 级**（`SO_RCVBUF/SO_SNDBUF` + backlog 显式传参） | 要自己选值并 A/B；Vista+ 设 `SO_RCVBUF` 关闭自动调优，可能更差；需 `supports_auto_tuning()` 能力位说明 | 仅显式设置的 socket；不需管理员；Win7 可用 |
| ③ **注册表 + 文档要求管理员** | 安装器提权；改完重启；键名跨版本不同；不可移植；测试机需还原快照 | 全机；Win7 与 Win10 行为不同；违反单二进制约束 |

## 推荐

**① 为默认 + ② 为 opt-in，③ 只写部署文档。**

理由：curl 在 Vista+ 主动放弃 `SO_SNDBUF` 调参、libuv 从不碰系统参数，是两个独立项目的同向结论；而注册表方案要管理员 + 重启 + 跨版本键名，违反 `15-win7-compat.md` 的单二进制约束。落地细节：`listen()` 的 backlog 保持**参数透传**（不 clamp、不读系统值）；`SO_RCVBUF/SO_SNDBUF` 只在压测证明有收益时按 socket 设置，并在 API 文档写明「会关闭自动调优」；新增能力位 `supports_kernel_tuning() == false`，让上层 UI 不再承诺「可调 sysctl」。

**用户最终决策（2026-11-10）**：**返回错误**（`kPlatformUnsupported` + log，**不做空接口**）——`SysctlGet/SysctlSet` 返回 `kPlatformUnsupported`，不做注册表模拟、不返回编造值。详见 [`WindowsCantDo/03-proc-sys.md`](../platform_diff/WindowsCantDo/03-proc-sys.md)。
