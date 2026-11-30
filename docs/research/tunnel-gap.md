# tunnel 差距矩阵（阶段 ② / ③）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `c0fb553`（调研 commit）。真树 `/UserData/CodexWorkSpace/Go2cpp`。
> 方法：逐项读当前代码核对，不引用旧报告结论；「已落地」项给出 file:line 证据，
> 「差距」项给出影响、优先级与本轮处置。行号对应当前 HEAD。
> 工业对照见 `docs/research/tunnel-industry.md`（frp/ngrok/cloudflared）。

## 1. 已落地（本轮核实，不再重复开发）

| # | 能力 | 证据 | 结论 |
|---|---|---|---|
| A1 | mux 批量帧 | `src/tunnel/mux.cpp:846-900`：16 帧/批，帧头 + stream_id 拼栈缓冲，body 作 iovec 第二段直写入参，注释与实现一致（`protocol.hpp:113` `kMaxSendBatchFrames=16`） | **已落地**；一次 `WriteV`、零中间拷贝。剩余优化空间是「跨流聚合」与「控制帧合批」，收益小 |
| A2 | raw 数据面零拷贝 | 服务端 `server.cpp:3420-3425`（`SplicePipe`），客户端 `client.cpp:1210-1218`（splice 优先、RelayPipe 回退） | **已落地**；Windows 无 splice，回退用户态 32 KiB 拷贝（平台限制） |
| A3 | 控制面 token v2 | `server.cpp:2523-2600` 先发 16B 挑战、只校验 AEAD tag、HELLO 里不再比对明文；`client.cpp:489-550` 回 tag | **已落地（鉴权面）**；残留见 B1 |
| A4 | 半关闭 FIN/RST 区分 | `protocol.hpp:143-155` `CloseCode::kWriteShutdown`；`mux.hpp` `ShutdownWrite`/`peer_write_closed`（C54） | **已落地**（兼容式扩展，旧对端降级为全关） |
| A5 | 控制帧与数据面解耦 | `src/tunnel/mux_aux.hpp:55-80`：PONG 普通队列 + CLOSE 专用队列 + 独立发送线程 | **已落地**；CLOSE 不丢，PONG 可丢 |
| A6 | 每流接收队列上限 | `mux.hpp:121-122` `recv_queue_cap`（默认 8 MiB），溢出 `FailStream(code=1)` | **已落地但语义是「杀流」不是背压**，见 B2 |

## 2. 真实差距（按优先级）

| # | P | 差距 | 位置 | 影响 | 本轮处置 |
|---|---|---|---|---|---|
| B1 | **P1** | **控制连接 HELLO 仍发送明文 token**：`hello.token = m_config.token`，注释自认「控制连接保持明文 token」 | `src/tunnel/client.cpp:580-585` | token 是长期凭证；未启 TLS 时同链路旁路可嗅探，PSK 挑战只保护「谁在线上」，不保护「线上有没有密码」 | **本轮修**：控制连接置空 token；`GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN=1` 回退旧行为（兼容旧服务端） |
| B2 | **P1** | **无按流 credit 窗口**：发送端无减速信号，慢消费者流队列满即被杀 | `mux.hpp:121-122`、`mux.cpp:522-524`、`mux.cpp:1049-1054` | 慢消费者不是被背压而是被断开；库层 `max_streams=1024` × 8 MiB ≈ 8 GiB 最坏排队 | 本轮**不做**：需要新帧类型 `WINDOW_UPDATE` + 两端状态机，超出本轮预算；矩阵留作下一轮 P1 |
| B3 | P2 | raw 绑定期不监听 `m_stop_ctx`（默认 10 s `raw_bind_timeout_ms`） | `server.cpp:1492-1497` | `Stop()` 最坏等 10 s/流，并发时叠加 | 本轮**不做**（正确性修复，非架构） |
| B4 | P2 | `Dispatch` 释放流表锁后 `PushData`，与本地 `Close()` 竞态静默丢尾帧 | `mux.cpp:1037-1049` | 关闭瞬间对端已发数据丢失且不回 RST | 本轮**不做**（旧报告已判「不修」，改动面大于收益） |
| B5 | P2 | 接收侧每帧从 8 KiB 栈缓冲解析，payload 再拷入 `Frame` | `mux.cpp:313-360`（`FrameReader::Next`） | 1e6 小帧时 syscall 与分配次数偏高 | 本轮**不做**：批量发送已解决写侧，读侧收益需单独基准；留待 L1 数据决定 |
| B6 | P2 | 无会话级「已排队字节」上限，只有每流上限 | `mux.cpp:987-999`、`mux_aux.hpp` | 对端可开满流表后每流灌 8 MiB | 本轮**不做**（与 B2 同一根因，一起做才有意义） |
| B7 | P3 | `FrameReader::Next` 对未知帧类型只按长度跳过？无独立计数 | `mux.cpp:1030-1100` | 不可观测的异常流量 | 本轮**不做**（P3） |
| B8 | P3 | splice 错误被 `(void)` 丢弃（raw 路径） | 旧报告 `server.cpp:1526` | 数据面故障不可观测 | 本轮**不做**（P3） |
| B9 | P3 | `MuxStream::NativeFd() == -1` 使 mux 路径永远无法 splice | `server.cpp:3226-3245` 注释自认 | mux 路径只能用户态搬运 | **结构限制，不修**（要零拷贝必须 raw 通道，已有） |

## 3. 阶段 ③ 二次滚动（与工业对照后的再排序）

1. **B1 升为唯一本轮开发项**：frp 明文 Login token、cloudflared 短期 JWT 都指向「凭证不上线」；
   我们的 PSK 挑战已就位，缺的只是把 HELLO 里的明文删掉，改动局部、可变异、可回归。
2. **B2/B6 合并为下一轮 P1**：ngrok muxado 的 per-stream window 是正解；单独加会话上限只是
   把「杀流」提前，不解决背压，故本轮不拆开做。
3. **A1/A2 不再重复投入**：已核实为「批量 writev + iovec 直写」与「双侧 splice」，
   继续优化的边际收益低于 B1 的安全收益。
4. **B3/B4/B8 归入「正确性小修」批次**：不影响架构结论，后续单独轮次处理。

## 4. 验收口径（本轮）

- B1：新增用例断言控制连接 HELLO 的 `token` 为空；`GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN=1` 时
  恢复明文（兼容路径有用例）；变异（把置空改回赋值）→ 用例红。
- 回归：`go2cpp_tunnel_test`（tunnel 全量，125 s 级，`timeout 300`）+ `go2cpp_mux_session_test`。
- 性能：不改数据面，p50 应无回归（对照 `docs/reports/t3/module/tunnel.md` 的 6.0 ms 门限）。
