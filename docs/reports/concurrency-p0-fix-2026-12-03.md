# 并发隐患 P0 批修复（H18）— 2026-12-03

- 基线：`feat/isolated` @ `ec298ccc`（真树 `/UserData/CodexWorkSpace/Go2cpp`）。
- 范围：H17 审计 A 类中 P0 5 处（mcp 4 + chat logger 1）；只改锁内 IO，不改对外行为（内容/格式不变）。
- 原则：锁内只保护内存结构（入队/快照），IO/flush 移到锁外。

## 逐处 before / after

| 位置 | before | after |
|---|---|---|
| `mcp/src/server/server.cpp:105` `ProcessMessage` | 持 `m_write_mutex` 调 `WriteMessage`（锁内写 stdout） | 删服务端写锁，交给 `ITransport::WriteMessage` 内部串行化 |
| `mcp/src/server/server.cpp:202` `EmitDirectedNotification` | 同上 | 同上 |
| `mcp/src/transport/stdio_transport.cpp:37` `WriteMessage` | `std::mutex` 内 `fwrite+fputc+fflush` | 锁内只入队 `deque`；唯一 native 写线程在锁外写 stdout |
| `mcp/src/tools/socket_registry.cpp:473` `FileSocketAuditSink::Append` | `m_mutex` 内 `open/write/close` | 锁内只快照 `m_path`，锁外 open/write/close |
| `user/modules/app/chat_server_full/logger.cpp:91` `LogMessage` | `g_log_mutex` 内 `cout<<flush` + 文件 flush | 锁内只入队 `deque`；单写者锁外按 FIFO 写；`Init/Shutdown` 等写者空闲后再动文件 |

## 验证

- 构建：`.build-gmp` → `douyin`、`go2cpp_chat_server_full` = 0 error / 0 warning；`.build-h18-mcp` → `mcp_server` = 0 error / 0 warning（本批 5 文件；全量 8 warning 均为既有文件）。
- mcp 压测（`--workers 4`，20 并发 `tools/call` echo，5s 超时）：5/5 轮 `responses=20/20 ok=True`，`11–15ms`。
- 背压：4KB 管道 + 客户端延迟 0.5s 读，3/3 轮 `20/20`（`0.501s`）。
- chat logger（管道写满 + 1 写者阻塞 + 200 次并发 LogInfo）：修复版 `OK 0ms`；HEAD 旧版 `TIMEOUT`（2s 内未返回）。
- 回归：`verify_concurrency_safety.py --skip-soak` → `checks=9 failures=0`；`verify_live_concurrency.py`（`U26_BIN=.build-gmp`）→ `checks=28 failures=0`。

## 变异（回退为锁内写）

`server.cpp:105` + `stdio_transport.*` 回退到 HEAD 原实现，同场景（20 请求、4KB 管道、客户端 1.5s 不读）：
- 变异版：`threads=6 pipe_write=1 futex_wait_multiple=0`，其余 3 个 worker 卡在 `futex_wait_queue` → **4/4 worker 被钉死**（1 个阻塞在 pipe 写、3 个卡在 std::mutex）。
- 修复版：`threads=7 pipe_write=1 futex_wait_multiple=4` → **0/4 被钉死**（写者转移到 native 线程，worker 全空闲）。
- 说明：本进程 hook 对 FIFO 写走 BlockingRegion（stdio 无 IOManager），客户端一读即恢复，故「5s 超时」判据不成立；此处红判据为 worker M 被钉死（`4/4` vs `0/4`）。HEAD 原版同样表现。

## 残留 / Follow-ups

- `SocketRegistry::Close` 仍在 registry 锁内调用 `audit.Append`（本批只把 Append 内部 IO 移出锁）；建议后续把审计调用移出 registry 锁或换 `sync::Mutex`。
- mcp 退出路径存在既有 `*** stack smashing detected ***`（HEAD 原版同样复现，SIGABRT），非本批 5 处范围，待单独定位。
- 豁免：`src/logging`、`src/log`、`src/config`、`src/hash`、`src/platform`、`src/error`、`src/core`、`src/debug` 因 concurrency 反向依赖，保留 std 原语（改则循环依赖）。
