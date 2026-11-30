# distributed 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 目标：挑战 R1「3 个 P1 已修」、R2 的测试数字，找未覆盖分支。

## 复核 `c5ca331`

1. **JoinElection 回滚**：`coordinator.cpp:670-700` 保存 `before` 快照，失败后校验 `owner/kind` 再恢复，避免覆盖期间被 Release/替换的记录；恢复后 `RecomputeLeaderLocked` 而非回退 epoch（epoch 单调）。**成立**。
2. **重复加入续约回滚**（原 P2）：同一段代码，`before` 含 `deadline/ttl/revision`，`m_dirty=true` 确保 `PersistAfterWrite` 不会因 `dirty=false` 短路——注释 `:666-669` 明确。**成立**。
3. **回调异常**：`lease_session.cpp:254-261` + `election.cpp:60-70`，两处均 try/catch，且计数 metric；不会 `std::terminate`。**成立**。
4. **RegisterService 回滚**：commit 标题声称「owned-index erase」；本轮只读了 `:380-405` 的续约分支，**未贴出回滚分支**，标「commit 证据 + 部分代码复核」。

## 攻击 R2 测试数字

- 报告「13/13，13.45 s」不可复现：`.build-t4-distributed` 只有 `go2cpp_distributed_api_test` 一个二进制，其余 13 个测试的 `add_test` 存在但可执行缺失 → ctest 报 `Could not find executable`。
- 这不是断言失败，**不能写成「distributed 测试 13 个失败」**；正确表述是「1 通过，13 未运行（二进制缺失）」。R1-T1 已如此标注。
- 缺失原因未查（可能构建时 `GO2CPP_BUILD_DISTRIBUTED_TESTS` 未开或编译失败被跳过）；属**证据缺口**。

## 未覆盖分支

- `start_sweeper=false` 时 leader 过期但 epoch 不推进（报告 §8.1 P2）是否仍存在：未复核。
- 多协调者脑裂：报告 §8.1 P2 已声明「无 Raft、单协调者」，属设计边界，不计缺陷。
- WAL 无文件锁（§8.4 P2）：未复核 `open` 是否加 `flock`。

## 矛盾

- 报告 §5.1「13 个 ctest / 13/13」与当前构建状态矛盾（时效问题，非造假）；报告未标「构建目录」路径，无法判断当时是否同一配置。

## 收敛判定

**代码收敛**：0 P1（历史 3 P1 已修，commit `c5ca331`）。
**证据未收敛**：13/14 测试不可运行，无法用测试证明回归；建议先修构建再判模块级收敛。
