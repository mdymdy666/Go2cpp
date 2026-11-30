# D 阶段批次 2 汇总（p2p / rpc / logging / debug / bento）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 日期：2026-11-27。真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），`feat/isolated` @ `2e1c4b8`。
> 产物：15 份审查报告（`audit-<module>-r{1,2,3}.md`，各 ≤40 行）+ 本汇总。
> 方法：r1 缺陷猎手（逐文件/抽样 + grep 复核历史修复）→ r2 标准对照（8 节 + 安全 6 项）→ r3 对抗性（为每条 P1/P2 造反例）。
> **限制（如实）**：delegation depth=0，无法派生不同 agent；D-1「≥3 次独立 agent」未满足，三视角为同一 agent 的三种独立方法，需父 agent 另派复核。

## P1 数表（每轮「提出/确认」的 P1 数）

| 模块 | r1 | r2 | r3 | 收敛判定 |
|---|---:|---:|---:|---|
| p2p | 0 | 0 | 0 | ✅ 收敛（P2×2、P3×3） |
| rpc | 0 | 0 | 0 | ✅ 收敛（P2×3、P3×2；R-1 待复核） |
| logging | 0 | 0 | 0 | ✅ 收敛（P2×4、P3×2；原 P1×4 已确认修复） |
| debug | **1** | **1** | **1** | ❌ **未收敛**（D-1：线程暂存槽 owner 悬垂 UAF） |
| bento | 0 | 0 | 0 | ⚠️ **有条件收敛**（仅抽读 8/45 cpp，37 个未逐行） |

> 收敛口径（D-2）：连续一轮无 P1+。debug 三轮均维持 P1=1 → 未收敛；bento 的 P1=0 不能外推到未审文件。

## 关键发现（带证据）

1. **debug D-1（新 P1，本轮最重要）**：`debug_events.hpp:293-299` 的 `OnEvent` 在跨实例时执行 `staging.owner->m_buffer.PushBatch(...)`，而 `Staging()`（`:483-490`）的线程局部槽永久持有裸 `owner` 且**无析构清理**。同线程先 A 写 1 条（<batch）→ A 析构 → B 写 1 条 → 解引用已析构 A → UAF。代码级论证成立；**未跑 ASan 复现**（只读预算）。
2. **p2p P-2（P2，接近 P1）**：`p2p_channel.cpp:1131` `RestoreTransportBinding` 回滚失败仍 `kConnected`、`m_transport_raw==nullptr`，`Send` 全失败但状态假活；原 D4 未修，报告已记录。
3. **logging L-2/L-3（P2）**：压缩 tmp 固定名 + 跟随符号链接（`rotate.hpp:868-876`）、`fsync`/`fclose` 失败被 `(void)` 吞掉（`:658-660`/`:996-1005`）；原 D-09/D-10/D-12 未修。
4. **bento B-1/B-2/B-3（P2）**：无每连接读超时/连接限流（`http_server.cpp:546/626`）、PeerHub/Relay 无注入缝（`peer_hub.hpp:202`/`relay.hpp:208`）、handler 内 Stop 无防护（`http_server.cpp:421`）；原 B-03/B-05/B-08 不修。
5. **rpc R-1（待复核 P2）**：`server.cpp:890` `AddConnection` 与 `Stop` 并发（原 D2）未读完函数体，不能断言锁覆盖；下轮用 TSan/压力闭环。

## 报告与代码的矛盾（按模块）

| 模块 | 矛盾内容 | 判定 |
|---|---|---|
| p2p | §11 S6 仍写 D7「需修」、§11.1 排期含已修 D2/D3；代码 `p2p_channel.cpp:918/1101/1299` 已修 | 报告未同步处置（非代码问题） |
| rpc | §8.6 称 4 条修复「未提交」，但 HEAD 已含 D14/D17 注释与实现；§10 仍列 D7/D14「需修」；§9「100%」实际为 119 直接 + 3 间接 = 97.5% | 3 处时效/口径问题 |
| logging | §10 把 D-17 判「需修 P2」而 §8.1 判「不修」；§10 把 D-08 判「需修 P3」而 §8.1 判「不修」；§10 仍称 D-04「fd 泄漏」但已改共享 Sink | 4 处内部矛盾 |
| debug | §8 开头「只读、不改源码」vs §8.4「已修 8 条」；§10/§10.1 仍列 #1/#3/#8 需修（均已修）；§10.1 仍称「1 个 P1」 | 4 处状态未同步 |
| bento | §10.1 仍列 B-04「需修」、B-06「无链式 API」，实际默认值已收紧、`ToGo2CppPreservingChain` 已加 | 3 处时效问题 |

## 已核验修复（正面）

- p2p：C37 `relay_stop` 计数（`turn_rfc.cpp:1153/1883`、`turn_server.cpp:388`、`transport.cpp:100`）；D2/D3/D7（`p2p_channel.cpp:918/1101/1299`）。
- rpc：D1 `JoinReader`（`client.cpp:215/1111`）、D7 原子超时（`client.hpp:545`）、D14 null 防御（`server.cpp:1090`、`protocol.cpp:34`）、D17 `no_delay` 接线（`transport.cpp:362`）。
- logging：D-01 `RenameNoReplace`（`rotate.hpp:227-262`）、D-02 路径锁+无缓冲（`log.cpp:753-858`）、D-03 限频重开（`:779-816`）、D-04 fd 共享（`:1332`）。
- debug：#1 `push_mutex`（`debug_events.hpp:130/194`）、#3 `poll_mutex`（`debug_signal_dump.hpp:219`）、#5 waiting 键（`debug_breakpoints.hpp:218`）、#8 `NormalizeCapacity`（`:118-125`）。
- bento：B-01 全限定（`ws_server.hpp:147`）、B-02 `Connection: close`（`http_server.cpp:672-679`）、B-04 默认 1MiB/8MiB（`ws_server.hpp:148-152`）、B-06 `PreservingChain`（`bridge.hpp:455`）。

## 未做 / 风险

- 未跑任何测试/ctest：全部引用历史数字（p2p 3937 checks、rpc 174、logging 6/6、debug 5/5、bento 60 tests），**本批无新运行时证据**。
- 未跑 ASan/UBSan/TSan；debug D-1 与 rpc R-1 均缺动态证据。
- D-3「与 C 阶段交替」未执行（只读审查，无性能改动）；D-1 不同 agent 未满足（见上）。
- bento 37/45 cpp 未逐行；p2p Windows 分支、rpc WebSocket、debug ON 构建、logging 跨进程均未覆盖。

## 下一步（一个具体动作）

父 agent 派**可写** agent 修 **debug D-1**：把 `StagingSlot` 的 `owner` 裸指针改为「实例 ID + 注册表校验」或切实例时丢弃旧暂存并计数；补最小复现（同线程 A 销毁后 B.OnEvent）+ ASan 红绿，再补 `GO2CPP_DEBUG_DUMP=ON` 的 #2/#6 用例；同批要求报告维护者修正上表 5 处未同步。
