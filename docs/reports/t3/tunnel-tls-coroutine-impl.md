# TLS 协程端到端接线（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 分支 `feat/isolated`，验证 HEAD `6c205df`。落地 `tunnel-tls-coroutine.md` 的 P0 与方案 A 传输层；
> `server.cpp`/`client.cpp` 归 25693110（清单 §4，主树当前仍是 TLS 线程模式）。复现：
> `cmake -S . -B .build-tlscoro -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=ON` + 对应 `--build`。

## 1. 结论
- WaitFd 支持同 fd 同事件多等待者：TLS 写协程 WANT_READ 与读协程 POLLIN 不再互相覆盖。
- net.cpp TLS 层全非阻塞：`TcpConn::PollFd` 在协程上下文走 `WaitFd`（握手 / SSL_read /
  SSL_write / 明文 Read/WriteAll/WriteV），API 与调用方零改动。
- 隔离 worktree 临时接线后：1000 并发 TLS 端到端 **1000/1000、server 峰值 12 线程**（旧线程
  模式 6007 线程 / 0 成功）；传输层探针 1000/1000、**6 线程**。

## 2. WaitFd 修复（对齐权威）
- 旧：`map<uint64_t, Waiter>`，key=(fd<<16|events)，后注册者覆盖先注册者 → 丢唤醒。
- 新：`map<SocketHandle, vector<Waiter>>` —— **每 fd 一个 watcher（libuv `uv__io_t`）+ 每等待者
  一个节点（Go runtime `sudog`）**；poll 按 fd 去重、events 取并集；只摘 `revents & (waiter.events
  | POLLERR|POLLHUP|POLLNVAL)` 命中的节点（libuv 按兴趣回调 / Boost.Asio 只完成对应操作）。签名不变。
- TLS WANT 映射沿用 **libuv `uv__io_poll` / seastar `tls.cc` / Boost.Asio `ssl::stream` async_***
  的「WANT → 挂 fd 等待 → 事件后重试 SSL_*」模式；socket BIO 保持非阻塞（`SSL_set_fd` + O_NONBLOCK）。
- 位置：`coroutine.hpp` 的 Waiter / Worker::waiters、WaitFd 注册、WorkerLoop 的 poll/唤醒/超时/Stop；
  Windows Fiber 区段保持 25693110 的实现。

## 3. 验证（Linux，`.build-tlscoro`，Release + `GO2CPP_WITH_TLS=ON`）
| 场景 | 结果 |
|---|---|
| WaitFd 双等待者（同 fd 同 POLLIN） | PASS：first=0 second=0（变异 §5 为 FAIL） |
| TLS echo 1000 并发（真实 TLS 透明层 + 4 worker） | **1000/1000，服务端峰值 6 线程**，1.15 s |
| 端到端 1000 并发（worktree 临时接线） | **1000/1000**，server 峰值 **12** 线程 / client 9，0.64 s |
| 变异：TLS 回退线程模式 | **0/1000**，server 峰值 **6007** 线程 / client 4798，60.7 s |
| `run_pair.py --tls` | **PASS**（证书校验 + 明文探测被拒 + 404 透传） |
| `ctest -R tunnel` | **2/2**（tunnel 83.9 s + tunnel_api；并行压测时 `CV<10%` 曾噪声失败一次，空载复跑通过） |

## 4. 需要 server.cpp / client.cpp 的接线（父 agent 协调 25693110）
1. `TlsEnabledFromEnv()` 旁新增 `TlsCoroutineEnabled()`：`GO2CPP_TUNNEL_TLS_COROUTINE=0` 回退线程（仅变异/回滚）。
2. 两个 `Start`：`if (!TlsEnabledFromEnv())` → `if (!TlsEnabledFromEnv() || TlsCoroutineEnabled())`；栈 32→64 KiB。
3. `FiberRead` 删掉协程内直接 `recv`，统一 `conn->Read`（TLS 必须解密）；`FiberWriteAll` 统一 `conn->WriteAll`。
4. 新增 `CoroutineConnStream`（Read/Write 走 `conn->Read/WriteAll`，`NativeFd()=-1`），替换 `HandlePublic` 的
   `detail::FiberSocketStream(conn, 1000)`。client 本地明文连接无需改。

## 5. 变异（红 → 还原 → 绿）
- WaitFd：注册改回单槽（`waiters[fd].assign(1, waiter)`）→ `first=-1 second=0 done=1` FAIL（第一个
  协程永久挂起）→ 还原 → `first=0 second=0` PASS。
- TLS 协程化：`GO2CPP_TUNNEL_TLS_COROUTINE=0` → 6007 线程 / 0 成功（红）→ 默认（协程）→ 12 线程 / 1000 成功（绿）。

## 6. 剩余
- **Windows TLS 仍 fail-closed**：`net.cpp` 的 `_WIN32` 分支无 Schannel 实现（不在本次范围）。
- mux 写锁：`MuxSession::SendData` 持 `m_send_mutex` 调 `WriteV`，协程等待时持锁；1000 并发未触发
  （写立即成功），慢客户端/大响应建议后续改「每会话发送线程/队列」。
