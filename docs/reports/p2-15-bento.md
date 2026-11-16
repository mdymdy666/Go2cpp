# P2-15：bento omni_server_m1 偶发失败/挂起调查（2026-11-16）

> 现象（接手时已知）：Windows 上 `bento_test_omni_server_m1` 8 连跑 7 过 1 失败
> （`TestMemoryCompatibility`：`link.Broadcast(4,...)==2`、两端
> `PumpUntil(StreamCount()>=2)`、`stats.active>=2`），另有一次 200s 挂起
> （`TestHttpStopWithActiveClients` 的 `idle_client.ReadResponse`/`body=="idle"` 前导失败）。

## 1. Linux 侧复现统计（子任务，`.build-sub-bento`）

- 主流程连跑 **50/50 全过**（每次 273 checks / 0 failures，日志 `/tmp/p215-run50/summary.txt`）；
- 单核竞争加压 **20/20 全过**；
- **Linux 未复现**（失败 0、挂起 0）。

## 2. 变异复现同签名

本地变异（`Broadcast` 强制返回 0 + idle body 改坏）得到与 Windows **同签名**：
`delivered == std::size_t{2}` 失败、两端 `PumpUntil(StreamCount()>=2)` 失败、
`SUMMARY checks=272 failures=6`；还原（touch 绕过 ninja mtime 陷阱）→ 273/0 绿。
ctest `bento_omni_server` + `bento_omni_server_m1` 100% 通过。

## 3. 根因假设（待 Windows 复核）

**A（UDP 接收饥饿）**：`LinkServer::Broadcast` 的
`ConnectedSnapshot→Send` 非原子；Windows `WSAPoll` 对 UDP ICMP 报 `POLLERR`，
而 `UdpSocket::WaitReadable`（`src/bento/net/link.cpp:645-655`）把 `POLLERR`
当致命、丢弃同批 `POLLIN` 且不消费错误 → 接收饥饿/广播帧停摆。

**B（HTTP 200s 挂起）**：SSE fiber 内 `5ms × 100000` 循环，`Stop` 仅 shutdown
socket 后 `manager->shutdown()` join；Windows 上 send 未即时失败 + Sleep 15.6ms
精度 → join 等满循环（前兆 idle 请求失败符合同一路径）。

**反向证据**：交接文档称 `stats.active>=2` 也失败，但本地变异复现同签名时
`[diag]` 显示 peers=2/active=2 → 该条记录可疑，需 Windows 复核第 6 条失败行。

## 4. 本轮改动

只改 `tests/bento/test_omni_server_m1.cpp`（+33/−4，纯 ASCII）：`[diag] broadcast …`
与 `[diag] idle …` 诊断输出（`src/` 未改——没有可定向验证的修复，不盲改）。

## 5. 下一步（Windows）

1. 同步 + 构建带 diag 的 Windows bento build，**8 连跑**，抓失败行的
   `[diag] broadcast peers=…/active=…` 与 `poll_errors/recv_errors`；
2. 若 `peers==2` → 查可靠通道重传/Windows 时序；
   若 `peers<2` → 查 `poll_errors/recv_errors`，实施
   `SIO_UDP_CONNRESET` + `POLLERR` 非致命修复（`link.cpp:645-655`）；
3. 修复后 8 连跑全绿 + 变异（关掉修复 → 红）再关闭 P2-15。

## 6. 结论

P2-15：**未闭环**（Linux 未复现、根因假设待 Windows diag）；已产出可执行的
Windows 诊断步骤与两个定向假设。
