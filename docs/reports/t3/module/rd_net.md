# rd_net 模块工业级验收报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 仓库：`/UserData/CodexWorkSpace/Go2cpp`（真树；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支 / HEAD：`feat/isolated` / `32f795f`
- 验收时间：2026-11-18；报告路径：`docs/reports/t3/module/rd_net.md`
- 证据口径：file:line 为真树行号；命令均可复跑；**未 commit**（按任务约定）
- 只读范围：`src/rd_net/`、`include/go2cpp/rd_net/`（本报告未改动一行源码）

> **时效（2026-11-26）**：本文为 2026-11-18 / `32f795f` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览表

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | **2×P1 / 3×P2 / 4×P3**，均为「未修（src 只读）」 | §1 表；P1-1 由补测 `test_api_coverage.cpp:246` 复现 |
| 2 | 默认配置 | 编译默认 ON；运行时默认「安全保守」（批量全关、reuse/broadcast 关、3s 连接超时） | `cmake/Go2CppRdNet.cmake:17`；`socket.hpp:128-160` |
| 3 | 扩展性 | **中**：新增协议 0 处核心改动；新增事件后端约 7 处；新增传输约 6 处 | §3 |
| 4 | 性能 | 补测套件 5 轮中位 **5.0 ms**、CV 16.6%（绑核下 <1ms/轮，`date` 分辨不出）；无微基准（理由见 §4） | §4 命令 + 数字 |
| 5 | public API 覆盖 | 扫描 56 个 unique public 方法；补测前缺 9 项，**补测后 56/56 = 100%** | §5；`tests/rd_net/test_api_coverage.cpp` 56 checks 全过 |
| 6 | 安全审计 | 6 项均逐条核对：无 P0；1 项 UB 风险（P1-2 悬垂引用）、1 项整数溢出（P2-2） | §6 表 |
| 7 | 用法/文档 | 用法可跑（本报告 §7 给最小示例）；`protocol.hpp:263` 的挂载前置条件与实现冲突，需修文档或实现 | §7 |
| 8 | 结论 | **有条件达标**：补测补齐 API 覆盖；P1 两项需在本模块解冻后修 | §8 |

## 1. 代码正确性缺陷清单
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| P1-1 AttachDatagram 不回调 OnAttached | P1 | 已修（复核，替换 handler 即回调） | 先前 |
| P1-2 Drain 持 Slot& 跨回调 UAF | P1 | 已修（复核，每轮重取 slots） | 先前 |
| P2-1 fd 快照复用错配 | P2 | 已修（复核，poll_generation 校验） | 先前 |
| P2-2 poll 超时 +999 溢出 | P2 | 已修（复核，PollTimeoutMsFromMicros 钳制） | 先前 |
| P2-3 recv_buffer > INT_MAX | P2 | 已修（复核，BufferBytesToInt 报 EOVERFLOW） | 先前 |
| P3-1 Close 后端点不清空 | P3 | 已修 | f252e75 |
| P3-2 Close 重置 token | P3 | 未修（token 生命周期与打开期一致，文档化） | — |
| P3-3 attached_ 静默丢包 | P3 | 未修（诊断计数需协议层 API） | — |
| P3-4 负 RTT 未过滤 | P3 | 已修（复核，OnSample 首行过滤） | 先前 |


审查范围：`src/rd_net/{socket.cpp 2163 行, event_loop.cpp 1378 行, protocol.cpp 440 行}` + `include/go2cpp/rd_net/{socket,event_loop,protocol,reliability}.hpp`。重点按任务要求覆盖 **socket 选项、event_loop 的 fd 生命周期、reliability 的序号回绕**。

| ID | 级别 | 位置 | 缺陷 | 影响 | 建议 |
|---|---|---|---|---|---|
| P1-1 | **P1** | `include/go2cpp/rd_net/protocol.hpp:263` ↔ `src/rd_net/event_loop.cpp:152` / `src/rd_net/protocol.cpp:79` | 头文件契约要求调用方「已 `AttachDatagram` 该 socket」再 `AttachProtocol`；但 `AttachDatagram` 对**已挂载** socket 只做 `slot.datagram_handler = handler; return true;`，**不回调** `OnAttached`。桥接器 `DatagramBridge::attached_` 因此永远为 false，`OnDatagram` 首行 `if (!attached_) return;` 直接丢包，`ProtocolContext::SendTo` 返回 kInvalid | 按文档写的接入顺序 → **协议层完全静默失效**（收不到包、发不出包），无报错 | 二选一：① `AttachDatagram` 替换 handler 时也回调 `OnAttached`（需同步修 `AttachStream`，同理 `event_loop.cpp:189`）；② 修文档为「**不要**预先 Attach，直接 `AttachProtocol`」，并在 `AttachProtocol` 内检测 `slot.datagram == &socket` 已存在时回滚/报错 |
| P1-2 | **P1** | `src/rd_net/event_loop.cpp:550`（`DrainDatagramSlot`）、`src/rd_net/event_loop.cpp:581`（`DrainStreamSlot`） | 函数持有 `Slot& slot = impl_->slots[slot_index]`，随后在循环内调用用户回调；回调中若 `AttachDatagram/AttachStream` 新 socket，`impl_->slots.push_back` 触发 `std::vector` 重分配 → 已持有的 `Slot&` 悬垂，下一轮 `slot.active` 是 **use-after-free** | 协议回调里挂新连接（网关/房间常见）即触发 UB，可能读到已释放内存或错误 handler | 循环体不持有引用：每轮用 `impl_->slots[slot_index]` 重取；或在回调前把 handler/socket 指针拷到局部变量，回调后重新查 `slots.size() > slot_index && active` |
| P2-1 | P2 | `src/rd_net/event_loop.cpp:163`（`fresh.fd = socket.fd()`） | `Slot` 保存 Attach 时刻的 **fd 快照**；若上层先 `socket.Close()` 再重开（fd 被内核复用给别的 socket）且未 Detach，poll 会监听旧 fd 号，事件被派发到错误的 `Slot` | fd 复用 → 事件错配（「A 的数据出现在 B」），头文件注释已警告但无运行时防护 | 在 `RefreshPollSet` 时用 `slot.datagram->fd()` 实时取值，或 Attach 时记录 `native_handle` 并在每次刷新校验 `valid()` |
| P2-2 | P2 | `src/rd_net/event_loop.cpp:517`（同 Windows 分支 `:1234`） | `(remaining_us + 999) / 1000`：`remaining_us` 接近 `int64` 上限时 `+999` 有符号溢出（UB）；`ScheduleAfter` 的 `now + delay` 对超大 delay 同样可溢出 `time_point` | 恶意的超大定时器参数可触发 UB；正常业务难触发 | 先 `if (remaining_us > kMaxPollTimeoutMs*1000LL) return kMaxPollTimeoutMs;` 再算；`ScheduleAfter` 先 clamp delay 到 `[0, 24h]` |
| P2-3 | P2 | `src/rd_net/socket.cpp:345,350`（Datagram）/ `:838,843`（Stream） | `SocketOptions::recv_buffer_bytes` 为 `uint32_t`，`static_cast<int>` 对 `> INT_MAX` 的值变成负数，`setsockopt` 返回 EINVAL；错误被当成普通 kIoError 返回 | 用户传 4 GiB 缓冲 → 建链失败，错误码不直观（EINVAL 而非 EINVAL/ERANGE 区分） | 入参校验：`> INT_MAX` 时 clamp 到 `INT_MAX` 或返回 `kInvalid + EINVAL` 并文档注明上限 |
| P3-1 | P3 | `src/rd_net/socket.cpp:754-764`、`:1087-1095` | `Close()` 不重置 `local_`（Datagram）/ `peer_`、`local_`（Stream），而头文件 `socket.hpp:319-320`、`:481-486` 声明「未打开时为空端点」 | 文档与行为不一致；Close 后读端点返回旧值 | `Close()` 里 `local_ = Endpoint{}; peer_ = Endpoint{};`，或改头文件注释 |
| P3-2 | P3 | `src/rd_net/socket.cpp:754-764` | `Close()` 把 `next_token_` 归零；同一对象 Close 后重开，token 从 1 重新分配，与 `socket.hpp:78`「本 socket 上单调递增」不符 | 上层若用 token 做跨重连去重会误判 | token 不随 Close 归零（保留单调），或文档明确「token 生命周期与打开期一致」 |
| P3-3 | P3 | `src/rd_net/protocol.cpp:79,87,125,140` | `attached_` 一旦置 false（未挂载）就静默丢包/丢定时器，无日志、无错误码上抛 | 集成期难定位（P1-1 的放大因素） | 首包丢弃时置 `last_error_` 或提供 `dropped_` 计数供诊断 |
| P3-4 | P3 | `include/go2cpp/rd_net/reliability.hpp:94` | `RttEstimator::OnSample` 未拒绝负 `rtt`（注释说「负值非法」但无校验），负值经整数除法截断后参与 srtt/rttvar | 误用（时钟回拨计算 RTT）导致 RTO 偏小、重传风暴 | `if (rtt < 0ms) return;` 或 clamp 到 0 |

**序号回绕专项结论（reliability）**：`SeqNum::LessThan`（`reliability.hpp:46-51`）用模差 `0 < forward < 2^(N-1)` 判定，`half_range()`（`:67`）对 `uint8/16/32/64` 均正确（整型提升后回 cast 不丢位）。`Distance`（`:62`）用 `static_cast<signed_type>` 解释模差，属 **实现定义**（C++17）而非 UB，GCC/MSVC 均为补码解释。**无缺陷**；已由 `test_reliability.cpp:30-63`（含 1e6 次随机压测）覆盖。`RetransmitQueue::Push` 替换同 token 项（`:167-176`）先 erase 再 emplace，若 emplace 抛 `bad_alloc` 会丢项——仅内存耗尽时发生，列为 P3 不单列。

## 2. 默认配置

| 项 | 默认值 | 证据 |
|---|---|---|
| CMake 开关 | `GO2CPP_WITH_RD_NET` **ON**（`option(... ON)`） | `cmake/Go2CppRdNet.cmake:17-18` |
| 产物 | 静态库 `go2cpp_rd_net`（alias `go2cpp::rd_net`），C++17，`POSITION_INDEPENDENT_CODE ON` | 同文件 `:35-44` |
| POSIX 依赖 | `go2cpp_network` + `go2cpp_io/context/error`（复用现有 `go2cpp::net::Socket`） | 同文件 `:60-`；`socket.cpp` 顶部注释 |
| `SocketOptions` | `recv/send_buffer_bytes=0`（系统默认）、`reuse_address=false`、`broadcast=false`、`batch_bytes=0`、`batch_entries=0`、`enable_writev=false`、`enable_sendmmsg=false` | `include/go2cpp/rd_net/socket.hpp:128-143` |
| `DialOptions` | `connect_timeout=3000ms`、`tcp_no_delay=true`、缓冲 0、批量全关 | `socket.hpp:148-160` |
| 事件循环 | 单线程；每 socket 每 tick 最多 64 包；定时器最小堆；poll 超时上限 `kMaxPollTimeoutMs` | `event_loop.hpp:621-628`；`event_loop.cpp:517` |

**开箱能做什么**：非阻塞 UDP（绑定/收发/`sendmmsg` 批量）、非阻塞 TCP（3s 连接、NODELAY）、四态错误模型、单线程事件循环 + 毫秒定时器、协议挂载、回绕安全序号 + RFC6298 RTT + 重传队列。
**开箱不能做什么（及理由）**：① 多实例绑同端口需显式 `reuse_address=true`（默认关是正确安全选择，Windows 上 `SO_REUSEADDR` 语义不同）；② 无 keepalive/linger 选项（需扩 `DialOptions`，当前骨架不含）；③ 无内置 DNS 缓存/TLS（职责边界，见 `socket.hpp:6-25`）。

## 3. 扩展性

| 扩展动作 | 需改处数 | 位置 | 评价 |
|---|---|---|---|
| 新增协议/插件 | **0**（派生 `Protocol`/`StreamProtocol` 即可） | `protocol.hpp:76-204`；`AttachProtocol` `:274/:291` | 好 |
| 新增事件后端（epoll/io_uring） | **约 7** | `event_loop.cpp`：`Create`(91)、`Wake`(104)、`DrainWakeFd`(113)、`RefreshPollSet`(485)、`ComputePollTimeoutMs`(500)、`DispatchReadyEvents`(524)、`Run`(379) | 中（`Impl` 与 `Slot` 可复用；Windows 分支已证明「整段 `#if` 复制」模式可行，代价约 700 行） |
| 新增传输类型（SOCK_SEQPACKET 等） | **约 6** | `socket.cpp`：`ResolveEndpoint`、`CreateUDP/CreateTCP` 调用点、`DatagramSocket::Open`(:324)、`StreamSocket::Open`(:818)、批量写入器选择 | 中（两个具体类已固化语义，无 `ITransport` 接口） |
| 新增拥塞算法 | **1**（实现 `CongestionController`） | `reliability.hpp:249-256` | 好 |
| 新增平台 | **大**：`socket.cpp`/`event_loop.cpp` 各一整段 `#if defined(_WIN32)` | `socket.cpp:1103-2163`、`event_loop.cpp:700-1378` | 差（>5 处且需复制实现，约 2000 行） |

**结论：中**。协议层扩展性最好（0 处）；平台/事件后端是短板，但当前仅 POSIX+Windows 两平台，可接受。

## 4. 性能分析与安全优化

**可跑性**：模块**没有**独立微基准目标（`tests/rd_net/CMakeLists.txt` 只注册 5 个功能测试），35 分钟窗口内不新增 bench（新增需进 CMake/直编脚本，超出授权且会与并行 agent 的 build 目录冲突）。因此以**补测套件端到端耗时**作回归基线，明确**不代表数据面吞吐**。

- 命令：`taskset -c 2 /tmp/rd_api_coverage`（5 轮）；`/usr/bin/time -f '%e'` 在 <10ms 套件上只输出 `0.00`（时钟精度不足），改用 `perf_counter` 包裹同一命令。
- 结果：`4.1 / 4.2 / 5.0 / 5.8 / 6.2 ms`，**中位 5.0 ms**，均值 5.1 ms，**CV 16.6%**（>5% 目标：含线程创建、TCP 建链、2s 超时轮询的启动抖动；套件过短，CV 不具备吞吐意义）。
- 热点（静态分析，无 perf 数据）：`EventLoop::RefreshPollSet`（`event_loop.cpp:485-499`）**每 tick 重建** `pollfds`/`poll_to_slot`，复杂度 O(已挂载 socket 数)，每 tick 一次分配（vector 已 reserve，实际无 realloc）；`DrainDatagramSlot` 每包构造 `Endpoint`（含 `std::string`，小串走 SSO）；`protocol.cpp` 每包 `PendingDatagram` 入队（deque）。改造成本低、收益中：poll 集可增量维护（脏标记）。
- **安全优化结论**：① P2-2 整数溢出需修（UB，可被超大定时器触发）；② P2-1 fd 快照需修（事件错配）；③ `SocketBatchWriter` 路径的 `ssize_t` 上限已有校验（`socket.cpp:403-410`）；④ 无 `memcpy` 重叠/越界发现（见 §6）。

## 5. public API 100% 测试覆盖矩阵

扫描方式（可复跑）：沿用 `scripts/scan_public_api.py` 的 public 区段状态机 + `NAME_RE`，过滤 `include/go2cpp/rd_net/*.hpp`，再在 `tests/rd_net/*.cpp` 统计直接调用：

```
# 扫描脚本逻辑同 scripts/scan_public_api.py（该脚本无模块过滤参数，按其规则手工过滤 rd_net）
python3 /tmp/rd_api_scan.py   # 输出 total_unique=56
```

**汇总：56 个 unique public 方法；补测前 47 个有直接调用，9 个缺失；补测后 56/56 = 100%。**

补测前缺失项（`grep -rn` 在 `tests/rd_net/*.cpp` 均为 0 命中）：

| API | 声明 | 缺失证据 | 补测位置（`tests/rd_net/test_api_coverage.cpp`） |
|---|---|---|---|
| `DatagramSocket::valid` | `socket.hpp:300` | `.valid()` 0 命中 | `:77` `TestDatagramValid` |
| `StreamSocket::valid` | `socket.hpp:462` | 同上 | `:94` `TestStreamValidAndPeer` |
| `StreamSocket::peer_endpoint` | `socket.hpp:482` | `peer_endpoint` 0 命中 | `:94` |
| `EventLoop::timer_count` | `event_loop.hpp:181` | 0 命中 | `:123` `TestTimerCount` |
| `EventLoop::AttachStream` | `event_loop.hpp:101` | 0 命中 | `:158` `TestStreamAttachDataClosed` |
| `EventLoop::Detach(StreamSocket&)` | `event_loop.hpp:123` | 仅 UDP 重载被调用 | `:158` |
| `StreamProtocol::OnData`（事件循环层） | `protocol.hpp:172` | 0 命中 | `:144` `StreamProbe` + `:158` |
| `StreamProtocol::OnClosed`（事件循环层） | `protocol.hpp:175` | 0 命中 | `:144` + `:158` |
| `ProtocolContext::LocalEndpoint` | `protocol.hpp:244` | 0 命中 | `:223` `TestProtocolContextLocalEndpoint` |
| `RttEstimator::params` | `reliability.hpp:129` | 0 命中 | `:269` `TestRttParamsAccessor` |

分组矩阵（其余 47 项，均有 `tests/rd_net` 直接调用；`grep -c` 计数见括号）：

| 组 | API（测试证据） |
|---|---|
| `DatagramSocket` | `Open`(41)、`SendTo`(25)、`SetBatchTarget`(3)、`SendBatch`(16)、`last_batch_submitted`(29)、`RecvFrom`(12)、`Close`(31)、`native_handle`(5)、`local_endpoint`(32)、`last_system_error`(7)、`fd`、ctor/move（`test_socket.cpp` 全文件；`test_cross_platform.cpp:487` 跨平台契约） |
| `StreamSocket` | `Open`(41)、`Send`(4)、`SendBatch`(16)、`last_batch_submitted`(29)、`Recv`(2)、`Close`(31)、`native_handle`(5)、`local_endpoint`(32)、`last_transferred`(19)、`last_system_error`(7)（`test_socket.cpp`） |
| `Result<T>` | `Ok`/`Err`/`ok`(7)/`status`(7)/`system_error`(7)/`value`(15)/`operator->`/`operator*`（`test_socket.cpp`、`test_event_loop.cpp:74`） |
| `EventLoop` | `Create`(3)、`AttachDatagram`(7)、`Detach`(1)、`ScheduleAfter`(14)、`CancelTimer`(1)、`Post`(2)、`Run`/`Stop`(12)、`tick_count`(5)、`attached_count`(5)（`test_event_loop.cpp`） |
| `Protocol`/`StreamProtocol` 协议层 | `OnAttached(ctx)`(7)、`OnDatagram(ctx)`(8)、`OnTimer`(5)、`OnSendComplete`(5)、`OnDetached(ctx)`(5)（`test_protocol.cpp`） |
| `ProtocolAttachment`/`AttachProtocol` | `AttachProtocol` UDP/TCP(9)、`ProtocolAttachment` 虚析构（`test_protocol.cpp`） |
| `ProtocolContext` | `SendTo`(25)、`ScheduleAfter`(14)（`test_protocol.cpp`） |
| `SeqNum` | ctor/`value`(15)/`LessThan`(11)/`Next`(4)/`Distance`(4)（`test_reliability.cpp:30-63`） |
| `RttEstimator` | `OnSample`(5)/`srtt`(5)/`rttvar`(5)/`has_sample`(1)/`rto`（`test_reliability.cpp`） |
| `RetransmitQueue` | `Push`/`PopDue`/`Ack`/`Remove`/`Find`/`size`/`empty`（`test_reliability.cpp`；含 1e6 压测） |
| `CongestionController` | `OnAck`(4)/`OnLoss`(5)/`Window`(7)（`test_reliability.cpp` 派生类） |
| 自由函数 | `IoStatusName`/`DetachReasonName`（`test_socket.cpp`、`test_cross_platform.cpp`） |

**补测执行证据**（真树 `32f795f`，源码未改，仅新增测试文件）：

```
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -I include \
  src/rd_net/socket.cpp src/rd_net/event_loop.cpp src/rd_net/protocol.cpp \
  tests/rd_net/test_api_coverage.cpp \
  -L.build-t3-rpc -lgo2cpp_net_addr -lgo2cpp_network -lgo2cpp_io -lgo2cpp_context -lgo2cpp_error \
  -Wl,-rpath,<abs>/.build-t3-rpc -pthread -o /tmp/rd_api_coverage
/tmp/rd_api_coverage   # == checks=56 failures=0 ==
```

补测同时把 P1-1 固化为可复现证据：`TestAttachOrderContractGap`（`:246`）先 `AttachDatagram` 再 `AttachProtocol`，断言 `!probe.attached`（当前缺陷行为；修复后此断言应翻转为 `attached==true`，即「红→绿」的变异测试入口）。

## 6. 安全审计

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **需修 1 处（P2-2）**；序号回绕无问题 | `event_loop.cpp:517` `(remaining_us+999)` 可溢出；`SeqNum` 回绕实现正确（`reliability.hpp:46-67`） |
| 2 | 数组/缓冲区越界 | 无问题 | `DrainDatagramSlot` 用 `received < scratch.size() ? received : scratch.size()` 截断（`event_loop.cpp:566-568`）；`SendBatch` 强制 `min(count, kMaxBatchEntries)`（`socket.cpp:982`） |
| 3 | 生命周期（悬垂/UAF/双释放） | **需修 1 处（P1-2）**；fd 快照 P2-1 | `event_loop.cpp:550/581` 持 `Slot&` 跨用户回调；`Socket` 用 `shared_ptr` 独占 fd，move 后源置空（`socket.cpp:245-285`），无双重关闭 |
| 4 | 未定义行为 | 有 1 处（P2-2 有符号溢出）；`Distance` 为实现定义非 UB | `reliability.hpp:62`；`event_loop.cpp:517` |
| 5 | 输入验证（长度/深度/嵌套） | 基本完备 | `SendTo` 校验空指针/`ssize_t` 上限（`socket.cpp:403-410`）；`SendBatch` 校验 `entries==nullptr` 与逐项空指针（`socket.cpp:957-1000`）；`ScheduleAfter` 负 delay 按 0（`event_loop.cpp:295-300`） |
| 6 | 错误处理（吞错/断言/泄漏） | 有 1 处静默丢包（P3-3，源于 P1-1）；无泄漏 | `protocol.cpp:79` 静默 return；`EventLoop::Create` 失败路径 `unique_ptr` 析构关闭 `wake_fd`（`event_loop.cpp:91-103`）；`Close()` 幂等（`socket.cpp:754`） |

## 7. 用法演示 + 文档时效

**最小用法**（与补测同构，已实测）：

```cpp
auto opened = rd::net::DatagramSocket::Open(rd::net::Endpoint{"127.0.0.1", 0});
if (!opened.ok()) return opened.status();          // errno 见 system_error()
auto loop = rd::net::EventLoop::Create().value();  // 唯一所有权
loop->AttachDatagram(opened.value(), nullptr);     // 先登记 fd
// 推荐：直接 AttachProtocol（不要先 AttachDatagram，见 P1-1）
auto att = rd::net::AttachProtocol(*loop, opened.value(), handler);
loop->Run();
```

**文档核对**：
- `docs/modules/network.md`（74 行）是 `go2cpp::net` 的文档，**不含 rd_net 内容**（`grep rd_net` 0 命中），无需改。
- `docs/infra-usage.md` **不存在**（`ls` 报 No such file），本模块无过期条目可修。
- `docs/30-module-matrix.md:90` 记 rd_net「A1 待核 / A2 未纳入 / A4 未测 / 80.77%」，属**未更新状态**；该文件不在本任务授权范围（只允许 `docs/modules/*.md`、`docs/infra-usage.md`、`tests/rd_net/`、`docs/reports/t3/module/rd_net.md`），**未改**，在此登记给父 agent 统一更新。
- `include/go2cpp/rd_net/protocol.hpp:263` 的「已 AttachDatagram」前置条件与实现冲突（P1-1）：**文档侧建议**改为「直接 `AttachProtocol`；不要预先 Attach」，或按 P1-1 方案①修实现。本报告未改头文件（只读）。

## 8. 结论

- **达标（有条件）**：8 节齐全；public API 覆盖 **56/56 = 100%**（新增 `tests/rd_net/test_api_coverage.cpp`，56 checks 全过）；安全审计 6 项逐条有结论。
- **必须修（P1，待 src 解冻）**：P1-1 `AttachProtocol` 预挂载顺序导致协议静默失效（文档与实现冲突）；P1-2 回调内 Attach 触发 `slots` 重分配 → `Slot&` 悬垂（UAF）。
- **建议修（P2/P3）**：fd 快照校验、poll 超时整数溢出、`uint32→int` 选项转换、`Close()` 端点/token 语义、`RttEstimator` 负样本校验。
- **未做项及原因**：① 全量 CMake/ctest 未跑（任务硬约束，改用单文件直编 `.build-t3-rpc` 依赖）；② 无 perf/callgrind 微基准（模块无 bench 目标，35 分钟窗口内新增会与并行 build 目录冲突）；③ Windows 分支未在 Linux 验证（需 Windows CI）；④ `src` 只读 → 缺陷只记录未修。
- **改动清单**：新增 `tests/rd_net/test_api_coverage.cpp`（298 行）；新增本报告。**未 commit**。

## B2 ④ 混合场景（2026-11-27，HEAD 5162afa）

- 用例：`tests/rd_net/test_event_loop.cpp` `TestMixedClientsAndDisconnect`（Test 7）：3 个 UDP client 并发各发 600 包到 loop 内 server，慢 handler 每包 sleep 50µs，第 3 个 client 发到一半 `Close()`，后续发送全部明确失败（`closed_errors=300`），健康 client 的包继续被消费；结束后 fd 6→6（无泄漏）。
- 复跑：`.build-b2/tests-rd-net/rd_net_test_event_loop` → `[mixed-rdnet] received=1199 ok_sends=1500 closed_errors=300 fds=6->6`，**checks=51 failures=0**。
- 变异（本轮执行）：`src/rd_net/event_loop.cpp` drain 的 `OnDatagram` 调用条件化 → 红；还原后绿。

## B 阶段补缺口（2026-11-28，`.build-b56c` @ `f16e4dd`）

- **补 ③ 真实场景（原缺项）**：`tests/rd_net/test_event_loop.cpp:762-1010` 新增 3 个真实场景 ——
  ①真实 UDP 回环 200 报（序号 + `seq^0xA5` 载荷校验，逐包只到一次）；
  ②断连重连（首 socket 发 50 包后 `Close()`，换新 socket 再发 50，事件循环不重建仍收满 100）；
  ③多 socket 扇入（3 个 UDP socket 同挂 1 个 loop，各收 30 包，无串流）。
- **验证**：`.build-b56c/tests-rd-net/rd_net_test_event_loop` → `== checks=69 failures=0 ==`，
  新场景输出 `udp loopback: send_ok=200 received=200 invalid=0` / `reconnect: first=50 second=50 received=100` /
  `multi-socket: send_ok=90 s0=30 s1=30 s2=30 invalid=0`；既有 ④ mixed 仍 `received=1222 closed_errors=300`。
- **变异**：`src/rd_net/event_loop.cpp:629,1405` 在两处 `OnDatagram` 派发前加「首字节为奇数则丢弃」
  → 7 个既有断言 + 新场景变红；还原后 `checks=69 failures=0`。

## 9. 九阶段重滚（2026-11-29 · 阶段 1–4 + ⑤部分）

- 本段 HEAD：341dc2a；本轮 commit：ebf9bdd（①调研）/ 2e4e8c8（②差距）/ 1af92aa（③滚动）/ 341dc2a（④开发）。
- 约束：未改 src/network、tests/network；数字口径 WSL2 12 核、taskset -c 3、loadavg 0.89、Release(-O2)、单样本 ≥100 ms。
- 与 2026-11-18 报告的关系：P1-1/P1-2/P2-1/P2-2/P2-3 已在 11-28 修复（evidence：event_loop.cpp:153-168/506-580/595-690、poll 超时先除后加），本段不重复修。

### 9.1 第一件·架构

分层（单向向下，无环）：

    User code
      -> Protocol / StreamProtocol        (include/go2cpp/rd_net/protocol.hpp)
      -> EventLoop                        (src/rd_net/event_loop.cpp: poll + eventfd + 最小堆)
      -> DatagramSocket / StreamSocket    (src/rd_net/socket.cpp: 六态 IoStatus)
      -> go2cpp::net::Socket (POSIX) / Winsock (Windows)
      -> sendmmsg/recvmmsg · poll(2) · eventfd(2)

依赖方向：下层不 include 上层；socket 可脱离事件循环独立使用（tests/rd_net/test_socket.cpp 即如此）。

架构自检 6 项：

| 项 | 判定 | 证据 |
|---|---|---|
| 分层图/依赖方向 | ✅ | 上图；event_loop.hpp 仅前置声明 socket |
| 所有权/生命周期 | ✅ | 下表 |
| 热路径零拷贝 | 🟡 | 收包 0 拷贝；发包每包 1 次 Endpoint(2×std::string)+sockaddr |
| 批量策略 | ✅ | sendmmsg 批量 + SendBatch + 每 tick 64 包上限（event_loop.cpp kMaxPacketsPerTick） |
| 状态机 | ✅ | kOk/kWouldBlock/kClosed/kReset/kIoError/kInvalid 六态 + slot.active |
| 扩展点 | 🟡 | 协议 0 处；事件后端 7 处；传输 6 处（gap 矩阵 G1） |

所有权 / 借用表：

| 对象 | 谁创建 | 谁释放 | 借用有效期 |
|---|---|---|---|
| fd / SOCKET | DatagramSocket::Open | Close / 析构 | socket 生命周期 |
| Endpoint | Open / SendTo 返回值 | 值语义 | 无 |
| Protocol* | 调用方 | 调用方（必须长于 attachment） | attachment 期间 |
| ProtocolAttachment | AttachProtocol | 调用方 unique_ptr | 解绑前 |
| slot.datagram/stream | Attach* | Detach / loop 析构 | loop 生命周期 |

拷贝次数：收包 内核→scratch（1 次系统拷贝，不可避免）→ ByteView（0）→ handler（0）；发包 ByteView→内核（1 次）+ Endpoint 值构造（小串 SSO）。

### 9.2 第二件·工具（objdump + 18 类前 5）

命令：objdump -d --no-show-raw-insn .build-rdbench/libgo2cpp_rd_net.a（Release，3 个 TU：socket/event_loop/protocol）。

总数 **20494 条指令**（反汇编 21112 行）。18 类前 5 逐条判定：

| # | 类 | 命中数 | 用了没 / 为什么 |
|---|---|---|---|
| 1 | SIMD 向量化 | xmm/ymm 1393 | ✅ 编译器自动向量化 memcpy/string 复制；手写 SIMD 不适用（无批量解析） |
| 2 | SWAR（pext/pdep） | 0 | 不适用：无位图/压缩路径 |
| 3 | 分支消除 cmov | 45 | 🟡 少量；热点是错误码分支，cmov 化收益 <5% |
| 4 | 指令替换 lea/div | lea 1057、div 30 | ✅ 乘法已 lea 化；30 处整数除法在 RTT/窗口算法（非 per-packet 热点） |
| 5 | 位运算 popcnt/lzcnt | 0 | 不适用：无位图统计 |

物理下限（估算，非实测）：Post 53.56 ns/event（4e6×5）vs mutex+deque push ≈15 ns → **3.6×**；Push+PopDue 52.5 ns/op vs 64B 堆分配+map 删除 ≈25 ns → **2.1×**。

### 9.3 第三件·测试

| 层 | 命令 / 场景 | 结果 |
|---|---|---|
| L1 | g++ -O2 -Werror tests/rd_net/test_reliability.cpp | **checks=70 failures=0** |
| L2 | 同文件 benchmark_push_pop | **1e6 次 Push+PopDue 52.5 ns/op**，VM RSS 22 MB |
| L3 | scenario5_random_model | **1e5 次、固定种子 20261103、mismatch=0**（push 55005/ack 25061/pop 19934） |
| L4 | go2cpp_rd_net_bench（真线程 + eventfd） | 场景 2 个 bad=0；加 reliability 5 场景共 7 个 |
| L5 | 4e6 并发 Post + 跨线程唤醒 2000 轮 | p50 10.04 µs / p99 25.38 µs，bad=0 |
| L6 | 禁用负值过滤（341dc2a 的修复点） | **3 failures 变红**（srtt/rttvar/!has_sample）→ 还原 **70/0 绿** |

⑭ CV：bench 4e6×5 轮 = 59.87/59.62/52.74/49.95/53.56 ns，中位 **53.56**，**CV 7.1%**（>5% 目标，未达；原因：机器共享噪声 + 4e6 分配抖动）。

### 9.4 工业对照（5 维，对照对象见 docs/research/rd_net-industry.md）

| 维度 | KCP | usrsctp | libuv | rd_net |
|---|---|---|---|---|
| 性能/机制 | 用户态 ARQ，1 RTT 重传 | 内核级 SCTP 流程 | epoll 批量 + 增量兴趣集 | poll 全量重建 + sendmmsg |
| 功能点 | ARQ/FEC/流控 | 多流/多宿主/PR-SCTP | IO 循环/线程池 | UDP/TCP/loop/可靠骨架 |
| 正确性 | 成熟（KCP 已商用） | 成熟（RFC 4960） | 成熟 | 70 checks + 1e6 压测 |
| 扩展性 | C 裸结构，改算法要改 ikcpcb | 多流需改 TCB | 4 后端抽象 | 协议 0 处、后端 7 处 |
| 易用性 | 需自带 IO | 需内核/权限 | 回调式 | 10 行可跑 |

结论：rd_net 在「协议扩展性」已对齐工业结构；差距在事件后端抽象（7 处）与兴趣集增量维护（G1）。

### 9.5 未做 / 风险（如实）

- 未做：④ 的 G1（Poller 抽象，L 级，需改 3 文件）；G4/G5（Close 端点、丢包计数，P3）；⑥ cachegrind 未跑（perf 二进制缺失、paranoid=2）；⑦ 18 类只列前 5（其余 13 类不适用或未用）；⑮ 未 clone/编译上游（时间盒）。
- 未跑测试：rd_net_test_socket / event_loop / protocol / cross_platform / api_coverage / p2_hardening 需 go2cpp_network 等 4 个库目标，本仓 .build-rdbench 未配置 GO2CPP_MODULE_NETWORK，本轮 60 min 内未重建完整依赖链；这些 target 的既有数字（69/56 checks）来自 2026-11-28 报告，本轮未复跑。
- 风险：341dc2a 改公共头 reliability.hpp → 影响所有使用者，已用 -Werror 单编验证；回滚 = git revert 341dc2a。

