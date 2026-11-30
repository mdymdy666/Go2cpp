# concurrency 阶段 6 自查（`c1338ad` / `e39b48b` / `c889aef` / `f8cc7f3`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非旧副本）；分支 `feat/isolated`；HEAD `f8cc7f3`
> 加本轮工作区改动（未 commit）。只读复核四个 commit，**不做性能测量**（loadavg 2.39，
> 另一 agent 在测 io CV，避免抢核）。证据均给 `file:line`；行号以本轮工作区为准。

## 结论

自查共 **6 个问题**：1×P1（已修）+ 2×P2 + 3×P3，无 P0。P1 是 cap1 通道不能进 Select，
根因是 60 行「单槽特化」绕开主模板的 select 钩子；已改为物理 2 槽/逻辑 1 槽并删除特化。
P2/P3 未修，均已登记修复动作，留待下一轮（先补测试再改）。

## 逐项

| # | 级 | 位置 | 问题 | 结论 / 修复动作 |
|--:|---|---|---|---|
| S1 | P1 | `fast_channel.hpp:689`、`:1096-1109`（旧特化 `:2763-2816`） | `Channel<T,1>` 走 `FastChannelLock` 第二套数据面，缺 `NotifySelectChange/ArmSelect*`，`RecvCase(shared_ptr<Channel<T,1>>)` **编译失败** | **已修**：删特化；`kRingCap=Cap==1?2:Cap` 物理 2 槽 + 逻辑 1 槽门闩（`TryEnqueue`，`:1207` 起），cap1 复用主模板全套 select 钩子。回归 `test_fast_channel.cpp:1271`（+28 checks） |
| S2 | P2 | `fast_channel.hpp:811`、`:839` | `TrySendBatch` 只在入口查 `m_closed`，批量 CAS 预留前不再查；并发 `Close()` 后仍可能入环（单条 `TrySend` 有查，批量语义不一致） | 未修。修法：CAS 前补一次 acquire 读 `m_closed`，并加「Close 与批量并发」回归（1 线程 Close + 1 线程批量） |
| S3 | P2 | `fast_channel.hpp:804` | 批量 API 对 move-only `T` 静默 `return 0`，而 `Send(T)` 支持 move-only；调用方无法区分「没发出去」与「类型不支持」 | 未修。修法：`static_assert` 或文档首行写明；测试补 `unique_ptr` 载荷断言 |
| S4 | P3 | `fast_channel.hpp:1265-1347` | 批量预留 `[pos,pos+n)` 后逐槽写值/`seq`；窗口内消费者看到旧 `seq` 按空处理（正确但抖动量未量化） | 保留（正确性无问题）；补注释说明窗口语义，压测时单独看 P99 |
| S5 | P3 | `c889aef`（bench 提交） | §11.6 比值表只有 Go 1 个库、无 CV/loadavg/同窗口 A/B；select 15.96× 仅单轮口径，不能作严格证据 | 本轮明确不测量；下一轮补 5 轮 CV + loadavg + 同窗口，再谈 ⑮ |
| S6 | P3 | `e39b48b`（测试提交） | 批量用例只覆盖 `int`/cap64：无 cap1、无 move-only、无 Close 并发，才让 S1 漏到本轮 | 本轮补 cap1 select 用例；S2/S3 的用例列下一轮 |

## 复核记录

- `c1338ad`：`TrySendBatch/TryRecvBatch` 主干正确（一次 CAS 预留、批末单次唤醒、`Cap==0`
  与有等待者退回逐条）；S2/S3/S4 是边界缺口，不是主路径错误。
- `e39b48b`：`checks` 基线可信（本轮重跑 `420,455/0`，与上轮 `420,427` 差异 +28 为本轮新增）。
- `c889aef`：bench 可复现（命令与 rpath 齐全），但 S5 的口径不足。
- `f8cc7f3`：§11.1 把 ⑤ 记 🟡 同时 ⑥ 记 ✅ 未解释；§11.8 已自认 P1。本轮更新状态表并补 ⑦。
