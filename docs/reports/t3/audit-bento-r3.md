# bento D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。目标：推翻 r1 的 P1=0；为每条 P2 构造反例；划清「已审范围」与「全模块」的边界。

## 对 r1 结论的挑战

| r1 项 | 构造的反例 | 结果 |
|---|---|---|
| B-1 无读超时（P2） | 客户端每 60 s 发 1 字节请求头，保持 64 KiB 上限内 | **成立**：`recv` 无 deadline（`http_server.cpp:546/626`），连接 Fiber + fd 常驻；slowloris 成立，维持 P2 |
| B-2 无注入缝（P2） | 想用假时钟触发 FEC/拥塞超时 | **成立**：`PeerHub`/`Relay` 为 final 且 0 虚函数，只能真 socket 回环；维持 P2（扩展性，非正确性） |
| B-3 handler 内 Stop（P2） | 在 handler 里调 `Stop()` | **成立**：`http_server.cpp:421` 直接 `manager->shutdown()`，当前 Fiber 属于该 manager → 自等待挂起。文档 `hpp:36-37` 已禁止 → 契约外，维持 P2 |
| B-4 死代码（P3） | 设 `worker_threads=4` 期望 4 个连接线程 | **成立**：`WorkerLoop` 无调用点，`worker_threads` 只映射 `processor_count`（报告 §8 B-07）；维持 P3 |
| B-5 旧入口叶子化（P3） | 用 `ToGo2Cpp` 桥接两层 Wrap 链 | **成立**：`bridge.hpp:349-352` 仍叶子化；新入口需显式调用；维持 P3 |
| B-6 SessionTable（P3） | `RemoveClient` 在 `MutableEntryLocked` 后使用旧 `clients` 引用 | **推翻**：offset 在 COW 前算好，之后不再解引用 `clients`（`session_table.cpp:218-226`）→ 无悬垂，降为「已核验安全」 |

## 对 r2 结论的挑战

- r2「B-01/B-02/B-04 默认值/B-06 新入口均在 HEAD」：复核 4 点**成立**。
- r2「3 处内部/时效问题」：逐条重读**成立**；补一处：§10 S-05 仍把 B-04 与 B-03 并列「需修 P2（2 条）」，而 B-04 只剩 base 子项 → 表述过时（同 r2 第 1 点）。

## 新发现（对抗中产生）

- **A-1（P3）**：`B-04` 修复只降默认值，未改 base 的「按声明长度 `resize` 再读」（报告指 `src/network/websocket.cpp:712`）。1000 连接 × 1 MiB 声明帧 = 1 GiB 预分配，仍可被单连接放大；bento 层无连接级内存记账。
- **A-2（P3）**：`HttpServer::Stop` 先 `m_manager.reset()` 再 `manager->shutdown()`（`http_server.cpp:420-422`）；若 `shutdown()` 抛异常（未标 noexcept 时），`m_manager` 已空、活动表已 shutdown，后续 `Stop` 幂等分支直接返回，无二次清理机会。
- **A-3（P3）**：`max_requests_per_connection` 的 clamp（`:36-37`）保证 ≥1，但 `http_server.hpp:137` 的默认 100 与文档 `:26`「未实现读超时」并列，运维会误以为 100 次请求后必然关闭（实际受 keep-alive 与客户端行为影响）。

## 未覆盖分支（如实）

1. 45 个 cpp 中仅深读 8 个：`coap/mqtt/socks5/crypto/keystore/udp_batch/udp_transport/file_transfer/link/backoff/token_pairing/omni_server/ws_server.cpp/http_server.cpp` 的其余部分未逐行。
2. 未跑 `ctest -R bento`（历史 60 tests / 59 passed / 1 skipped），未复跑 `bento_test_hardening` 89 checks。
3. Windows 路径（`ws_server.cpp:461-468` 的可 join 线程注释）无实机证据；TLS/PSK 路径未审。

## 结论

**P1=0 仅在「已审 8 文件」范围内成立**；B-6 经反例检验降为「已核验安全」。**收敛判定：有条件收敛**——按 D-2 三轮均无 P1，但 bento 的 37 个未审 cpp 不能据此判安全，父 agent 若要求全模块结论，需追加一轮针对性审查（优先 `omni_server`、`crypto/keystore`、`socks5/coap/mqtt` 解析器）。

> r4 覆盖其余 38 个 cpp（P2=2/P3=6，P0/P1=0）：docs/reports/t3/audit-bento-r4.md
