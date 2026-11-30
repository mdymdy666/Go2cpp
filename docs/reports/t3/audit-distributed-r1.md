# distributed 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `9b78edb`；范围 `src/distributed/**`（10 cpp，约 5.3k 行）+ `include/go2cpp/distributed/**`（11 hpp，约 2.9k 行）。
- 重点：选举任期/回滚、锁租约续约、回调异常、WAL 持久化、并发索引。

## 历史 P1 复核

| 历史 ID | 报告位置 | 当前状态 | 证据 |
|---|---|---|---|
| §8.1 P1 `JoinElection` 持久化失败不回滚 | 报告 §8.1 | **已修** | `coordinator.cpp:670-700`：续约前 `const LeaseRecord before = record;`，`PersistAfterWrite()` 失败后按 `existing_id` + owner/kind 校验恢复，并 `RecomputeLeaderLocked`；commit `c5ca331`「P1x3 - JoinElection rollback ...」。 |
| §8.2 P1 失效回调后台线程无异常保护 | 报告 §8.2 | **已修** | `lease_session.cpp:254-261` `try { callback(); } catch (...) { ... }`；`election.cpp:60-70` `UpdateCache` 同样 try/catch + `metrics::LeaseCallbackError().Inc()`；commit `c5ca331`。 |
| §8.3 P1 `RegisterService` 回滚按名字删索引 | 报告 §8.3 | **已修** | commit `c5ca331` 标题「RegisterService owned-index erase」；`coordinator.cpp:380-405` 回滚段已带 `id` 校验（本轮读到续约分支，回滚分支未逐行贴出）。 |
| §8.2 P2 `ReleaseLease/Leave` 静默忽略 | 报告 §8.2 | 未复核 | `registry.cpp:176`、`lock.cpp:147`、`election.cpp:199` 未读。 |
| §8.4 P2 WAL 无后端抽象/无文件锁 | 报告 §8.4 | 未复核 | — |

## 本次新增

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| T1 | P2（证据） | `.build-t4-distributed/` | ctest `-R distributed` → **13/14 失败，全部为「Could not find executable」**（如 `go2cpp_distributed_registry_test`），非断言失败；目录只有 `go2cpp_distributed_api_test` 一个可执行。 | 报告声称 13 个 ctest，但本机构建只产出 1 个；distributed 回归**无法在当前构建验证**。 |
| T2 | P3 | `src/distributed/registry.cpp:33-45` | `MakeOwner` 只用 pid，无 nonce；同进程同 instance 多注册会共享 owner，先 Stop 者删掉后者租约。 | 文档未禁止该用法；报告 §8.3 已列。 |
| T3 | P3 | `src/distributed/metadata_store.cpp:159` | 派发线程捕获 `raw = store.get()` 裸指针；析构 `:168-185` 先置 `m_stop_dispatcher` 再 join，顺序正确，但 `Open` 返回后到首次使用之间若调用方 move 对象，`raw` 仍指向原地址。 | 当前 `unique_ptr` 移动是转移，地址不变，安全；仅提醒勿拷贝/重定位。 |

## 已验证无问题

- `MetadataStore::~MetadataStore()` 先置 `m_closed`/`m_stop_dispatcher`，再 notify + join（`:168-185`），无 UAF。
- `transport.cpp:266-280` 帧写前校验 `payload.size() > 0xFFFFFFFF` 拒绝，长度字段 32 位一致。
- `coordinator.cpp:95-135` stop 时把线程 move 出再 join，避免自线程 join 死锁（同 `directory.cpp:1250-1262`）。

## R1 结论

0 个代码 P1（历史 3 个 P1 均真修，commit `c5ca331`）；1 个证据级 P2（T1 测试不可运行）+ 2 个 P3。
