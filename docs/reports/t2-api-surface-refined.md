# T2.1 精化：public API 面候选的真实性分析（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 上一轮词频法给出 628 个「production 零引用、tests 有引用」候选。本轮人工抽检 +
> 按特征复核后结论：**大部分是误报**，真候选约 **8–12 个**。

## 1. 三类误报（占 628 条的大多数）

| 误报类型 | 例子 | 原因 |
|---|---|---|
| **成员变量/构造初始化** | `inner_`（`ThreadSafeCache` 私有成员，`inner_(std::move(inner))` 初始化） | 正则把 `name(` 误认为方法声明 |
| **Go 风格别名** | `record_undo` / `rollback_done`（`RecordUndo`/`RollbackDone` 的 snake_case 兼容别名） | 有意的 Go API 兼容层，非内部细节 |
| **用户 API（库内不用）** | `RecvFor`/`SendFor`/`ValueOrDefault`（Channel 超时收发/Select 默认值）、`Sprintf`/`Print`（fmt） | 框架 API 由用户调用，库内部零引用是正常 |
| **Select 构造器** | `RecvCase`/`SendCase`/`DefaultCase`（`go/chan.go.hpp`） | Go `select` 的公开构造 API |

## 2. 真候选（强特征：命名即内部/测试专用）

| # | 符号 | 位置 | 特征 | 建议 |
|---|---|---|---|---|
| 1 | `SetNowFunctionForTesting` / `ResetNowFunctionForTesting` | `concurrency/context.hpp:373/375` | 显式 ForTesting | 保留（测试注入点，文档标注「仅测试」） |
| 2 | `SetSignalInstallerForTest` | `debug/debug_signal_dump.hpp:153` | 显式 ForTest | 保留（同上，已有文档说明） |
| 3 | `PushInbound` / `TakeOutbound` | `network/http2/transport.hpp` | 内部队列操作 | **转 detail 或 private** |
| 4 | `read_fd` / `write_fd` | `os/channel.hpp` | 裸 fd 读写 | 评估：若是用户 API 则保留+文档；否则 detail |
| 5 | `earliest` | `app/realtime_room.hpp` | 内部时间戳 | **转 private** |
| 6 | `outbound_size` | `bento/net/pairing.hpp` | 内部尺寸 | **转 private** |
| 7 | `IsWriteLocked` | `concurrency/rwmutex.hpp` | 调试状态 | 保留（调试可观测性）或 detail |
| 8 | `ErrorCount`/`ErrorCategoryOf`/`TypeNameOf` | `json/document.hpp`、`error/*.hpp` | 诊断辅助 | 保留（用户诊断会用） |

## 3. 结论与下一轮方案

1. **public 面整体干净**：显式 `*ForTest` 仅 3 个，真内部泄露候选约 4–6 个（#3/#4/#5/#6）；
2. **词频法不足以自动分类**：下一轮改为「按 `public:` 区段 + 完整方法签名（返回类型 + 名称 +
   参数列表）提取」+ 排除成员初始化/别名，预计候选数从 628 降到 <50；
3. **试点**（下一轮）：`PushInbound`/`TakeOutbound` 与 `earliest`/`outbound_size` 四个转
   `private`/`detail`（改动小、无 production 调用者），配「编译通过 + 相关测试绿」验证；
4. **显式 ForTest 接口**保留但统一加 `@note 仅测试可用` 文档注释（已有 2 个，补齐 3 个）。
