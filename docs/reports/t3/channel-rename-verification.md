# Channel 族重命名验证（只读排查）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **基线**：真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；
> 分支 `feat/isolated`，HEAD `9cbb8d67e30a15bca762024a588ffe7102fcbd1e`（2026-11-24 21:57:57 +0800，≥ 9cbb8d6）。
> **重命名两步**：`3de03b7`（旧 `Channel`→`ContextChannel`）、`803731d`（`FastChannel`→`Channel`）。
> **方法**：WSL 真树 `grep`/`read` 静态核对 + `g++ -std=c++20 -fsyntax-only -Iinclude` 编译探针；
> **只读**：未改任何源码、未 commit。修复建议均未执行。
> **结论先行**：**无静默换语义、无编译错**；文档/注释 8 处不一致（低严重度）。

## 一、逐项判定

| 项 | 判定 | 证据（file:line / grep 摘要） | 修复建议 |
|---|---|---|---|
| A1 旧 `Channel` 残留 | **PASS** | `grep -rnE '\bChannel\b'` = **525 处 / 121 文件**；代码级 102 处逐类核对：新类定义 `fast_channel.hpp:607,2522`、新语义使用 `stress_matrix.cpp:1076-1462`（全为 `Channel<T,Cap>`）、`test_fast_channel.cpp:44-58`、`bench_fast_channel.cpp:283-317`、排除项 `turn_rfc.cpp:831` / `stress_matrix.cpp:164`；其余 423 处为注释/字符串。**0 处「写 Channel 期望旧语义」** | 注释旧名统一改 `ContextChannel`（见 F1/F5） |
| A2 `class/struct Channel` 声明 | **PASS** | `fast_channel.hpp:607`（主模板）、`:2522`（`Channel<T,1>` 特化）；`src/p2p/turn_rfc.cpp:831`（p2p 私有 `struct Channel`，排除）；`tests/concurrency/stress_matrix.cpp:164` `enum class Structure { Channel = 0, … }`（枚举成员，排除）；`include/go2cpp/concurrency/channel.hpp` 已不存在（`ls` 报 No such file） | 无 |
| A3 类名/构造/析构 | **PASS** | `context_channel.hpp:961` `class ContextChannel final`、`:986` `explicit ContextChannel(std::size_t)`、`:996` `~ContextChannel`；`fast_channel.hpp:607` `class Channel final`、`:621` `Channel()`、`:629` `~Channel`、`:2522/:2529/:2530` 特化 | 无 |
| A4 派生名归属 | **PASS** | `select.hpp:682` `using ContextChannelPtr = std::shared_ptr<ContextChannel<T>>`；`select.hpp:83` `enum class ContextChannelStatus`；全树无 `using ChannelPtr` / `ChannelStatus` 定义（grep 0），新 `Channel` 无自有 Ptr/Status，**无冲突** | 新 `Channel` 的 Select 探针复用 `ContextChannelStatus`（`fast_channel.hpp:1092,2595`），语义上仍属旧前缀，属设计说明，不是错误 |
| B5 转发头语义 | **PASS**（附脆弱点） | 59 个 `#include "go2cpp/channel.hpp"` 文件分类：**34** 仅显式 `ContextChannel<T>`、**9** 两族混用、**1** 仅注释含裸 `Channel`（`bench_asm_rest.cpp:32`，代码 `:298/:333` 为新 `Channel<T,64>`）、**15** 不含通道类型。**无文件「期望旧语义却用裸 `Channel<T>`」**；旧语义文件靠转发头传递包含 `<channel.hpp:5>` → `fast_channel.hpp:26` → `context_channel.hpp` | 建议把 34 个旧语义文件 include 改为 `concurrency/context_channel.hpp`，消除隐式依赖 |
| C6 测试归属 | **PASS**（附建议） | `test_channel.cpp:1` include 转发头；`:48-49,:55` 明确测 `ContextChannel`（`MakeChannel` 主体）；`:66,:1184,:1547-1575` 另含新 `Channel<T,Cap>` 的 Select 专项；`test_fast_channel.cpp:22` 直接 include `fast_channel.hpp`，`:39,:44-58` 测新 `Channel`（`Channel<int,0/1/4>` 契约）。**各测对应语义** | `test_channel.cpp` 改名 `test_context_channel.cpp`，或把 `:1540-1575` 拆到 `test_fast_channel.cpp` |
| C7 bench 指标归属 | **PASS** | `bench_fast_channel.cpp:299-304` `fiber-fast-cap0/64/1024` 模板实参是 `go2cpp::Channel<std::uint64_t, 0/64/1024>`（**新 Channel**）；`:283-287` `fast-*` 同；`:310-313` `fiber-fc-*` 对应 `FiberChannel` | `fast` 前缀为历史名，可保留（名字不改变归属） |
| D8 兼容别名 | **PASS** | `fast_channel.hpp:2549-2550` `template <typename T, std::size_t Cap = 0> using FastChannel = Channel<T, Cap>;`；编译探针 `static_assert(std::is_same_v<go2cpp::FastChannel<int,4>, go2cpp::Channel<int,4>>)` 通过（`PROBE_OK`，g++ WSL） | 无 |
| D9 API-CHANGELOG | **PASS** | `docs/API-CHANGELOG.md:32-80`：两处改名（`:37-40`）、派生类型清单（`:43-46`）、未改名项（`:47-50`，`MakeChannel` 见 `context_channel.hpp:3293-3294`）、转发头说明（`:51-52`）、source/binary/behavioral（`:54-59`）、迁移示例（`:60-76`）均与代码一致 | 可补「新 Channel 的 `RecvCase/SendCase` 重载在 `fast_channel.hpp:2553-2750`」 |
| D10 转发头双可见 | **PASS** | `include/go2cpp/channel.hpp:5` 只 include `fast_channel.hpp`；`fast_channel.hpp:26` 再 include `context_channel.hpp`；编译探针同时使用 `ContextChannel<int>*` 与 `Channel<int,0>*` 通过（`PROBE_OK`） | 无 |
| E11 文档一致性 | **FAIL**（文档） | `docs/modules/channel.md:1` 标题即 `ContextChannel / Select`，`:21,:59` 讲旧类；新 `Channel` 内容在 `bounded-queue.md:3-10`；`docs/modules/context-channel.md` **不存在**；`docs/state-machines/ContextChannel.md:3-4` 说类在 1544 行/成员 3806 行，实际 `context_channel.hpp` 仅 **3481 行**（类 961、成员 3287），行号越界 | 将 `channel.md` 重命名 `context-channel.md`（或加显式反向指针）；修正 state-machine 行号（F2/F3） |

## 二、FAIL 清单（静默换语义 > 编译错 > 文档不一致）

- **静默换语义：0 条**（核心风险未发生）。
- **编译错：0 条**（旧路径 `concurrency/channel.hpp` 已删除，无残留 include；转发头 + 别名编译探针通过）。
- **文档/注释不一致：8 条**（均低严重度，不改代码行为）：

| # | 位置 | 问题 | 建议 |
|---|---|---|---|
| F1 | `include/go2cpp/concurrency/context_channel.hpp:2` 及全文 68 处 | `@file concurrency/channel.hpp` 仍是旧路径；注释/`static_assert` 文本（`:969,:971`）仍写 `Channel<T>` 指本类 | 全文替换为 `context_channel.hpp` / `ContextChannel<T>` |
| F2 | `docs/state-machines/ContextChannel.md:3-4` | 行号 1544/3806 来自旧 4683 行文件，现文件 3481 行、类在 961、成员 3287 | 按当前树重标行号并标注「易漂移，用符号名定位」 |
| F3 | `docs/modules/channel.md:58`、`:67` | 引用 `context_channel.hpp:3873/3877` 超出 3481 行；状态表 `:125-137` 实为 `select.hpp:83-104` | 更新行号/改指 `select.hpp` |
| F4 | `user/modules/concurrency/01-send-on-closed.cpp:14`、`02-blocking-in-thread.cpp:16`、`tools/startup_cost/pools.cpp:632`、`tests/concurrency/bench_channel_opt.cpp:7` | 注释引用已删除的 `include/go2cpp/concurrency/channel.hpp:NNNN` | 改指 `context_channel.hpp` 并去行号 |
| F5 | `go/chan.go.hpp:6`、`debug/debug_server.hpp:269`、`debug/diagnostic_agent.hpp:62`、`fiber.hpp:59/66/95`、`tools/migration/adopt_demo.cpp:24`、`benchmarks/channel_vs_queue_benchmark.cpp:3/6`、`user/.../01-send-on-closed.cpp:7` | 把**旧语义**（Go 语义/ExportWaitState/迁移/dump）仍写作 `Channel<T>`；新 `Channel` 无这些 API，属误导 | 改 `ContextChannel<T>`（代码本身已正确用 `ContextChannel`/`MakeChannel`） |
| F6 | `include/go2cpp/concurrency/fast_channel.hpp:2`、`:610-617` | 头注释「实验版（/tmp 专用，不入库）」与实际入库矛盾（行号 2764）；`static_assert` 文本仍写 `FastChannel<T, Cap> requires…` | 更新为正式头说明与 `Channel<T, Cap>` |
| F7 | `tests/concurrency/test_status_message.cpp:85` | 标签 `"ChannelStatus"` 是旧名，实际枚举已 `ContextChannelStatus` | 改标签（仅显示文本） |
| F8 | `docs/modules/channel.md` 文件名 | 文件名 `channel.md` 与新入口 `channel.hpp`（新 `Channel`）同名，内容却是旧类 `ContextChannel` | 重命名 `context-channel.md`，新 `Channel` 文档留在 `bounded-queue.md` |

## 三、总体结论

**重命名成功**（HEAD `9cbb8d6`，两步提交均在历史，`3de03b7`/`803731d`）。
- 旧语义（ContextChannel）与新语义（Channel=FastChannel）在**代码层**已彻底分开：525 处 `Channel` 匹配中 0 处旧语义误用；59 个转发头使用者全部显式写明类型或使用双参数 `Channel<T,Cap>`。
- **必须修**：F1（源码注释/断言文本旧名，影响读者判断）、F2/F3（文档行号越界，会误导按行号定位）、F8（文档文件名与新入口同名）。其余 F4-F7 建议随下次文档整理一并修。
- 兼容别名、API changelog、转发头双可见均验证通过。

## 四、复现命令（真树，只读）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
grep -rnE '\bChannel\b' --include='*.cpp' --include='*.hpp' src include tests examples user mcp tools | wc -l   # 525
grep -rnE '(class|struct)[[:space:]]+Channel\b' --include='*.hpp' --include='*.cpp' src include tests | grep -v ContextChannel
grep -rlF '#include "go2cpp/channel.hpp"' --include='*.cpp' --include='*.hpp' . | wc -l                      # 59
printf '#include "go2cpp/channel.hpp"\nstatic_assert(std::is_same_v<go2cpp::FastChannel<int,4>,go2cpp::Channel<int,4>>);\nint main(){go2cpp::ContextChannel<int>*a=nullptr;(void)a;}\n' > /tmp/p.cpp
g++ -std=c++20 -fsyntax-only -Iinclude /tmp/p.cpp && echo PROBE_OK && rm -f /tmp/p.cpp
```
