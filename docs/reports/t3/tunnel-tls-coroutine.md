# TLS 协程化方案调研（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 快照 `d9c613c2`（调研基线；当前 HEAD `048612d`，tunnel 源码未再变）；只读调研，主树零变更；试点补丁已还原。
> 证据：源码 `file:line`（HEAD 行号）+ `tunnel-stress-v2.md` + 独立 `.build-tls-coro` 试点。

## 1. 结论

- **TLS 能进协程，无需重写记录层**：fd 已非阻塞（`net.cpp:126-140`），`SSL_read/SSL_write` 已按
  WANT_READ/WANT_WRITE 循环（`753-781`/`842-865`）；唯一阻塞点是循环里的 `TcpConn::PollFd`（`1175`）。
- 推荐 **方案 A**（`SSL_set_fd` + WANT + `CoroutineRuntime::WaitFd`）：约 150 行、沿用已验证状态机；
  方案 B（`BIO_new_bio_pair`）作备选。
- 试点：**1000 并发 TLS echo 1000/1000、服务端峰值 6 线程**（v2 线程模式 4499–4687）→ 核心成立；端到端接 server/client 未做（不在授权内）。

## 2. 阻塞点（HEAD `file:line`）

| # | 位置 | 现状 | 协程化要求 |
|---|---|---|---|
| 1 | `net.cpp:585-628` 握手（等待 `621`） | WANT 后阻塞 poll | 改 `TlsWaitFd` |
| 2 | `net.cpp:717-798` 读（等待 `773`） | 同上 | 同上 |
| 3 | `net.cpp:802-875` 写（等待 `858`） | 同上 | 同上 |
| 4 | `server.hpp:271-380` `FiberSocketStream` | 直接 recv/send（`294`/`332`）→ TLS 下是密文（`277`） | 新增 TLS 感知 stream |
| 5 | `server.cpp:497-570` `FiberRead` | 协程分支直接 recv（`524`）→ 密文 | `FindTlsSession()` 非空时走 `conn->Read` |
| 6 | `coroutine.hpp:141-153` `waiters` | key=`fd<<8\|events`，同 fd 同事件仅 1 waiter | 写 WANT_READ 与读 POLLIN 冲突 |

## 3. 方案 A vs 方案 B

| 维度 | A：`SSL_set_fd` + WANT + WaitFd | B：`BIO_new_bio_pair` + 手动泵 |
|---|---|---|
| 改动面 | 4 处等待 + `TlsFiberStream` + 接线，约 150 行 | 新增 `TlsChannel`（握手/读/写/泵），约 400–600 行 |
| 复杂度 | 低：状态机不动，只换等待原语 | 中高：WANT 映射、泵方向、缓冲上限、部分写 |
| 性能 | 与现状同，无额外拷贝 | 每方向多一次 memcpy，预计 +5–15% CPU |
| 记录层边界 | OpenSSL 内部处理 | 同样由 OpenSSL 处理（BIO 对是字节流），**不需要**自己切记录 |
| 重协商/KeyUpdate | 现有 WANT 循环已覆盖 | 泵须双向驱动；SSL_read 可能要求先写，映射易错 |
| close_notify | `SSL_shutdown` 忽略返回值（`884`），不卡，语义同现状 | 须 flush wbio 里的 close_notify，否则对端只见 TCP FIN |

**选 A**：现有代码已把「非阻塞 + WANT」做对，差距只在等待原语与三个调用路径；B 留给长期解耦重构。

## 4. 方案 A 落地（2–3 人日）

1. `net.cpp`：新增 `TlsWaitFd`（`InFiber()` → `WaitFd`，否则 `PollFd`），替换 3 处等待（0.5 d）。
2. `server.hpp`：新增 `TlsFiberStream`（Read/Write 走 `conn->Read/Write`，`NativeFd()=-1` 防 splice），
   `server.cpp:2128-2137` 按 `FindTlsSession()` 选择；`FiberRead` 在 TLS 下走 `conn->Read`、
   `m_fiber_mode` 去掉 TLS 排除；client 同步（1 d）。
3. 协程栈 32 KiB → 64 KiB（TLS 栈更深；1000×64 KiB=64 MB 虚拟）；回归明文 A/B/C/E、`--tls`、
   1000 并发线程数、100 长连接（0.6–1.1 d）。

## 5. 试点结果（独立 `.build-tls-coro`）

- **改动**：仅 `net.cpp` 加 `#if GO2CPP_TUNNEL_TLS_COROUTINE` 的 `TlsWaitFd()` + 3 处调用（23 行），
  宏默认关闭 → 主树零变化；**试点后已还原**（`git diff` 干净，sha256 与改前一致）。
- **方法**：临时探针（不进仓库）走真实 TLS 透明层：`TcpListener::Listen` + 4 worker `CoroutineRuntime`，协程内 `conn->Read/WriteAll` echo；客户端 1000 线程各 1 条 TLS 连接 ping/pong；自签证书 + `GO2CPP_TUNNEL_TLS*`。

  | 场景 | 成功 | 服务端峰值线程 |
  |---|---|---|
  | **1000 并发 TLS echo** | **1000/1000，failed=0** | **6**（4 worker + accept 主线程 + 采样） |
  | 16 连接×延迟 3 s / 对照未协程化库 | 16/16，均 3.03 s | 6 |

- **解读**：线程数与连接数解耦，达到「~12 线程」量级。对照**未**复现饥饿——延迟结束时数据已在内核
  缓冲，掩盖了 worker 阻塞；真实饥饿场景（大量空闲 keep-alive + 少量活跃请求）未测，**不宣称**。
  v2 的 4499–4687 线程来自 `m_fiber_mode=false` 的每连接线程，不是 TLS 本身。
- **复现**：`cmake -S . -B .build-tls-coro -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=ON
  -DGO2CPP_BUILD_TESTS=OFF -DCMAKE_CXX_FLAGS=-DGO2CPP_TUNNEL_TLS_COROUTINE`，再
  `cmake --build .build-tls-coro --target go2cpp_tunnel -j8`（试点后已删除该目录，可重建）。

## 6. 风险

1. **P0 WaitFd 单 waiter**（`coroutine.hpp:145` 假设「同 fd 读写各占一格」）：TLS 写协程 WANT_READ 与
   读协程 POLLIN 冲突 → 丢唤醒；`FiberRelay` 反方向 Spawn 到别的 worker（`server.hpp:612`）降低概率
   但不消除。落地前必须把 key 扩到 `fd|events|fiber`（改 `coroutine.hpp`，当前属他人未提交文件）或
   TLS 两方向绑定同一 worker。**方案 A 唯一阻塞上线的问题**。
2. **P1 握手在 accept 线程串行**（`net.cpp:1760`）：1000 并发握手约 0.5–1 s；建议 Accept 只收 fd、
   握手在 Spawn 协程内做（改变「Accept 返回即已握手」的隐式契约）。
3. **P1 栈深度 + P2 锁/线程**：32 KiB 对 TLS 握手/KeyUpdate 偏小（试点 64 KiB 通过，生产需实测）；
   `TlsSession::io` 串行化 SSL，须保持 `SSL_get_error` 与 `SSL_*` 同线程、持锁不跨 `WaitFd`。

## 7. 为什么不能只改 `m_fiber_mode`

`m_fiber_mode=true` 会让 `FiberSocketStream`/`FiberRead` 直接 recv 密文（`server.hpp:294`、
`server.cpp:524`），且 TLS 等待走阻塞 `PollFd` 卡死 worker；必须先完成 §4 的 1–2，否则 1000 并发
会从「线程爆炸」变成「连接饥饿 + 解密失败」，比现状更糟。
