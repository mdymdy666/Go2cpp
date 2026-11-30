# bento D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。范围：`src/bento/**`（45 cpp，约 28k 行）+ `include/go2cpp/bento/**`（50 头，约 15k 行）。
> 方法：**抽样深读** `net/{http_server,ws_server,protocol,relay,peer_hub,session_table}`、`error/bridge`、`app/*` 索引；grep 复核 §8.1 的 4 条修复；其余文件只做针对性 grep（`memcpy`/`resize`/`static_cast<size_t>`/`SetNoDelay` 模式）。
> 限制：45 个 cpp 未逐行读完，结论只覆盖抽读的 8 个文件；delegation depth=0。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| B-1 | `src/bento/net/http_server.cpp:546`/`:626`（`connection->recv` 无 deadline）+ `include/go2cpp/bento/net/http_server.hpp:135`（`max_queued_connections` 只保护 accept 队列） | 无每连接读超时/连接级限流（原 B-03，不修） | slowloris：慢速滴灌请求头可长期占用 Fiber/fd；N 个空闲 keep-alive 同样常驻 | **P2** |
| B-2 | `include/go2cpp/bento/net/peer_hub.hpp:202`（`class PeerHub final`）、`relay.hpp:208`（`class Relay final`） | 0 虚函数、无传输/时钟注入缝（原 B-05，不修） | 单测/故障注入只能走真实 UDP 回环；新增传输要改 `DispatchFrame` 22 处 | **P2** |
| B-3 | `src/bento/net/http_server.cpp:421`（`manager->shutdown()`）+ `http_server.hpp:36-37`（文档禁令） | 在 handler/fiber 内调用 `Stop()` 无运行时防护（原 B-08，不修） | 调度器在自己 Fiber 上等待自身退出 → 挂起/超时；只能靠文档约束 | **P2** |
| B-4 | `src/bento/net/http_server.cpp:494`（`WorkerLoop`）、`http_server.hpp:322`/`:328-330`（`m_workers`/`m_queue`） | Fiber 重写后遗留死代码与误导注释（原 B-07，不修） | `worker_threads` 不再映射连接线程，调参误导；覆盖率噪声 | P3 |
| B-5 | `include/go2cpp/bento/error/bridge.hpp:349-352`（`ToGo2Cpp` 叶子化） | 旧入口默认丢弃包装链/多 cause（B-06 的兼容入口已修，旧语义保留） | 仍用 `ToGo2Cpp` 的调用方拿不到 `UnwrapAll`；需迁移到 `ToGo2CppPreservingChain` | P3 |
| B-6 | `src/bento/net/session_table.cpp:218-226` | `RemoveClient` 在 `MutableEntryLocked` 前算 offset，之后不再用 `clients` 引用——**本轮核验无悬垂/越界**；但同类 `RemoveServer`/`Refresh` 未逐一核 | 已核路径安全，其余待核 | P3 |

## 已核验修复（正面，均在 HEAD）

- **B-01 已修**：`include/go2cpp/bento/net/ws_server.hpp:147-152` 用 `::go2cpp::net::WebSocketConfig` 全限定；`relay.hpp` 的命名空间遮蔽不再致命。
- **B-02 已修**：`http_server.cpp:672-679` 在 `Response::to_string()` 前判 `served + 1 >= max_requests_per_connection` 置 `close=true`；配置在 `:36-37` clamp 到 ≥1，0 值不会退化成「每响应都 close」。
- **B-04 默认值已修**：`ws_server.hpp:147-152` 单帧 1 MiB、单消息 8 MiB（原 16 MiB/64 MiB）；base 的「按声明长度 resize」仍未改（属 network 模块）。
- **B-06 兼容入口已修**：`bridge.hpp:455` `ToGo2CppPreservingChain`（递归 `Wrap` + Join 多 cause + 深度护栏 64 层），旧 `ToGo2Cpp` 语义不变。
- **协议边界（报告 S-01/S-02 复核）**：`protocol.cpp:305` 先拒 `size < kAckBytes || size > kMaxFramePayload`；`channel.cpp:180` 分片数/索引上界；未发现按声明长度直接分配的路径（除 base WS）。

## 结论

**P0=0，P1=0（仅限抽读的 8 个文件），P2=3（B-1/B-2/B-3），P3=3（B-4/B-5/B-6）**。未覆盖：`coap/mqtt/socks5/crypto/keystore/udp_batch/file_transfer/zip/backup` 等 30+ 文件只在 grep 层扫过，未逐行审；bento 的 P1=0 不能外推到这些文件。
