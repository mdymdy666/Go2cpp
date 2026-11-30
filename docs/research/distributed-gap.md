# distributed 差距矩阵（九阶段 ②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，HEAD `2edb520`。
> 基线：`docs/reports/t3/three-piece-why-rest24-2026-11-29.md:71`（distributed 缺口 7.5/10，9 项未达标）。
> 口径：✅ 达标｜🟡 半达标（有但不合格/规模不足）｜❌ 未做。证据优先 `file:line`；「未核」= 本轮未回代码复核。

## 1. 15 维逐项（现状 → 本轮动作 → 目标）

| # | 维度 | 现判 | 证据（file:line） | 根因（A/B/C/D/E） | 本轮动作 | 本轮后目标 |
|---|---|---|---|---|---|---|
| ① | 分层图 | ❌ | `distributed.md:38-40` 只有 CMake 目标清单；`docs/modules/distributed.md` 为 API 文档 | A 文档类型错位 | 写「应用（registry/lock/election）→ 协调者状态机 → ICoordinator → 本地/TCP 传输 → 存储（内存/WAL/快照）」分层图 + 依赖方向 | ✅ |
| ② | 所有权/借用 | 🟡 | `coordinator.hpp:17-20` 只有生命周期与线程模型；无所有权表 | D 生命周期≠所有权 | 补所有权表：`Coordinator` 独占租约表、`LeaseSession` 共享 `State`、`Candidate` move-only、快照字节流由调用方持有 | ✅ |
| ③ | 拷贝次数 | 🟡 | `transport.cpp` 半包重组 + `coordinator_snapshot.cpp:401` 序列化整块拷贝；未打点 | B 未量化 | 本轮快照传输：导出 1 次序列化 + 安装 1 次解析；文档给「单次快照 2 拷贝（序列化 buffer + 接收 buffer）」计数 | 🟡 |
| ④ | 扩展点 | 🟡 | 存储后端无抽象：新增后端改 10 处（`distributed.md:19`） | C 超线 | 本轮不动（重构大）；先给快照 Export/Install 稳定边界 | 🟡 |
| ⑤ | objdump | 🟡 | 仅 `docs/reports/asm-distributed.md` 旧档（2026-11-07） | D 旧档当现行 | 当前 HEAD `.build-dist9` Release 下 `objdump -d`：append（WAL）/commit（fsync）路径指令数 | ✅（前 5 类中的核心 2 类） |
| ⑥ | perf/IPC | ❌ | 全文 0 次 `perf stat/cachegrind`；WSL2 `perf_event_paranoid=2` | E 无权限 + 未兜底 | 用 `objdump` 静态指令数 + 自建计数器（wal_fsyncs/renew 次数）替代，报告标注非 PMU | 🟡 |
| ⑦ | 18 类+下限 | ❌ | 全项目「18 类」grep 仅审计报告自身 | A 未立项 | 本轮补前 5 类（顺序写/fsync/CRC32/网络 RTT/定时器），物理下限 | 🟡（前 5/18） |
| ⑧ | L1 正确性 | 🟡 | `distributed.md` 报告 13 ctest 历史；本轮 ctest Not Run 待复现 | B 证据过期 | `.build-dist9` 重建 + ctest 全量 + 记录 checks | ✅ |
| ⑨ | L2 1e6 | ❌ | `distributed.md:334` 仅 10 万步 | A 规模不足 | 日志 append 1e6（WAL 批量/内存）+ 延迟分位 | ✅ |
| ⑩ | L3 10 万随机 | ✅ | `test_random.cpp` 10 万固定种子 | — | 复跑 10 万固定种子 | ✅ |
| ⑪ | L4 ≥3 场景 | ✅ | `test_scenarios.cpp` 7 scenario | — | 复跑 | ✅ |
| ⑫ | L5 混合 | 🟡 | 分区/重连/快照未同一轮混合 | B 未混跑 | 本轮：快照导出→损坏→拒绝安装→合法安装 混合序列 | 🟡 |
| ⑬ | L6 变异 | ✅ | 历史变异记录（`distributed.md`） | — | 本轮对 `InstallSnapshot` CRC 校验做 1 次变异红绿 | ✅ |
| ⑭ | CV+同窗口 | 🟡 | 历史 bench 16 项，无 5 轮 CV | B | 本轮 bench_distributed 5 轮 + CV（若时间不足标未做） | 🟡 |
| ⑮ | 2 库×5 维 | ❌ | 全文 0 次 etcd/hashicorp 关键词 | A 从未对照 | 本轮调研已引 3 库；对照需可运行二进制，本轮不引依赖 → 用「同参数模拟基线」替代并标注不等价 | ❌（计划下轮） |

## 2. 缺口与动作的对齐

| 缺口来源 | 计划 | 本轮覆盖 |
|---|---|---|
| A 类 ①⑦⑮ | ① 文档分层图（本轮）；⑦ 前 5 类（本轮）；⑮ 2 库（下轮，需外部二进制） | ①⑦ 部分 |
| B 类 ③⑧⑨⑫⑭ | ⑨ 1e6（本轮）；⑧ ctest 复核（本轮）；③⑫⑭ 部分 | ⑧⑨ |
| D 类 ②⑤ | ② 所有权表（本轮）；⑤ 当前 HEAD objdump（本轮） | ②⑤ |
| C/E 类 ④⑥ | ④ 存储抽象（下轮，重构 10 处）；⑥ objdump+计数器兜底（本轮） | ⑥ 兜底 |

## 3. 本轮可验证的验收口径（数字）

- **架构自检 6 项**：分层单向依赖（应用→ICoordinator→传输/存储）、无环、公共头不含实现细节、每个扩展点 1 文件可加、错误码单一来源、快照兼容（v1 读取旧文件）。
- **objdump**：`nm -C` 定位 `MetadataStore::AppendWalLocked` 与 `Coordinator::Snapshot`，`objdump -d --no-show-raw-insn` 统计指令数；给「前/后」两组（变异/优化前后）。
- **L1**：`ctest -R distributed` 全绿，checks 汇总。
- **L2**：1e6 次 WAL append，记录 ns/op、fsync 次数、p50/p99。
- **L3**：`test_random` 10 万固定种子（seed 0x5EED2026A2 等）。
- **L6**：改坏 CRC 校验 → 测试红 → 还原绿。

## 4. 未核 / 风险

- `distributed.md:19/334` 为历史报告行号，本轮未逐条回代码复核（⑧ 以 ctest 实跑为准）。
- ⑮ 2 库×5 维需 etcd/Hashicorp Raft 可运行二进制（Go 工具链 + 网络），本轮环境不具备，如实标 ❌。
- ④ 存储后端 10 处抽象属重构（L），本轮不做，避免破坏 13k 行现有测试面。
