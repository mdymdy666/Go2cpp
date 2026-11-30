# network D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `b622627`。范围：`src/network/**`（28 文件，含 `http2/`、`http3/`、`quic/`）28,895 行 + `include/go2cpp/network/**`。
> 方法：按「HTTP/1 keep-alive → WS 帧 → SSE → HTTP/2 帧/HPACK/TLS → IO」主路径读实现，对每条边界做反推；未跑全量测试（时间预算），引用报告 §11 B4 复验（10/10）。
> 审查者：batch5-audit（r1）。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| N-1 | `src/network/http2/connection.cpp:838-841` | 收到 SETTINGS `INITIAL_WINDOW_SIZE` 时对所有流 `window += delta`，**不校验结果是否 ≤ 2^31-1**（RFC 9113 §6.9.2 要求超限即 `FLOW_CONTROL_ERROR`） | 对端先发 1 再发 2^31-1，流窗口可累到 2^31+，本端仍接受并继续发 DATA；与对端窗口语义失配，属协议违规未拒绝 | P2 |
| N-2 | `src/network/http2/connection.cpp:996-1008` `AssembleHeaderBlock` | HEADERS 无 END_HEADERS 时同步 `TakeFrame` 循环等 CONTINUATION；若对端不发且连接无读超时，**接收线程无限阻塞**，该会话所有流停摆 | 单连接可低成本拖住一个 worker（DoS 面），无「header block 组装超时」 | P2 |
| N-3 | `include/go2cpp/network/http.hpp:500` `Client::m_idle_socket` | keep-alive 单槽复用无锁；`Client` 类注释未声明线程安全约束 | 多线程共享同一 `Client` 时请求/响应串写、socket 双用；属契约缺口 | P3 |
| N-4 | `src/network/websocket.cpp:938` | Close 帧把含 2 字节 code 的原始 payload 赋给 `message.payload`，与 `close(code,reason)` 不对称（历史 D6，已补文档） | 调用方按 reason 解析多 2 字节 | P3 |

## 已核验无问题（历史缺陷复核）

- **CONTINUATION 交错**：`connection.cpp:1002-1009` 明确「header block 未结束前出现其它帧 = 协议错误」；孤立 CONTINUATION 在分发器 `:1429-1436` 拒绝。
- **PUSH_PROMISE**：`:1423-1431` 直接 `kProtocolError` 并关连接，不跳过（避免 HPACK 动态表失步）。
- **HPACK 表大小顺序**：`hpack.cpp:497-519` 记录 `previous_table_size`，第二条变小即 `kInvalidTableSize`（D10 已修）。
- **TLS 默认安全**：`tls_transport.cpp:303` `SSL_VERIFY_PEER`，`:348-354` 主机名/IP 校验；`verify_peer=true` 为默认（`tls_transport.hpp:123`）。
- **SSE 析构**：`sse.cpp:506-512` `HeadersCommitted` 时 best-effort `close()`，chunked 终止块会发出（D8 已修）。
- **WS 分片首片上限**：`websocket.cpp:969-970` 在 `assign` 前检查 `max_message_payload`（D5 误报复核成立）。

## 结论

**P0=0，P1=0，P2=2，P3=2**。未发现内存破坏/证书校验/HPACK 失步类 P1；风险集中在 HTTP/2 流控窗口的协议上限与 header block 组装的阻塞面。
