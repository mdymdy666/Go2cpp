# P2-08 distributed：6 条状态与 ⑤ 修复（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 来源：L65/L66 distributed A4 审查转 backlog 的 6 条 P2。本轮处理 ⑤
> 「同 instance 两进程时先 Stop 者删对方租约」。

## 1. ⑤ 已修：registry owner 进程唯一化

**缺陷**：`ServiceRegistry::Register` 里 `registration.owner = registration.instance`
（registry.cpp:164）。`Coordinator::RegisterService` 对「同 owner 重复注册」走幂等
续约、**保留原 lease 编号**（coordinator.cpp:347-348）。因此同一 instance 由两个
进程注册时：第二个进程拿到的是第一个进程的 lease；第一个进程 `Stop()` →
`ReleaseLease(lease, owner)` 成功 → **第二个进程的注册被误删**（幽灵/误删租约）。

**修复**：
1. `src/distributed/registry.cpp`：`MakeOwner(instance)` = `instance + "#" + pid +
   nonce`（pid 跨进程唯一、nonce 用 steady_clock ^ 原子计数器，防同进程重复注册
   撞号）；
2. `Registration` 新增 `owner()` 访问器（诊断与测试定向释放需要）；
3. `tests/distributed/test_registry.cpp`：新增
   `TestSameInstanceOwnersAreProcessScoped`——同 instance 注册两次，断言两个 lease
   不同、Stop 第一个后第二个仍在（endpoint 仍可见）、Stop 第二个后消失；
   `TestLostCallback` 原来硬编码 `"inst-1"` 作 owner，改为 `registration.owner()`。

**验证**（`.build-p204`，`go2cpp_distributed_registry_test`）：
- 修复后：`all cases passed`（含新用例）；
- **变异**：`owner = registration.instance`（原逻辑）→
  `check failed: first.value.lease() != second.value.lease()` + 后续 watchdog
  core（红）；还原 + touch → `all cases passed`（绿）。

## 2. ④ 未做：回滚失败留半条 WAL

`metadata_store.cpp:126-131` 的 `BestEffortTruncate` 静默忽略失败；按审查建议应
「回滚失败即置不可写」，并让后续 AppendWalLocked 返回失败。本轮未做（需要
`MetadataStore` 加 `m_wal_broken` 成员 + ftruncate 失败注入测试），下一轮 M 任务。

## 3. 其余 4 条（未做/已定性）

| # | 条目 | 状态 |
|---|---|---|
| ① | trace.hpp:103 大端 8 字符段反转 | **P3**（x86_64/arm64 正确，Python 复刻 20 万随机全对） |
| ② | trace.hpp:657/661 注释与实现矛盾（72 实为 86） | **P3 文档债**，未改 |
| ③ | metadata_store ftruncate 失败用 DescribeErrno 但 Windows 不写 errno | 根因 **已由 `bf1881b` 修复**（`_chsize_s` 返回码同步 errno）；distributed 侧调用点未改 |
| ⑥ | coordinator 落盘失败不回滚内存租约（幽灵注册）+ lease_session 单次 Renew 失败即 MarkLost | **未做**（升 P1 条件明确：TTL 达分钟级时死实例持续被路由） |

## 4. 结论

- P2-08：**部分闭环**——⑤ 已修并带测试/变异；④ 与 ⑥ 未做（④ 已有明确修复方案），
  ①②③ 分别为 P3/文档/根因已修。

## 5. ④ 已修（2026-11-15 晚，续）

**修复**（`metadata_store.hpp` + `metadata_store.cpp`）：
- `BestEffortTruncate` 改为返回 bool；
- `MetadataStore` 新增 `m_wal_broken`；
- `AppendWalLocked` 开头：`m_wal_broken` 为真时直接返回 false（错误
  `wal rollback failed earlier: store is read-only`），**不再写 WAL**；
- 两处回滚点（write 失败、fsync 失败）在 `ftruncate` 失败时置 `m_wal_broken`
  并把 "read-only" 写进 `m_last_error`。

**测试**（`tests/distributed/test_metadata_store.cpp`）：
`TestWalRollbackFailureMarksUnwritable` 用 `/dev/full` 注入（write → ENOSPC，
ftruncate → EINVAL）：第一次 Put 失败且消息含 `rollback failed`；第二次 Put
必须被拒绝、消息含 `read-only` 且**不含** `write wal`（证明没有再次写 WAL）。

**验证**：
- 修复后 `go2cpp_distributed_metadata_store_test` → `all cases passed`；
- **变异**：删掉 `m_wal_broken` 门控 → `1 checks failed`（第二次写又走 WAL，
  消息以 "write wal" 开头）；还原 + touch → `all cases passed`（绿）。

**结论更新**：P2-08 现为 **④⑤ 已修**，⑥（coordinator 落盘失败幽灵注册 +
lease_session 单次 Renew 失败）未做；①②③ 分别为 P3/文档/根因已修。

## 6. ⑥（注册路径）已修（2026-11-15 晚，续）

**缺陷**：`Coordinator::RegisterService` 先插入 `m_services`/`m_leases`，再
`PersistAfterWrite()`；落盘失败时只返回 Failure、**不回滚内存** → 调用方看到
注册失败，但 TTL 内 `Lookup` 仍能发现它（幽灵注册），唯一候选者甚至会成为 leader。

**修复**：落盘失败时持 `m_mutex` 回滚——从 `m_services[name]` 删除 instance（为空
则删 service）、`m_leases.erase(id)`。回滚所需的 key 在 `record` 被 move 前另存。

**测试**：`TestPersistFailureRollsBackRegister` 把 `snapshot_path` 指向
`/proc/self/go2cpp_snapshot_test`——构造时 `stat` 返回 ENOENT（视为全新部署），
注册时写快照必失败；断言 `Register` 返回失败且 `Lookup("svc")` 为空。

**验证**：
- 修复后 `go2cpp_distributed_registry_test` → `all cases passed`；
- **变异**：删掉回滚块 → `check failed: registry.Lookup("svc").empty()`（红）；
  还原 + touch → 绿。

**仍未做**：`lease_session.cpp:197-201` 单次 Renew 失败即 `MarkLost`（网络抖动
丢锁）——需要区分「kNotFound/kNotOwner（真丢）」与「kUnavailable/kDeadlineExceeded
（暂时失败，应重试到 TTL 到期）」，下一轮做。

## 7. ⑥（Renew 暂时失败）已修（2026-11-15 深夜，续）

**缺陷**：`LeaseSession::RenewFromHeartbeat` / `RenewNow` 在续约失败时**无条件**
`MarkLostState`——一次 `kUnavailable`（网络抖动）就丢锁，集群里常见。

**修复**（`src/distributed/lease_session.cpp`）：
- 新增 `IsTransientRenewFailure(status)`：只有 `kNotFound` / `kNotOwner` /
  `kInvalidArgument` / `kClosed`（协调者明确说「不是你的」）算真丢失；
  `kUnavailable` / 超时等算暂时失败；
- 心跳路径：暂时失败**返回 true**（Heartbeat 把 false 当「会话已坏」并立即
  MarkLost），由本地 `relay::Lease`（TTL 到期）兜底；
- `RenewNow`：暂时失败不 MarkLost（返回失败给调用方，会话仍 alive 到 TTL）。

**测试**：`TestTransientRenewFailureKeepsLease` —— renew 前两次返回
`kUnavailable`、之后成功；断言 150ms 后 `!lost()`、`alive()`、lost 回调 0 次。

**验证**：修复后 `all cases passed`；**变异**（去掉 transient 分支）→ 3 checks
failed（`!lost()`/`alive()`/`lost==0` 全红）；还原 + touch → 绿。

## 8. P2-08 最终状态：**关闭**

| # | 条目 | 状态 |
|---|---|---|
| ① | trace 大端 8 字符段 | P3（x86_64/arm64 正确，已降级） |
| ② | trace 注释漂移（72 实为 86） | P3 文档债（未改） |
| ③ | ftruncate 失败 errno | 根因已由 `bf1881b` 修（platform） |
| ④ | 回滚失败留半条 WAL | ✅ 已修（`m_wal_broken` + `/dev/full` 注入 + 变异） |
| ⑤ | 同 instance 两进程删对方租约 | ✅ 已修（owner 进程唯一 + 用例 + 变异） |
| ⑥ | 幽灵注册 / 单次 Renew 失败 MarkLost | ✅ 已修（注册回滚 + transient 判定 + 变异） |
