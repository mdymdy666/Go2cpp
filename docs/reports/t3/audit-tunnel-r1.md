# tunnel D 阶段审查 r1（缺陷猎手）

> 基线：`feat/isolated` @ `b622627`。范围：`src/tunnel/**`（7 文件 9,880 行）+ `include/go2cpp/tunnel/**`（6 文件 4,979 行），共 14,859 行。
> 方法：重点读 mux 流状态机/CLOSE 语义、协议帧、server Stop/raw splice、client 重连；对历史 §8.5「P1 不修」逐条复核当前代码。
> 审查者：batch5-audit（r1）。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| T-1 | `include/go2cpp/tunnel/mux.hpp:218-219`（只有 `m_closed`/`m_eof` 两个 atomic bool）；`src/tunnel/mux.cpp:1110-1128`（`DecodeClose` 只取 `close.stream_id`） | **无 half-close**：收到对端 CLOSE 即 `MarkPeerClosed`，此后 `MuxStream::Write` 直接失败；CLOSE 同时当 FIN 与 RST。`include/go2cpp/tunnel/net.hpp:356` `EofClosingStream` 把 EOF 翻译成全关（`net.cpp:2141-2157`） | 对端单向关闭后无法回写响应（HTTP「客户端关请求、等响应」语义无法表达）；可能砍断反方向在途响应 | **P1** |
| T-2 | `src/tunnel/mux.cpp:1110-1128` | CLOSE 的 `code`（0 正常/1 溢出/2 协议错误）被丢弃，`MuxStream` 无 `close_reason()`；上层无法区分优雅收尾与 reset | 重试/计费/日志语义丢失；`FailStream` 与正常 Close 不可区分 | **P1** |
| T-3 | `src/tunnel/mux.cpp:1104-1109` | 接收队列溢出直接 `FailStream`（发 CLOSE code=1 并删流），无按流 credit 窗口；默认 `recv_queue_cap=8 MiB` × `max_streams`（默认 1024）最坏 8 GiB 排队 | 慢消费者被直接杀掉（不是背压），发送端无减速信号 | P2 |
| T-4 | `src/tunnel/mux.cpp:1085-1100`（Dispatch 的 kData 分支） | 释放 `m_streams_mutex` 后再 `PushData`；期间本地 `Close()` 已 `erase`，`PushData` 见 `m_closed` 返回 true 静默丢弃，不回 RST | 关闭瞬间对端已发数据被丢，对端认为送达（历史 #4，未修） | P2 |
| T-5 | `src/tunnel/server.cpp`（`SplicePipe::Run` 返回后无条件 `Shutdown`） | `Run` 因 `m_stop_ctx` 取消而返回时也执行 `Shutdown`，已进内核缓冲的数据可能被 RST 截断 | 关闭期 raw 响应尾部截断（历史 #13，未修） | P2 |

## 已核验修复（正面）

- #3 `MuxStream::Read` 已改为「队列空才返回 EOF」，Close 后先排空（报告 §8.5 有 `TestCloseDrainsReceivedQueue` + 变异）。
- #5 `SendData` 发送前查流表，流已移除返回 false（`TestSendDataRejectsClosedStream`）。
- #9 `MuxConfig::max_streams` 在 OPEN 分支检查，超限回 CLOSE(code=1)（`TestStreamLimitRejectsOpen`）。
- #10 CLOSE 走独立高优先级队列，队列满降级同步发送（`TestCloseSurvivesControlQueueOverflow`）。
- #11 `ServeRawStream` 等绑定改 100 ms 分片并查 stop，Stop 9831 ms → 198 ms（`TestRawBindInterruptedByStop`）。
- #12 raw 前缀写改 64 KiB/3 s 分段并查 stop（无独立用例，报告已如实标注）。

## 结论

**P0=0，P1=2，P2=3，P3=0**。P1 集中在 mux 的 CLOSE 语义（无 half-close + code 丢弃），报告 §8.5 明确「不修」但未给出可接受的替代方案或版本兼容计划。
