# Channel / FastChannel 重命名 · 代码引用审计清单（只读排查）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 仓库：`/UserData/CodexWorkSpace/Go2cpp`（WSL 真树；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 分支：`feat/isolated`；扫描基线 HEAD：`57a5ef1c1035d6d4d8118ca1016b9220feab9e2a`（`git log -1` 复核，满足 ≥ 57a5ef1）；复查时 HEAD 已前进到 `6196eb04cca1651b3537caaea285d9f8e190043f`（仅 +docs 提交，未触及 src/include/tests，代码结论不变）
> 范围：`src/ include/ tests/ examples/ user/ mcp/ benchmarks/` 全部 `*.cpp/*.hpp/*.h/*.inc`（1593 个文件）
> 方法：`grep -rnE '\bChannel\b'`、`\bFastChannel\b`（大小写敏感，`FastChannel` 内的 `Channel` 不重复计）+ C++ 注释/字符串状态机逐行分类
> 约束：本次**只读**，未修改任何代码；本清单中的「→」均为建议，未执行

## 0. 结论

- 旧 `Channel` 真实类型使用 **90 处 / 32 文件**；旧 `FastChannel` 类型使用 **60 处 / 7 文件**；两者合计 150 处。
- 相关 include 共 **89 处**：`go2cpp/channel.hpp`（转发头）60 + `go2cpp/concurrency/channel.hpp` 21 + `go2cpp/concurrency/fast_channel.hpp` 8。
- 注释/字符串共 **451 处**（`Channel` 注释 297 + 字符串 66；`FastChannel` 注释 33 + 字符串 55）。
- 结论：**不能直接做文本替换**。`FastChannel`→`Channel` 与旧 `Channel<T>` 主模板在同一命名空间 `go2cpp` 会硬冲突；转发头 `include/go2cpp/channel.hpp` 使 60 处 include 在文件名复用时**静默换语义**。

## 1. 统计

| 指标 | 旧 `Channel` | 旧 `FastChannel` |
|---|---|---|
| 匹配行总数 | 459 | 151 |
| **类型使用（代码）** | **90** | **60** |
| 注释（`//`、`/* */`、文档注释） | 297 | 33 |
| 字符串字面量 | 66 | 55 |
| 同名非目标（枚举值 / P2P 局部 struct） | 3 + 3 | 3 |
| 相关 include | 81（60 转发 + 21 直连） | 8 |
| 涉及文件 | 32 | 7 |
| 同文件混用 `Channel`+`FastChannel` 类型 | 2 个文件（见 §5 第 3 条） | 同左 |

## 2. 类型使用逐处清单

### 2.1 旧 `Channel` → `ContextChannel`（90 处）

| # | file:line | 原文（截断） | 分类 | 建议 |
|---|---|---|---|---|
| 1 | include/go2cpp/concurrency/channel.hpp:1544,1556,1565,1568,1572,1578,1590,1591,2755,2782,2862,3869,3873,3878,4252,4255,4349,4352 | `class Channel final : public std::enable_shared_from_this<Channel<T>>` | 类型·类定义/自引用/别名/static_cast（18 处） | →ContextChannel |
| 2 | include/go2cpp/bento/net/omni_server.hpp:339 | `using RawChannel = go2cpp::Channel<RawFrame>;` | 类型·别名右值 | →ContextChannel（别名 `RawChannel` 名保留） |
| 3 | include/go2cpp/debug/debug_server.hpp:275,279 | `std::shared_ptr<Channel<T>> channel) {` | 类型·参数 / weak_ptr | →ContextChannel |
| 4 | include/go2cpp/debug/diagnostic_agent.hpp:412,416 | `std::shared_ptr<Channel<T>> channel) {` | 类型·参数 / weak_ptr | →ContextChannel |
| 5 | include/go2cpp/go/chan.go.hpp:83 | `: m_channel(::go2cpp::Channel<T>::Create(capacity)) {}` | 类型·限定静态调用 | →ContextChannel |
| 6 | mcp/src/transport/http_transport.hpp:101 | `std::shared_ptr<go2cpp::Channel<std::string>> queue;` | 类型·成员 | →ContextChannel |
| 7 | src/bento/net/omni_server.cpp:1226 | `impl->accept_channel = Channel<RawConnection>::Create(...)` | 类型·静态调用 | →ContextChannel |
| 8 | src/os/monitor/aggregator.cpp:404 | `std::shared_ptr<Channel<CollectorResult>> channel;` | 类型·成员 | →ContextChannel |
| 9 | tests/bench/channel_thread_mixed_retry.cpp:94,118 | `std::atomic<go2cpp::Channel<int>*> g_channel{nullptr};` | 类型·指针（2 处） | →ContextChannel；变量 `g_channel`/`channel` 不改 |
| 10 | tests/concurrency/bench_context_opt.cpp:302 | `Channel<int> buffered(8);` | 类型·栈对象 | →ContextChannel |
| 11 | tests/concurrency/bench_m_affinity.cpp:87,88,264 | `auto channel = Channel<int>::Create(0);` | 类型·静态工厂（3 处） | →ContextChannel |
| 12 | tests/concurrency/fiber_opt_scenarios.cpp:166 | `auto channel = go2cpp::Channel<int>();` | 类型·栈对象 | →ContextChannel |
| 13 | tests/concurrency/stress_select_value_first.cpp:95,221,353,450,544,565,566 | `channels.push_back(Channel<long long>::Create(4));` | 类型·静态工厂（7 处） | →ContextChannel |
| 14 | tests/concurrency/stress_top_opt.cpp:235,304 | `std::vector<std::shared_ptr<go2cpp::Channel<int>>> channels(batch);` | 类型·容器模板实参（2 处） | →ContextChannel |
| 15 | tests/concurrency/test_bounded_queue.cpp:270 | `go2cpp::Channel<Item>* ch = channels[lane].get();` | 类型·指针 | →ContextChannel |
| 16 | tests/concurrency/test_channel.cpp:47,48 | `static_assert(noexcept(std::declval<go2cpp::Channel<int>&>().Close()));` | 类型·static_assert（2 处） | →ContextChannel |
| 17 | tests/concurrency/test_channel_thread_stress.cpp:121 | `const std::shared_ptr<go2cpp::Channel<T>>& channel) {` | 类型·参数 | →ContextChannel |
| 18 | tests/concurrency/test_context_opt.cpp:506 | `Channel<int> jobs(16);` | 类型·栈对象 | →ContextChannel |
| 19 | tests/concurrency/test_d1d2d3_regressions.cpp:120,121 | `auto a = Channel<long long>::Create(1);` | 类型·静态工厂（2 处） | →ContextChannel ⚠ 同文件混用 FastChannel |
| 20 | tests/concurrency/test_m_affinity.cpp:98,393,456 | `auto channel = Channel<int>::Create(0);` | 类型·静态工厂（3 处） | →ContextChannel |
| 21 | tests/concurrency/test_park_wake_pair.cpp:141,257,375 | `std::vector<std::shared_ptr<go2cpp::Channel<int>>> channels;` | 类型·容器模板实参（3 处） | →ContextChannel |
| 22 | tests/concurrency/test_select_value_first.cpp:88,89,137,138,200,201,256,257,300,382,471,514,561,562,605 | `auto closed_channel = Channel<int>::Create(1);` | 类型·静态工厂（15 处） | →ContextChannel |
| 23 | tests/concurrency/test_state_machine_matrix.cpp:931,952 | `using go2cpp::Channel;` | 类型·using 声明 + 实例化（2 处） | →ContextChannel |
| 24 | tests/debug/test_debug_dump.cpp:48,387,398,1142 | `using go2cpp::Channel;` | 类型·using + 实例化（4 处） | →ContextChannel |
| 25 | tests/debug/test_diagnostic.cpp:45,551 | `using go2cpp::Channel;` | 类型·using（2 处） | →ContextChannel |
| 26 | tests/debug/test_resource_history.cpp:31,197 | `using go2cpp::Channel;` / `Channel<int> channel(4);` | 类型·using + 栈对象（2 处） | →ContextChannel |
| 27 | tests/debug/test_resource_history_stress.cpp:79,229,297 | `using go2cpp::Channel;` / `Channel<int> channel(2);` | 类型·using + 栈对象（3 处） | →ContextChannel |
| 28 | tests/debug/debug_subscribe_demo.cpp:89 | `auto channel = go2cpp::Channel<int>::Create(0);` | 类型·静态工厂 | →ContextChannel |
| 29 | tests/debug/diagnostic_deadlock_demo.cpp:76 | `auto channel = Channel<int>::Create(0);` | 类型·静态工厂 | →ContextChannel |
| 30 | tests/debug/resource_history_demo.cpp:95 | `auto channel = go2cpp::Channel<int>::Create(0);` | 类型·静态工厂 | →ContextChannel |
| 31 | tests/enhanced/debug/fixture_parent_park.cpp:49,50 | `auto parent_channel = go2cpp::Channel<int>::Create(0);` | 类型·静态工厂（2 处） | →ContextChannel |
| 32 | user/modules/debug/debug_module_demo.cpp:293 | `auto gate = Channel<int>::Create(0);` | 类型·静态工厂 | →ContextChannel |

### 2.2 旧 `FastChannel` → `Channel`（60 处）

| # | file:line | 原文（截断） | 分类 | 建议 |
|---|---|---|---|---|
| 1 | include/go2cpp/concurrency/fast_channel.hpp:587,601,609,614,615,1686,1692,1693,1695,1696 | `class FastChannel final {` / `class FastChannel<T, 1> final : public FastChannelLock<T, 1>` | 类型·主模板 + 单槽偏特化（10 处） | →Channel（必须先完成 2.1，否则主模板重定义） |
| 2 | tests/concurrency/bench_asm_rest.cpp:298,333 | `go2cpp::FastChannel<std::uint64_t, 64> channel;` | 类型·栈对象（2 处） | →Channel |
| 3 | tests/concurrency/bench_fast_channel.cpp:228,230,232,244,246,248,255 | `BenchPair<go2cpp::FastChannel<std::uint64_t, 0>>(...)` | 类型·模板实参（7 处） | →Channel |
| 4 | tests/concurrency/stress_final.cpp:458 | `go2cpp::FastChannel<std::uint64_t, 1024> fast_mpmc;` | 类型·栈对象 | →Channel |
| 5 | tests/concurrency/stress_matrix.cpp:116,1076,1098,1119,1144,1200,1251,1252,1295,1322,1356,1415,1462 | `using go2cpp::FastChannel;` / `FastChannel<long long, 8> channel;` | 类型·using + 实例化（13 处） | →Channel ⚠ 同文件混用 `Channel` 枚举 |
| 6 | tests/concurrency/test_d1d2d3_regressions.cpp:105,106,107,108 | `RunD3One<FastChannel<int, 0>>("FastChannel<cap=0>", ...)` | 类型·模板实参（4 处） | →Channel ⚠ 同文件混用旧 `Channel` |
| 7 | tests/concurrency/test_fast_channel.cpp:39,85,118,145,208,238,288,309,361,419,508,530,552,684,698,708,726,745,813,887,888,927,975 | `FastChannel<int, 64> channel;` | 类型·using + 实例化（23 处） | →Channel |

### 2.3 同名非目标（明确「不改」）

| file:line | 原文（截断） | 分类 | 建议 |
|---|---|---|---|
| src/p2p/turn_rfc.cpp:831,847,1656 | `struct Channel {` / `std::unordered_map<std::uint16_t, Channel> channels;` | 其他同名·P2P 局部结构体 | 不改；全局替换**必须排除**此文件 |
| tests/concurrency/stress_matrix.cpp:164,193,5296 | `Channel = 0,` / `{Structure::Channel, "Channel", true, 2000000}` | 其他同名·枚举值/测试名（CLI `--structures Channel,Select` 依赖） | 不改（或另立显示名映射，勿动枚举串） |
| tests/concurrency/stress_matrix.cpp:165,194,5297 | `FastChannel,` / `{Structure::FastChannel, "FastChannel", true, 2000000}` | 其他同名·枚举值/测试名 | 不改 |
| 第三方：`boost::fibers::channel` / `seastar::channel` / `*_channel` | 0 处（大小写敏感与 `-i` 均未命中）；`tls_schannel.hpp`、`<schannel.h>` 为 Windows TLS | 第三方/无关 | 不改 |

## 3. include（89 处相关）

| include 路径 | 处数 | 目录分布 | 代表位置 | 建议 |
|---|---|---|---|---|
| `go2cpp/channel.hpp`（4 行转发头 → concurrency/channel.hpp） | 60 | src 1 / include 2 / tests 47 / examples 2 / user 8 / benchmarks 2 | src/concurrency/channel.cpp:36、include/go2cpp/runtime.hpp:11、tests/concurrency/stress_matrix.cpp:56、tests/concurrency/test_channel.cpp:1、benchmarks/channel_vs_queue_benchmark.cpp:23 | **不改**（文件名保留即零改动）；若复用文件名，这 60 处会静默换语义 |
| `go2cpp/concurrency/channel.hpp` | 21 | include 7 / tests 12 / mcp 2 | include/go2cpp/concurrency/fast_channel.hpp:25、include/go2cpp/go/chan.go.hpp:48、tests/concurrency/bench_context_opt.cpp:20、mcp/src/transport/http_transport.hpp:39 | 不改（类名改、文件名不改） |
| `go2cpp/concurrency/fast_channel.hpp` | 8 | tests 7 / examples 1 | tests/concurrency/stress_matrix.cpp:58、tests/concurrency/test_fast_channel.cpp:22、examples/concurrency/concurrency_demo.cpp:17 | 不改；注意 `test_status_message.cpp:14` 与 `concurrency_demo.cpp:17` 只用到 `FastStatus`，无 `FastChannel` 类型 |
| `go2cpp/bento/net/channel.hpp` | 17 | 无关（Reliable/Unreliable/VideoChannel） | src/bento/net/channel.cpp:9 | 不改 |
| `go2cpp/p2p/p2p_channel.hpp` | 14 | 无关（P2P 通道） | src/p2p/p2p_channel.cpp:9 | 不改 |
| `go2cpp/os/channel.hpp` | 12 | 无关（MessageChannel/FdChannel） | src/os/channel.cpp:57 | 不改 |
| `tls_schannel.hpp` / `<schannel.h>` | 2 | 无关（Windows Schannel TLS） | src/tunnel/net.cpp:21 | 不改 |
| `replay/sync_channel.hpp` | 1 | 无关（测试自建通道） | tests/replay/test_timer_replay.cpp:26 | 不改 |

## 4. 注释与字符串（451 处，按区域聚合）

| 区域 / 文件 | Channel 注/串 | FastChannel 注/串 | 代表原文（截断） | 建议 |
|---|---|---|---|---|
| include/go2cpp/concurrency/channel.hpp | 72 / 2 | 0 / 0 | `:7 Channel<T> 是 Go chan T 的对应物`、`:1551 "Channel<T> requires a nothrow move constructor"` | 注 →ContextChannel；static_assert 串同步 |
| include/go2cpp/concurrency/fast_channel.hpp | 0 / 0 | 10 / 4 | `:2 实验版（/tmp 专用，不入库）`、`:590 "FastChannel<T, Cap> requires..."` | →Channel；同时删除已失效的「不入库」自述（该文件已入库且有 8 处 include） |
| include/go2cpp/concurrency/fiber.hpp | 10 / 0 | 0 / 0 | `:31 Channel<T> 的等待状态导出/接纳接口` | →ContextChannel |
| include/go2cpp/debug/*（4 文件） | 12 / 2 | 0 / 0 | `diagnostic_agent.hpp:62 已注册的 Channel<T>`、`debug_server.hpp:281 "Channel<T> buffer/waiters/select registrations"` | →ContextChannel；调试 kind 串需与 `src/debug/debug_dump.cpp:2873` 成对 |
| include/go2cpp/config/watch.hpp | 4 / 0 | 0 / 0 | `:836 本类不是 concurrency::Channel<T> 的替代品` | →ContextChannel；顺带修正命名空间（实际在 `go2cpp` 顶层，不在 `concurrency`） |
| include/go2cpp 其余 13 文件（concurrency/{context,future,scheduler,core/*}、go/*、tools/*、platform/futex、os/monitor、os/channel） | 24 / 0 | 0 / 0 | `platform/futex.hpp:8 Channel 的 per-node 代际字`、`tools/time.hpp:595 Channel<Time>（go2cpp::Channel）` | →ContextChannel；`os/channel.hpp:6 万能 Channel` 指 os 模块概念，不改 |
| include/go2cpp/bento/{app,net}/*（4 文件） | 4 / 0 | 0 / 0 | `app/session.hpp:39 Data/Control/Channel 帧`、`net/fec.hpp:63 见 Channel 的说明`、`net/pairing.hpp:59 与 Link/Channel 一样` | **不改**（bento 协议帧/通道，与 concurrency 无关） |
| src/concurrency/channel.cpp | 4 / 1 | 0 / 0 | `:3 Channel 与 Select 的实现`、`:97 "[Channel] WARN: 在非 Scheduler 线程上阻塞等待"` | →ContextChannel，日志前缀同步 |
| src/concurrency/{context,fiber}.cpp | 5 / 1 | 0 / 0 | `fiber.cpp:3333 constexpr char kMigrationHandleChannel[] = "go2cpp::Channel";` | →ContextChannel；与 `fiber.cpp:3620/4104` 的句柄比较同步 |
| src/debug/{debug_dump,debug_event_ring,diagnostic_agent}.cpp | 2 / 1 | 0 / 0 | `debug_dump.cpp:2873 add_kind("Channel<T>", true, "")` | 若改，与 `test_resource_history_stress.cpp:103` 的期望列表成对 |
| src/os/monitor/aggregator.cpp | 4 / 0 | 0 / 0 | `:241 这里直接丢弃即可，不能阻塞在 Channel 上。` | →ContextChannel |
| src/bento/app/session.cpp | 1 / 0 | 0 / 0 | `:539 发出在途的 Data/Control/Channel 帧` | **不改**（bento 帧类型） |
| tests/（51 文件，含 concurrency/bench/debug 等） | 114 / 37 | 23 / 51 | `stress_final.cpp:1770 "Channel(cap64) 无丢失/无重复"`、`stress_matrix.cpp:1090 "S1 FastChannel Close 未打断 Recv"` | 旧 →ContextChannel；Fast →Channel；断言语义不变 |
| examples/* + benchmarks/* | 11 / 11 | 0 / 0 | `channel_vs_queue_benchmark.cpp:413 "=== Go2Cpp Channel vs 传统线程+异步队列 基准 ==="` | 文字 →ContextChannel |
| user/*（15 文件） | 29 / 11 | 0 / 0 | `channel_demo.cpp:20 "[channel][场景1] 无缓冲 Channel 的同步交接"` | 文字 →ContextChannel；`[channel]` 小写标签不改 |
| mcp/src/transport/http_transport.hpp | 1 / 0 | 0 / 0 | `:16 建立 Channel<std::string> 作为推送队列` | →ContextChannel |

## 5. 高风险点（Top 10）

| # | 风险 | 证据 | 说明 |
|---|---|---|---|
| 1 | **主模板硬冲突** | fast_channel.hpp:587 `class FastChannel final`；channel.hpp:1544 `class Channel final` | 两者同处 `namespace go2cpp`；`FastChannel`→`Channel` 后与旧 `Channel<T>` 构成同名重定义，必须先把旧名全部改为 `ContextChannel` 并编译通过 |
| 2 | **转发头静默换语义** | include/go2cpp/channel.hpp 全文 4 行仅转发；被 60 处 include | 若把 `concurrency/fast_channel.hpp` 改名/覆盖为 `concurrency/channel.hpp`，60 处 include **不改也照样编译**，但拿到的是新类 → 静默换语义。**建议文件名一律不动** |
| 3 | **同文件混用** | stress_matrix.cpp（`Structure::Channel` + `FastChannel` 13 处）；test_d1d2d3_regressions.cpp（`Channel<long long>` 2 处 + `FastChannel` 4 处） | 改名后裸 `Channel` 指向新语义；旧 `Channel` 漏改处若为 `auto` 会静默传播，非 `auto` 处才是编译错 |
| 4 | **模板偏特化** | fast_channel.hpp:1686 `class FastChannel<T, 1> final : public FastChannelLock<T, 1>` | 主模板、偏特化、基类 `FastChannelLock` 三处必须同步；偏特化须在主模板之后 |
| 5 | **P2P 局部同名 struct** | src/p2p/turn_rfc.cpp:831 `struct Channel {`（同文件 847/1656 使用） | 与 `go2cpp::Channel` 同名；该文件当前无 `using`，一旦引入即遮蔽冲突，全局替换会误改 |
| 6 | **调试协议串成对** | src/debug/debug_dump.cpp:2873 `add_kind("Channel<T>")` ↔ tests/debug/test_resource_history_stress.cpp:103 `"Channel<T>"` | 只改一处 → JSON kind 与期望不一致，测试红；跨版本 dump 解析也会失配 |
| 7 | **迁移句柄串** | src/concurrency/fiber.cpp:3333 `kMigrationHandleChannel = "go2cpp::Channel"` ↔ 同文件 3620/4104 比较 | 同文件内自洽，但若旧镜像/日志按该串解析会失配；改时三处同改 |
| 8 | **`using` 声明漏改** | 8 处 `using go2cpp::Channel;`（test_state_machine_matrix:931、test_debug_dump:48、test_diagnostic:45、test_resource_history:31、test_resource_history_stress:79 等）+ 2 处 `using go2cpp::FastChannel;`（stress_matrix:116、test_fast_channel:39） | 旧名消失后 using 编译错；若误指向新 `Channel`（旧 FastChannel）则静默换语义 |
| 9 | **`Fast*` 设施命名残留** | `FastChannelLock`、`FastSpscChannel`、`FastStatus`、`FastSlot`、`FastSendNode`、`FastRecvNode`、`FastWaitNode`、`FastWakeHint`、`FastPublishNodeLocked` | 用户只要求 `FastChannel`→`Channel`；改名后特化基类仍叫 `FastChannelLock`，语义混乱，需单独决策（建议同批改名为 `ChannelLock`/`ChannelStatus` 等） |
| 10 | **注释指向其他模块** | bento `Data/Control/Channel 帧`（session.cpp:539、session.hpp:39）、`见 Channel 的说明`（fec.hpp:63）、`与 Link/Channel`（pairing.hpp:59）、os「万能 Channel」（os/channel.hpp:6） | 这些不是旧 `Channel`；全局替换会改错文字，需白名单排除 |

## 6. 派生标识符（不匹配 `\bChannel\b`，但改名必须评估）

| 标识符 | 定义位置 | 引用量 | 影响 / 建议 |
|---|---|---|---|
| `ChannelPtr` | channel.hpp:3873 `using ChannelPtr = std::shared_ptr<Channel<T>>;` | 115 处（channel.hpp、go/chan.go.hpp、go/os_signal.hpp、bento/omni_server 等） | 建议同步改 `ContextChannelPtr`（或保留名但确认绑定 `ContextChannel`）；`MakeChannel`/`SendChecked`/`RecvChecked` 返回值随之 |
| `RawChannel` | bento/net/omni_server.hpp:339 | omni_server.cpp/hpp 多处 | 右值改 `go2cpp::ContextChannel<RawFrame>`；别名名保留 |
| `SendOnlyChannel` / `RecvOnlyChannel` | channel.hpp:3898 / 3975 | channel.hpp + 少量调用 | 类名可保留，但内部 `ChannelPtr` 必须跟随改 |
| `AsSendOnly` / `AsRecvOnly` 工厂 | channel.hpp:4028 / 4034 | 同文件 | 无 `Channel` 字样，不受文本替换影响，但返回类型绑定 `ChannelPtr` |
| `MessageChannel` / `FdChannel` / `ChannelOptions` / `ChannelStats` / `ChannelKind` / `ChannelSpec` / `kChannelClosed` | include/go2cpp/os/channel.hpp | os 模块 12 文件 | **不改**（os 模块自有命名） |
| `ReliableChannel` / `UnreliableChannel` / `VideoChannel` | include/go2cpp/bento/net/channel.hpp | bento 17 文件 | **不改** |
| `ChannelWakeManaged` / `ChannelWaitNative` / `ChannelBindManaged` / `ChannelParkOnce` / `ChannelFutexWake` / `ChannelSpinLock` | channel.hpp `detail` | channel.hpp + fast_channel.hpp | 与旧 `Channel` 实现绑定，`fast_channel.hpp` 也调用；改前缀需与主类同批，否则命名误导 |
| `ChannelStatus` / `ChannelSendResult` / `ChannelRecvResult` / `ChannelCloseResult` / `ChannelStatusName` | channel.hpp:121–639 一带 | 头文件 + 调用方较多 | 不匹配 `\bChannel\b`，文本替换不会动；改名后仍带 `Channel` 前缀，建议保留或单独批次评估 |
| `kChannel`（枚举） | diagnostic_agent.hpp:533 | 调试事件码 | **不改** |

## 7. 建议执行顺序（仅建议，本次不执行）

1. **先定文件名策略**：建议只改类名、文件名与 include 全部不动（规避 §5 第 2 条 的静默换语义）。
2. 第一批：旧 `Channel` → `ContextChannel`（90 处类型 + 8 处 using + 363 处注释/字符串），编译全绿。
3. 第二批：`FastChannel` → `Channel`（60 处 + 88 处注释/字符串），同步 `FastChannel<T,1>` 偏特化与 `FastChannelLock` 基类。
4. 第三批：成对修改调试协议串（`add_kind("Channel<T>")` ↔ 期望列表、`kMigrationHandleChannel`）、派生别名（`ChannelPtr`/`RawChannel`）。
5. 每批后用 `grep -rnE '\bChannel\b'` / `\bFastChannel\b` 复核剩余，并排除 p2p 局部 struct、`Structure::*` 枚举、bento/os 注释。

## 8. 复跑命令（可审计）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
git log -1 --format='%H %s'
grep -rnE '\bChannel\b' src include tests examples user mcp benchmarks --include='*.cpp' --include='*.hpp' --include='*.h' --include='*.inc'
grep -rnE '\bFastChannel\b' src include tests examples user mcp benchmarks --include='*.cpp' --include='*.hpp' --include='*.h' --include='*.inc'
grep -rnE '#include ["<].*(channel\.hpp|fast_channel\.hpp)' src include tests examples user mcp benchmarks --include='*.cpp' --include='*.hpp' --include='*.h' --include='*.inc'
grep -rnE '\b(ChannelPtr|RawChannel|SendOnlyChannel|RecvOnlyChannel)\b' src include tests examples user mcp benchmarks
grep -rniE 'buffered_channel|unbuffered_channel|fibers::channel|seastar::channel' src include tests examples user mcp benchmarks
```
