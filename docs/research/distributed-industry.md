# distributed 工业实现调研（2026-11-29，distributed 九阶段 ①）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，
> 写作 HEAD `2edb520`。目标：为「日志批量复制 / 选举超时随机化 / 快照传输」三项架构补强找到可抄的骨架，
> 同时明确**不能抄**的部分（本模块是租约协调者，不是完整 Raft 共识）。

## 1. etcd Raft（Go，生产级 Raft 库）

| 文件:函数 | URL | 结论 |
|---|---|---|
| `server/storage/wal/wal.go:Save` / `ReadAll` | https://github.com/etcd-io/etcd/blob/main/server/storage/wal/wal.go | **抄**：一次 `Save` 接收 `[]raftpb.Entry` 批量落盘、单次 fsync；段文件 64MiB 滚动。**不抄**：段号/切段/预分配（本模块无分段 WAL） |
| `server/raft/raft.go:appendEntry` | https://github.com/etcd-io/etcd/blob/main/server/raft/raft.go | **抄**：把「追加日志 + 更新 committed + 唤醒 apply」拆成同一进度；**不抄**：`raftLog.unstable` 内存易失段（本模块快照直接持久化） |
| `raft/raft.go:resetRandomizedElectionTimeout` | https://github.com/etcd-io/raft/blob/main/raft.go | **抄**：`electionTimeout + rand.Intn(electionTimeout)`，即 `[T,2T)` 均匀随机；**不抄**：`tickElection` 与逻辑时钟绑定（本模块用 steady_clock 租约） |
| `raft/raft.go:maybeSendAppend`（快照分支） | https://github.com/etcd-io/raft/blob/main/raft.go | **抄**：落后超过日志窗口时改发 `MsgSnap`，而非无限补日志；**不抄**：`snapshot` 由应用层 `Storage.Snapshot()` 提供的回调式设计（本模块快照是同步字节流） |
| `raft/log.go:maybeAppend` / `commitTo` | https://github.com/etcd-io/raft/blob/main/log.go | **抄**：`maybeAppend` 的「term/index 匹配才追加」防覆盖；**不抄**：`Log` 的切片压缩（`compact`）与 1-based 下标约定 |

## 2. Hashicorp Raft（Go，工程化封装最完整）

| 文件:函数 | URL | 结论 |
|---|---|---|
| `raft.go:randomTimeout` | https://github.com/hashicorp/raft/blob/main/raft.go | **抄**：`min + rand.Int63n(max-min)`，且 `ElectionTimeout`/`HeartbeatTimeout` 同窗口独立随机；**不抄**：`randomTimeout` 由全局 `rand` 驱动（本模块应可注入种子以便 L3 复现） |
| `raft.go:runCandidate` / `elect` | https://github.com/hashicorp/raft/blob/main/raft.go | **抄**：候选者失败后**重新随机**超时再重试（split vote 自愈）；**不抄**：`candidate` 状态与 `leaderCh` 事件流（本模块 `epoch` 已承担 fencing） |
| `raft.go:appendEntries` | https://github.com/hashicorp/raft/blob/main/raft.go | **抄**：一次 RPC 携带 `[]*Log` 多条 + `PrevLogIndex/Term` 前置校验，天然批量；**不抄**：`rpc.AppendEntries` 的 gob 编解码 |
| `fsm.go:Apply` / `Snapshot` / `Restore` | https://github.com/hashicorp/raft/blob/main/fsm.go | **抄**：`Snapshot()` 返回 `FSMSnapshot`、`Restore(io.ReadCloser)` 由 sink 流式写入的**三段式**（Persist→Write→Close）；本模块快照传输取「字节流 + 原子替换」等价物；**不抄**：用户 FSM 接口（本模块无用户状态机） |
| `snapshot.go:takeSnapshot` / `FileSnapshotStore` | https://github.com/hashicorp/raft/blob/main/snapshot.go | **抄**：快照带 `Index/Term/ID` 元数据 + 临时目录 + rename 原子发布；**不抄**：gzip/tar 打包（本模块用自定义二进制 + CRC） |

## 3. TiKV / raft-rs（Rust，性能与流控最强）

| 文件:函数 | URL | 结论 |
|---|---|---|
| `src/raft.rs:bcast_append` | https://github.com/tikv/raft-rs/blob/master/src/raft.rs | **抄**：leader 广播时按 follower `Progress` 各自 `next_idx` 取批量；**不抄**：`Ready` 批量结构（本模块无事件队列） |
| `src/raft.rs:step`（MsgApp 处理） | https://github.com/tikv/raft-rs/blob/master/src/raft.rs | **抄**：`maybe_append` 失败即回退 `next_idx` 重发（日志回溯）；**不抄**：`Message` 的 20+ 字段全量快照语义 |
| `src/raft_log.rs:append` / `commit_to` | https://github.com/tikv/raft-rs/blob/master/src/raft_log.rs | **抄**：`append` 接受 `&[Entry]` 切片 + `commit_to(min(committed, last))` 夹紧；**不抄**：`Term` 用 `u64` 而 index 从 1 起、`unstable` 双缓冲 |
| `src/progress.rs:Progress`（inflight 窗口） | https://github.com/tikv/raft-rs/blob/master/src/progress.rs | **抄**：每 follower 一个 `inflight` 上限（默认 256）+ `paused` 流控，避免慢 follower 拖垮 leader 内存；**不抄**：`ProgressState` 五态与 `matched` 增量探测 |
| `src/storage.rs:Storage`（snapshot 生成） | https://github.com/tikv/raft-rs/blob/master/src/storage.rs | **抄**：`snapshot(request_index, to)` + `ApplySnapshot` 两段式，接收端先校验后安装；**不抄**：`Arc<dyn Snapshot>` trait 对象与 `Rc` 共享（本模块用 move 语义） |

## 4. 抄什么 / 不抄什么（结论）

**抄（本轮 + 下轮落地）**
1. **批量复制**：`etcd:w.Save`/`hashicorp:appendEntries`/`tikv:bcast_append` 的共同点——「一次调用携带多条记录、一次 fsync/一次 RPC」。
   本模块落点：`MetadataStore` 已有 fsync 攒批（1MiB/64 条），缺的是**跨节点批量传输**（`CoordinatorClient` 无批量 RPC）；
   本轮先在 `Coordinator` 侧提供快照批量字节流（Export/Install），下轮给 transport 加 `AppendBatch` 帧。
2. **选举超时随机化**：`etcd:randomizedElectionTimeout`/`hashicorp:randomTimeout` 的共同点——`[T,2T)` 均匀随机且失败后重随机。
   本模块落点：`CandidateOptions` 加 `renew_jitter`，把「租约最早者为主」的续约相位打散，等价于分散 election timeout（当前硬编码 `ttl/3`）。
3. **快照传输**：`hashicorp:FSM.Snapshot/Restore` 与 `tikv:snapshot/apply_snapshot` 的共同点——导出字节 + 版本/CRC 校验 + 接收端**先校验后安装**。
   本模块落点：`Coordinator::ExportSnapshot()` / `InstallSnapshot(blob)`，复用现有 `G2CSNP01` 格式与 CRC。

**不抄（明确边界）**
- 不引入 Raft 的 `term/vote/commitIndex` 三件套：本模块权威源是**单协调者租约**，fencing token 已承担单调性；硬搬 Raft 会让 13k 行代码翻倍且无对应验证。
- 不抄 etcd 的分段 WAL、Hashicorp 的 gob RPC、raft-rs 的 `unsafe`/`Rc` 单线程模型。
- 不抄「快照流式 gzip/tar」：本模块快照最大 64MiB 上限（`kMaxSnapshotBytes`），单次字节流足够。
