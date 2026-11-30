# rd_net 工业级实现调研（九阶段 · 阶段 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，HEAD `f712f31`。
> 模块定位（先确认）：`rd::net` = **可靠数据报网络基础层**，不是远程桌面。四块：非阻塞 UDP/TCP 四态 Socket、单线程 poll(2)+eventfd 事件循环、协议挂载（`Protocol`/`StreamProtocol`）、可靠骨架（回绕安全 `SeqNum`、RFC 6298 `RttEstimator`、`RetransmitQueue`、`CongestionController`）。
> 证据口径：`file:function` 为上游仓库路径；URL 可访问；**本轮未 clone/编译上游**（时间盒 60 min），函数名来自源码级阅读与上游公开 API，未逐行核对处标注「未核」。

## 1. 两个主对照库（源码级）

### 1.1 KCP — https://github.com/skywind3000/kcp

- `ikcp.c:ikcp_update()`：每个 tick 把待发/重传/ACK 按窗口一次 flush，不依赖系统定时器精度。
- `ikcp.c:ikcp_flush()`：RTO 重传、快重传（两次重复 ACK）、窗口探测三合一。
- `ikcp.c:ikcp_input()` / `ikcp_parse_ack()`：收到段先剥头→按 `sn` 查 `snd_buf`→更新 RTT→出队确认。
- `ikcp.c:ikcp_update_ack()`：`rtt = now - ts`，负值（时钟回拨）在 KCP 里用 `if (rtt >= 0)` 过滤——**与本项目 `RttEstimator` 缺口正好对应**。
- **抄**：算法层与 IO 层零耦合（`ikcp_input/output` 只吃 `char*`，socket 由调用方驱动）；重传队列按键（序号）而非按 token 查找；tick 驱动而非每包一个定时器。
- **不抄**：`ikcpcb` 单结构体约 40 个字段的巨型状态；固定 24 字节头（本项目头格式由 `protocol.hpp` 自定，KCP 头会绑死线上格式）；`conv` 会话号全局约定（本项目用 `Endpoint` 五元组 + 槽位）。

### 1.2 usrsctp（SCTP over UDP，RFC 6951/4960）— https://github.com/sctplab/usrsctp

- `usrsctplib/netinet/sctp_timer.c:sctp_handle_timer()`：单一定时器轮询所有 TCB 的 `timer` 到期，避免每关联一个 timerfd。
- `usrsctplib/user_socket.c:usrsctp_sendv()`：用户态入口，把 `sendv` 组装成 `mbuf` 链后交给 SCTP 层，**零拷贝靠 mbuf 引用**。
- `usrsctplib/netinet/sctp_output.c:sctp_sendall()`：按 `cwnd`/`flight_size` 批量出包，一次推进多个 chunk。
- `usrsctplib/netinet/sctp_indata.c:sctp_process_control()`：ACK/ sack 处理与重排（reassembly）分离。
- **抄**：分层（序号/ACK/重传/拥塞四层各自独立、可单测）；单定时器轮 + 最小堆选下一个 deadline（本项目 `EventLoop::ComputePollTimeoutMs` 同构）；批量出包受 cwnd 约束。
- **不抄**：多流/多宿主/PR-SCTP（本项目无多路径需求）；内核态 `struct sctp_tcb` 体量（数千字节/关联）；SCTP 四次握手（本项目协议挂载是「已连 socket + 自定握手」）。

### 1.3 libuv（事件循环对照）— https://github.com/libuv/libuv

- `src/unix/udp.c:uv__udp_recvmsg()` / `uv__udp_sendmsg()`：一次 `recvmmsg/sendmmsg` 取/发多包。
- `src/unix/linux.c:uv__io_poll()` + `uv__io_feed()`：epoll 就绪队列 + `watcher_queue` **增量**注册，不在每次 poll 前重建整个兴趣集。
- **抄**：poll 集增量维护（脏标记 + 增删队列）——本项目 `RefreshPollSet()` 目前每 tick 全量重建 `pollfds/poll_to_slot/poll_generation`（O(挂载数)，每 tick 一次 clear），是本模块最明确的架构差距。
- **不抄**：kqueue/IOCP/事件端口四套后端与 handle/req 生命周期机（本项目只要 poll + Winsock 两套）。

## 2. 旁证（不作为主对照，只取边界结论）

| 库 | 关键入口 | 只抄这一点 | 明确不抄 |
|---|---|---|---|
| quiche（RFC 9221） | `quiche/src/lib.rs:Connection::dgram_send()` | datagram 与可靠流**共享**拥塞控制与 pacing | TLS/QUIC 全栈、0-RTT |
| Go `net` | `internal/poll/fd_unix.go:(*FD).ReadMsg`、`net/netpoll_epoll.go:netpoll()` | fd 注册 + 就绪队列 + 非阻塞重试语义 | goroutine 调度器耦合 |
| Linux `io_uring` | `io_uring_prep_sendmsg` 批量提交 | 一次提交多 SQE 的批处理思想 | 内核版本绑定（本项目 C++17/poll 基线） |

## 3. 对本模块的结论（进入阶段 2 的输入）

1. **架构上唯一硬差距**：poll 兴趣集每 tick 全量重建 vs libuv 的增量维护 → 事件后端扩展点 7 处、每 tick O(n) 分配。
2. **可靠性层已对齐工业结构**：纯头文件、算法与 IO 解耦、RTT/重传/拥塞各自独立类（与 KCP/SCTP 同构），缺的是**负样本防护**（KCP 有、我们没有）。
3. **不要引入**：SCTP 多流、QUIC 全栈、io_uring 后端——超出本模块「可靠数据报基础层」职责，且会把依赖从 4 个库扩到 10+。
4. **可复用的工业做法**：单定时器轮（已有）、批量 `sendmmsg`（已有 `SocketBatchWriter`）、序号回绕比较（已有 `SeqNum::LessThan`）。
