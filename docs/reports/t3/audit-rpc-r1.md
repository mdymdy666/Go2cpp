# rpc D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。范围：`src/rpc/**`（6 文件 3,750 行）+ `include/go2cpp/rpc/**`（8 头）。
> 方法：读 `client.cpp` 析构/超时/取消路径、`server.cpp` 响应与生命周期、`protocol.cpp` 编解码边界；用 `grep` 复核 §8.6 声称的 4 条修复是否真在 HEAD；未跑测试。
> 限制：delegation depth=0，三视角由同一 agent 分方法执行。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| R-1 | `src/rpc/server.cpp:890`（`ServerImpl::AddConnection`） | 报告 §8.6 D2 判「AddConnection 与 Stop 并发」不修；本轮未读到覆盖全程的 `m_lifecycle_mutex`（`Listen` 在 `:876` 持锁，AddConnection 函数体未核完） | WebSocket 外部线程路径下 `Stop()` 返回后仍可能有连接线程；`Start`/`Join` 自我 join 风险 | **P2（待复核）** |
| R-2 | `include/go2cpp/rpc/registry.hpp`（约 :520，`void* service`）+ `server.hpp:174` 注释 | 注册表只存服务对象裸指针，无生命周期校验（报告 D4） | 用户让服务先于 `Server` 析构 → handler UAF，无运行时防护 | **P2** |
| R-3 | `src/rpc/client.cpp:215-235`（`JoinReader` 超时 detach）、`:1111`（`~Client` 调用） | 读线程 2 s 未退出即 `detach`；不守「Close 唤醒阻塞读」契约的自定义 Transport 会留下线程 + fd，析构返回时资源未释放 | 反复建/删 Client 累积线程与 fd（线程泄漏，非 UAF：`Connection` 由 shared_ptr 保活） | **P2** |
| R-4 | `src/rpc/client.cpp:445-475` / `:333-347` | 超时复查与 `FinishTimedOutCall` 之间有窗口：已成功的响应可能被报成 `kDeadlineExceeded`（报告 D8） | 错误码归属错误，响应被丢弃；不串线 | P3 |
| R-5 | `src/rpc/client.cpp:548-553` | 流 `Next` 超时后不摘 `m_streams`、不 Cancel（报告 D9） | 流状态驻留到连接关闭；内存有界（1024 帧/16 MiB） | P3 |

## 已核验修复（正面，均在 HEAD）

- **D1 已修**：`Connection::JoinReader`（`client.cpp:215-235`）有 `m_reader_exited` + cv 等待；`~Client` 在 `:1111` 调用 `JoinReader(kReaderJoinTimeout)`；自我线程 detach 分支在 `:190-199`。
- **D7 已修**：`include/go2cpp/rpc/client.hpp:545` `std::atomic<std::int64_t> m_timeout_ms`；`set_timeout` 原子 store（`:396`），`timeout()` 原子 load（`:540`）。
- **D14 已修**：`src/rpc/server.cpp:1090-1097` `ServerStream::SendSerialized` 拒绝 `nullptr && size!=0`；内部 `StreamSenderImpl`（`:259-264`）同样防御；`protocol.cpp:34-40` `Writer::Bytes` 对 nullptr 直接返回。
- **D17 已修**：`transport.cpp:362`/`:386-390` `SetNoDelay(fd, no_delay)`，`client.cpp:1081-1083` 传 `m_options.tcp_no_delay`；accept 路径 `:613` 恒 true（服务端无同名选项，报告已声明）。
- 协议边界：`protocol.cpp:67-86` varint 10 字节上限 + 第 10 字节 `>1` 拒绝；`:88-113` 先比 Remaining；四类帧做 `AtEnd()`；状态码只收 0..15（`:133-135`）。

## 结论

**P0=0，P1=0，P2=3（R-1/R-2/R-3），P3=2（R-4/R-5）**。R-1 是本轮唯一未闭环的复核项（只读预算下未读完 `AddConnection` 函数体），如实标「待复核」而非「已确认存在」。
