# distributed 二次滚动（九阶段 ③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp`），HEAD `2edb520`，分支 `feat/isolated`。
> 输入：`docs/research/distributed-industry.md`（①）、`docs/research/distributed-gap.md`（②）、
> `docs/reports/t3/three-piece-why-rest24-2026-11-29.md:71`。输出：可执行滚动计划（本轮 / 下轮），每项带落点与验收。

## 1. 滚动原则（为什么不是「按 15 项顺序补」）

1. **先架构后证据**：②⑤⑦⑮ 里 ②⑤ 是「口径纠正 + 一次测量」，①⑦ 是「一次建标准」，④ 是「重构 L」。
   滚动顺序按「单位时间消掉的缺口」排：①（S，1 图）→ ⑤（M，objdump）→ ⑦前5（M）→ ⑨（M，1e6）→ ②（S，表）。
2. **架构能力优先于补数字**：任务指定「优先架构——日志批量复制、选举超时随机化、快照传输」。
   其中「快照传输」是本模块唯一缺的**边界能力**（快照只有本地磁盘路径，无法给新节点供给全量状态），
   且能同时服务 ①（分层图里的存储边界）与 ③（拷贝计数）→ 本轮开发第一优先。
3. **不碰 ④（存储抽象 10 处）**：重构面覆盖 `metadata_store.cpp` 768 行 + 3 个 facade，破坏 13k 行测试面，
   一圈下来只能消 0.5 分；留到专项轮。
4. **⑮ 2 库×5 维需要外部 Go 二进制**（etcd/hashicorp raft），本轮环境无 Go 工具链与网络，
   如实标 ❌，下轮用「同参数模拟基线」起步（明确标注不等价，不再犯「单库当 2 库」的 D 类错）。

## 2. 本轮（阶段 1–4 + ⑤部分）任务分解

| 序 | 任务 | 落点 | 验收 | 缺口 |
|---|---|---|---|---|
| R1 | ① 调研 | `docs/research/distributed-industry.md` | 3 库 ×（文件:函数 + URL + 抄/不抄） | ①⑮ 的认知底座 |
| R2 | ② 差距矩阵 | `docs/research/distributed-gap.md` | 15 维逐项 + 本轮动作 | 台账 |
| R3 | ③ 二次滚动 | 本文件 | 本轮/下轮分解 | 台账 |
| R4 | ④ 快照传输 | `Coordinator::ExportSnapshot/InstallSnapshot`（`coordinator.hpp` + `coordinator_snapshot.cpp`） | 导出→新实例安装后 fencing/epoch/next_lease 只升不降；坏 CRC 拒绝且内存不变 | ④③⑥ |
| R5 | ④ 选举超时随机化 | `CandidateOptions::renew_jitter`（`election.hpp`/`election.cpp`/`lease_session.hpp`） | 100 候选者续约相位打散（间隔 CV > 阈值），默认 0 保持旧行为 | ④ ② |
| R6 | ⑤ 架构自检 6 项 | `docs/reports/t3/module/distributed.md` §架构 | 6 项逐条过 | ① |
| R7 | ⑤ objdump | 报告 + `.build-dist9` | append/commit 路径指令数（前/后） | ⑤⑥ |
| R8 | ⑤ L1 | `.build-dist9` ctest | checks/failures | ⑧ |
| R9 | ⑤ L2 | `bench_distributed` | 1e6 append ns/op、fsync 次数、p50/p99 | ⑨ |
| R10 | ⑤ L6 | 变异 CRC 校验 | 红→绿 | ⑬ |

## 3. 下轮（阶段 5–9 收尾）任务分解

| 序 | 任务 | 落点 | 验收 | 缺口 |
|---|---|---|---|---|
| N1 | 日志批量复制（跨节点） | `transport.hpp` 加 `AppendBatch` 帧 + `CoordinatorClient` 批量 RPC | 单 RPC 携带 K 条，RTT 次数 1/K | ③④ |
| N2 | 选举超时随机化完整版 | `LeaderElection::Join` 支持 `[T,2T)` 随机加入延迟 + 失败重随机 | split-vote 模拟 1000 轮无死锁 | ② |
| N3 | L3 10 万固定种子 | `test_random.cpp` 扩到 1e6 决策步 | seed + 步数 | ⑩ |
| N4 | L4 ≥3 场景 | 分区/重连/快照混合（跨进程） | 3 scenario 全绿 | ⑪ |
| N5 | L5 混合 | 分区→重连→快照→恢复 一条链 | 链式测试 | ⑫ |
| N6 | 18 类后 13 类 | 报告 §18 类表 | 18/18 + 物理下限 | ⑦ |
| N7 | 2 库×5 维 | etcd/hashicorp raft 同参数模拟 | 比值 ≤1.1× | ⑮ |
| N8 | CV 5 轮 | bench_distributed `taskset` 5 轮 | 中位 + CV ≤5% | ⑭ |
| N9 | 报告 8 节 + 矩阵行 | `distributed.md` + 矩阵 distributed 行 | 逐节带证据 | 全 |

## 4. 风险与回滚

- R4 改公共头 `coordinator.hpp` → 全量重编 `go2cpp_distributed` 及 13 个测试；回滚 = revert 单 commit。
- R5 改 `CandidateOptions` 默认值必须为 0，否则现有测试（断言 `ttl/3` 精确间隔）会抖；回滚同上。
- 快照 Install 只做「合并（只升不降）」，**不重建租约持有权**（与 `Restore()` 同语义），避免「安装快照后双主」。
- 时间预算：本轮 ≤60 分钟；若 R7–R10 超时，优先保 R4/R6/R8（架构 + L1），其余标未做。
