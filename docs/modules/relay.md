# 模块文档：relay（Hub / Lease / Heartbeat / RelayPipe）

> **状态：正文入口（2026-11-27）**。`relay` 是「进程间通道」总称：控制面（hub-lease）与
> 数据面（relay-pipe）是两个**独立编译、独立测试**的子模块。本文给出自洽的职责、对照、
> 选择指引、API、性能、测试与边界；细节以 [hub-lease.md](hub-lease.md)、
> [relay-pipe.md](relay-pipe.md) 为准，源码 `include/go2cpp/relay/*`、构建见文末。

## 1 定位：一个目录，两个子模块

- **hub-lease（控制面）**：`Hub` 是房间级连接注册表（key → `streams::Closer`，按 key
  哈希切 16 分片、每分片 `FutexMutex` + 自建开放寻址表，稳态 Register/Unregister 零堆
  分配，`include/go2cpp/relay/hub.hpp:49-68,403`），不搬字节/不解析协议/不做路由；
  `Lease` 是单调时钟存活窗口（构造即布防、`Renew()` 重置、到期回调最多一次，
  `include/go2cpp/relay/lease.hpp:107-130`）；`Heartbeat` 每 `interval` 调一次 `send()`，
  false/抛异常触发一次 `on_dead`，Context 取消则静默停止（`lease.hpp:229-253`）。
- **relay-pipe（数据面）**：两条**已配对**双向流逐字节透传，不解析/不重排/不改写；
  每方向「读线程 → 有界队列 → 写线程」，另加 5 ms 看门狗，`direct=true` 时每方向退化
  为单泵线程（`relay_pipe.hpp:149,166-191,251-300`、`src/relay/relay_pipe.cpp:82`）。
  `SplicePipe` 是 Linux `splice(2)` 零拷贝变体，复核用例 `relay_review` 已注册 ctest
  （`cmake/Go2CppRelayPipe.cmake:81`）。
- **不属于本模块**：`p2p::RelayServer`/`p2p::TurnServer` 在 `include/go2cpp/p2p/turn.hpp`
  （见 [p2p-nat-traversal.md](p2p-nat-traversal.md)）；两个子模块互不依赖，可单用也可按 §3 组合。

## 2 对照表

| 维度 | hub-lease（控制面） | relay-pipe（数据面） |
|---|---|---|
| 解决的问题 | key→连接集合；存活窗口；周期探测 | 两条已配对流的字节透传与背压 |
| 公共头 / 目标 | `hub.hpp`、`lease.hpp`；`go2cpp_relay` | `relay_pipe.hpp`、`splice_pipe.hpp`；`go2cpp_relay_pipe` |
| 核心 API | `Hub::{Register,Lookup,Unregister,CloseKey,Keys}`；`Lease::{Renew,Stop}`；`Heartbeat::{Start,Stop}` | `RelayPipe(Stream*,Stream*,PipeConfig)`、`Run(ctx,&err)`、`Stats()` |
| 并发模型 | 16 分片 Futex 锁；Lease/Heartbeat 各 1 后台线程 | 每方向读+写 2 线程（共 4）+ 1 看门狗；`direct` 时每方向 1 线程 |
| ctest | `relay_hub`、`relay_lease`、`relay_heartbeat`、`relay_scenarios`、`relay_lease_90s`、`relay_lease_clockjump`、`relay_hub_tsan` | `relay_pipe`、`relay_review` |
| 性能口径 | 95.5 ns/迭代（Hub 单线程）、80.5 ns/次（Renew） | 725.2 MiB/s（2×100 MB，单次旁证） |

> 默认值以代码为准：`queue_cap` 是 **256 KiB/方向**（`relay_pipe.hpp:170`），不是旧索引
> 写的 8 MiB；`write_timeout` 默认 30 s（`relay_pipe.hpp:172`）。

## 3 选择指引

- 只维护「key → 连接集合」、按房间批量关闭：用 `Hub`；`CloseKey` 锁外逐条 `Close()`，允许 `Close()` 回调里再次操作 Hub（`hub.hpp:71-73`）。
- 判半开/存活：`Lease` 负责窗口，收到对端数据才 `Renew()`；`Heartbeat` 只负责「按时
  发包 + 单次失败判死」。**不要**把 `send()` 成功当成对端存活（`hub-lease.md:180-186`）。
- 纯字节双向搬运：用 `RelayPipe`；socket/TLS/内存流只需实现 `Stream` 的 `Read/Write/Close`（`relay_pipe.hpp:149`）。
- 组合（调用方职责，三者无编译期耦合）：Hub 保存两端 `Stream`；`Lease::on_expire` 或
  `Heartbeat::on_dead` 调 `Hub::CloseKey`，端点被关后 `RelayPipe::Run` 因读写失败返回（`hub-lease.md:236-247`）。
- 不要用它们做：配对/鉴权/协议帧解析（JinShan 上层）、TLS（tls 模块）、TCP 半关闭（`Stream`
  无 `CloseWrite`，需 `shutdown(SHUT_WR)`）；`RelayPipe` 不知道 key/房间，`Hub` 也不搬字节。

## 4 关键 API（`file:line` 已核对）

```cpp
// hub.hpp
using Stream = ::go2cpp::streams::Closer;                        // :326
bool Register(std::string_view, std::shared_ptr<Stream>);        // :343
std::vector<std::shared_ptr<Stream>> Lookup(std::string_view) const; // :357
void Lookup(std::string_view, std::vector<std::shared_ptr<Stream>>&) const; // :368
void Unregister(std::string_view, const std::shared_ptr<Stream>&); // :378
bool CloseKey(std::string_view);  std::vector<std::string> Keys() const; // :392,:399
static constexpr std::size_t kShardCount = 1 << kShardBits;      // :403
// lease.hpp
Lease(std::chrono::milliseconds, std::function<void()>);         // :116
void Renew();  void Stop();                                      // :127,:130
explicit Heartbeat(std::chrono::milliseconds);                   // :232
void Start(::go2cpp::Context*, std::function<bool()>, std::function<void()>); // :249
void Stop();                                                     // :253
// relay_pipe.hpp
class Stream : public streams::Reader, streams::Writer, streams::Closer { ... }; // :149
struct PipeConfig { std::size_t copy_buf=32KiB, queue_cap=256KiB;
                    std::chrono::milliseconds write_timeout{30000}; bool direct=false; }; // :166-188
struct PipeStats { std::uint64_t a_to_b, b_to_a, dropped, timeouts; }; // :191
RelayPipe(Stream*, Stream*, PipeConfig);                         // :259
bool Run(const ContextPtr&, ErrorPtr* err = nullptr);            // :291
PipeStats Stats() const;  const PipeConfig& Config() const noexcept; // :297,:300
```

`Run` 只在两方向都干净 EOF 时返回 true；任一失败/超时/取消返回 false，`err` 是第一条
错误；重复/并发 `Run` 返回 false。`PipeConfig` 零值归一化为 32 KiB / 256 KiB / 30 s，
`queue_cap < copy_buf` 时提升到 `copy_buf`，`write_timeout > 1 天`封顶
（`relay_pipe.hpp:160-172`）。`Run(ctx, nullptr)` 是宽松 API、会吞错误，业务路径必须传
`ErrorPtr*`（`relay_pipe.hpp:270-291`）。

## 5 性能

**relay_pipe**：v2 审计单次实测 2×100 MB 双向、**263 ms、725.2 MiB/s**，digest oracle
175 ms（`docs/reports/t3/module-audit-network-v2.md:24`）。口径是**单次旁证、n=1、无 CV、
机器有测试负载**，审计明确「不构成回归结论」（同报告 :65：旧 874.9 MiB/s，−17%）；要定性
需同窗口 n=5。与 `relay-pipe.md` 旧数据不可直接比：旧值 330–428 MiB/s 是 1e8 双向且内含
纯标量 SHA-256 校验（摘要本身约 400 MiB/s，是瓶颈），RSS 6.2–6.8 MiB（`relay-pipe.md:305-310`）。

**hub / lease**（非本轮复测）：Hub 单线程 Register+Lookup+Unregister 95.5 ns/迭代
（10.47 Mops/s），Lease `Renew` 80.5 ns/次（12.43 Mops/s），200 个 50 ms 租约迟到
P99=10 ms（`hub-lease.md:255-262`）。

**Heartbeat 1 ms 脚枪已修**：2026-11-26 前 `interval<=0` 被夹到 1 ms，漏传参数会约
1000 次/秒唤醒（审计 P2#8）。现 `kMinHeartbeatInterval{100ms}`（`src/relay/lease.cpp:278`），
`NormalizeInterval` 对 `<=0` 返回 100 ms、正数保持原值（`lease.cpp:297-300`），头文件契约
同步（`lease.hpp:215,231`）。旧索引的「1 ms」已按代码更正；100 ms 只是防脚枪下限，
JinShan 业务用 30 s（`hub-lease.md:313-315`）。

## 6 测试与验证

`ctest -N -R '^relay'` 当前 `.build-netv2` 列出 **9 项**：

| ctest 名 | 内容 | 标签 |
|---|---|---|
| `relay_hub` | 功能/幂等/重入/1e5 并发/CloseKey 竞态 | relay |
| `relay_lease` | 到期一次/续约/Stop/析构/0 超时/并发 | relay |
| `relay_heartbeat` | 周期/首拍/死亡一次/ctx 取消/重启 | relay |
| `relay_scenarios` | 7 个房间生命周期/半开/重连场景 | relay |
| `relay_lease_90s` | 真实 90 s 不续约（`fired=1`） | relay;long |
| `relay_lease_clockjump` | `LD_PRELOAD` 墙钟 ±1 h 跳变 | relay |
| `relay_hub_tsan` | 1e5 并发 TSan（需 `GO2CPP_RELAY_TSAN`） | relay;tsan |
| `relay_pipe` | 1e7/1e8 byte-exact、慢 peer、写超时、取消 | relay |
| `relay_review` | SplicePipe/零拷贝复核 | relay |

```bash
cmake --build .build-netv2 --target go2cpp_relay_hub_test go2cpp_relay_lease_test \
  go2cpp_relay_heartbeat_test go2cpp_relay_scenarios_test go2cpp_relay_pipe_test -j8
ctest --test-dir .build-netv2 -N -R '^relay'          # 先核对用例名
ctest --test-dir .build-netv2 -L relay -LE long --output-on-failure
```

注意：`relay_lease_90s` 带 `long` 标签；`relay_hub_tsan` 仅在 `GO2CPP_RELAY_TSAN=ON` 时注册，
WSL 下 TSan 需 `setarch --addr-no-randomize`；最小构建目录里未构建的用例显示 Not Run，不是产品失败。

## 7 安全与可用边界

1. **租约过期**：`on_expire` 最多一次；到期后 `Renew()` 不复活、`Stop()` 后不再触发。它只
   维护窗口，**不取消业务操作**，业务 deadline 仍由调用方 `Context` 负责（`hub-lease.md:272-283`）。
2. **心跳下限 100 ms**：`Heartbeat(0ms)` 现在夹到 100 ms，不再 1 ms；但 `send()` 成功
   不等于对端存活——必须在收到对端数据/pong 时 `lease.Renew()`。
3. **fail-closed**：Hub 空 `conn`/重复登记返回 false；RelayPipe 非干净 EOF 一律 false 且 `err`
   为第一条错误；非法 `PipeConfig` 归一化而非崩溃；`Run(ctx,nullptr)` 吞错误，业务路径传
   `ErrorPtr*`（`relay_pipe.hpp:270-291`）；`timeouts` 每方向最多一次、未写字节入 `dropped`（`relay-pipe.md:236-246`）。
4. **慢 peer 隔离**：只关该方向目的端；但 `Stream` 只有完整 `Close`、无半关闭，适配层应
   `shutdown(SHUT_WR)`，且 `Close` 必须能打断阻塞 I/O，否则 `Run` 收不回线程（`relay-pipe.md:344-351`）。
5. **Hub 不感知连接状态**：已关闭连接仍可登记/查询；析构**不关闭**任何连接，销毁前需
   显式 `CloseKey`（`hub.hpp:76-80`）。
6. **安装集合不对称**：`go2cpp_relay_pipe` 已加入 `GO2CPP_MODULE_TARGETS`，
   `go2cpp_relay` 尚未，`install(EXPORT)` 缺 Hub/Lease/Heartbeat；需要发布时补
   `Go2CppInstall.cmake` 的导出（`hub-lease.md:290-293`）。

## 8 延伸阅读

- [hub-lease.md](hub-lease.md)：Hub 语义表、Lease 状态机/单调时钟、Heartbeat 的 Context 生命周期、7 个场景与压测。
- [relay-pipe.md](relay-pipe.md)：`Stream` 三契约、队列/背压算法、写 deadline、统计口径、8 组测试、JinShan REQ-002 对照。
- [p2p-nat-traversal.md](p2p-nat-traversal.md)：`RelayServer` / `TurnServer`（**不属于**本模块）。
