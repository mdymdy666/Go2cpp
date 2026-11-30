# storage D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：挑战 r1「R1 未修」与 r2「报告 P1 记录不实」，并复核 C1/L1/L2 的「已修」是否成立。基线 `b622627`。

## 挑战记录

| # | 被挑战的声明 | 反例构造 | 结果 |
|---|---|---|---|
| D1 | 报告：R1 已由 `060d90d` 修复 | `git blame -L 1048,1055 src/storage/kv.cpp` → 全部 `^17a43cc`（2026-11-07）；`git show 060d90d -- src/storage/kv.cpp \| grep -c "corrupt wal"` = 0；`sed -n 1051,1053p` 仍是 `SetError + return false` | **反例成立：R1 未修** |
| D2 | 构造触发：一条坏 batch 是否真能让整库打不开 | WAL 帧校验能挡住位翻转，但 `ApplyBatch` 还会因「batch 编码版本/长度字段非法/历史超容量 batch」失败；代码对失败没有 recover 分支，直接 `Open=false` | **成立**：数据可用性 P1（需人工删 WAL 才能启动） |
| D3 | C1 已修 | `watch.cpp:393-426` `FlushOffsets` 内 `KvLease lease(lifetime_)`；`KvLease` 锁 `LifetimeToken::mu` 并检查 alive；`KV` 析构置 alive=false 时持同一锁 | **成立**，C1 修复有效 |
| D4 | L1 已修（LastError 值返回） | `060d90d` commit message + 报告 M3 编译期 `static_assert`；若仍引用返回则会编译失败 | **成立**（未逐行读 `leveldb_kv.cpp` 声明，但 M3 编译期证据充分） |
| D5 | L2 已修（DB 共享所有权） | `leveldb_kv.cpp:518` `NewIterator` 用 `std::shared_ptr<leveldb::DB>`；`LoadDb` 返回 shared_ptr | **成立** |
| D6 | R2/R3「不修」是产品决策而非遗漏 | §9.7 给出「自动跳过损坏段会静默丢数据」的理由，属显式决策；但未给 `repair=true` 的后续项 | **部分成立**：决策理由成立，但 R2 的「中部损坏 vs 尾部」仍缺可观测性 |
| D7 | §10 覆盖 138/138 能证明恢复路径安全 | 覆盖矩阵不含 `corrupt wal batch`/`corrupt sstable` 的失败注入用例；R1 正是该路径 | **不成立**：覆盖率 ≠ 错误路径覆盖 |

## 结论

- **R1 未修**经三条独立证据（blame、diff、当前代码）确认，报告 §9.7 的「P1×4 已修」不实；这是 storage 唯一 P1。
- C1/L1/L2 的修复成立；R2/R3 的「不修」理由成立但缺可观测性/repair 路径。
- 最终：**P0=0，P1=1，P2=3，P3=0**；第 3 轮仍有 P1 → storage **未收敛 ❌**。原因：一条坏 WAL batch 即整库不可用，且历史报告误记已修，掩盖了该风险。
