# 并发隐患 · B 类 mcp 批（H25）— 2026-12-03
- 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `0f5ebd24`（H18/A 类之后）。**只换原语，不改粒度/顺序/语义**。
- 前置：`mcp→concurrency` 正向依赖（`transport/http_transport.*`、`llm/agent.cpp` 含 `go2cpp/concurrency/*`），`concurrency` 不 include mcp（无环）→ 可用 `go2cpp::sync::Mutex`；`go2cpp_runtime` 已 PUBLIC 链 `go2cpp_sync`，**mcp 无需改 cmake**。
## 修法
- 字段 `std::mutex` → `go2cpp::sync::Mutex`；`std::lock_guard<std::mutex>` 模板参数同换（`lock()/unlock()/try_lock()` 满足 BasicLockable，标准 RAII 直接可用）；9 个 .cpp 与 8 个 .hpp 各补 `#include "go2cpp/sync.hpp"`。
- `socket_autoregister.cpp` 的全局 `g_auto_mutex` 改函数内 leaky 静态 `AutoMutex()`（同 `src/math/rand.cpp:106`）：`sync::Mutex` 等待队列在 `Impl` 里，析构后再加锁会解引用空指针；锁语义不变。
## 逐文件改动（处数 = 原语替换；括号内为 H17 标 B 行数）
| 文件 | 处数（H17） | 明细 |
|---|---|---|
| `plugin/plugin_loader.cpp` + `.hpp` | 8（8） | `Targets().mutex` 1 声明 + 3 guard；`NotificationHub::m_mutex` 3 guard + 1 声明 |
| `retrieval/document_store.cpp` + hpp | 14（13） | 13 guard + 1 声明（`m_mutex`） |
| `retrieval/tool_retriever.cpp` + hpp | 19（18） | 18 guard + 1 声明 |
| `server/registry.cpp` + hpp | 22（21） | 21 guard + 1 声明（含移动构造/赋值双锁） |
| `server/server.cpp` + hpp | 5（4） | `m_sink_mutex` 4 guard + 1 声明 |
| `tools/socket_autoregister.cpp` | 11（11） | 全局锁 1 + 10 guard |
| `tools/socket_registry.cpp` + hpp | 23（19） | `SocketRegistry::m_mutex` 17 guard + 1 声明；审计汇 2 guard + 2 声明 |
| `transport/http_transport.cpp` + hpp | 11（9） | `m_sessions_mutex` 8 guard + 1 声明；`NotificationTarget::mutex` 2 guard + 1 声明 |
| `vector/embedding.cpp` + hpp | 5（4） | 4 guard + 1 声明 |
| **合计** | **118** | 9 cpp + 8 hpp |
## 未换（有理由）
- `stdio_transport.hpp:47 m_write_mutex` + `.cpp:15/36/64/79`：与 `std::condition_variable m_write_cv` 的 `wait(unique_lock<std::mutex>&)` 绑定；锁内只操作队列，IO 已由 H18 移到 `WriterLoop` 锁外。已加注释。
- `vector_index.hpp:78` + `.cpp` 11 行 `std::shared_mutex`：`go2cpp::sync` 无读写锁原语；换 `sync::Mutex` 会把并发读串行化（性能语义变化），且锁内纯内存（Save/Load 快照与文件 IO 在锁外）。保留并注明。
- `mcp/tests/**`（测试进程，C 类）不在范围。
## H17 误标复核：1 处 B 实为 A
- `socket_registry.cpp:1002 Close`（H17 标 B，报告行号 ≈994）：锁内 `ProbeFd`（readlink/getsockopt 系统调用）+ `audit.Append`（open/write/close 文件 IO）+ `::close(fd)`。H18 报告已自认该残留（"Close 仍在 registry 锁内调用 audit.Append"）。按任务第 3 条按 A 处理：换 `sync::Mutex` 让等待者 park，保留锁内 fail-closed 原子性（审计先落盘再 close），不改语义。
- 其余 8 文件逐行复核锁内纯内存：embedding 计算在锁外、handler/sink 在锁外调用、socket Probe 在锁外、SSE 队列投递在锁外。
## 验证（`.build-h18-mcp`：GO2CPP_WITH_MCP=ON + MCP_BUILD_TESTS=ON）
- 逐文件：9 个 .cpp 每改一次 `--target mcp_core` 编译，均 0 error。
- 链接：`mcp_server`、`mcp_agent`、17 个 mcp 测试目标全 0 error。
- ctest：`json_rpc/registry/tools/vector/validation/retrieval` **6/6**；`process/robot_control/plugin_notify/monitor_client/monitor_tools/socket_tools/socket_whitelist/monitor_boundaries/monitor_capacity/monitor_concurrent_tools/monitor_args_fuzz` **11/11** → 合计 **17/17**。
- 压测（stdio，`--workers 4`，20 并发 `tools/call` echo，5s 超时）：5/5 轮 **20/20**，11–13ms（H18 基线 11–15ms）。
- 回归：`verify_concurrency_safety.py --skip-soak` → **checks=9 failures=0**；`verify_gmp.py` → **19/1**，唯一失败 C3（`gmp=14 base=12`：30080 已切 GMP 后脚本仍按 bento 对照，判据 `threads_100 < base_threads` 失效；被测 30199 与 30080 同为 `.build-gmp`，douyin 二进制 mtime 18:22 早于本轮 mcp 改动，与 mcp 无关）。
## 变异
`document_store.{cpp,hpp}` 全量 `go2cpp::sync::Mutex`→`std::mutex`：grep 0→**14**；`test_retrieval` 编译通过、**144 断言 0 失败**（B 类临界区纯内存、无死锁红绿，与 H23 一致）；还原后 grep→**0**、144/0。验收证据：`grep -rn "std::mutex" mcp/src mcp/include` 仅剩 stdio 的 cv 绑定 4 行 + 注释 1 行。
## 结论
H17 mcp B 类 121 行中可换原语的 **118 处全部换到 go2cpp::sync::Mutex**；H17 口径余 12 行（stdio 的 cv 绑定 1 行 + vector_index 的 shared_mutex 11 行），加同族使用共保留 17 处（stdio 1 声明 + 4 使用、vector 11 使用 + 1 声明），均有硬约束并有注释。复核发现 1 处 B 实为 A（SocketRegistry::Close），按 A 换原语、保留 IO 语义。
- 遗留（非本批、不在权限）：全量 `cmake --build .build-h18-mcp` 时 `tunnel-client` 链接失败——`cmake/Go2CppTunnel.cmake:51` 把 `src/metrics/metrics.cpp` 编入 `go2cpp_tunnel` 但未链 `go2cpp_sync`（H24 换 metrics 锁后暴露）；mcp 各目标不受影响。
