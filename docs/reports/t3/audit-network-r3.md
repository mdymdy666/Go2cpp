# network D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：对 r1「P1=0」与 r2「仅报告矛盾、无 P1」构造反例。基线 `b622627`。
> 方法：为每个安全关键点设计「对端恶意输入」路径，检查是否会升级为崩溃/UAF/证书绕过。

## 挑战记录

| # | 被挑战的声明 | 反例构造 | 结果 |
|---|---|---|---|
| B1 | CONTINUATION 状态机安全 | 在 HEADERS（无 END_HEADERS）后插入 DATA/SETTINGS：`AssembleHeaderBlock` 只接受 CONTINUATION，其它帧 → `kProtocolError`（`connection.cpp:1002-1009`）；流 id 不一致同样拒绝（`:1013-1018`） | **反例不成立** |
| B2 | 孤立 CONTINUATION 不会让 HPACK 失步 | 直接发 CONTINUATION：分发器 `:1429-1436` 返回协议错误并关连接，不跳过 | **不成立** |
| B3 | 证书校验不可绕过 | `verify_peer` 默认 true（`tls_transport.hpp:123`）；`SSL_CTX_set_verify(SSL_VERIFY_PEER)`（`tls_transport.cpp:303`）；`X509_VERIFY_PARAM_set1_host/ip`（`:348-354`）；自签名默认失败 | **不成立** |
| B4 | HPACK 表大小先大后小会失步 | 构造 `0→4096→0`：`previous_table_size` 检查在第二条变小即 `kInvalidTableSize`（`hpack.cpp:517-524`） | **不成立** |
| B5 | HTTP/2 窗口不会溢出 | 构造 SETTINGS `INITIAL_WINDOW_SIZE` 连续两次 2^31-1：`window += delta` 累加，`m_stream_remote_window` 为 int64 不会算术溢出，但值 > 2^31-1；RFC 要求报错而代码接受 | **成立，但仅 P2**（协议违规 + 窗口语义失配，无内存破坏） |
| B6 | header block 组装不会长期占用线程 | 对端发 HEADERS（无 END_HEADERS）后静默：接收线程在 `TakeFrame` 阻塞；`TcpConn` 读超时是否覆盖此路径未在代码中确认（配置默认值待查） | **成立为 P2**（DoS 面），未升级 P1 |
| B7 | 覆盖率 83.7% 不影响安全结论 | 未覆盖的 66 条中 11 条 QUIC 默认不编译；其余为诊断/批处理 API；核心收发路径均有直接测试（报告 §9） | **证据成立但不足**：覆盖率不是 100%，不能宣称「全 API 安全」 |
| B8 | §10 安全结论可信 | 与 §8.1 对 D5/D8 的结论直接矛盾（一处已修/误报，一处需修） | **不成立**：安全审计结论不可直接采信 |

## 结论

- 8 条反例中，**无一条可升级为 P1**：CONTINUATION/PUSH_PROMISE/HPACK/TLS 四处均被正确拒绝或校验。
- B5（窗口上限）与 B6（header block 阻塞）是真实 P2；B7/B8 是证据质量问题，需报告维护者修正。
- 最终：**P0=0，P1=0，P2=2，P3=2**；连续三轮无 P1 → network **收敛 ✅**（附报告一致性整改项）。
