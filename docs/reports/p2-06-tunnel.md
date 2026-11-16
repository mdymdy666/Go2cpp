# P2-06 tunnel：Host 模式 502 修复（2026-11-15 深夜）

> 来源：L34 tunnel A4 转 backlog 的 7 条 P2。本轮处理「Host 模式 502 缺口」。

## 1. 已修：Host 模式未注册子域名返回 502

**缺陷**（`src/tunnel/server.cpp` 的 Host 路由）：`--domain` 模式下，Host 头
命中本域后缀、但子域名没有对应隧道时，`route.matched` 保持 false，随后落到
「未匹配」分支——`/` 返回 **200 隧道索引页**、其他路径返回 **404**。
浏览器访问 `missing.example.com` 会看到「隧道目录」而不是网关错误，语义误导。

**修复**：Host 命中本域且子域名字符合法时，`Lookup(candidate)` 失败即返回
**502 Bad Gateway** + `tunnel '<name>' is not registered`。

**测试**：`TestHostModeMissingTunnelReturns502`——`StartStack` 新增可选
`domain` 参数（默认空，不影响现有调用），服务端配 `example.com`；
请求 `Host: missing.example.com` 断言 502 + 消息含 `not registered`；
再请求非本域 Host 断言仍是 200 索引页（不误伤）。

**验证**（`.build-p204`，`go2cpp_tunnel_test`）：
- 修复后 **5,500,463 checks / 0 failures**；
- **变异**：把 502 分支改为落回索引/404 → **failures=2**（红）；
  还原 + touch → 0（绿）。

## 2. 其余 6 条（未做，如实）

| # | 条目 | 状态 |
|---|---|---|
| 1 | 接收线程同步 `Send` | 未做（需改 RelayPipe/发送队列，L） |
| 2 | 重复 stream id | 未做（需审查 `AllocateStreamId` 与跨会话分配） |
| 3 | raw 未 TrackInflight | **代码审查显示已实现**：`client.cpp:798-799` 对 server/local 两条连接都 `TrackInflight`，并有 `InflightGuard` 统一注销——原条目可能已过时，待原审查记录核对 |
| 4 | raw 无空闲超时 | 未做（splice 在内核阻塞，需带 poll 的空闲检测或改造用户态中继，M） |
| 5 | Host 路由 0 覆盖 | 未做（无路由时的兜底行为需产品定义） |
| 6 | （Host 502） | ✅ 已修 |

## 3. 结论

- P2-06：**部分闭环**——Host 模式 502 已修并带测试/变异；其余 4 条未做、
  1 条疑似已过时（TrackInflight）。

## 4. raw 空闲超时已修（2026-11-16 凌晨，续）

**缺陷**：raw 流不建 `MuxSession`，会话级 `idle_timeout_ms` 对它不生效；splice
在两端都空闲时永久阻塞在 poll——空闲连接会一直占用线程与两个 socket。

**修复**（`src/tunnel/client.cpp` `RelayRawStream` 的 splice 分支）：起一个
watchdog 线程，每 100ms 读 `SplicePipe::Stats()`（原子计数，线程安全）；若
`a_to_b + b_to_a` 在 `idle_timeout_ms`（下限 100ms）内没有增长，`Shutdown` 两端
连接，使阻塞在 poll 的 splice 立即返回；`Run` 返回后置 `relay_done` 并 join
watchdog。

**测试**：`TestRawIdleTimeoutClosesConnection`——raw 模式（`GO2CPP_TUNNEL_RAW_STREAM=1`
+ 阈值 0）+ client `idle_timeout_ms=300`；慢服务端收到请求、回响应后保持连接；
断言 5 秒内服务端观察到对端关闭（`peer_closed`）。

**验证**（`.build-p204`，`go2cpp_tunnel_test`）：
- 修复后 **5,500,471 checks / 0 failures**；
- **变异**：watchdog 超时分支改成空操作 → **failures=1**（红）；
  还原 + touch → 0（绿）。

## 5. P2-06 当前状态（更新）

| 条目 | 状态 |
|---|---|
| Host 模式 502 缺口 | ✅ 已修 |
| raw 无空闲超时 | ✅ 已修 |
| 接收线程同步 Send | ⬜ 未做 |
| 重复 stream id | ⬜ 未做 |
| Host 路由 0 覆盖 | ⬜ 未做 |
| raw 未 TrackInflight | ⚠️ 代码审查显示已实现（`client.cpp:798-799`），原条目疑过时 |
