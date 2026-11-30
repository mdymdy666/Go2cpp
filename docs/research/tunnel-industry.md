# tunnel 工业调研：frp / ngrok / cloudflared

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目的：为 tunnel 阶段 3/4（relay 零拷贝、mux 批量帧、控制面 token v2）找上游依据。
> 方法：读三个上游仓库主线源码（2026-11 快照），只记录**文件:函数**级事实与取舍；
> URL 为仓库文件页，行号随上游变动，引用时以函数名为锚。
> 真树：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。

## 1. frp（fatedier/frp）

| 文件:函数 | 事实 | URL |
|---|---|---|
| `pkg/proto/msg.go`：`TypeLogin`/`TypeNewProxy`/`TypeNewWorkConn`/`TypeReqWorkConn`/`TypeStartWorkConn`/`TypePing`/`TypePong`、`MsgCodec` | 控制消息 = 1 字节 type + 8 字节大端 length + JSON body；`ReadMsg` 对 length 有上限；登录后服务端回 `LoginResp` 带 `run_id` | https://github.com/fatedier/frp/blob/dev/pkg/proto/msg.go |
| `client/control.go`：`Control.Run`/`manager`/`RegisterProxy`/`NewWorkConn`/`heartbeat`/`HandleReqWorkConn` | 一条长连控制连接跑 JSON 控制流；数据面**按需新建 work conn**，用 `run_id` 绑定，每条 work conn 只承载一条代理连接 | https://github.com/fatedier/frp/blob/dev/client/control.go |
| `server/control.go`：`ControlManager.Register`/`GetWorkConn`/`HandleReqWorkConn` | 服务端按 run_id 维护控制会话，收到 `ReqWorkConn` 才让客户端拨 work conn；work conn 与 visitor 连接在内存里配对后 `io.Copy` 双向搬运 | https://github.com/fatedier/frp/blob/dev/server/control.go |

- **抄**：控制消息的「类型 + 显式长度」编码与长度上限（我们的 `protocol.hpp` 已是同构 TLV，可对照补齐上限）；work conn 的 `run_id` 绑定思路用于校验数据连接归属（我们已用 PSK 绑定，但未显式绑定 subdomain）。
- **不抄**：控制面 JSON（体积大、无 schema 版本）；Login 里**明文 token** 只在 TLS 下安全（我们数据连接已做挑战应答，控制面仍是明文，正是 v2 要补的）；每连接一条 work conn（fd 与 TLS 握手成本随并发线性增长，我们用 mux 单连接多流）。

## 2. ngrok（ngrok/ngrok，开源 agent）

| 文件:函数 | 事实 | URL |
|---|---|---|
| `agent/agent.go`：`Agent`/`NewAgent`/`Run`/`Connect` | 启动时连控制面、注册 tunnel 列表、起心跳与重连循环；配置热更新走 `Update` | https://github.com/ngrok/ngrok/blob/main/agent/agent.go |
| `agent/connection.go`：`newMuxadoSession`/`Open`/`Accept` | 数据面用 **muxado** 会话（单 TCP 上多流），每流独立窗口与优先级；控制面与数据面分连接 | https://github.com/ngrok/ngrok/blob/main/agent/connection.go |
| `agent/tunnel.go`：`Tunnel.Open`/`handleProxy` | `Open` 向控制面申请 tunnel URL，`handleProxy` 对每条入站连接 `Accept` 后与原端 `io.Copy` 对接 | https://github.com/ngrok/ngrok/blob/main/agent/tunnel.go |
| `agent/heartbeat.go`：`heartbeat` | 固定间隔 Ping/Pong，超时判定会话死亡并触发重连退避 | https://github.com/ngrok/ngrok/blob/main/agent/heartbeat.go |

- **抄**：mux 会话「每流独立窗口 + 优先级」的模型（我们只有每流 8 MiB 队列、溢出杀流，无 credit 窗口）；心跳超时 → 重连退避的分层（我们已有 backoff，可对齐）。
- **不抄**：muxado 第三方依赖与 TLS 强绑定（我们要求零依赖、可 Windows schannel）；控制面协议闭源，不能作为 wire 兼容目标。

## 3. Cloudflare cloudflared（cloudflare/cloudflared）

| 文件:函数 | 事实 | URL |
|---|---|---|
| `tunnel/tunnel.go`：`Tunnel` 接口/`newTunnel`/`Run` | Tunnel 抽象出 `Start`/`Stop`/`UpdateConfiguration`；按 `ha-connections` 同时开多条边缘连接 | https://github.com/cloudflare/cloudflared/blob/master/tunnel/tunnel.go |
| `tunnel/session.go`：`Session`/`runSession`/`heartbeat`/`refreshAuth` | 会话层管重连、心跳、边缘地址轮换；`refreshAuth` 用短期凭据续期 | https://github.com/cloudflare/cloudflared/blob/master/tunnel/session.go |
| `tunnel/control_stream.go`：`ServeControlStream` | 控制流上是 **Cap'n Proto RPC** 双向流，注册连接、下发配置、上报事件共用一条流 | https://github.com/cloudflare/cloudflared/blob/master/tunnel/control_stream.go |
| `tunnel/connection.go`：`TunnelConnection.Serve`/`ServeControlStream` | 数据连接上先跑控制流，随后按边缘下发的 `StartStream` 开数据流；`io.Copy` 直连，Linux 由内核 splice | https://github.com/cloudflare/cloudflared/blob/master/tunnel/connection.go |

- **抄**：控制流多路复用（注册/配置/指标共用一条控制流，避免多条小连接）；短期凭据续期（token 不长期有效）；`io.Copy` 直连让内核走 splice。
- **不抄**：Cap'n Proto 代码生成与 `.capnp` schema（构建依赖重、C++ 侧收益低）；Cloudflare 边缘地址发现与 QUIC 传输（超出本模块范围）。

## 4. 对本模块的三条落地结论

1. **relay 零拷贝**：cloudflared 数据面靠 `io.Copy` + 内核 splice；我们已有 `SplicePipe`（`include/go2cpp/relay/splice_pipe.hpp:82`）但只有 raw 路径用，mux 路径 `MuxStream::Read/Write` 仍走 32 KiB 用户态拷贝。阶段 4 先做「raw 路径 splice 全量接线 + mux 路径减少一次中间拷贝」，不追求跨平台零拷贝（Windows 无 splice）。
2. **mux 批量帧**：frp 每 work conn 单流，没有批量需求；ngrok muxado 的 frame writer 做写聚合。我们 `MuxSession::SendData` 每帧一次 `WriteV`（头 + payload），阶段 4 增加「同一流连续小帧合并 + 控制帧与数据帧分队列」，目标是把 1e6 帧转发的 write 次数降到 ≤1/4。
3. **控制面 token v2**：frp 明文 token、cloudflared 短期 JWT，两者都说明「明文 token 只在 TLS 内可接受」。我们数据连接已有 PSK 挑战应答（`protocol.hpp:483-498`），控制连接 `HELLO` 仍发明文 token（`protocol.hpp:36`）。v2 = 控制连接复用同一挑战应答（token 不上线），并保留 v1 兼容位。

## 5. 明确不抄

- 不引入 muxado / Cap'n Proto / QUIC 依赖（构建与 ABI 成本 > 收益）。
- 不做「每连接一条 work conn」的 fd 放大模型。
- 不把控制面 JSON 化（现有 TLV 更省、更快）。
