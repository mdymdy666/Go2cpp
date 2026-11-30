# tunnel 独立盲复核（D-1 补强）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`（HEAD 的 mux 未含 half-close）。复核者：blind-auditor（新 agent，未参与批 1）。方法：只读批 1 结论后，自行读 `mux.hpp`/`mux.cpp` 的流状态机与 CLOSE、`protocol.cpp` 的帧解码、`net.cpp` 的 EOF 适配；未跑测试。**注意**：工作区有另一 agent 未提交的 tunnel 修复（`mux.hpp`/`protocol.hpp`/`mux.cpp`/`test_mux_session.cpp`），本报告只对 HEAD 负责，不评价该 diff。

## 一、独立清单（P0/P1/P2）

| ID | file:line | 缺陷 | P |
|---|---|---|---|
| TB-1 | `include/go2cpp/tunnel/mux.hpp:218-219`；`src/tunnel/mux.cpp:1110-1128`；`src/tunnel/net.hpp:356`/`net.cpp:2141-2157` | **无 half-close**：收到 CLOSE 即 `MarkPeerClosed`，`MuxStream::Write` 直接失败；CLOSE 同时当 FIN 与 RST；`EofClosingStream` 把 EOF 翻成全关。HTTP“客户端关请求、等响应”无法表达，可能砍断反方向在途响应 | **P1** |
| TB-2 | `src/tunnel/mux.cpp:1110-1128` | CLOSE 的 `code` 被丢弃（只取 `stream_id`），`MuxStream` 无 `close_code()/close_reason()`；正常收尾与 reset、资源超限、协议错误不可区分 | **P1** |
| TB-3 | `src/tunnel/mux.cpp:1104-1109` | 接收队列溢出直接 `FailStream(CLOSE code=1)` 并删流，无按流 credit；默认 `recv_queue_cap=8 MiB` × `max_streams=1024` 最坏 8 GiB/会话 | P2 |
| TB-4 | `src/tunnel/mux.cpp:1085-1100` | Dispatch 的 DATA 分支释放 `m_streams_mutex` 后才 `PushData`；期间本地 `Close()` 已 erase，`PushData` 见 `m_closed` 返回 true 静默丢弃，不回 RST | P2 |
| TB-5 | `src/tunnel/server.cpp`（`SplicePipe::Run` 返回后无条件 `Shutdown`） | 因 `m_stop_ctx` 取消而返回时也执行 `Shutdown`，已进内核缓冲的数据可能被 RST 截断 | P2 |

P0=0，P1=2（与本报告基线 HEAD 一致）。

## 二、与批 1 对比

- **批 1 遗漏：0 条**。TB-1/2/3/4/5 与批 1 T-1..T-5 一一对应；我另核了 `protocol.cpp` 的帧解码（HELLO/OPEN/DATA 的 `ExpectExact`、`kMaxPayload`、`kMaxDataChunk`、`Reader::Remaining` 下溢保护），未发现新的解析类 P1。
- **批 1 误报：0 条**。T-1 的“无 half-close”在 HEAD 成立；T-2 的“code 丢弃”成立（HEAD 的 `Close()` 发 `MakeClosePayload(m_id,0)`，接收侧不保存 code）。
- **批 1 判 P1=2 是否成立：成立**。两处都是协议/语义能力缺失，不是内存安全，但会让 HTTP 语义错、排障不可区分，按项目 P1 口径合理。
- **工作区修复（仅备注，不计入结论）**：未提交 diff 新增 `CloseCode{kNormal,kResourceLimit,kProtocolError,kWriteShutdown}`、`ShutdownWrite()`、`peer_write_closed()`、`close_code()`，并让 `Write` 只看 `m_write_closed/m_eof`；`git diff --stat` 为 274 行含 116 行测试。合入后应重跑 `test_mux_session` 并复核旧对端降级语义（code=3 会被旧端当全关）。

## 三、结论

独立复核确认 tunnel 在 HEAD 上有 P1×2（无 half-close、CLOSE code 丢弃），批 1 判定成立。修复已在工作区进行但未提交，不改变本结论；合入后需重新审查一次。
