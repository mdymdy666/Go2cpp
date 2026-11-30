# network 独立盲复核（D-1 补强）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。复核者：blind-auditor（新 agent，未参与批 1）。方法：只读批 1 结论后，自行抽查 HTTP/1 报文解析、WebSocket 帧、HTTP/2 流控、HTTP/3 证书校验；未跑测试。

## 一、独立清单（P0/P1/P2）

| ID | file:line | 缺陷 | P |
|---|---|---|---|
| NB-1 | `src/network/http2/connection.cpp:838-841` | 收到 SETTINGS `INITIAL_WINDOW_SIZE` 时对所有流 `window += delta`，不校验结果 ≤ 2^31-1（RFC 9113 §6.9.2 要求超限即 `FLOW_CONTROL_ERROR`） | P2 ✅ 已修（C42，2026-11-27） |
| NB-2 | `src/network/http2/connection.cpp:1396-1408` | `WINDOW_UPDATE` 的连接级窗口与流级窗口均直接 `+= increment`，同样不校验 2^31-1 上限——**批 1 只报了 SETTINGS，漏了这条更常走的路径** | P2 ✅ 已修（C42，2026-11-27） |
| NB-3 | `src/network/http2/connection.cpp:996-1008` | HEADERS 无 END_HEADERS 时同步循环等 CONTINUATION，无组装超时；对端不发且无读超时则接收线程无限阻塞（单连接 DoS 面） | P2 |
| NB-4 | `src/network/websocket.cpp:938` | Close 帧把含 2 字节 code 的原始 payload 赋给 `message.payload`，与 `close(code,reason)` 不对称；调用方按 reason 解析会多 2 字节 | P3 |

P0=0，P1=0。

> **修复状态（C42，2026-11-27）**：NB-1 / NB-2 已修。`src/network/http2/connection.cpp` 新增 `kMaxFlowControlWindow`（2^31-1）与累加前预检：SETTINGS 变更（§6.9.2）与连接级 `WINDOW_UPDATE`（§6.9.1）超限 → `GOAWAY(FLOW_CONTROL_ERROR)` + 关闭连接；流级 `WINDOW_UPDATE` 超限 → `RST_STREAM(FLOW_CONTROL_ERROR)` + 关闭该流（连接存活）。测试 `tests/network/test_connection.cpp` 场景 12（正常增量 + 三处溢出），变异（上限常量提到 int64 max）13 条断言红 → 还原绿；`.build-h2fix`（Release）`go2cpp_connection_test` failures=0。

## 二、与批 1 对比

- **批 1 遗漏：1 条（NB-2，P2）**。批 1 N-1 只覆盖 SETTINGS 的窗口累加；WINDOW_UPDATE 两个分支都无上限校验，位置在 `connection.cpp:1396`（连接级）与 `:1408`（流级）。
- **批 1 误报：1 条**。N-3 称 `Client::m_idle_socket` “类注释未声明线程安全约束”，但 `include/go2cpp/network/http.hpp:490` 已明确写“开启后实例内部缓存一条空闲连接，**不可跨线程/Fiber 并发使用**”。契约已声明，N-3 不成立（实现仍非线程安全，但这是文档已声明的使用约束）。
- **批 1 判 P1=0 是否成立：成立**。复核了 HTTP/1 `Content-Length`/chunked 的长度与溢出检查（`http.cpp:667-751`）、WebSocket 64 位长度/控制帧/最大载荷（`websocket.cpp:698-720`）、HTTP/3 `verify_peer` 无信任根即拒连（`quic/picoquic_connection.cpp:300-345`），未发现内存破坏或校验绕过。

## 三、结论

独立复核未发现 P1，批 1 的 network P1=0 可采纳；补 1 条 P2（WINDOW_UPDATE 上限）并纠正 1 条误报（N-3）。

- **补充（C42，2026-11-27）**：NB-1/NB-2 已修并加入回归，详见上节「修复状态」。
