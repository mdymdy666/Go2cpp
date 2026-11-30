# Channel / FastChannel 重命名：文档引用排查清单

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 仓库：`/UserData/CodexWorkSpace/Go2cpp`（真树；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支：`feat/isolated`；HEAD：`57a5ef1c1035d6d4d8118ca1016b9220feab9e2a`（`git log -1`，满足 ≥ `57a5ef1`）
- 范围：`docs/**/*.md`、`important_docs/**/*.md`、根目录 `*.md`；**不含** `include/go2cpp/**/*.hpp` 注释（另一 agent 负责）
- 口径：1「处」= 1 个命中行（同行多处算 1）；已剔除网络同名物（`Reliable/Video/P2P/Tunnel/Message/Fd/Shm/Mq/ChannelBind` 等）
- 只读排查，**未改动任何被排查文档**；本清单是唯一新增文件

## 0. 统计

| 分类 | 文件数 | 处数 | 其中 FastChannel | 处置 |
|---|---:|---:|---:|---|
| API 文档（含教学 exam、指标账本、bench 说明） | 24 | 205 | 28 | **改**（含代码块类型名） |
| 架构/设计/指南（含索引、规范） | 31 | 167 | 1 | **改文字** |
| 计划/TODO | 7 | 25 | 0 | **改**（Net Channel 的 13 处除外） |
| 历史报告（reports/history/longrun/audit/重要文档） | 62 | 497 | 149 | **不改，加注「旧名」** |
| 第三方/同名不同物（TURN/Bento/WebRTC/os IPC） | 75 | 305 | 0 | **不改** |
| 合计 | 203（主分类，互有交叉） | 1199 | 178 | — |

- 并发 `Channel`/`FastChannel` 共 **894 处 / 128 文件**；其余 305 处是网络同名物。
- `FastChannel` 共 **178 处 / 37 文件**：API 28、历史 149、指南 1；**计划文档 0 处**。

## 1. API 文档（必须改，含代码块里的类型名）

| file:line | 原文（截断 80 字） | 分类 | 建议 |
|---|---|---|---|
| docs/modules/channel.md:1 | `# 模块文档：Channel / Select` | API | 改（整章重写，见 §6） |
| docs/modules/channel.md:16 | `go2cpp::Channel<T>` 是 Go `chan T` 的对应物：容量 0 的无缓冲会合点… | API | 改 |
| docs/modules/channel.md:36-47 | `#include "go2cpp/channel.hpp"` + `MakeChannel<int>(0)` 最小示例 | API | 改（示例类型名） |
| docs/modules/channel.md:55-58 | `ChannelStatus` / `ChannelSendResult` / `ChannelRecvResult<T>` 签名表 | API | 改 |
| docs/modules/channel.md:67 | `Channel<T>::Create(cap=0)` / `MakeChannel<T>(cap=0)` | API | 改 |
| docs/modules/channel.md:88-98 | `SendOnlyChannel<T>` / `RecvOnlyChannel<T>`；`RecvCase(ChannelPtr<T>)` / `SendCase(...)` | API | 改 |
| docs/modules/channel.md:121 | `Channel<T>` 的静态约束：`T` 必须 nothrow move + nothrow destruct | API | 改 |
| docs/modules/bounded-queue.md:6 | `fast_channel.hpp`（`FastChannel` / `FastSpscChannel`） | API | 改（`FastChannel` → 新 `Channel`） |
| docs/modules/bounded-queue.md:164-193 | §3 `Channel<T>` vs `FastChannel`：什么时候用哪个（三列对比 + 选型判据） | API | 整节重写 |
| docs/modules/concurrency-usage.md:38-124 | `go2cpp::Channel<T>` / `FastChannel` / `FastSpscChannel`（含头文件路径行） | API | 改 |
| docs/getting_started.md:155-176 | §5 Channel、Select 和取消 + `MakeChannel<int>` 示例 | API | 改 |
| README.md:33 | `Channel<T>`（阻塞/关闭/select/Context 注入）+ `FastChannel`（Vyukov ring） | API | 改 |
| README.md:144-156 | Fiber 之间用 Channel / Context 协作 + `MakeChannel<int>(8)` 示例 | API | 改 |
| docs/error_guide.md:95-106,200-204 | `channel` 错误映射（`ChannelStatus::kDeadlineExceeded`）+ `ChannelClosedError` 等 5 个错误类 | API | 改（错误名是否保留待拍板） |
| docs/modules/go-api-compat.md:141-145 | `go2cpp::Channel<T>` 对照 `make(chan T, n)` 等 5 行 | API | 改 |
| docs/modules/select-semantics.md:33 | `Channel::Close()` 的 D1 注释 | API | 改 |
| docs/state-machines/Channel.md:1-3 | `# Channel 状态机` / 源文件 `channel.hpp`（`Channel<T>` 在 756 行起） | API | 文件名+整篇重写 |
| docs/fiber-migration.md:7,88-90,318,620-625 | `Channel<T>` 等待状态/迁移字段；`class Channel<T> { ExportWaitState… }` 代码块 | API | 改 |
| docs/modules/fiber.md:317-322 | `ChannelMigrationBase::ExportWaitState` / `Channel<T>::ExportWaitState` | API | 改 |
| docs/modules/debug.md:142,210 | 资源表 `Channel<T>` + `channels` 调试视图 | API | 改 |
| docs/testing.md:520 | `Channel Select` 对 move-only 立即返回 `kInvalid` | API | 改 |
| docs/metrics-ledger.md:32-64 | M01 / M01b-a / M01b-b 指标条目（`FastChannel<1024>`） | API | 改标签（条目 ID 保留） |
| docs/exam/01-concurrency.md:93-107 | Q04 `Channel<T>` 为何不全用 `FastChannel` 的 Vyukov ring | API | 改 |
| docs/exam/answers/01-concurrency.md:71-91 / answers/REVIEW.md:45 | `FastChannel` 解析 + `FastChannel<T,1>` 代码片段 / 同负载差别 | API | 改 |
| docs/perf/README.md:155 | `go2cpp_fast_channel_bench` FastChannel 数据面 | API | 改（bench 名可保留） |

## 2. 架构/设计/指南（改文字）

| file:line | 原文（截断 80 字） | 分类 | 建议 |
|---|---|---|---|
| docs/design.md:154-161 | `## Channel、Select 与同步` / `Channel<T>` 使用互斥保护的 FIFO 缓冲 | 架构 | 改标题+文字 |
| docs/design.md:31,42,109,246 | Channel 生命周期；析构不是并发取消原语；后端不得改 Channel 状态 | 架构 | 改 |
| docs/modules/sync.md:274,481-482 | Channel 最终落到 parking_condition；引用 `channel.md` | 架构 | 改 |
| docs/modules/timer.md:38,173,288 | `kChannel*` 事件来源/自动标注（`kScheduler/kChannel`） | 架构 | 改（枚举名） |
| docs/modules/portability.md:17,37 | Mutex/CV/Channel/WaitNode 的 futex 后端表 | 架构 | 改 |
| docs/modules/low-dependency-architecture.md:30 | `go2cpp_channel     Channel（→ L1）` | 架构 | 改 |
| docs/INDEX.md:72,111,175,363 | 索引：fiber-migration / channel-hang / `state-machines/Channel.md` / `modules/channel.md` | 架构 | 改（链接+标题） |
| docs/modules.md:12 | concurrency 模块职责含 Channel | 架构 | 改 |
| docs/performance.md:14-15 | `Channel cap0 rendezvous` / `Channel ping-pong` 基准行 | 架构 | 改 |
| docs/compatibility.md:16 | `channel` 兼容行：类型化容量 0/1/N、FIFO、close 唤醒、取消/deadline | 架构 | 改 |
| docs/code-review-guide.md:38,66 | `src/concurrency/` … Channel；`channel.cpp` 534 行 | 架构 | 改 |
| docs/go_reference_audit.md:70-85 | §3 Channel / select；`Channel<T>` 与 Go `hchan` 对照 | 架构 | 改（我方类型名） |
| docs/direction_plan.md:175-180 | 每个状态机一个 Fiber + 一个 `Channel<Event>` | 架构 | 改 |
| docs/development-directions.md:12,65 | Channel（协程间通信）/ Channel（流控） | 架构 | 改 |
| docs/control_flow_guide.md:453-454 | 其后 60 行全在测 `Channel`/`Select`/`SelectValue` | 架构 | 改 |
| docs/boundary_audit.md:49-51 | `## 5. Channel、Select 和 Timer 等待` | 架构 | 改 |
| docs/engineering-standards.md:92,119 | 基准表 Channel 行 / `Channel 10.73ns（赢 Go 2.2×）` | 架构 | 改 |
| docs/CODE-REVIEW-MAP.md:90 | `channel.hpp` 拆「Channel / Select / 等待节点」 | 架构 | 改 |
| docs/state-machines/EventBatch.md:5 | 外部依赖：`Channel::Select`、`sync::Mutex`、`Context` | 架构 | 改 |
| docs/modules/bento-roadmap.md:73-79 | `Channel<TcpFrame>` 统一入口（与 base `concurrency::Channel<T>` 兼容） | 架构 | 改（未来名） |
| docs/modules/cache.md:13 / docs/extensibility.md:38 / docs/dependencies.md:79 | 一句话提及 Channel（不依赖/不泄漏/等待后端） | 架构 | 改文字 |
| docs/trace_format.md:118 / docs/timer_usage.md:45 / docs/integration-test.md:104-105 | 调度层含 Channel / Fiber 原语 / `Channel<int>::Recv()` 阻塞 | 架构 | 改文字 |

## 3. 计划/TODO（改，Net Channel 除外）

| file:line | 原文（截断 80 字） | 分类 | 建议 |
|---|---|---|---|
| docs/plans/subline-todo.md:46-48 | L1 `Channel<T>`：Send/Recv… 与并发 Channel 同形 | 计划 | 改（3 处旧名） |
| docs/plans/subline-todo.md:3,33-54 | 子线 B「Net Channel」/ `2PCChannel` / `RaftChannel` | 计划 | 不改（新命名的网络通道） |
| docs/quality_backlog.md:54,122,135 | `#include "go2cpp/channel.hpp"` / `SendUntil` 私有函数 | 计划 | 改（引用类型名） |
| docs/plans/lost-wakeup-plan.md:48 | `Channel::Send/Recv` 阻塞（已审 2026-11-05 无丢唤醒） | 计划 | 改 |
| docs/plans/douyin-clone.md:149 | concurrency/（Fiber/Scheduler/Channel） | 计划 | 改 |
| docs/plans/future-plan.md:54 | 子线 B（net/分布式 Channel） | 计划 | 不改（Net Channel） |
| docs/plans/cross-platform-plan.md:147 / docs/reports/t3/TODO-INDUSTRIAL.md | futex 行为行（无旧类型名）；TODO-INDUSTRIAL 0 处命中 | 计划 | 查证后微调 / 无 |

## 4. 历史报告（不改，只加注「旧名」）

| file:line | 原文（截断 80 字） | 分类 | 建议 |
|---|---|---|---|
| docs/reports/2026-10-30-performance.md:354-381 | `### 2.6 FastChannel / FastSpscChannel` 性能表 | 历史报告 | 加注 |
| docs/reports/2026-10-31-stress-matrix.md:71-80,251-257 | FastChannel 9 场景矩阵 + 多线程背压停摆 | 历史报告 | 加注 |
| docs/reports/2026-10-31-base-backlog.md:17,130-133 | 通用 `Channel` 2.8–7× Go；热点改用 FastChannel | 历史报告 | 加注 |
| docs/reports/2026-11-01-concurrency-survey.md:135-154 | `FastChannel<1024>` 10.73 ns 对标 Go/muduo/TBB | 历史报告 | 加注 |
| docs/reports/2026-10-30-handoff.md:29 | Channel P0（cap1024 96ns）；FastChannel v2 | 历史报告 | 加注 |
| docs/reports/t1-asm-limit-channel.md:1,18-26 | `# T1.3 …FastChannel / SPSC 数据面` | 历史报告 | 加注 |
| docs/reports/t3/module/concurrency.md:106-140 | 模块验收：`Channel<T>` / `FastChannel<T,Cap>` 契约与覆盖 | 历史报告 | 加注 + 重命名后重生成 |
| docs/reports/reuse-audit.md:328,362 | Channel vs FastChannel 库关系（不要合并） | 历史报告 | 加注 |
| docs/reports/capability-gap.md:96-98 / vs-concurrency.md:90-104 / vs-network.md:22 | M01 口径（10.73 实为 FastChannel）+ `FastChannel<1024>` 对标 | 历史报告 | 加注 |
| docs/reports/2026-10-31-verify-final.md:56-170 | 每 worker 执行 Channel/FastChannel 压测 | 历史报告 | 加注 |
| docs/history/channel-hang.md:1-7 | `# 线程版 Channel 挂起调查（2026-10-21）` | 历史报告 | 加注 |
| docs/history/concurrency-baseline.md:42,218 | `Channel` MPMC 吞吐 7.76 M ops/s、p99 39.7 µs | 历史报告 | 加注 |
| docs/history/debug-reliability.md:29 / HANDOFF.md:23 | `Channel<T>` 调试事件 / 模块表 | 历史报告 | 加注 |
| docs/longrun/10-progress.md:2331-2370 / 90-checkpoint.md:590-610 | FastChannel 单线程 4.6 ns 优化候选 | 历史报告 | 加注 |
| AI_COLLAB.md:396-413 | `## 2026-10-30 FastChannel 数据面通道` | 历史报告 | 加注 |
| codex.md:1096,1445-1453 | `Channel::Select` 增加 DoneCase / Fiber-Channel adopt | 历史报告 | 加注 |
| docs/audit/audit-base-channel.md:35,158 | Channel 专项审计（`Channel<Msg>` 延迟装置、无 Range） | 历史报告 | 加注 |
| important_docs/compiler_diff/.../05-PERF.md:51-154 | `fast_channel` / `FastChannel cap1024` MinGW vs MSVC | 历史报告 | 加注 |
| important_docs/compiler_diff/.../05-PERF-ANALYSIS.md:14-188 | 同上分析 + FastChannel 等待门 P1 | 历史报告 | 加注 |
| important_docs/platform_diff_code/by-module/tests-concurrency.md:214,264 | 测试清单 `Channel`/`FastChannel` 9 种结构 | 历史报告 | 加注 |
| docs/reports/t3/bench-methodology.md:196-197 / final-acceptance.md:224 / t1-asm-limit-summary.md:11 | bench 口径 FastChannel cap1024/cap64；T1.3 验收 4.6 ns | 历史报告 | 加注 |
| docs/reports/* 其余约 30 文件（各 1–8 处） | 各报告内 Channel 场景/数字（含 mindset-concurrency 25 处） | 历史报告 | 加注 |

## 5. 第三方/同名不同物（不改）

| file:line | 原文（截断 80 字） | 分类 | 建议 |
|---|---|---|---|
| docs/modules/os.md:105-410 | `MessageChannel` / `FdChannel` / `ShmChannel` / `MqChannel` / `ChannelRegistry` | 第三方/同名 | 不改 |
| docs/modules/p2p-nat-traversal.md:23-25 | `P2PChannel::RebindLocalSocket` / TURN `ChannelBind` | 第三方 | 不改 |
| docs/modules/webrtc-media.md:12-49 / sfu-signaling.md:14-39 | `VideoChannel` 1200B 分片 | 第三方 | 不改 |
| docs/modules/bento-*.md:32-138 | `ReliableChannel` / `ChannelOpen` / `channel_id` | 第三方 | 不改 |
| docs/modules/fec_controller/jitter-degradation/reorder_histogram/ice-switchover/media-audio | 网络通道字段（FEC/丢包/重排） | 第三方 | 不改 |
| important_docs/webRTC/09-turn-relay-impl.md:34-88 | TURN `ChannelBind`/`ChannelData`/`Channel 表` | 第三方 | 不改 |
| important_docs/webRTC/01-overview.md:25 / 02-ice-stun-turn.md:21 | `P2PTransportChannel` / RFC 5766 Channel | 第三方 | 不改 |
| docs/reports/t3/tunnel-*.md | TURN `ChannelBind` / 新类 `TlsChannel` | 第三方 | 不改 |
| docs/audit/audit-relay.md:145 / review-* | relay 层 `Channel`/`TcpTransport` | 第三方 | 不改 |
| docs/replay-service.md:106-119,319 | `SyncChannel<T, Codec>`（replay 自有类，非旧 `Channel`） | 第三方/同名 | 不改（防混淆） |

## 6. 需要整体重写的章节（Top3）

1. **`docs/modules/channel.md`**（469 行 / 7 节）：标题、§1 示例、§2 API 表、§3 设计、§4 边界、§5 性能、§6 相关文档全部使用旧名；等价于重写整章。
2. **`docs/modules/bounded-queue.md` §0/§1.1/§2/§3/§4/§6**：`Channel<T>` vs `FastChannel` 三列对比是全篇骨架；改名后 `FastChannel` 变成 `Channel`，需重排「默认 vs 性能选项」的叙述与所有示例。
3. **`docs/state-machines/Channel.md`**：文件名 + 通篇状态机均以旧名命名；另有 `docs/modules/concurrency-usage.md` 消息传递表与 `docs/getting_started.md` §5 需整段改（次优先）。

## 7. 边界与待决策

- 文档树中**不存在** `docs/modules/concurrency.md`；被误指的对应物是 `docs/modules/channel.md`（API 章）与 `docs/reports/t3/module/concurrency.md`（模块验收报告，按历史报告处理）。
- 衍生符号：`ChannelStatus`、`ChannelXxxError`、`RecvOnlyChannel`/`SendOnlyChannel`、`ChannelPtr`、`ChannelMigrationBase`、`kChannel*` 事件名是否随主类改名，需统一拍板；尤其 `ChannelPtr`（现指 `shared_ptr<Channel<T>>`）与新 `Channel` 撞名。
- 历史报告加注建议统一格式：`名称注：本文写于重命名前，Channel 即今 ContextChannel，FastChannel 即今 Channel`；`include/**/*.hpp` 注释不在本清单范围（另一 agent 在查）。
