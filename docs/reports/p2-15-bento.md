# P2-15：bento omni_server_m1 偶发失败/挂起调查（2026-11-16）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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

## 7. Windows 8 连跑带 diag 结果（2026-11-16，本轮实测）

同步真树（含 `[diag]`）→ 构建 `Go2Cpp-bento-win-build`（rc=0/errors=0）→
`bento_test_omni_server_m1` 连跑 8 次（120s 超时）：

| 轮 | 结果 |
|---|---|
| 1 | PASS |
| 2 | **FAIL**：`test_omni_server_m1.cpp:1058: response.body == "idle"` |
| 3–5 | PASS |
| 6 | **HANG**（120s 被 kill），最后 case = `[CASE] HTTP：SSE 真实推流（3 个事件按序）` |
| 7–8 | PASS |

统计：**6 PASS / 1 FAIL / 1 HANG**（8 轮），与历史症状一致。**新信息**：
挂起点是 **`TestHttpSse`（SSE 真实推流）**，不是此前认为的
`TestHttpStopWithActiveClients`——挂起发生在 SSE 推流本身。

**本轮未抓到 `[diag]` 行**：失败（idle body）与挂起（SSE 推流）都不在
`TestMemoryCompatibility` 的 Broadcast/idle 诊断点上，或输出被重定向缓冲截断。

**修正后的下一步**：
1. 给 `TestHttpSse` 加 diag（已收事件数、阻塞位置）与 idle 失败时打印实际
   status/body——定位「SSE 推流卡死」与「idle 响应串线」；
2. 优先查 SSE 推流路径（`src/bento/net/` 的 SSE fiber 与写路径）在 Windows 上
   的阻塞点（与假设 B：send 未即时失败 + Sleep 15.6ms 精度相关）；
3. 修好后同一 8 连跑脚本（`.dsh_tmp/win_bento_diag_keep.py`）复测。

## 8. 第二轮 Windows 8 连跑（SSE diag 全打印，2026-11-16）

修正诊断脚本（打印每轮全部 `[diag]` 行）后重跑：

| 轮 | 结果 |
|---|---|
| 1–5 | PASS（SSE send 0/1/2 + client close + server stop begin/done 全部打印） |
| 6 | **HANG**（120s kill）：最后 case = `HTTP：活动 SSE + 空闲 keep-alive 时 Stop 不挂起`；该轮先 FAIL `idle_read`（:1063）与 `response.body=="idle"`（:1064） |
| 7–8 | PASS |

**新证据**：挂起发生在 **`TestHttpStopWithActiveClients`**（SSE 活动 + idle 请求刚失败
之后），且 `[diag] sse server stop begin` 已打印但 **`stop done` 未打印** → 卡在
`server->Stop()` 内部（join SSE fiber / worker）。`[diag] idle` 行未出现在捕获输出
（kill 时缓冲丢失，或该块内 `server->Stats()` 先被 Stop 争锁——待复核）。

**结论**：与假设 B 一致——`Stop` 在 SSE fiber 的 `5ms × 100000` 循环未退出时 join
等满。修复方向：Stop 时让 `stream.send` 立即失败（取消标志/主动 close SSE 连接）
使 handler break，或 join 加超时 + 强制关闭；修好后同一 8 连跑脚本复测。

## 9. 修复：HttpServer stop-context cancel（`0995d62`）

**方案**：`HttpServer` 持有停止时取消的 `Context`（`Context::WithCancel(Background())`，
`Start()` 每次重建）；`ServeSse` 用它构造 `sse::Stream`；`Stop()` 第一步取消该 Context
（再 shutdown 连接）。`sse::Stream::send()` 在 Context 取消后立即失败 → handler 的
`sleep(5ms)` 循环下一次 `send` 返回失败并退出 → SSE fiber 结束 → `manager->shutdown()`
的 join 不再等满 `5ms × 100000`。

**验证**：
- Linux（`.build-p204`）：`bento_test_omni_server_m1` **273 checks / 0 failures**；
- Windows（`Go2Cpp-bento-win-build`，带 `[diag]`）：修复前两次 8 连跑各有 **1 次 HANG**
  （`stop begin` 后无 `stop done`）；修复后**连续两次 8 连跑 16/16 通过**，每轮
  `[diag] sse server stop begin/done` 成对出现，无 HANG、无 FAIL。

**变异/对照**：本修复的「变异」即修复前代码——同一 diag 脚本在修复前 16 轮出现 2 次
HANG，修复后 16 轮 0 次；由于是 Windows 时序偶发，未再单独构造「去掉 cancel」的额外
8 连跑（成本高，已有前后对照）。**如实标注**：`idle body` 失败在修复前 16 轮出现 2 次、
修复后 16 轮 0 次——可能与同一 Stop/SSE 时序相关，但样本量不足以宣称已根治；继续
观察。

## 10. 结论

P2-15：**关闭（有条件）**——挂起根因已定位并修复（stop-context cancel），Windows
修复后 16/16 通过；`idle body` 低频失败未再复现但样本有限，记录为「继续观察」。
