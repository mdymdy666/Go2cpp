# 分布式系统工业级方案调研：12 个场景 × 方案取舍 × Go2Cpp 落点

> **调研基线**：Go2Cpp 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`；开始调研时 HEAD `5a9b8f1f60f38b39d8e9aa6b5e84065a098dd92b`（2026-11-24 21:04 复核），收尾复核 HEAD `b67fd76d451ba0f2496e267fbcf37a5b72705330`（期间他人推进 1 个 commit；本产出未提交）。
> **产出范围**：只写 `important_docs/distribution/`，不修改 `src/`、`include/`，不 commit。
> **方法**：两轮滚动。第 1 轮写场景 1–10 初稿；第 2 轮自我审查、补场景 11–12、校准工业界真实参数、修正不准确表述，并在文末留下修订记录。
> **引用纪律**：只引用真实系统、论文与官方文档；参数写成"官方默认值/论文建议值/常见生产配置"三类之一，不把社区经验冒充官方默认值。默认值随版本变化，落地前必须按目标版本复核。

## 0. 阅读指南

### 0.1 两份文档的分工

| 文档 | 回答的问题 | 读者 |
|---|---|---|
| `01-scenarios-and-solutions.md`（本文） | 每个问题"是什么、工业界怎么做、坑在哪、Go2Cpp 接在哪" | 做方案设计的工程师 |
| `02-industrial-comparison.md` | 同一问题的不同方案"在一致性/可用性/延迟/复杂度上如何取舍" | 做技术选型与评审的人 |

### 0.2 场景总览

| # | 场景 | 核心不变量 | 本项目主承接模块 | 现状 | 建议优先级 |
|---|---|---|---|---|---|
| 1 | 分布式锁 | 同一时刻至多一个有效持有者；下游按 fencing token 拒绝旧持有者 | `distributed`（`DistributedLock`/`Coordinator`） | 已有租约 + fencing，单点 | P0 补等待与校验库 |
| 2 | 分布式事务 | 跨资源操作最终一致；补偿/重试幂等 | `rpc` + `storage::Queue` + `distributed::MetadataStore` | 有 RPC/队列/KV，无事务协调器 | P1 新增 Saga/TCC 协调器 |
| 3 | 一致性协议 | 已提交日志不丢、不分裂；单一 leader/term | `distributed`（新增 `consensus`） | 无复制，单协调者 | P0 新增 Raft 组 |
| 4 | 服务发现与协调 | 实例视图最终一致；健康实例可被路由 | `distributed::ServiceRegistry` | 有租约注册/查询，无 watch，查询 O(n) | P0 补 watch 与客户端缓存 |
| 5 | 消息队列语义 | 至少一次投递；分区内有序；可重放 | `storage::Queue` | 有 at-least-once 与持久化游标，无分区/副本/事务 | P1 补分区与 DLQ |
| 6 | 分布式存储 | 副本可收敛；R+W>N 时读写相交 | `storage::KV` + `distributed` | 单机 LSM，无分片/副本 | P1 分片 + Quorum |
| 7 | 限流与熔断 | 过载时保护下游；阈值全局/局部可控 | `network`/`rpc`（新增 `governance`） | 无统一治理层 | P0 单机限流熔断 |
| 8 | 分布式追踪 | 一次调用链可拼接；上下文跨线程/进程传播 | `distributed::trace` | 有 W3C 风格 ID 与 header 注入，无 span/采样/导出 | P1 补 Span 与 OTLP |
| 9 | 任务调度 | 同一任务同一时刻只被一个执行器触发（或按分片） | 新增 `scheduler` + `distributed` | 无调度模块 | P1 选主调度 + 幂等 |
| 10 | 分布式 ID | 全局唯一；趋势递增；时钟回拨不破坏唯一性 | 新增 `idgen` + `distributed` | 无 ID 生成器 | P0 Snowflake/UUIDv7 |
| 11 | 缓存一致性 | 缓存最终等于源；热点失效不击穿 | `cache` + `storage::Watch` | 有 7 种淘汰策略，无 TTL/回源/失效总线 | P1 补 TTL + loader |
| 12 | 文件/对象存储 | 对象原子可见；分片可续传；纠删码可重建 | `storage` + `network::http` | 有 KV/HTTP，无对象语义 | P2 分片上传 + EC |

### 0.3 第 1 轮范围与假设（留痕）

- **第 1 轮（初稿）**：覆盖场景 1–10，每场景五要素齐全，参数以"常见值"为主，未逐条校准官方默认值；横向对比只给雏形（见 02 文档第 1 轮矩阵）。
- **第 2 轮（审查/深化）**：补场景 11（缓存一致性）、12（对象存储）；逐场景校准参数（RedLock 时钟漂移补偿、Raft 选举超时、Kafka `min.insync.replicas`、Snowflake 位宽、S3 分片上限等）；修正"3PC 完全非阻塞""ZK 锁绝对安全"等过度简化；把失败模式从"清单"升级为"触发条件 → 后果 → 对策"三列；在 02 文档补齐 8 张新增矩阵（共 12 张）与选型决策树。
- **基本假设**：以单机房为主、同城双活为辅；C++17；库形态优先，不把 JVM/独立集群作为硬依赖；外部系统（etcd/Kafka/S3）通过适配器接入，而不是重写。
- **非目标**：不追求替代 etcd/Kafka/Ceph；目标是给出"可嵌入的最小工业级子集"与"何时必须外接成熟系统"的边界。

### 0.4 标记与评分口径

- `【现状】` 已有能力；`【缺口】` 明确缺失；`【建议】` 可落地动作；`【边界】` 不应在本项目解决的问题。
- 复杂度评分：1 = 一个头文件可完成；2 = 单模块千行级；3 = 多模块 + 持久化/协议；4 = 需要独立集群与运维；5 = 需要专门团队长期维护。
- 一致性评分：5 = 线性一致；4 = 顺序一致/强最终一致；3 = 会话/单调读；2 = 最终一致（秒级）；1 = 弱一致。

### 0.5 术语

| 术语 | 含义 |
|---|---|
| fencing token | 单调递增的令牌；资源端只接受比已见值更大的 token，用于挡住"过期但仍自认为持有"的旧持有者 |
| lease（租约） | 带截止时间的持有权；到期由权威方判定，客户端本地时间只用于快速失败 |
| quorum | 多数派；Raft 的 commit、Dynamo 的 R+W>N 都依赖读写集合相交 |
| ISR | Kafka In-Sync Replicas，与 leader 保持同步的副本集合 |
| LSM | Log-Structured Merge Tree；写优化，读放大/写放大需 compaction 平衡 |
| 2PC/TCC/Saga | 三类跨资源一致性协议，分别对应强阻塞、业务补偿、长流程补偿 |
| CAP/PACELC | 分区时在一致性/可用性间取舍；PACELC 进一步描述无分区时的延迟/一致性取舍 |

---

## 场景 1：分布式锁

### 1.1 背景与核心问题

单机互斥靠 `mutex` 即可；一旦临界区跨进程、跨机器，"谁持有锁"就变成分布式共识问题。锁服务必须在**持有者崩溃**与**网络分区**之间做取舍：租约太短，GC/调度抖动会误判失锁；租约太长，崩溃后资源长时间不可用。更麻烦的是，客户端可能在"自认为仍持有"的窗口里继续写共享资源——因此工业级锁的正确答案不是"锁服务保证互斥"，而是"**锁服务给租约 + 单调 fencing token，资源端按 token 拒绝旧持有者**"。

核心不变量有两条：安全性（同一时刻至多一个有效持有者）与活性（持有者失效后有限时间内可被接管）。FLP 与异步网络决定了二者不能同时绝对成立；所有工程方案都是在明确的时钟/故障假设下逼近。

### 1.2 工业界主流方案

**方案 A：Redis RedLock（antirez，2016；Redis 官方文档 "Distributed Locks with Redis"）**

部署 N 个**相互独立**的 Redis master（官方参考实现 N=5），客户端依次对每个 master 执行 `SET lock_key <random_token> NX PX <ttl>`；只有在多数派（≥3）成功、且总耗时小于 TTL 时才算获得。有效窗口按 `validity = ttl - elapsed - drift` 计算，drift 取 `ttl × 0.01 + 2ms` 量级的时钟漂移补偿；释放用 Lua 脚本"比较 token 再 DEL"，避免误删别人的锁。重试时随机延迟，避免同时抢锁。

争议必须写清：Martin Kleppmann 在 2016 年《How to do distributed locking》中指出，RedLock 依赖**有界时钟漂移**与**有界 GC 停顿**；进程在持有锁时发生长 STW，租约过期后另一个客户端获锁，旧客户端恢复后仍会写，RedLock 本身不提供 fencing token。antirez 以《Is Redlock safe?》回应，Redis 官方文档也保留了争议链接。工程结论：**RedLock 只能降低双持概率，不能替代 fencing**；对正确性敏感的资源必须使用单调 token（如独立 `INCR`，但主从故障切换仍可能回退，需配合资源端版本号）。

**方案 B：etcd lease + 事务（Raft 复制）**

`LeaseGrant(ttl)` 申请租约并周期性 `LeaseKeepAlive`；抢锁用一次事务：`if create_revision(key) == 0 then put(key, owner) else get(key)`。etcd 的全局 `revision` 单调递增，可直接作为 fencing token；释放即删除 key，watch 可等待删除事件。etcd 默认 `--heartbeat-interval=100ms`、`--election-timeout=1000ms`，租约过期由 Raft leader 推进，仍有时钟假设，但不会出现"单机 Redis 主从异步复制丢锁"的问题。缺点是必须运维一个 Raft 集群（通常 3/5 节点），且写请求都要过 Raft，P99 写延迟在毫秒到十毫秒级。

**方案 C：ZooKeeper 临时顺序节点（ZAB）**

客户端在 `/lock` 下 `create -e -s` 创建临时顺序节点，`getChildren` 后若自己的序号最小则持有；否则只 watch **前一个**节点（避免所有等待者同时被唤醒的羊群效应）。会话失效时 ZK 自动删除临时节点，下一顺位被唤醒。顺序号/zxid 可作为 fencing token。ZooKeeper 默认 `tickTime=2000ms`，会话超时默认在 `2×tickTime` 到 `20×tickTime` 之间协商（即默认下限 4s、上限 40s）。代价是 JVM + ZK 集群运维，且 watch 是一次性的，需要重新注册。

**方案 D：数据库行锁/唯一索引**

`SELECT ... FOR UPDATE` 在事务内锁行，提交/回滚释放；或用唯一索引插入争锁（插入成功即持有，删除即释放）。InnoDB 的行锁基于索引，走不到索引会退化为大范围锁；`innodb_lock_wait_timeout` 默认 50s，长事务会占住连接。优点是应用已有数据库、无需新组件；缺点是把锁竞争压力转嫁给业务库，且跨库/跨实例无法直接使用。fencing 可用自增 `version` 列实现。

### 1.3 关键设计要点

**（1）租约与续约窗口。** 设操作 P99 耗时为 `T_op`，续约 RTT 为 `T_rtt`，时钟误差为 `ε`，则 TTL 应满足 `TTL > T_op + T_rtt + ε`；续约间隔取 `TTL/3`，允许连续两次失败仍不丢锁。TTL 常见取值：etcd/ZK 10–30s，Redis 锁 10s 起；短 TTL 提升故障恢复速度但增加续约压力与误失锁概率。

**（2）fencing 的落点必须在资源端。** 锁服务返回 token 只是第一步；数据库/对象存储/配置中心必须执行"`if token > last_seen_token then accept else reject`"，且比较与写入在同一事务/原子操作内。只在客户端比较 token 等于没做。

**（3）Redis 抢锁伪代码（含 drift 补偿）：**

```text
start = monotonic_now()
ok = 0
for each redis in shuffled(masters):
    if SET(key, token, NX, PX=ttl) succeeded: ok += 1
elapsed = monotonic_now() - start
drift = ttl * 0.01 + 2ms
if ok >= N/2+1 and elapsed < ttl - drift:
    validity = ttl - elapsed - drift   # 只有这段时间可安全操作
else:
    release_all()                      # 尽力释放已成功的节点
```

**（4）etcd 抢锁/等待时序：**

```text
txn:
  compare: create_revision(key) == 0
  success: put(key, owner); get response.header.revision -> token
  failure: get(key) -> 当前持有者
等待: watch(key) 的 DELETE 事件；收到后重试 txn
续约: LeaseKeepAlive 每 ttl/3；keepalive 失败 -> 主动放弃并停止写
释放: txn(compare value == owner) then delete
```

**（5）ZooKeeper 羊群规避：** 所有等待者只 watch 自己前一个节点，而不是 watch `/lock` 的 children；前驱删除只唤醒一个等待者，把 O(n) 惊群降为 O(1)。

**（6）可重入与公平性。** 可重入锁需在 value 中带 `(owner_id, thread_id, count)`，释放按 count 递减；公平锁用顺序节点/队列实现，非公平锁允许插队但可能饿死。多数业务不需要严格公平，优先保证吞吐。

### 1.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 时钟回拨/漂移 | NTP 调整、虚拟机暂停、容器迁移 | RedLock 有效窗口计算错误，双持 | 用单调时钟计时；fencing token 兜底；RedLock 不用于强正确性场景 |
| GC/STW 超过 TTL | JVM Full GC、C++ 进程被换出、CPU 饥饿 | 锁过期后旧持有者继续写 | TTL 留足余量；资源端校验 token；把长临界区拆小 |
| Redis 主从异步复制丢锁 | master 故障切换，锁尚未复制到 replica | 新客户端获锁，旧客户端仍持有 | RedLock 用独立 master；或改用 etcd/ZK；仍须 fencing |
| 锁误删 | A 租约过期，B 获锁，A 执行 DEL | 删除 B 的锁 | Lua 比较 token 后删除；删除操作带 owner 条件 |
| 脑裂/网络分区 | 客户端与锁服务分区，但客户端仍能访问资源 | 双写 | 租约到期即停止写；资源端 token 单调；分区恢复后重新抢锁 |
| 羊群效应/惊群 | 大量等待者 watch 同一节点，锁释放同时唤醒 | 锁服务瞬间高负载、抢锁风暴 | ZK watch 前驱；etcd 客户端随机退避 + 抖动；限制等待队列 |
| 续约风暴 | 大量锁在同一时刻续约 | 周期性尖峰，P99 抖动 | 续约时间加随机抖动（如 ±10% TTL） |
| 协调者单点 | 本项目 Coordinator 进程退出 | 租约表丢失，锁全部失效 | 快照只恢复 token 水位、不恢复租约；客户端幂等重注册；生产接 etcd 或 Raft 复制 |

**特别提醒：** "ZK 临时节点不会双持"只在"客户端能感知会话过期"的前提下成立。若客户端发生长 GC，会话已在服务端过期，客户端恢复后仍可能短时间自认为持有；因此 ZK 同样需要 fencing（可用 zxid/顺序号）。

### 1.5 本项目落点

**【现状】** `distributed::DistributedLock` 已实现本场景最关键的两件事：`Acquire` 原子"检查 + 授予"、每次授予分配**严格单调、永不复用**的 fencing token；`LockHandle` 按 `ttl/3` 后台续约，本地 `relay::Lease` 在一个 TTL 未续约时置 `lost()`；`Release` 幂等，错误 owner 返回 `kNotOwner`。`Coordinator` 用单锁保护租约表，10ms 清扫线程惰性过期；`CoordinatorServer/Client` 可把协调者通过 TCP 暴露给多进程。设计取舍已在 `docs/modules/distributed.md` §3.2 写明：**优先不双持锁**，因此调用方必须每次写操作携带 `fencing_token()`。

**【缺口】**（1）`Acquire` 非阻塞，没有服务端等待/排队，调用方只能轮询；（2）没有下游 fencing 校验的公共设施，每个业务都要自己写"拒绝更小 token"；（3）Coordinator 单点、无复制，快照不恢复租约；（4）单锁在 16 线程时 p99 约 82µs（`docs/modules/distributed.md` §10），更高并发需分片；（5）无跨机房/多地域方案。

**【建议】**
- **P0**：新增 `distributed/fencing.hpp`，提供 `FencingGuard`（记录 `last_token`，`Accept(token)` 原子比较并推进）与 `FencedWrite` 适配接口；先在 `storage::KV` 的元数据写入路径接入，作为示例。
- **P0**：`DistributedLock::AcquireWait(key, ttl, deadline)`：服务端为锁 key 增加"释放通知"（复用 `MetadataStore` 的 revision/watch 机制，但需扩展到租约表，不能直接复用其 KV），客户端收到通知后重试；同时保留指数退避 + 抖动的降级路径。
- **P1**：按 key hash 把 `m_locks` 分片（如 64 片），降低单锁争用；`Coordinator` 的 fencing 计数器单独分片，保证跨分片仍单调（可用全局原子 + 分片批预留，类似号段）。
- **P1**：把 `Coordinator` 的状态机接到场景 3 的 Raft 组：租约授予/释放作为日志条目复制，fencing 由 Raft 日志序号导出；或者提供 `ICoordinator` 的 etcd 适配器（接口不变，`docs/modules/distributed.md` §9 已给出该路线）。
- **P2**：可重入锁、读写锁、公平队列；跨机房锁只保证"同地域强、跨地域最终"，不承诺跨地域线性一致。

**【边界】** 不应在本项目内重写 RedLock 或 ZK；需要跨机强一致时，优先接 etcd（Raft）而不是给单 Coordinator 加复杂复制。

---

## 场景 2：分布式事务

### 2.1 背景与核心问题

单体应用用一个本地事务就能保证"扣库存 + 扣余额"原子；拆成微服务后，两个操作落在不同数据库/服务，本地事务失效。分布式事务要在**一致性、可用性、隔离性、性能**之间取舍：强一致方案（2PC/XA）会同步阻塞并持有资源锁；柔性方案（Saga/TCC/消息）放弃强隔离，用补偿与重试换可用性。

工程上先要区分三类需求：（1）**必须原子**的金融账务，通常用 2PC/TCC + 幂等 + 对账；（2）**允许最终一致**的下单/履约，用 Saga 或本地消息表；（3）**只要求消息不丢**的通知类场景，用事务消息/Outbox。把三类混为一谈，是分布式事务落地失败的最常见原因。

### 2.2 工业界主流方案

**方案 A：2PC / XA（强一致、同步阻塞）**

协调者先向所有参与者发 `prepare`，全部回答 yes 后再发 `commit`；任一 no 则 `abort`。XA 是 X/Open 定义的标准接口，MySQL、PostgreSQL、Oracle 都提供 XA 事务；Seata AT 模式本质是"增强版 2PC"：一阶段执行业务 SQL 并记录 `undo_log`、注册分支、拿全局锁；二阶段异步提交或按 undo_log 回滚。

2PC 的硬伤：协调者单点、同步阻塞、`in-doubt`（参与者 prepare 后协调者崩溃，资源被锁住直到超时/人工介入）；网络分区时可能出现部分提交。3PC（Skeen，1981）在 prepare 前加 `CanCommit`、并给参与者超时自动提交规则，降低了阻塞，但**并不能在分区下保证一致**，工程上很少单独使用。

**方案 B：Saga（长流程补偿）**

Hector Garcia-Molina 与 Kenneth Salem 在 SIGMOD 1987 的《Sagas》中提出：把长事务拆成 `T1…Tn`，每个 `Ti` 有补偿 `Ci`；失败时逆序执行 `C(i-1)…C1`。Saga 有两种编排方式：**协同（choreography）** 由各服务监听事件自行决定下一步；**编排（orchestration）** 由中心状态机驱动。Seata Saga 模式用 JSON 状态机描述"服务节点 + 补偿节点 + 重试/超时"，支持可视化编排；Apache ServiceComb Saga 也采用类似模型。

Saga 没有隔离性：中间状态对外可见，可能出现"库存已扣、余额未扣"的脏读。工业界用**语义锁**（如订单状态 `PENDING`）、**幂等补偿**、**对账兜底**来缓解。补偿必须幂等且可重试，否则一次超时重试就会重复退款。

**方案 C：TCC（Try-Confirm-Cancel）**

TCC 把每个参与者的操作拆成 Try（预留资源）、Confirm（确认，必须成功且幂等）、Cancel（释放预留，必须幂等）。Seata TCC 模式要求业务实现三个方法，并用事务控制表记录分支状态。TCC 的经典三坑：**空回滚**（Try 未到达，Cancel 先到）、**悬挂**（Cancel 先到，Try 后到并预留资源）、**幂等**（Confirm/Cancel 重试）。防悬挂的标准做法是 Cancel 时写入 `CANCELLED` 状态，Try 到达时先查状态、若已 Cancel 则拒绝；Seata 的 TCC 事务控制表就是为此设计。

TCC 比 Saga 隔离性好（Try 阶段就锁定资源），但业务侵入最大，只适合核心链路。

**方案 D：本地消息表 / Outbox（eBay BASE，2008）**

Dan Pritchett 在《Base: An Acid Alternative》（ACM Queue，2008）中总结 eBay 做法：在**同一个本地事务**里写业务表和消息表（Outbox），事务提交后由后台任务扫描消息表投递到 MQ，消费方幂等处理；投递失败重试，直到成功或进死信。它把"跨库原子"降级为"本地原子 + 至少一次投递 + 消费幂等"，是最终一致最朴素的实现。缺点是消息表与业务库耦合、扫描有延迟、需要清理历史消息。

**方案 E：RocketMQ 事务消息**

生产者先发"半消息"（half message，消费者不可见），再执行本地事务，根据结果向 broker 发送 Commit/Rollback；broker 若长时间未收到确认，会**回查**生产者的本地事务状态（`checkLocalTransaction`）。RocketMQ 默认最多回查 15 次（`transactionCheckMax`），检查间隔默认 60s 量级（以目标版本配置为准），超过后丢弃并告警。它解决的是"本地事务与发消息的原子性"，**不保证消费者成功**，消费端仍需幂等 + 重试 + 死信。

### 2.3 关键设计要点

**（1）2PC 的日志与恢复。** 协调者必须在发 prepare 前把事务 ID、参与者列表持久化；参与者 prepare 后也要落盘。协调者重启后扫描日志，对 `prepared` 但未 commit 的事务向参与者查询/重放 commit。没有协调者日志的 2PC 等于没有恢复能力。

**（2）Saga 状态机（伪代码）：**

```text
state = START
for step in [T1, T2, ..., Tn]:
    retry(step.forward, max=N, backoff=exponential+jitter)
    if failed:
        for prev in reverse(executed_steps):
            retry(prev.compensate, max=N)   # 补偿必须幂等
        state = COMPENSATED
        break
state = COMPLETED
# 每个 forward/compensate 都带全局 tx_id + step_id 作为幂等键
```

**（3）TCC 防悬挂/空回滚：**

```text
Try(tx, branch):
    row = control.get(tx, branch)
    if row == CANCELLED: return REJECT   # 防悬挂
    if row == CONFIRMED: return REJECT
    reserve_resource(); control.put(tx, branch, TRIED)
Cancel(tx, branch):
    if control.get(tx, branch) == null:
        control.put(tx, branch, CANCELLED)  # 空回滚占位
        return OK
    if row == TRIED: release(); control.put(..., CANCELLED)
Confirm(tx, branch): 幂等确认；若 row == CANCELLED 则拒绝
```

**（4）本地消息表的关键：同库同事务 + 投递幂等 + 消费幂等。** 消息表要有 `(status, next_retry_at, retry_count)` 索引；投递用"抢占 + 乐观锁"避免多实例重复扫同一行；消费端用业务唯一键去重（唯一索引/Redis SETNX/状态机 CAS）。

**（5）RocketMQ 事务消息的边界：** 半消息对消费者不可见；回查接口必须能根据事务 ID 查到本地事务真实状态；生产者重启后回查仍要可用。不要把"事务消息"当成"消费者事务"。

**（6）超时与重试参数。** 全局事务超时（Seata 默认 60s 量级）要大于最长分支耗时；重试采用指数退避 + 抖动；补偿失败不能无限重试，超过阈值进人工工单/死信队列。所有分支操作必须带 `tx_id + branch_id` 幂等键。

### 2.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 协调者崩溃 | 2PC prepare 后协调者宕机 | 参与者长期 in-doubt，资源锁不释放 | 协调者日志 + 恢复扫描；超时后人工/自动裁决；避免长事务 |
| 参与者 prepare 后失联 | 网络分区/进程崩溃 | 事务悬挂，锁占用 | 事务超时 + 反查；预留资源设 TTL |
| 空回滚 | Try 请求丢失/超时，Cancel 先到 | Cancel 释放了不存在的资源，或留下脏状态 | 事务控制表记录 CANCELLED 占位；Cancel 幂等 |
| 悬挂 | Cancel 先到，Try 后到 | Try 预留资源后无人 Confirm/Cancel | Try 前检查控制表状态；已 Cancel 则拒绝 |
| 补偿重复执行 | 超时重试、网络重发 | 重复退款/重复释放 | 补偿幂等键 + 唯一索引；状态机只允许一次迁移 |
| Saga 中间态脏读 | 无隔离性，其他请求读到半完成状态 | 业务判断错误 | 语义锁（PENDING 状态）、预留资源、对账 |
| 消息重复消费 | 至少一次投递、ack 丢失 | 重复下单/重复扣款 | 消费幂等（唯一键/去重表/状态机） |
| 回查失败 | 生产者本地事务记录缺失/DB 不可用 | 半消息长期悬挂 | 回查接口高可用；事务表保留足够长时间；告警 |
| 长事务锁表 | 2PC/TCC 预留资源过久 | 连接池耗尽、死锁 | 拆分事务；设置分支超时；非核心链路改 Saga |

### 2.5 本项目落点

**【现状】** `rpc` 提供服务注册/方法绑定/传输；`storage::Queue` 提供 at-least-once、消费游标持久化、段滚动；`distributed::MetadataStore` 提供带 revision 的 KV 与 watch。三者组合已经能拼出"本地消息表"的骨架：业务写 KV + 消息写 Queue（但**不是同一事务**，需要额外设计）；`storage::KV` 有 WriteBatch/WAL，可作为事务日志底座。

**【缺口】**（1）没有跨资源事务协调器（无全局 tx_id、分支注册、状态机、补偿调度）；（2）`storage::Queue` 没有"事务性写入 + 条件提交"，无法直接做 Outbox；（3）没有幂等键/去重表的标准设施；（4）没有 TCC 控制表与防悬挂逻辑；（5）没有对账/人工干预入口。

**【建议】**
- **P1**：新增 `transaction/` 模块（或 `distributed/transaction.hpp`），先做 **Saga 编排器**：`SagaDefinition`（步骤、补偿、超时、重试策略）+ `SagaExecution`（持久化到 `MetadataStore`，每步状态迁移带 revision 条件写）；补偿用 `Queue` 投递，消费端幂等。Seata Saga 的状态机 JSON 可作为 DSL 参考，但不要引入其运行时。
- **P1**：在 `storage::KV` 上补 `CompareAndSwap(key, expected, value)` 与 `WriteBatch` 的原子提交语义（若尚未暴露），这是 TCC 控制表、幂等表、Outbox 的共同底座；`MetadataStore` 的 revision 可作为轻量 CAS 版本号。
- **P1**：`Outbox` 实现：业务 KV 与 outbox 记录放同一 `WriteBatch`（同 WAL），后台 relay 扫描 `status=pending`，投递 `Queue` 后置 `sent`；消费端用 `(consumer, msg_id)` 去重表。这比"业务写完再发 Queue"可靠得多。
- **P2**：TCC 控制表：`tx_id + branch_id -> {TRIED, CONFIRMED, CANCELLED}`，Try 前查 CANCELLED 防悬挂，Cancel 对空记录写 CANCELLED 防空回滚；所有状态迁移用 CAS。
- **P2**：2PC/XA 适配器：只作为"接外部数据库 XA"的桥，不在本项目内实现完整的 XA 事务管理器；需要强一致账务时优先接 Seata/数据库原生 XA。
- **【边界】** 不承诺跨异构系统（MySQL + Redis + 对象存储）的强原子性；跨系统一律按"最终一致 + 对账"设计。

**【与现有 distributed 模块的关系】** 事务协调器不放进 `Coordinator`（协调者是租约状态机，职责单一）；但可复用其租约做"事务协调者选主"（避免多实例同时驱动同一 Saga），复用 `MetadataStore` 存事务状态，复用 `trace` 传播 `tx_id`。

---

## 场景 3：一致性协议（Raft / Paxos / Multi-Paxos / EPaxos / Zab）

### 3.1 背景与核心问题

复制状态机的目标：多个副本对同一命令序列达成一致，即使少数节点宕机/网络分区/消息乱序。需要同时保证：**安全性**（已提交的日志不会丢、不会出现两个 leader 同时提交不同值）、**活性**（多数派存活时能继续推进）、**成员变更安全**（变更过程中不出现双多数派）。

共识协议不是"选一个算法"这么简单：Raft 把问题拆成 leader 选举、日志复制、安全性约束三块，可理解性好；Paxos 理论优雅但工程实现常有大量未写进论文的细节；EPaxos 在多地部署下能降低延迟，但冲突处理和实现复杂度高；Zab 是 ZooKeeper 的专用协议，与 Raft 同属"leader-based atomic broadcast"，细节不同。

### 3.2 工业界主流方案

**方案 A：Raft（Ongaro & Ousterhout，USENIX ATC 2014）**

- **选主**：节点状态为 follower/candidate/leader；选举超时随机化（论文建议 150–300ms），先获得多数派投票者成为 leader；每个 term 最多一个 leader；投票持久化 `currentTerm` 与 `votedFor`。
- **日志复制**：leader 收到客户端命令后追加本地日志，并行发 `AppendEntries(prevLogIndex, prevLogTerm, entries, leaderCommit)`；follower 校验前缀一致才接受，否则回退；leader 在多数派复制后提交，提交 index 随下一次 AppendEntries 传播。
- **安全性**：选举限制（candidate 的日志必须至少和投票者一样新）；leader 只能提交**当前 term** 的日志（不能直接提交旧 term 日志，必须等当前 term 的条目提交后间接提交）。
- **成员变更**：论文给出 joint consensus（C_old,new 双重多数派）；工程上 etcd 采用"一次一个节点"的变更 + Learner 非投票成员，避免双多数派问题；变更期间仍要保证新旧配置的 quorum 相交。
- **工程实现**：etcd/raft（Go）、Hashicorp raft、TiKV raft-rs、Openraft（Rust）。etcd 默认 `--heartbeat-interval=100ms`、`--election-timeout=1000ms`；生产跨机房通常把 election timeout 调到 1–3s。

**方案 B：Paxos / Multi-Paxos（Lamport，1998/2001）**

Paxos 用 `prepare(n)` / `accept(n, v)` 两阶段在多数派上就一个值达成一致；Multi-Paxos 选出一个 leader 后复用 prepare 阶段，后续只需一轮 accept，适合连续日志复制。Google Chubby 用 Paxos 实现粗粒度锁与元数据；Spanner 的 Paxos 组用于跨地域副本。

Paxos 的工程难点：活锁（两个 proposer 交替提高编号）、leader 选举与租约、日志空洞填补、成员变更、快照。论文《Paxos Made Simple》刻意省略了这些，直接照抄伪代码往往无法上线。工业界通常用"Raft 风格"的工程约束来实现 Multi-Paxos。

**方案 C：EPaxos（Moraru et al.，SOSP 2013）**

EPaxos 是 leaderless 协议：每个副本都可提议，无冲突命令走 fast path 只需 1 个 RTT（多数派直接 accept），冲突命令通过依赖图与强连通分量（SCC）排序后提交。它在跨地域、低冲突负载下能显著降低尾延迟；代价是实现复杂（依赖跟踪、SCC 计算、恢复流程），且高冲突时退化为多轮协调。生产采用较少，学术原型与部分 NewSQL 实验系统有实现。

**方案 D：Zab（Junqueira et al.，DSN 2011；ZooKeeper）**

Zab 是 ZooKeeper 的原子广播协议：leader 选举（epoch 最大的候选者优先）→ 发现/同步（leader 把最新历史同步给 follower）→ 广播（提案带 ZXID）。ZXID 为 64 位，高 32 位是 epoch、低 32 位是事务计数器，单调递增。Zab 与 Raft 的差异主要在恢复阶段与事务标识：Zab 强调"leader 选举后先同步再服务"，Raft 用 term + 日志匹配性质达到类似效果。ZooKeeper 的写请求全部由 leader 处理，读请求可在 follower 本地读（可能读到旧值，除非 `sync()`）。

### 3.3 关键设计要点

**（1）Raft 选举与日志复制时序：**

```text
follower 超时未收到 heartbeat -> 转为 candidate:
  currentTerm += 1; votedFor = self; 并行 RequestVote(term, lastLogIndex, lastLogTerm)
  获得多数派 -> leader; 否则等待下一轮随机超时

leader:
  nextIndex[i] = lastLogIndex + 1; matchIndex[i] = 0
  收到命令 -> append local log; 并行 AppendEntries
  多数派 matchIndex >= index -> commitIndex = index; apply 到状态机
  follower 日志冲突 -> 回退 nextIndex 重试，直到前缀匹配

安全性:
  RequestVote 拒绝 lastLogTerm 更小、或 term 相同但 lastLogIndex 更小的 candidate
  leader 不直接提交旧 term 条目；必须等当前 term 条目提交后间接提交
```

**（2）持久化顺序。** 投票前必须 `fsync(currentTerm, votedFor)`；追加日志后、回复 leader 前必须 `fsync(entries)`。只写 page cache 不落盘，掉电后会违反"一个 term 只投一票"，可能导致双 leader。生产用 `O_DSYNC`/`fdatasync` 或 WAL + group commit。

**（3）成员变更。** joint consensus 流程：`C_old -> C_old,new -> C_new`，前两阶段都需要**各自多数派**同时同意；单节点变更要求"一次只加/减一个"，保证任意多数派交集非空。新增节点先以 Learner 追赶日志，`matchIndex` 接近 leader 后再转投票成员。

**（4）快照与日志压缩。** 状态机定期打快照（含 `lastIncludedIndex/Term`），日志截断；落后太多的 follower 用 `InstallSnapshot` 分块传输。快照期间不能阻塞正常复制（用 COW/只读快照）。etcd 默认快照阈值 10000 条日志（`--snapshot-count=10000`）。

**（5）读一致性。** leader 直接读可能读到未提交/旧值；强一致读用 ReadIndex（记录当前 commitIndex，等状态机 apply 到该 index 再读）或 lease read（依赖时钟，leader 租约期内直接读）。etcd 默认线性一致读，`--consistency=eventual` 可放宽。

**（6）预投票与 CheckQuorum。** 分区中的节点不断自增 term 会扰乱集群；Pre-Vote 先询问"我是否有资格发起选举"，CheckQuorum 让 leader 定期确认多数派可达，否则主动退位。etcd 在 server 层启用 CheckQuorum（raft 库层可配），Pre-Vote 也可配置；两者都不是 Raft 论文的强制要求，而是工程加固。

### 3.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 双 leader | 网络分区 + 旧 leader 未退位 | 两个 leader 各自认为可提交，客户端可能读到不同值 | 多数派提交约束；CheckQuorum/Pre-Vote；fencing（epoch/term） |
| 投票未持久化 | 掉电后重启，重复投票 | 同一 term 选出两个 leader | 投票前 fsync；WAL 校验 |
| 日志未 fsync 就 ack | 掉电丢日志 | 已提交日志丢失 | ack 前 fsync；group commit 不改变持久化语义 |
| 直接提交旧 term 日志 | leader 刚当选，日志中有旧 term 条目 | 已提交条目可能被覆盖 | 只提交当前 term 条目（Raft §5.4.2） |
| term 膨胀 | 分区节点反复选举 | 恢复后集群被高 term 打断 | Pre-Vote + CheckQuorum；限制选举频率 |
| 成员变更双多数派 | 一次性变更多个节点/旧新配置 quorum 不相交 | 脑裂 | joint consensus 或一次一个节点；Learner 先同步 |
| 快照阻塞复制 | 大状态机打快照/传输 | follower 落后、心跳超时 | COW 快照；分块传输；限速 |
| 时钟假设 | 用物理时钟做 lease read，时钟跳变 | 读到旧值/双主 | lease 租约留安全边界；强一致读用 ReadIndex |
| 磁盘慢 | fsync 延迟高 | 选举超时、吞吐下降 | 独立 NVMe；批量提交；调大 election timeout |

### 3.5 本项目落点

**【现状】** `distributed` 是**单协调者**状态机：`Coordinator` 用一把 mutex 维护租约表，`CoordinatorServer/Client` 通过 TCP 暴露，快照只恢复 fencing/epoch/lease-id 水位，不恢复租约（`docs/modules/distributed.md` §10 明确"没有 Raft/Paxos 复制"）。`storage::KV` 已有 WAL + MemTable + SSTable，`network` 有非阻塞 Socket，`rpc` 有请求/响应框架，`net::simulated_network` 可注入分区/延迟——这些是自研 Raft 的良好底座。

**【缺口】** 没有 term/日志/投票持久化、没有复制组、没有成员变更、没有快照传输、没有 ReadIndex；协调者单点。

**【建议】**
- **P0**：新增 `consensus/`（或 `distributed/raft/`）最小 Raft：`RaftNode`（角色/term/选举）、`LogStore`（复用 `storage::KV` 的 WAL，key 为 `raft/log/<index>`，value 为 `{term, command}`）、`RaftTransport`（复用 `rpc` 或 `network::Socket`，消息 `RequestVote/AppendEntries/InstallSnapshot`）、`StateMachine` 接口。先做 3 节点单组，不做多组分片。
- **P0**：持久化 `currentTerm/votedFor/log/commitIndex/snapshotMeta`，投票与日志 ack 前 fsync；用 `net::simulated_network` 写分区/丢包/乱序测试，验证"已提交日志不丢、不双主"。
- **P1**：把 `Coordinator` 改造成 Raft 状态机的一个应用：租约授予/释放作为日志命令，fencing token 由 `(term, logIndex)` 导出；对外 `ICoordinator` 接口不变，`CoordinatorServer` 变成"转发到 leader"的代理。这样既保留现有 API，又消除单点。
- **P1**：成员变更先实现"一次一个节点 + Learner 追赶"，joint consensus 作为后续；快照用 `storage::KV` 的全量导出 + 分块传输。
- **P2**：ReadIndex/lease read、Pre-Vote、CheckQuorum、多 Raft 组（按 key range 分片，为场景 6 的分布式存储铺路）。
- **【边界】** 不自研 Paxos/EPaxos；如果业务需要跨地域低延迟共识，优先接 etcd/TiKV，或在 Raft 之上做"本地组 + 异步跨地域复制"。

**【与现有 distributed 模块的关系】** Raft 不是替代 `Coordinator` 的租约语义，而是给它换一个**复制的日志底座**：租约过期仍由 leader 的单调时钟判定，但"谁是 leader""租约表如何复制"由 Raft 决定。短期可先做 `ICoordinator` 的 etcd 适配器（不改接口），中期再自研 Raft。

---

## 场景 4：服务发现与协调

### 4.1 背景与核心问题

服务实例动态扩缩容、滚动发布、故障漂移，调用方不能把地址写死在配置里。服务发现要维护"服务名 → 健康实例列表"的视图，并让调用方在秒级内感知变化。核心问题有三个：**注册与保活**（实例如何证明自己还活着）、**变更通知**（调用方如何及时知道列表变了）、**故障判定**（多快剔除、误剔除如何避免）。

CAP 取舍在此非常具体：Eureka 选择 AP（分区时继续用旧列表，靠客户端缓存与自我保护），etcd/Consul/ZK 选择 CP（多数派不可用时拒绝写入/查询），K8s Service 则把"服务发现"拆成 DNS + EndpointSlice + kube-proxy 数据面，控制面依赖 apiserver/etcd。

### 4.2 工业界主流方案

**方案 A：etcd（Raft + MVCC + Watch + Lease）**

服务注册为 `Put(/services/<name>/<instance>, endpoint, LeaseGrant(ttl))`，实例定期 `LeaseKeepAlive`；租约过期 key 自动删除。调用方 `Watch` 前缀，etcd 按 revision 推送事件；断线重连可从上次 revision 重放，但如果历史被 compaction，会收到 `ErrCompacted`，必须全量 relist 后重新 watch。etcd 默认后端 quota 2GiB（`--quota-backend-bytes`），单请求默认上限 1.5MiB（`--max-request-bytes`），适合"小元数据"，不适合存大对象。

健康检查由**客户端租约**承担（应用自己 keepalive）；etcd 不做主动 TCP/HTTP 探活。优点是线性一致、revision 单调、watch 语义清晰；缺点是要运维 Raft 集群，且大量 lease 续约会对 leader 造成压力。

**方案 B：Consul（Raft + Serf gossip + 多数据中心）**

每个节点跑 agent，服务通过配置文件/API 注册；健康检查支持 HTTP/TCP/TTL/脚本/gRPC，agent 本地执行检查并把结果同步到 server。server 用 Raft 复制 catalog，LAN/WAN 用 Serf gossip 传播成员与故障。提供 DNS 接口（`<service>.service.consul`）和 HTTP API；支持 ACL、 intentions、多数据中心。Consul 的检查间隔常见 10s（可配），故障判定比"租约过期"更主动，但也带来检查风暴与误判风险。

**方案 C：ZooKeeper（ZAB + 临时节点 + Watch）**

服务在 `/services/<name>` 下创建临时节点，会话失效自动删除；调用方 `getChildren + watch` 获取列表，节点变化触发一次 watch，需要重新注册。ZK 的 watch 是一次性的、不保证事件不丢（客户端断线期间的变化只能靠重新读取），因此客户端必须"watch + 全量刷新"配合。ZK 强一致（写走 leader），但读可能读到 follower 旧值。

**方案 D：Eureka（AP + 客户端缓存 + 自我保护）**

Eureka server 之间异步复制，不保证强一致；客户端每 30s 发送心跳，server 默认 90s 未收到心跳剔除实例（`lease-renewal-interval-in-seconds=30`、`lease-expiration-duration-in-seconds=90`）。客户端本地缓存注册表（默认 30s 刷新），即使 server 全挂，调用方仍能用旧列表。**自我保护**：15 分钟内心跳续约率低于 85% 时，server 不再剔除实例，避免网络抖动导致大面积误剔除；代价是可能返回已死实例，调用方必须靠超时/重试/熔断兜底。

**方案 E：Kubernetes Service / EndpointSlice**

Service 提供稳定的 ClusterIP/DNS 名；kube-controller-manager 根据 Pod 的 `readinessProbe` 生成 EndpointSlice（默认每片最多 100 个端点），kube-proxy 监听 EndpointSlice 变化并更新 iptables/IPVS 规则；CoreDNS 把 `svc.cluster.local` 解析到 ClusterIP。服务发现实际上分两层：**名字解析**（DNS）与**端点路由**（kube-proxy/eBPF）。优点是跟 K8s 生命周期天然集成；缺点是强依赖 K8s，跨集群/虚拟机场景不适用。

### 4.3 关键设计要点

**（1）注册模型：租约 vs 主动探测。** 租约（etcd/ZK/本项目）由实例自己续约，适合"进程活着但服务不可用"要靠 readiness 区分；主动探测（Consul/K8s）由外部判断，能发现端口不通/健康检查失败，但探测本身有成本。生产通常两者结合：租约保活 + readiness/健康检查。

**（2）watch 的正确用法（etcd 风格）：**

```text
revision = 0
loop:
  resp = Watch(prefix, start_revision=revision+1)
  for event in resp:
      apply(event); revision = event.revision
  if error == ErrCompacted:
      list = Range(prefix)          # 全量 relist
      revision = list.header.revision
      rebuild_cache(list)
  else if disconnected:
      backoff_with_jitter(); continue
```

关键点：**事件与全量列表之间要有 revision 对齐**，否则会漏掉"relist 之后、watch 之前"的变更；客户端缓存要记录 `revision`，不能只存列表。

**（3）健康检查参数。** 心跳间隔 `T_hb`、超时 `T_to`、失败阈值 `N` 的关系：`T_to > 2×RTT_p99`，`N×T_hb` 决定故障发现时间；剔除太快会误杀（GC/网络抖动），太慢会打到死实例。Eureka 的 30s/90s 是"3 次心跳"的经验值；K8s 的 `failureThreshold` 默认 3、`periodSeconds` 默认 10s，即约 30s 判定。

**（4）惊群与推送风暴。** 一次大规模发布可能让数百实例同时注册/注销；watch 消费者要合并事件（debounce/批量），服务端要限制单连接推送速率；客户端重连要加随机抖动，避免"注册中心重启 → 所有客户端同时重连"。

**（5）优雅下线。** 先调用 `Deregister`（或把 readiness 置 false），等待负载均衡摘除（如 2–3 个健康检查周期），再停进程；否则会出现"实例已停、调用方仍拿到地址"的窗口。K8s 的 `preStop` + `terminationGracePeriodSeconds` 就是为此。

### 4.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| watch 丢失/compaction | 客户端断线太久、etcd 压缩历史 | 事件缺口，缓存与真实列表不一致 | 带 revision 的 watch + ErrCompacted 时全量 relist；定期对账 |
| 心跳误判 | GC 停顿、CPU 饱和、网络抖动 | 健康实例被剔除，流量抖动 | 失败阈值 ≥3；TTL 留余量；自我保护（Eureka） |
| 注册中心分区 | 网络分区，client 连不上 server | 新实例注册失败、旧列表过期 | 客户端缓存继续服务；本地优先/兜底列表；分区恢复后全量同步 |
| Eureka 自我保护 | 续约率骤降 | 死实例不被剔除，调用方报错 | 客户端超时/重试/熔断；监控续约率；必要时手动清理 |
| 惊群/推送风暴 | 大批实例同时上线/下线 | 注册中心 CPU/网络尖峰，客户端卡顿 | 事件合并、批量推送、重连抖动、限速 |
| DNS 缓存 | TTL 未生效、JVM DNS 缓存 | 解析到旧 IP | 合理 TTL；客户端长连接 + 服务端优雅摘除；避免依赖 DNS 做实时路由 |
| 列表不一致 | 多注册中心/多数据中心 | 同一服务不同视图 | 明确"单一权威源"；跨域异步复制；调用方以本地域优先 |
| 查询 O(n) | 大服务数千实例，每次全量拷贝 | 注册中心延迟高 | 分页/分片查询；客户端缓存 + 增量 watch；限制单次返回 |

### 4.5 本项目落点

**【现状】** `distributed::ServiceRegistry` 已实现"服务名 → 存活实例"的租约模型：`Register` 在协调者登记 `(service, instance)` 租约，`Registration` 按 `ttl/3` 心跳，`Stop()` 主动注销；`Lookup` 过滤过期项并按实例 id 排序；`Services()` 只返回至少一个存活实例的服务。与 `relay::Hub` 的边界也明确：注册中心只管元数据，连接池由 Hub 管，避免一次租约抖动关闭正在传输的流（`docs/modules/distributed.md` §3.1）。

**【缺口】**（1）**没有服务端 watch**：`Lookup` 是轮询式全量查询，1000 实例约 163µs，大规模下客户端会不断拉全量（`docs/modules/distributed.md` §10）；（2）没有客户端缓存与增量推送；（3）没有主动健康检查（只有租约）；（4）没有分页/分片查询；（5）没有 K8s/Consul 等外部注册源适配器；（6）单协调者，注册中心不可用则无法注册。

**【建议】**
- **P0**：给租约表增加**全局 revision**（复用 `MetadataStore` 的 revision 机制，但注意其文档明确"不覆盖租约"，需要把 revision 引入 `Coordinator` 的租约表），新增 `WatchServices(service, start_revision, callback)` 流式接口；事件类型 `ADDED/UPDATED/REMOVED`，客户端缓存记录 revision，断线重连从 `revision+1` 重放，历史不足时全量刷新。
- **P0**：新增 `RegistryCache`（客户端侧）：本地快照 + 增量合并 + 定期对账（如每 30s 全量 `Lookup` 一次，防止 watch 静默丢失）；对 `Lookup` 结果做分页上限。
- **P1**：主动健康检查适配器：`HealthChecker` 接口（TCP connect / HTTP GET / 自定义），由协调者或独立探活进程执行，结果作为"实例可用"的附加条件；与租约解耦，避免探活失败直接删注册。
- **P1**：外部注册源适配器：`K8sEndpointSource`（监听 EndpointSlice）、`ConsulSource`、`EtcdSource`；统一转换成 `ServiceRegistry` 的实例模型，便于混合部署。
- **P2**：按服务名分片查询/索引（倒排 `service -> set<instance>` 已有，可加 `instance -> service` 反向索引用于批量注销）；大列表用分页游标。
- **【与现有 distributed 模块的关系】** 不新增平行注册中心；扩展 `registry.hpp` + `coordinator.cpp`，watch 复用 `MetadataStore` 的"revision + 游标重放"设计思想，但租约表独立存储，避免把服务发现的高频心跳写进通用 KV。

**【边界】** 跨机房服务发现不在本项目内做；多地域优先用 DNS/全局负载均衡 + 本地注册中心，强一致视图交给 etcd 多集群方案。

---

## 场景 5：消息队列语义

### 5.1 背景与核心问题

消息队列承担解耦、削峰、异步、事件分发。选型时真正要回答的是**语义**：消息会不会丢、会不会重复、是否保序、能否重放、故障时是否丢数据。大多数"MQ 选型"争论其实是把不同语义混在一起：Kafka 强在吞吐与可重放，RabbitMQ 强在灵活路由与低延迟，Pulsar 强在存算分离与分层存储。

三个基本事实：（1）** exactly-once 在端到端链路上几乎不存在**，工程上落地为"至少一次 + 消费幂等"；（2）**顺序只在分区/队列内成立**，跨分区顺序需要业务自己收敛；（3）**持久化不等于不丢**，还要看副本同步策略与 leader 选举策略。

### 5.2 工业界主流方案

**方案 A：Kafka（分区 + ISR + 幂等生产者 + 事务）**

- **分区与顺序**：topic 分为多个 partition，partition 内追加日志、严格有序；跨 partition 无序。消费者组内一个 partition 同时只被一个消费者消费，并行度上限是 partition 数。
- **副本与 ISR**：每个 partition 有 1 个 leader + N 个 follower；与 leader 保持同步（`replica.lag.time.max.ms` 默认 30s 未追上即移出 ISR）的副本构成 ISR。`acks=all` 时 leader 要等 ISR 全部写入；`min.insync.replicas` 默认 1，生产通常设 2（3 副本），当 ISR 小于该值时 producer 收到 `NotEnoughReplicas`，宁可不写也不丢。`unclean.leader.election.enable` 默认 false（0.11+），禁止非 ISR 副本当 leader，避免丢已提交数据。
- **幂等生产者**：`enable.idempotence=true`（Kafka 3.0 起默认 true），broker 用 `PID + epoch + partition + sequence` 去重；每个 PID 每个分区维护最近若干个 batch 的元数据，重复 batch 直接丢弃。要求 `max.in.flight.requests.per.connection <= 5` 且 `retries > 0`，否则可能乱序。
- **事务**：`transactional.id` 跨会话唯一，TransactionCoordinator 用 `__transaction_state` 持久化事务状态；两阶段提交（prepare/commit marker），`isolation.level=read_committed` 的消费者看不到未提交消息。事务解决"多分区写入 + 消费位点提交"的原子性，不解决外部副作用。
- **日志管理**：`segment.bytes` 默认 1GiB，`retention.ms` 默认 7 天（168h），`retention.bytes` 默认不限；按时间/大小删除或 compact（`cleanup.policy=compact` 保留每个 key 的最新值）。

**方案 B：RabbitMQ（AMQP + ack + 死信）**

- **模型**：producer → exchange（direct/fanout/topic/headers）→ binding → queue → consumer；路由灵活，适合复杂业务分发。
- **确认**：消费者 `basic.ack` / `basic.nack` / `basic.reject`；`basic.qos(prefetch_count)` 限制未确认消息数，防止消费者过载。publisher confirm 保证消息到达 broker（不等于落盘）；队列 durable + 消息 persistent 才可能持久化。
- **死信**：`x-dead-letter-exchange` 指定 DLX；消息被 reject/nack 且 `requeue=false`、TTL 过期、队列超长（`x-max-length`）时进入死信，便于人工排查/延迟重试。
- **高可用**：经典镜像队列（mirror queue）在 3.9 标记弃用、4.0 移除；替代是 **Quorum Queue**（基于 Raft，3/5 副本），提供更强的一致性与故障恢复。RabbitMQ 单队列吞吐低于 Kafka，但低延迟、路由灵活。

**方案 C：Pulsar（存算分离 + 分层存储）**

- **架构**：broker 无状态，消息存 BookKeeper（ledger 追加写，多 bookie 副本）；计算与存储分离，扩容 broker 不动数据。
- **订阅**：exclusive/failover/shared/key_shared；ack 按位图累积，支持批量确认；消费位点持久化在 BookKeeper。
- **分层存储**：旧 ledger 可 offload 到 S3/GCS/Azure Blob，broker 只保留近期数据，历史消费从对象存储读；适合长保留（天/月级）与事件溯源。
- **多租户**：tenant/namespace/topic 三级，配额与隔离在 namespace 级。

### 5.3 关键设计要点

**（1）Kafka 写入语义组合（生产推荐）：**

```text
acks=all
min.insync.replicas=2          # 3 副本时
enable.idempotence=true
max.in.flight.requests.per.connection<=5
retries=Integer.MAX_VALUE
unclean.leader.election.enable=false
# 消费端：enable.auto.commit=false，处理成功后手动提交位点
# 端到端：业务唯一键去重，不能只依赖 MQ 的 exactly-once
```

**（2）ISR 收缩的连锁反应。** 副本落后（磁盘慢/网络抖动）被移出 ISR；若 ISR 降到 `min.insync.replicas` 以下，`acks=all` 写入直接失败，这是**故意的保护**——宁可不可写，也不接受可能丢的数据。运维要监控 `UnderReplicatedPartitions`、`IsrShrinksPerSec`，而不是把 `min.insync.replicas` 调回 1。

**（3）消费位点与重复。** Kafka 的位点提交是"至少一次"：先处理后提交，崩溃会重复；先提交后处理，崩溃会丢。正确做法是"处理 + 位点写在同一事务/幂等表"，或接受重复并用唯一键去重。RabbitMQ 的 ack 同理：ack 前崩溃会重投。

**（4）死信/重试队列设计。** 不要无限重试：`retry_count` 超过阈值转 DLQ；重试用延迟队列/定时消息（RabbitMQ TTL + DLX，Kafka 用重试 topic + 延迟消费），避免立即重试打爆下游。DLQ 要有监控、告警、重放工具。

**（5）分区数规划。** 分区数决定并行度，但过多分区会增加 leader 选举、文件句柄、rebalance 成本；单 broker 分区数常见上限数千。扩容分区会破坏 key 的顺序（同一 key 可能落到新分区），需要业务接受或使用自定义分区器。

**（6）Pulsar 分层存储的边界。** offload 后读历史消息延迟高于读 BookKeeper；对象存储的吞吐/成本模型与本地盘不同，适合冷数据，不适合高频随机读。

### 5.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 重复消费 | ack 丢失、消费者崩溃、重平衡 | 重复下单/重复扣款 | 消费幂等（唯一键/去重表）；事务或幂等生产者 |
| 消息丢失 | `acks=1`、unclean 选举、未持久化 | 已确认消息丢失 | `acks=all` + `min.insync.replicas>=2` + 禁止 unclean 选举 |
| 顺序错乱 | 多分区、重试、`max.in.flight>5` | 同一 key 的事件乱序 | 按 key 分区；幂等生产者；单分区单消费者 |
| ISR 收缩导致不可写 | 副本落后、磁盘故障 | 生产端 `NotEnoughReplicas`，业务不可用 | 监控 ISR；扩容/换盘；不要降低 min ISR 掩盖问题 |
| 消费者 rebalance 风暴 | 消费者频繁上下线、处理超时 | 消费停顿、重复消费 | 缩短 rebalance 时间（cooperative sticky）；调大 `max.poll.interval.ms`；静态成员 |
| 消息积压 | 消费能力不足/下游故障 | 延迟飙升、磁盘打满 | 扩容消费者（受分区数限制）；降级；DLQ 分流 |
| 死信堆积 | 重试耗尽、格式错误 | 业务丢消息/人工积压 | DLQ 监控告警；重放工具；schema 校验前置 |
| 事务超时 | 事务跨分区过多、处理慢 | 事务 abort，消息重复 | 控制事务大小；`transaction.timeout.ms` 与处理时间匹配 |
| 元数据/控制器故障 | KRaft 控制器选举、ZK 不可用 | 无法建 topic/选 leader | 多控制器；KRaft 替代 ZK；监控 controller 状态 |

### 5.5 本项目落点

**【现状】** `storage::Queue` 已实现顺序追加日志（复用 WAL 块格式）、每 `(topic, consumer)` 持久化消费游标、`Consume` 只读不推进、`Ack` 才推进、段滚动 + 稀疏检查点；语义是 **at-least-once**，崩溃后最多重复投递窗口内 N 条、不丢（`include/go2cpp/storage/queue.hpp` 文件头）。这已经覆盖"单机持久化队列"的核心，但离工业级 MQ 还差分区、副本、消费组、DLQ、事务。

**【缺口】**（1）无 partition/consumer group 概念，单一 topic 串行；（2）无副本与 leader 选举，单机磁盘故障即丢；（3）无死信/延迟/重试队列；（4）无幂等生产者（PID/sequence）；（5）无事务消息/Outbox 集成；（6）无 TTL/ compaction/分层存储。

**【建议】**
- **P1**：在 `storage::Queue` 上增加 **partition**：`topic -> N 个 partition`，producer 按 key hash 选分区，consumer group 内按分区分配（rebalance 可先做静态分配）；游标 key 改为 `queue/<topic>/<partition>/<group>/offset`。这是成本最低、收益最大的一步。
- **P1**：**DLQ + 重试**：消息带 `retry_count` 与 `not_before`；消费失败 nack 后写重试 topic（延迟由 `not_before` 控制），超过阈值转 `topic.dlq`；提供 `Replay(dlq, from, to)` 工具。
- **P1**：**幂等生产者**：`producer_id + epoch + seq` 写入消息头，broker 端按 `(producer_id, partition)` 维护最近 seq 窗口去重；与场景 2 的 Outbox 配合，保证"业务提交 + 消息写入"原子。
- **P2**：**副本**：partition 的日志段用场景 3 的 Raft 组复制（或先做 leader/follower 异步复制 + ISR 简化版），`acks=all` 语义与 `min.insync.replicas` 对应到 `QueueOptions`；这是从"单机队列"到"工业级 MQ"的分水岭。
- **P2**：**分层存储**：段文件封段后上传对象存储（场景 12），本地只保留热段；消费游标回退到冷段时从对象存储拉取。可参考 Pulsar 的 ledger offload 思路，但不必实现 BookKeeper。
- **【与现有模块的关系】** 不建议另起 `mq/` 重写：`storage::Queue` 的 WAL/游标/段管理是可靠底座，扩展 partition/DLQ/幂等即可；`rpc` 可用于消费端推送，`distributed` 可用于 consumer group 的成员协调（租约 + 选主），但不要用 Coordinator 存消息。

**【边界】** 不自研 Kafka 协议兼容层；需要 Kafka 生态（Connect/Flink/Streams）时直接接 Kafka，本项目只做嵌入式轻量队列。

---

## 场景 6：分布式存储（分片 / 副本 / Quorum / 一致性哈希 / Raft 组 / LSM vs B+tree）

### 6.1 背景与核心问题

单机存储受限于容量、吞吐与故障域；分布式存储要把数据切分到多节点、复制多份、在节点故障时自动迁移与修复。核心问题：**如何分片**（范围/哈希/一致性哈希）、**如何复制**（主从/Quorum/Raft 组）、**如何保证读写一致**（R+W>N、读修复、反熵）、**如何选择存储引擎**（LSM vs B+tree）。

这里没有"银弹"：强一致复制（Raft 组）实现复杂但语义清晰；Dynamo 式最终一致（Quorum + 向量时钟）可用性高但应用要处理冲突；范围分片利于扫描但易热点；哈希分片均匀但范围查询要 scatter-gather。

### 6.2 工业界主流方案

**方案 A：Dynamo 式（一致性哈希 + Quorum + 反熵）**

Amazon Dynamo 论文（DeCandia et al.，SOSP 2007）给出经典组合：一致性哈希环 + 虚拟节点把 key 映射到 N 个副本；读写走 Quorum，`R + W > N` 保证读写集合相交（常见 N=3、R=2、W=2）；写失败时用 **sloppy quorum + hinted handoff** 暂存到其他节点，恢复后移交；副本间用 **Merkle tree** 做反熵，用 **vector clock** 检测冲突并交给应用合并。Cassandra 继承该路线，提供 `ONE/QUORUM/ALL/LOCAL_QUORUM` 可调一致性，commitlog + memtable + SSTable 的 LSM 存储。

优点是高可用、低延迟、易扩展；缺点是冲突合并复杂、读可能读到旧值、范围查询低效、运维（repair/compaction）成本高。

**方案 B：Raft 组（TiKV / CockroachDB / etcd）**

把 key 空间切成 Region/Range，每个分片是一个 Raft 组（通常 3 副本），leader 处理读写，日志复制到多数派后提交；PD/调度器根据负载/容量迁移 Region、分裂/合并。TiKV 的 Region 默认约 96MiB（可配置），CockroachDB 的 Range 默认 512MiB 量级；etcd 适合小元数据（默认 2GiB quota），不适合大数据。

优点是强一致、范围扫描友好、故障自动切换；缺点是每个分片都有 Raft 开销（心跳/选举/日志），分片过多会导致元数据与心跳风暴；跨地域写延迟受 Raft 往返限制。

**方案 C：范围分片（Bigtable/HBase/Spanner）**

按 row key 有序切分 tablet/region，元数据层（如 HBase Master、Spanner Placement Driver）管理分片位置；客户端缓存路由。范围分片天然支持前缀扫描与有序遍历，但写入集中在单调递增 key（如时间戳）时会产生热点，需要 salting/哈希前缀/预分区。

**方案 D：LSM vs B+tree 存储引擎**

- **LSM**（O'Neil et al.，1996）：写入先追加 WAL + MemTable，MemTable 满后刷 SSTable，后台 compaction 合并。写放大低（顺序写）、读放大高（多层查找 + Bloom filter）、空间放大（旧版本/墓碑）。RocksDB/LevelDB/Cassandra/HBase 都用 LSM。WiscKey（FAST 2016）把 value 与 key 分离，降低 compaction 写放大。
- **B+tree**：原地更新、页分裂，读放大低（树高 3–4 层）、写随机 I/O、范围扫描高效；MySQL InnoDB、PostgreSQL 使用。写密集且随机更新多的场景，LSM 通常更优；读多且范围查询多的场景，B+tree 更稳。

### 6.3 关键设计要点

**（1）Quorum 的读写相交：**

```text
N = 3, R = 2, W = 2  => R + W = 4 > N = 3  # 读写集合必相交
读: 向 N 个副本发读，取 R 个响应中 version 最大者；若版本不一致 -> 读修复
写: 向 N 个副本发写，W 个成功即返回；失败副本记录 hinted handoff
注意: R+W>N 只保证"读到最新已确认写"，不保证"读到所有写"；并发写仍可能冲突
```

**（2）一致性哈希与虚拟节点。** 将节点和 key 都映射到环上（如 `hash(key) % 2^32`），key 顺时针找到的第一个节点即归属；每节点放 100–200 个虚拟节点，使负载更均匀。节点增减只影响相邻区间，迁移量约为 `1/N`。缺点：环上仍可能有热点（大 key/明星 key），需要按 key 拆分或加随机后缀。

**（3）读修复与反熵。** 读时发现副本版本不一致，异步把最新版本写回旧副本（read repair）；后台用 Merkle tree 对比副本区间哈希，只同步差异（anti-entropy）。Cassandra 的 `nodetool repair` 就是反熵；Dynamo 用 Merkle tree 减少传输。

**（4）Raft 组的分片管理。** 每个 Region 有 `(range_start, range_end, epoch, peers)` 元数据；分裂时先冻结写入、生成两个新 Region、通过 Raft 配置变更切换；合并反之。调度器要限制并发迁移数，避免"迁移风暴"打满网络。

**（5）LSM 的 compaction 策略。** Leveled compaction 读放大低但写放大高（每层重写）；Tiered/Universal 写放大低但空间放大高；生产按读写比选择，并监控 `pending_compaction_bytes`、`read_amplification`、`write_stall`。写入限速（rate limiter）防止 compaction 跟不上导致 stall。

### 6.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 热点分片 | 单调递增 key、明星 key | 单节点 CPU/磁盘打满 | 预分区/加盐/哈希前缀；热点 key 拆分；动态分裂 |
| 数据倾斜 | 哈希函数不均、虚拟节点太少 | 部分节点容量/负载过高 | 增加虚拟节点；按实际负载再平衡 |
| 副本不一致 | 异步复制、网络分区、读修复未完成 | 读到旧值/丢失更新 | Quorum 读写；读修复；反熵；版本号/向量时钟 |
| 脑裂 | 网络分区，两侧都认为自己是主 | 双写、数据分叉 | Raft 多数派；fencing/epoch；分区恢复后冲突合并 |
| 重建风暴 | 磁盘故障后大规模补副本 | 网络/CPU 打满，影响在线流量 | 限速重建；优先级队列；延迟修复 |
| LSM 写停顿 | compaction 跟不上写入 | 写延迟飙升、超时 | 限速写入；增加 compaction 线程；Tiered 策略；扩容 |
| 元数据瓶颈 | 分片数过多、心跳/路由表膨胀 | 调度器/客户端压力大 | 分层元数据；客户端缓存；限制分片数 |
| 跨地域延迟 | Raft 跨地域复制 | 写 P99 受最远副本 RTT 限制 | 同地域 Raft + 异步跨域复制；本地读 |

### 6.5 本项目落点

**【现状】** `storage::KV` 是自研 LSM：WriteBatch → WAL（批量追加 + group commit）→ MemTable → SSTable（mmap），单进程多线程，支持前缀扫描与 Watch；`storage::Watch` 基于 WAL 变更通知；`distributed::MetadataStore` 提供 revision + watch。**没有分片、副本、Quorum、路由层**，本质是单机嵌入式 KV。

**【缺口】**（1）无一致性哈希/路由表；（2）无副本复制与读修复；（3）无 Quorum 读写 API；（4）无 Region 分裂/迁移；（5）无跨节点元数据管理；（6）LSM 的 compaction 策略较简单（文档说刻意砍掉多版本/快照/多级 compaction）。

**【建议】**
- **P1**：先做**客户端分片**（不改变单机 KV）：`ShardedKV` 用一致性哈希环把 key 路由到多个 `storage::KV` 实例（本地多进程/多机），提供 `Get/Put/Delete` 与 `R+W` Quorum 封装；环信息存 `MetadataStore`，客户端 watch 更新。这是最低成本的水平扩展。
- **P1**：新增 `storage/placement`：`Ring`（虚拟节点 100–200）、`Router`（key → 节点列表）、`QuorumClient`（读修复 + hinted handoff 简化版）；失败节点用 `distributed` 的租约标记不可用，恢复后反熵（先做区间哈希对比，不做完整 Merkle tree）。
- **P2**：**Raft 组**：每个分片一个 Raft 组（场景 3 的 `RaftNode`），日志即 KV 的 WAL；Region 元数据（range/epoch/peers）存 `MetadataStore`；先支持静态分片 + 手动迁移，再做自动分裂。
- **P2**：**存储引擎增强**：为 LSM 增加 Bloom filter、块缓存、分层 compaction 策略配置；大 value 场景参考 WiscKey 做 KV 分离（value 存独立段文件，SSTable 只存指针）。
- **【与现有 distributed 模块的关系】** 分片/副本的成员管理与故障检测复用 `Coordinator` 的租约（节点心跳），但**数据复制不走 Coordinator**（它是元数据/租约服务，不是数据面）；`MetadataStore` 存路由表与 Region 元数据；`storage::KV` 保持单机引擎职责，不把网络逻辑塞进 KV。

**【边界】** 不自研完整分布式数据库（SQL/事务/优化器）；需要强一致多副本时优先接 TiKV/CockroachDB，或只对"元数据/小对象"用 Raft 组。

---

## 场景 7：分布式限流与熔断

### 7.1 背景与核心问题

限流解决"下游容量有限，上游流量无限"；熔断解决"下游已经故障，继续调用只会拖垮自己"。两者常被混为一谈：限流是**主动**控制入口速率，熔断是**被动**感知失败后快速失败。分布式场景还多一层：单机限流只能保证单实例不超载，全局限流才能保证下游总流量不超预算。

核心问题：阈值定多少、窗口怎么算、状态放哪里、失败时是排队还是拒绝、如何避免"限流器本身成为单点/瓶颈"。

### 7.2 工业界主流方案

**方案 A：令牌桶 / 漏桶 / 滑动窗口（单机算法）**

- **令牌桶**：桶容量 `B`，每秒补充 `r` 个令牌；请求取令牌，取不到则拒绝/等待。允许突发（最多 B），平均速率 r。Guava `RateLimiter` 是典型实现（支持 `SmoothBursty` 与 `SmoothWarmingUp` 预热）。
- **漏桶**：请求入桶，以固定速率流出；桶满则拒绝。强制平滑，不允许突发，适合保护下游固定带宽。
- **滑动窗口**：把时间切成 N 个桶，统计最近一个窗口的计数；Sentinel 的 `LeapArray` 默认 1s 窗口、2 个 500ms 样本，避免固定窗口的"临界双倍流量"问题。
- **GCRA**（Generic Cell Rate Algorithm）：用"理论到达时间"表示令牌桶，Redis `cell` 模块用它实现原子限流。

**方案 B：Sentinel（流量治理全家桶）**

Alibaba Sentinel 提供 FlowRule（QPS/并发线程数；直接/关联/链路；快速失败/Warm Up/排队等待）、DegradeRule（慢调用比例/异常比例/异常数熔断，可配最小请求数、统计窗口、熔断时长）、SystemRule（自适应保护：Load/RT/线程数/入口 QPS）。核心数据结构是滑动窗口 `LeapArray` + 责任链 `ProcessorSlotChain`；规则可动态推送（Nacos/ZK/文件）。Sentinel 的熔断是"统计窗口内达到阈值 → OPEN → 熔断时长后 HALF_OPEN 放一个探测请求"。

**方案 C：Hystrix（经典熔断器，已进入维护模式）**

Hystrix 用线程池/信号量隔离依赖调用，滚动窗口默认 10s、请求数阈值 20、错误率 50% 触发熔断，熔断 5s 后进入半开。它把"熔断 + 隔离 + 降级 + 监控"打包，但线程池隔离带来上下文切换开销；Netflix 已宣布维护模式，社区多转向 Resilience4j/Sentinel。

**方案 D：Envoy（数据面限流/熔断）**

Envoy 在连接/请求层提供 local rate limit（token bucket：`max_tokens`、`tokens_per_fill`、`fill_interval`）、global rate limit（通过 gRPC `RateLimitService` 按 descriptor 计数）、circuit breaker（`max_connections`、`max_pending_requests`、`max_requests`、`max_retries`）、outlier detection（连续 5xx 驱逐 endpoint，`consecutive_5xx`、`interval`、`base_ejection_time`）。优势是与语言无关、对应用透明；缺点是策略表达能力不如 Sentinel，且全局限流依赖外部 RLS。

**方案 E：分布式全局限流**

- **集中式**：所有实例每个请求都去 Redis/Lua 或限流服务取令牌，原子但多一次 RPC，Redis 成为热点/单点。
- **配额切片（推荐）**：中心按实例数把全局配额切成小份（如全局 10000 QPS，10 个实例各预领 1000），实例本地令牌桶消费，定期（如 1s）上报用量并续领；允许短暂超发（≤ 一个续领周期），换取零每请求开销。类似"租约 + 本地配额"，与场景 1 的租约思想同源。
- **分层**：网关做粗粒度全局限流，服务做细粒度单机限流；避免所有限流都压到中心。

### 7.3 关键设计要点

**（1）令牌桶伪代码（本地）：**

```text
on_request(now, tokens_needed=1):
    refill = (now - last_refill) * rate
    tokens = min(capacity, tokens + refill)
    last_refill = now
    if tokens >= tokens_needed:
        tokens -= tokens_needed; return ALLOW
    return REJECT   # 或计算等待时间，进入有界队列
```

**（2）滑动窗口计数。** 窗口 `W` 切成 `N` 个桶，当前窗口计数 = 最近 `N` 个桶之和；桶按时间轮转，过期桶清零。`N` 越大越平滑，内存/计算越高；Sentinel 默认 2 个桶是延迟与精度的折中。

**（3）熔断状态机：**

```text
CLOSED --(窗口内请求数>=min && 错误率>=threshold)--> OPEN
OPEN --(经过 open_timeout)--> HALF_OPEN
HALF_OPEN --(探测成功)--> CLOSED
HALF_OPEN --(探测失败)--> OPEN
# 半开只放少量请求，避免恢复瞬间被打满
```

**（4）阈值设定。** 限流阈值应来自压测的"安全水位"（如 P99 延迟开始上升的 QPS 的 70–80%），而不是拍脑袋；熔断阈值要区分"业务异常"与"系统异常"（4xx 不应计入熔断）；最小请求数防止低流量下误熔断。

**（5）分布式配额续领的边界。** 实例崩溃会浪费已领未用的配额（最长一个续领周期），实例新增会短暂超发；用"用量上报 + 动态调整"收敛，不要追求强一致。中心不可用时，本地降级为"按上次配额继续限流"或"直接放行并告警"，取决于业务对过载的容忍度。

### 7.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 固定窗口临界突刺 | 窗口边界前后各打满 | 瞬时 2× 阈值 | 滑动窗口/令牌桶；Sentinel LeapArray |
| 限流器时钟跳变 | NTP 调整、容器暂停 | 令牌补充异常、误放行/误拒绝 | 单调时钟；按 token 时间戳计算 |
| 阈值过敏感 | 流量天然抖动、低 QPS | 频繁误杀，业务抖动 | 最小请求数；Warm Up；多窗口确认 |
| 半开风暴 | 熔断恢复瞬间大量请求 | 下游再次被打挂 | 半开只放探测请求；令牌桶限速恢复 |
| 全局限流中心故障 | Redis/RLS 不可用 | 所有请求失败或全部放行 | 本地配额兜底；降级策略明确；中心多副本 |
| 配额超发 | 续领周期长、实例数变化 | 下游短时过载 | 缩短续领周期；按实际用量动态调整；预留水位 |
| 限流误伤核心业务 | 所有接口同一阈值 | 核心链路被普通流量挤占 | 按接口/租户/优先级分桶；隔离舱 |
| 熔断统计偏差 | 采样窗口太短、异常分类错误 | 该熔断不熔断/误熔断 | 足够窗口；区分异常类型；监控熔断次数 |

### 7.5 本项目落点

**【现状】** `network` 提供 Socket/HTTP/QUIC 等传输；`rpc` 有方法注册与调用链；`metrics` 有进程级 Counter；`distributed` 有租约与选主。**没有统一的限流/熔断/降级层**，业务只能在各自循环里手写计数。

**【缺口】**（1）无令牌桶/滑动窗口实现；（2）无熔断状态机与半开探测；（3）无 RPC 拦截器/中间件机制（或未统一）；（4）无分布式配额协调；（5）无自适应保护（Load/RT）。

**【建议】**
- **P0**：新增 `governance/`（或 `resilience/`）模块：`TokenBucket`（单调时钟、容量/速率、可选排队）、`SlidingWindow`（可配桶数）、`CircuitBreaker`（CLOSED/OPEN/HALF_OPEN + 最小请求数 + 半开探测配额）；纯头文件/轻量实现，不依赖网络。
- **P0**：在 `rpc` 的调用路径加拦截器钩子：`BeforeCall(method, peer)` / `AfterCall(status, latency)`；限流/熔断作为默认拦截器之一，支持按方法/服务配置规则；`network` 层可做连接级并发上限。
- **P1**：**分布式配额**：用 `Coordinator` 的租约做"配额租约"——实例启动时申请 `(global_key, quota_slice, ttl)`，按 `ttl/3` 续领并上报用量；协调者按活跃实例数重新分配。允许一个续领周期的超发，换取无每请求 RPC；Coordinator 不可用时本地按上次配额降级。
- **P1**：规则动态化：规则存 `MetadataStore`，各实例 watch 变更；规则带版本号，避免半新半旧。
- **P2**：自适应保护：采集 `metrics` 的 RT/并发/错误率，按 PID/滑动窗口动态调阈值；与场景 8 的 trace 关联，定位"哪个下游导致熔断"。
- **【与现有 distributed 模块的关系】** 限流本身不放进 `Coordinator`（它是数据面高频路径）；只有"全局配额分配"用 Coordinator 的租约，且配额更新频率低（秒级），不会给协调者造成压力。

**【边界】** 不做 Service Mesh 数据面；需要 L7 全局限流/灰度时优先用 Envoy + RLS，本项目只在进程内提供库级治理。

---

## 场景 8：分布式追踪

### 8.1 背景与核心问题

一次用户请求可能经过网关、RPC、消息队列、数据库、缓存，跨几十个进程。出问题时需要回答：慢在哪一跳、错误由谁引起、调用链长什么样。分布式追踪用 `trace`（一次请求的全局 ID）和 `span`（一次操作）把调用链拼起来，核心难点是**上下文传播**（跨线程/协程/进程/消息）与**采样**（全量采集成本过高）。

追踪系统通常分三层：埋点 API（创建 span、注入上下文）、采集与传输（agent/collector、OTLP）、存储与查询（Jaeger/Zipkin/Tempo）。选型的关键不是 UI，而是**传播格式是否标准、采样是否可控、开销是否可接受**。

### 8.2 工业界主流方案

**方案 A：OpenTelemetry（OTel，CNCF 标准）**

OTel 统一了 API、SDK、语义约定（semantic conventions）与传输协议 OTLP。核心模型：`TracerProvider` → `Tracer` → `Span`；span 包含 `trace_id`（16 字节）、`span_id`（8 字节）、`parent_span_id`、`name`、`kind`（SERVER/CLIENT/PRODUCER/CONSUMER/INTERNAL）、`start/end`、`attributes`、`events`、`links`、`status`。上下文传播支持 W3C Trace Context（`traceparent: 00-<32hex trace_id>-<16hex span_id>-<flags>`、`tracestate`）与 B3 等格式；OTLP 默认 gRPC 4317、HTTP 4318。

OTel Collector 负责接收、批处理、重试、采样、导出到 Jaeger/Tempo/Prometheus 等后端。它的价值是**厂商中立**：应用只依赖 OTel SDK，后端可换。

**方案 B：Jaeger（Uber 开源，CNCF）**

Jaeger 提供 collector、query、UI、存储适配（Cassandra/Elasticsearch/ClickHouse 等）；早期有 agent（UDP 6831），新版本已弃用 agent，推荐 OTLP 直连 collector。Jaeger 支持 remote sampler：client 向 sampling server 请求"当前应使用的采样率"，服务端按目标吞吐动态调整（自适应采样）。查询侧支持按 service/operation/tag/duration 搜索，生成依赖图。

**方案 C：Zipkin（Twitter 开源）**

Zipkin 是最早的追踪系统之一，传播格式 B3（`X-B3-TraceId`、`X-B3-SpanId`、`X-B3-ParentSpanId`、`X-B3-Sampled`），collector + storage（ES/Cassandra/MySQL）+ UI。模型比 OTel 简单，适合已用 Spring Cloud Sleuth/B3 的体系；新项目通常选 OTel + Jaeger/Tempo。

### 8.3 关键设计要点

**（1）Span 生命周期与上下文传递：**

```text
server 收到请求:
  ctx = Extract(headers)              # traceparent/tracestate 或 B3
  span = tracer.StartSpan("rpc.Handle", SERVER, parent=ctx.span)
  scope = SetCurrent(span)            # 线程/协程局部
  try: handle()
  finally: span.End(); scope.Close()

client 发请求:
  span = tracer.StartSpan("rpc.Call", CLIENT)
  Inject(headers, span.context)       # 写入 traceparent
  send(headers)
```

关键点：**异步/线程池/协程切换时必须显式传递 context**，不能只依赖 `thread_local`；消息队列要把 trace 上下文写进消息头，消费端 Extract 后作为 child span。

**（2）采样策略：**

- **Head-based**：请求入口决定是否采样，后续所有 span 跟随。实现简单、开销低；缺点是采样决策时还不知道请求会不会失败/变慢。OTel 提供 `AlwaysOn`、`AlwaysOff`、`TraceIdRatioBased`、`ParentBased`（根 span 按比例，子 span 跟随父）。
- **Tail-based**：Collector 缓冲完整 trace，等所有 span 到齐后按"错误/慢/比例"采样。能保留所有异常请求，但需要 Collector 有状态、低延迟聚合，成本高；适合中小规模或关键链路。
- **自适应**：按目标 QPS/存储预算动态调比例（Jaeger remote sampler、OTel Collector 的 probabilistic/rate limiting）。

**（3）低开销埋点。** span 创建/结束要无锁或低锁；属性用预分配/池化；批量导出（batch span processor，默认队列/批次可配）；采样在创建 span 前决定，避免"创建后丢弃"的无效开销。生产经验：追踪开销控制在请求延迟的 1–3% 以内。

**（4）语义约定。** 用 OTel semantic conventions 统一 `http.method`、`http.status_code`、`db.system`、`messaging.system` 等属性，否则后端无法跨服务聚合。自定义属性要控制基数（不要把 user_id/order_id 当 tag，放 event/log 或采样后再存）。

**（5）时钟与因果。** 跨机器时钟有偏移，span 的父子关系靠 `parent_span_id` 而不是时间戳；UI 展示的时间线可能"子 span 比父 span 早开始"，这是时钟偏移而非逻辑错误。需要精确因果时用 span links/events。

### 8.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 上下文丢失 | 线程池切换、异步回调、消息消费未 Extract | trace 断裂，无法拼接 | 显式传递 context；框架拦截器自动注入；消息头带 trace |
| 采样偏差 | 固定比例采样，错误请求被采掉 | 关键故障无 trace | tail-based 采样（错误/慢必采）；ParentBased；动态调整 |
| 高基数标签 | 把 user_id/URL 全量当 tag | 存储爆炸、查询慢 | 语义约定；限制 tag 基数；敏感信息脱敏 |
| Collector 过载 | 流量突增、批量配置不当 | 丢 span、应用阻塞 | 批量 + 队列 + 背压；水平扩容；采样前置 |
| 时钟偏移 | 机器 NTP 不同步 | 时间线错乱，误判慢请求 | 用 span 关系而非时间戳；NTP 监控；显示时钟偏移 |
| 追踪开销 | 全量采样 + 同步导出 | 延迟上升、吞吐下降 | 低开销 SDK；异步批量；采样；限制 span 数 |
| PII 泄漏 | 把请求体/手机号写进 attribute | 合规风险 | 脱敏/过滤；Collector 处理器；最小化采集 |
| 存储成本 | 长保留全量 trace | 成本失控 | 采样 + TTL；冷热分层；只保留慢/错 trace |

### 8.5 本项目落点

**【现状】** `distributed::trace` 是 header-only 的**最小上下文层**：128 位 `TraceId`、64 位 `SpanId`、全 0 无效；`TraceContext::ToHeader/TryParseHeader` 采用 W3C traceparent 风格；`InjectTrace/ExtractTrace` 把上下文写入/读出请求头 map；线程局部 `SetCurrentTraceContext` + RAII `TraceScope`（`include/go2cpp/distributed/trace.hpp` 文件头明确"P0 目标是串起来，不是完整 OTel"）。`rpc`/`tunnel`/`p2p` 都有请求头/元数据通道，可挂载传播。

**【缺口】**（1）没有 `Span` 生命周期（start/end/属性/事件/状态）；（2）没有 `Tracer`/`Sampler`；（3）没有导出器（OTLP/JSON）；（4）线程局部 context 在 fiber/协程切换时不自动继承（项目有 `fiber_local`，但 trace 未接入）；（5）没有与 `rpc`/`tunnel`/`p2p` 的自动拦截；（6）没有采样与背压。

**【建议】**
- **P1**：扩展 `trace.hpp` 为 `trace/` 子模块：`Span`（RAII，记录 start/end、attributes、events、status）、`Tracer`（创建 root/child span）、`Sampler`（AlwaysOn/Off、TraceIdRatioBased、ParentBased）、`SpanExporter` 接口 + `OtlpHttpExporter`（JSON/protobuf over HTTP，复用 `network::http`）与 `JsonFileExporter`（测试/本地调试）。
- **P1**：上下文传递：把 `TraceContext` 接入 `fiber_local`（或提供 `TraceScope` 的 fiber 版本），在 `rpc` 的 client/server 拦截器、`tunnel` 的帧头、`p2p` 的信令/数据帧中自动 Inject/Extract；消息队列（`storage::Queue`）的消息头增加 `traceparent` 字段。
- **P1**：采样与开销：默认 `ParentBased(TraceIdRatioBased(0.01))`，错误/慢请求由服务端强制采样（通过响应头回传 sampled 标志或 tail 采样器）；导出用后台批量线程 + 有界队列，队列满丢弃并计数（不能阻塞业务）。
- **P2**：与 `metrics` 打通：trace 中的 `service.name`、`peer.service` 作为 metrics 标签；提供"慢请求 → trace → 具体 span"的排障链路。
- **【与现有 distributed 模块的关系】** 追踪是横切能力，放在 `distributed::trace` 合理（它已经是跨模块的上下文层），但**不要**把 exporter/collector 塞进 `Coordinator`；追踪数据面独立于租约/选主。

**【边界】** 不自研存储/UI；后端用 Jaeger/Tempo/Zipkin，本项目只负责产生标准 OTLP/B3 数据。

---

## 场景 9：分布式任务调度

### 9.1 背景与核心问题

定时任务从单机 `crontab` 走向集群后，要解决四件事：**不重复触发**（同一时刻只有一个执行器跑）、**不丢触发**（调度器/执行器故障后补跑）、**分片并行**（大任务拆给多台机器）、**幂等重试**（失败重试不能产生副作用）。

难点在于"时间"本身：集群时钟有漂移、夏令时/时区会跳变、任务执行时间可能超过调度间隔、节点在触发瞬间宕机。工业界方案通常把"调度"（决定何时/谁来跑）与"执行"（真正跑任务）分离，并用数据库/注册中心做协调。

### 9.2 工业界主流方案

**方案 A：Quartz 集群（数据库锁 + misfire 策略）**

Quartz 把 Job、Trigger、Calendar 持久化到数据库（`QRTZ_*` 表），集群模式下多个调度器实例通过 `QRTZ_LOCKS` 行锁竞争触发权，保证同一 Trigger 同一时刻只被一个实例触发；节点故障后其他实例接管。`misfire` 处理：调度器停机/线程池满导致错过触发时，按 `MISFIRE_INSTRUCTION_*` 策略补跑或顺延（`SMART_POLICY` 会按触发器类型与重复次数选择具体策略（Cron 常见立即补一次，Simple 常见顺延），落地前按 Quartz 版本核对）。

优点是成熟、支持复杂 cron/日历；缺点是数据库成为中心、表多、集群规模大时锁竞争明显，且"补跑"语义需要业务理解。

**方案 B：Kubernetes CronJob（声明式 + Job 控制器）**

CronJob 用标准 cron 表达式（5 段，默认 UTC；1.27+ 支持 `.spec.timeZone`）创建 Job，Job 再创建 Pod。关键字段：`concurrencyPolicy`（Allow/Forbid/Replace）、`startingDeadlineSeconds`（错过多久内仍启动）、`backoffLimit`（默认 6）、`successfulJobsHistoryLimit`（默认 3）、`failedJobsHistoryLimit`（默认 1）、`suspend`。控制器会检查错过的调度：若错过超过 100 个窗口，不再补跑并记录 event。

优点是跟 K8s 天然集成、无需自研调度器；缺点是调度精度受 controller 轮询影响、不适合毫秒级/高频任务，且跨集群/非 K8s 环境不适用。

**方案 C：XXL-JOB（调度中心 + 执行器 + 分片广播）**

调度中心负责 cron 解析与触发，执行器注册到中心并接收任务；路由策略包括第一个/最后一个/轮询/随机/一致性 HASH/最不经常使用/最近最久未使用/故障转移/忙碌转移/分片广播；支持失败重试、调度过期策略、阻塞处理策略（单机串行/丢弃后续/覆盖之前）。分片广播把 `shardIndex/shardTotal` 传给执行器，各分片处理自己那份数据，适合批量对账/数据迁移。

调度中心多实例部署时通过数据库锁/抢占避免重复调度；执行器故障由心跳剔除并触发故障转移。

**方案 D：ElasticJob / 自研选主调度**

Apache ShardingSphere ElasticJob 用 ZooKeeper 做分布式协调：选举 leader 调度、分片分配、故障转移；任务按分片项执行，支持弹性扩缩容。自研方案常用"选主 + 数据库任务表 + 租约"：leader 负责扫描到期任务并投递，worker 领取任务并续租，失败重试。

### 9.3 关键设计要点

**（1）调度与执行分离。** 调度器只负责"到点生成任务实例并派发"，执行器负责"跑 + 上报状态"；任务状态机：`PENDING -> DISPATCHED -> RUNNING -> SUCCEEDED/FAILED -> RETRYING/DEAD`。每次状态迁移带版本号/CAS，避免并发更新覆盖。

**（2）不重复触发的三种实现：**

```text
A. 数据库行锁:  SELECT ... FOR UPDATE 抢 trigger 行；触发后更新 next_fire_time
B. 选主:        leader 独占调度，follower 待命；leader 租约到期后重新选举
C. 分布式锁:    每个触发窗口用 (job_id, fire_time) 做 key 抢锁，抢到才执行
# 推荐: 选主做"调度"，分布式锁做"同一窗口幂等"，双保险
```

**（3）错过触发（misfire）策略。** 明确三选一：补跑一次、顺延到下一次、全部补跑。补跑要有上限（如最多补 3 次），否则停机一天后恢复会瞬间打爆下游；`startingDeadlineSeconds` 就是"过期不补"的显式表达。

**（4）分片广播。** 任务实例携带 `shardIndex`（0..N-1）与 `shardTotal`；执行器按 `hash(key) % shardTotal == shardIndex` 过滤数据，或按主键区间切分。分片数应大于等于执行器数，且支持动态调整；分片不均时用一致性哈希/范围切分，而不是简单取模。

**（5）幂等重试。** 每次执行生成唯一 `run_id`；业务写入带 `(job_id, run_id)` 唯一键；重试前查状态，已成功则跳过；外部副作用（转账/发券）必须用业务幂等键，不能只靠任务框架。重试用指数退避 + 最大次数 + 死信队列。

**（6）时钟与时区。** 统一用 UTC 存储 `next_fire_time`，展示时转换本地时区；cron 解析用成熟库（如 croniter/Quartz CronExpression），不要手写；夏令时跳变时明确"跳过/重复"策略；调度器与执行器都要 NTP 同步，但不要依赖物理时钟做唯一性判断（用租约/版本号）。

### 9.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 重复触发 | 调度器多实例、锁失效、网络分区 | 任务跑两遍，重复扣款 | 选主 + 每窗口分布式锁 + 业务幂等键 |
| 触发丢失 | 调度器宕机、时钟跳变、队列丢消息 | 任务不跑，数据延迟 | 持久化 trigger + 补跑；startingDeadlineSeconds；监控 |
| 任务堆积 | 执行时间 > 调度间隔、线程池满 | 内存/队列膨胀，延迟累积 | 阻塞策略（丢弃/覆盖/串行）；并发上限；告警 |
| misfire 风暴 | 停机后恢复，大量过期任务同时补跑 | 下游被打爆 | 限制补跑次数；随机抖动；分批恢复 |
| 分片不均 | 取模分片 + 数据倾斜 | 个别执行器过载 | 一致性哈希/范围切分；动态分片；监控 |
| 执行器假死 | 进程卡住但心跳仍在 | 任务显示 RUNNING 但不推进 | 心跳带进度；租约超时；任务级超时 kill |
| 时区/DST 错误 | 本地时间解析、夏令时 | 任务提前/延后/重复 | UTC 存储；成熟 cron 库；DST 策略显式化 |
| 长任务阻塞调度 | 单线程调度器同步执行 | 后续任务全部延迟 | 调度与执行分离；异步派发；线程池隔离 |

### 9.5 本项目落点

**【现状】** 项目有 `distributed::LeaderElection`（租约最早者为主、epoch 单调）、`MetadataStore`（revision + watch 的 KV）、`storage::Queue`（持久化队列）、`trace`（可传 `run_id`）；**没有调度模块**。`LeaderElection` 的"不双主 + epoch"正好是调度器选主的基础。

**【缺口】**（1）无 cron 解析/时区处理；（2）无 Job/Trigger 持久化模型；（3）无任务状态机与重试/死信；（4）无分片广播协议；（5）无执行器注册/心跳/负载上报；（6）无 missed trigger 策略。

**【建议】**
- **P1**：新增 `scheduler/` 模块：`CronExpression`（5/6 段、UTC、DST 策略）、`Job`/`Trigger`/`JobRun` 模型（存 `MetadataStore`，key 如 `sched/job/<id>`、`sched/run/<id>`）、`Scheduler`（leader 扫描到期 trigger，CAS 更新 `next_fire_time`）、`Executor`（注册租约 + 领取任务 + 心跳 + 状态上报）。
- **P1**：选主用 `LeaderElection`（或 Raft 组），follower 只待命；每个触发窗口用 `(job_id, fire_time)` 在 `MetadataStore` 做条件写（CAS）实现"同一窗口只派发一次"，即使 leader 切换也不会重复。
- **P1**：分片广播：`JobRun` 携带 `shard_index/shard_total`；执行器按 `hash(biz_key) % shard_total` 过滤；分片分配可参考 XXL-JOB 的 `shardIndex` 协议，但分片算法用一致性哈希减少扩缩容抖动。
- **P2**：重试/死信：失败按指数退避写回 `PENDING`，超过 `max_retry` 转 `DEAD` 并告警；`run_id` + 业务唯一键保证幂等；长任务加心跳与超时 kill。
- **P2**：与 K8s 集成：提供 `K8sCronJobAdapter`（把 Job 定义渲染成 CronJob），或反向让 K8s CronJob 调用本项目的执行器 HTTP 接口；不要在 K8s 内重复实现调度。
- **【与现有 distributed 模块的关系】** 调度器是 `LeaderElection` 的第一个"重业务"消费者：选主保证单实例调度，`MetadataStore` 存任务状态，`Queue` 做派发缓冲；`Coordinator` 不存任务明细（避免租约表膨胀）。

**【边界】** 不做工作流引擎（DAG/依赖/人工审批）；复杂 DAG 用 Argo Workflows/Temporal，本项目只做"定时 + 分片 + 重试"。

---

## 场景 10：分布式 ID

### 10.1 背景与核心问题

分库分表后，数据库自增主键不再全局唯一；业务需要**全局唯一、趋势递增、高吞吐、低延迟**的 ID。趋势递增很重要：随机 ID（UUIDv4）作为 B+tree 主键会导致页分裂与索引碎片，写入放大；而严格递增又会暴露业务量、容易被枚举。

核心取舍：**是否依赖中心协调**（Snowflake 靠 workerId 协调，号段靠 DB，UUIDv7 完全去中心）、**是否时间有序**（Snowflake/UUIDv7 有序，UUIDv4 随机）、**时钟回拨时怎么办**（等待/拒绝/借用未来/切换 worker）。

### 10.2 工业界主流方案

**方案 A：Snowflake（Twitter，2010）**

64 位：1 位符号（0）+ 41 位毫秒时间戳（自定义 epoch，约 69.7 年）+ 10 位机器 ID（5 位数据中心 + 5 位 worker，最多 1024 台）+ 12 位序列（每毫秒 4096 个）。同一毫秒内序列自增，溢出则等待下一毫秒。优点是趋势递增、本地生成、无网络开销；缺点是依赖时钟，**时钟回拨会产生重复 ID**，且 workerId 需要分配/回收。

时钟回拨的工业处理：（1）回拨幅度小（如 <5ms）自旋等待追平；（2）回拨大则拒绝服务并告警；（3）"借用未来"：把序列用完/推进到更大时间戳，但会透支未来 ID；（4）切换备用 workerId（需要预留）； （5）用历史最大时间戳兜底（可能阻塞）。美团 Leaf-snowflake 用 ZooKeeper 顺序节点分配 workerId，并在启动时校验本机时间与 ZK 记录的时间。

**方案 B：号段模式（Leaf-segment / TinyID）**

DB 维护 `(biz_tag, max_id, step, version)`，应用用 `UPDATE ... SET max_id = max_id + step WHERE biz_tag=?` 原子领取一段 `[max_id+1, max_id+step]`，本地内存发号；段用尽前异步预取下一段（双 buffer），避免每次请求访问 DB。美团 Leaf 默认 `step=1000`（可配），DB 故障时靠本地缓存段撑一段时间；缺点是 ID 不连续（段浪费）、DB 是弱依赖但仍是单点，多 DB 需分片。

号段模式生成的 ID 严格递增（同一 biz_tag 内），适合订单号/消息 ID；需要"无业务含义"时可加随机前缀/混淆。

**方案 C：UUIDv7（RFC 9562，2024）**

128 位：48 位 Unix 毫秒时间戳 + 4 位版本（0111）+ 12 位 `rand_a` + 2 位 variant（10）+ 62 位 `rand_b`。前 48 位时间有序，后 74 位随机，兼具"趋势递增"与"去中心"；RFC 还允许在 `rand_a` 中放亚毫秒精度/计数器（方法 1/2/3）以保证同毫秒单调。优点是无需协调、无时钟回拨问题（回拨只影响排序，不影响唯一性）；缺点是 128 位存储/索引成本高于 64 位，且随机部分仍可能泄露/被枚举（安全场景用 UUIDv4 或加密随机）。

**方案 D：数据库自增/序列/Redis INCR**

单库自增简单，但分库后需步长（如 3 库分别从 1/2/3 开始，步长 3），扩容麻烦；Redis `INCR` 性能高但持久化/主从切换可能回退（AOF everysec 丢 1s），不适合严格唯一；etcd 的 revision/lease 也可发号，但吞吐有限。

### 10.3 关键设计要点

**（1）Snowflake 位分配与容量：**

```text
| 1 bit sign | 41 bit timestamp(ms) | 10 bit worker | 12 bit sequence |
容量: 2^41 ms ≈ 69.7 年；1024 worker；单 worker 4096 ID/ms ≈ 409.6 万/s
时间戳基准: 自定义 epoch（如 2020-01-01），避免 2038/位数浪费
```

**（2）时钟回拨处理（伪代码）：**

```text
next_id():
    now = clock_ms()
    if now < last_ts:
        drift = last_ts - now
        if drift <= MAX_WAIT_MS: sleep(drift); now = clock_ms()
        else: raise ClockBackwards(drift)   # 或切备用 worker / 告警
    if now == last_ts:
        seq = (seq + 1) & 0xFFF
        if seq == 0: now = wait_next_ms(last_ts)
    else:
        seq = 0
    last_ts = now
    return (now - EPOCH) << 22 | worker_id << 12 | seq
```

**（3）workerId 分配。** 不能用 IP/hostname 哈希（会冲突/漂移）；用中心分配：ZK 顺序节点、etcd 租约 key（`/workers/<id>` 带 TTL）、DB 唯一索引；进程退出释放，租约过期回收；启动时校验"该 workerId 未被占用"，并用 fencing 防止旧进程复活后继续用同一 ID。容器化环境要避免"Pod 重建后 IP 复用导致 workerId 冲突"。

**（4）号段双 buffer。** 当前段剩余 10%–20% 时异步加载下一段；加载失败重试并告警；DB 不可用时用本地段继续服务，段耗尽则拒绝（宁可短暂不可用，也不发重复 ID）。多实例共享同一 `biz_tag` 时，DB 的 `UPDATE` 必须原子（行锁/乐观锁 version）。

**（5）UUIDv7 的单调性。** 同一毫秒内多个 ID 若 `rand_a/rand_b` 随机，可能不单调；RFC 9562 的方法 1 用 `rand_a` 做计数器、方法 2 用亚毫秒时间戳，可在同毫秒内保持单调。数据库主键用 UUIDv7 时，注意 MySQL InnoDB 的聚簇索引按字节比较，UUIDv7 的十六进制/二进制存储要一致（建议 `BINARY(16)`，避免字符串排序差异）。

**（6）ID 的"业务含义"与安全。** 连续 ID 会暴露订单量、可被遍历；对外展示用独立 token/加密映射；Snowflake 的 workerId/时间戳也会泄露部署信息。内部主键可以用趋势递增，对外 ID 用随机/加密。

### 10.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 时钟回拨 | NTP 校正、VM 迁移、容器暂停 | Snowflake 重复 ID | 回拨检测 + 等待/拒绝；历史最大时间戳；备用 worker |
| workerId 冲突 | 手工配置重复、IP 复用、ZK 会话过期后重注册 | 两节点同 worker 同毫秒发号 | 中心分配 + 租约 + fencing；启动校验；监控重复 |
| 序列溢出 | 单毫秒 >4096 请求 | 等待下一毫秒，延迟尖峰 | 加机器/加位宽；批量预取；限流 |
| 号段耗尽 | DB 故障、预取失败 | 发号服务不可用 | 双 buffer；本地缓存；DB 多副本；降级拒绝 |
| 号段浪费 | 实例重启、段未用完 | ID 空洞（通常可接受） | 减小 step；按实例动态分配；不要求连续 |
| UUIDv4 索引碎片 | 随机主键插入 B+tree | 页分裂、写放大、缓存命中低 | 用 UUIDv7/有序 ID；或业务主键 + 随机外部 ID |
| 时间戳位耗尽 | 自定义 epoch 太小/41 位用尽 | ID 溢出 | 选合适 epoch；预留位宽；迁移方案 |
| 多时钟源 | 容器内时钟与宿主机不同步 | 回拨/跳跃 | 统一 NTP；用单调时钟做间隔；监控时钟偏移 |

### 10.5 本项目落点

**【现状】** 项目没有 ID 生成模块；`distributed::Coordinator` 有租约（可用于 workerId 分配）、`MetadataStore` 有 revision（可做轻量单调计数）、`storage::KV` 有 WAL/原子写但**未暴露自增/CAS API**（需确认 `kv.hpp` 的接口）。

**【缺口】**（1）无 Snowflake/号段/UUIDv7 实现；（2）无 workerId 分配与回收；（3）无时钟回拨检测；（4）无号段持久化与双 buffer；（5）无 ID 单调性/唯一性测试设施。

**【建议】**
- **P0**：新增 `idgen/` 模块：`SnowflakeGenerator`（可配 epoch/workerId/sequence 位宽；时钟回拨策略：`WAIT/SWITCH/REJECT`）、`UuidV7`（RFC 9562，时间戳 + CSPRNG，支持同毫秒计数器）、`SegmentAllocator`（号段，DB/KV 后端可插拔）。
- **P0**：workerId 分配用 `Coordinator` 租约：启动时 `Acquire("/idgen/worker/<n>", ttl)`，租约内独占；续约失败/丢失则停止发号（宁可不可用，不发重复）；进程退出释放。租约的 fencing token 可作为 workerId 的"代次"，旧进程复活后 token 更小，拒绝其写入/发号。
- **P1**：号段后端：在 `storage::KV` 上实现 `AllocateSegment(biz_tag, step)`（利用 WAL 的原子 WriteBatch + 条件写；若 KV 无 CAS，新增 `CompareAndSwap`），双 buffer 预取；多实例共享时用 `MetadataStore` 的 revision 做乐观锁。
- **P1**：时钟监控：`ClockMonitor` 记录最近时间戳与偏移，回拨超过阈值触发告警并切换策略；容器环境检测 `CLOCK_MONOTONIC` 与 `CLOCK_REALTIME` 差异。
- **P2**：ID 编码/混淆：对外 ID 用 Base62/加密映射，避免连续 ID 泄露业务量；提供 `IdCodec` 工具。
- **【与现有 distributed 模块的关系】** workerId 分配复用 `Coordinator` 的租约与 fencing（这是"租约 + token"的又一个自然消费者）；号段状态存 `storage::KV`/`MetadataStore`；不要把 ID 生成塞进 `Coordinator` 的锁表（高频发号会打爆单锁）。

**【边界】** 不追求"绝对无空洞/严格连续"；分布式 ID 的唯一性与趋势递增是目标，连续性不是。

---

## 场景 11：分布式缓存一致性（第 2 轮补充）

### 11.1 背景与核心问题

缓存把读放大到内存，但引入"缓存与源数据不一致"的窗口。典型链路：读请求先查缓存，未命中回源数据库并回填；写请求更新数据库后删除缓存。并发下会出现：A 读未命中 → 回源读到旧值；B 更新 DB 并删缓存；A 把旧值回填，缓存长期脏。更隐蔽的是"删除失败/主从延迟"：DB 已更新，缓存删除请求丢失，脏数据直到 TTL 过期。

核心问题：**一致性窗口能容忍多大**、**失效是删除还是更新**、**如何防击穿/穿透/雪崩**、**热点 key 如何不打爆源库**。工业界共识：缓存与 DB 之间通常是**最终一致**，强一致需要把缓存当主存储（Write-Through/分布式事务），代价高。

### 11.2 工业界主流方案

**方案 A：Cache-Aside（旁路缓存）+ 删除失效**

读：`get(cache)` 未命中 → 查 DB → `set(cache, value, ttl)`；写：先更新 DB，再 `delete(cache)`（推荐"先 DB 后删缓存"，而不是先删缓存再更新 DB——后者在并发读回填时更容易脏）。删除失败要重试/进消息队列补偿。TTL 是最后的兜底，不能省略。

**延迟双删**：更新 DB 前后各删一次，第二次延迟 `N ms`（大于一次读回填的耗时，常见 500ms–1s），降低"旧值回填"概率；但它不是强一致，只是缩小窗口，且延迟值难调。

**方案 B：Write-Through / Write-Behind**

Write-Through：写请求同时更新缓存与 DB（同步），缓存层封装 DB 写；一致性较好，但写延迟高、缓存可能被冷数据占满。Write-Behind：先写缓存，异步批量刷 DB；吞吐高，但缓存故障会丢未刷数据，只适合可接受丢失的场景（如计数、点赞）。Redis 作为主存储 + AOF/RDB 时，Write-Behind 才相对安全。

**方案 C：订阅 binlog 失效（CDC）**

用 Canal（阿里，伪装 MySQL slave 解析 binlog）、Debezium（Kafka Connect CDC）、Maxwell 订阅 DB 变更，按 binlog 顺序异步删除/更新缓存。优点：业务代码无侵入、失效顺序与 DB 提交顺序一致、可回放；缺点：链路长（binlog → MQ → 消费者 → 缓存）、有延迟、DDL/大事务/主从切换要处理。它适合"缓存失效逻辑复杂/多语言服务"的团队。

**方案 D：多级缓存 + 热点保护**

L1 本地缓存（Caffeine，W-TinyLFU；Guava Cache 已较少用）+ L2 Redis；热点 key 用"本地缓存 + 逻辑过期"抗住，或做 key 拆分/读扩散。防击穿用 singleflight/互斥锁（同一 key 只放一个回源）；防穿透用布隆过滤器/空值缓存；防雪崩用随机 TTL（如基础 TTL ±10%）、熔断降级、缓存集群多副本。热点探测可用京东 hotkey、有赞 TMC 等方案，核心是"采样 + 本地计数 + 上报"。

### 11.3 关键设计要点

**（1）Cache-Aside 并发回填的修复：**

```text
读:
  v = cache.get(k)
  if v != null: return v
  lock(k)                       # singleflight，防击穿
    v = db.get(k)
    cache.set(k, v, ttl + jitter)  # 回填前再查一次版本/或用 lease
  unlock(k)
写:
  db.update(k, new)
  cache.delete(k)               # 删除失败 -> 重试队列
  # 可选: 延迟 500ms 再删一次（延迟双删）
```

更严格的方案是"版本号/lease"：回填时带 DB 版本，缓存只接受更大版本；Facebook 的 memcache lease 机制（NSDI 2013《Scaling Memcache at Facebook》）用 lease token 让"未命中的读"在回填时校验数据是否已变，避免旧值覆盖。

**（2）删除 vs 更新。** 优先删除：更新缓存需要处理并发写覆盖、字段合并，且可能写入"计算后又被别的事务改掉"的值；删除让下次读回源，逻辑简单。只有"读多写少且能保证写顺序"才考虑更新。

**（3）TTL 与随机抖动。** TTL 是最终一致的兜底；同一批 key 不要设相同过期时间，加 ±10% 随机抖动，避免同时失效引发雪崩。热点 key 可用"逻辑过期"：value 里带 `expire_at`，物理不过期，后台异步刷新，读请求在刷新期间返回旧值（可用性优先）。

**（4）缓存穿透/击穿/雪崩三件套：**

| 问题 | 触发 | 对策 |
|---|---|---|
| 穿透 | 查询不存在的 key，每次都打 DB | 布隆过滤器、空值缓存（短 TTL）、参数校验 |
| 击穿 | 热点 key 过期瞬间大量并发回源 | singleflight/互斥锁、逻辑过期、热点永不过期 |
| 雪崩 | 大量 key 同时过期/缓存集群故障 | 随机 TTL、多级缓存、熔断降级、集群多副本 |

**（5）binlog 失效的边界。** binlog 是"已提交事务"的顺序日志，消费端要按主键去重、按表过滤；大事务会拆成多条 row event，消费要幂等；主从切换后 binlog 位置可能变化，需要重新定位；DDL 不产生 row event（或产生 query event），缓存结构变更要单独处理。

### 11.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 旧值回填 | 读未命中与写并发 | 缓存长期脏 | 延迟双删、版本号/lease、TTL 兜底 |
| 删除失败 | 网络抖动、Redis 故障 | 脏数据直到 TTL | 删除重试队列、binlog 补偿、监控 |
| 主从延迟 | 写主库后立即读从库 | 读到旧值并回填 | 写后短时间读主库、会话一致性、延迟双删 |
| 缓存击穿 | 热点 key 过期 | 源库瞬间被打爆 | singleflight、逻辑过期、热点永不过期 |
| 缓存穿透 | 恶意查询不存在 key | 源库压力 | 布隆过滤器、空值缓存、限流 |
| 缓存雪崩 | 大量 key 同时过期/集群故障 | 源库崩溃 | 随机 TTL、多级缓存、熔断、多副本 |
| 热点 key | 明星数据/秒杀 | 单分片 CPU 打满 | 本地缓存、key 拆分、读扩散、热点探测 |
| binlog 延迟 | 大事务、MQ 积压 | 缓存脏窗口变长 | 监控延迟、限流大事务、缩短链路 |
| 一致性误判 | 把"最终一致"当"强一致" | 业务读到旧值 | 明确一致性等级；强一致读走 DB/加锁 |

### 11.5 本项目落点

**【现状】** `cache` 模块有 7 种淘汰策略（LRU/LRU-K/TinyLFU/ARC/2Q/GDSF/CLOCK）与 `ThreadSafeCache`/`ShardedCache`，但模块文档明确列出限制：**无 TTL/过期/刷新语义、裸策略非线程安全、ShardedCache 无全局顺序、权重只对 GDSF 生效**（`docs/modules/cache.md` §8）。`storage::Watch` 提供基于 WAL 的变更订阅（前缀匹配 + 游标重放），`storage::Queue` 可做失效广播，`distributed::MetadataStore` 有 revision + watch。

**【缺口】**（1）无 TTL/过期；（2）无 loader/回源与 singleflight；（3）无失效总线（本地缓存与分布式缓存之间）；（4）无多级缓存抽象；（5）无热点探测/布隆过滤器；（6）无 binlog/CDC 适配器。

**【建议】**
- **P1**：在 `cache` 上新增 `TtlCache` 装饰器（不改 7 种策略）：`get` 时检查 `expire_at`，过期视为 miss；TTL 带随机抖动；`ShardedCache` 的 TTL 需要按分片独立。
- **P1**：新增 `cache/loader.hpp`：`LoaderCache<Key, Value>`（`get_or_load(key, loader)` + singleflight + 负缓存/空值缓存 + 回源超时）；这是防击穿/穿透的最小实现。
- **P1**：**失效总线**：`CacheInvalidationBus` 基于 `storage::Queue`（或 `MetadataStore` watch）广播 `(cache_name, key, version)`；本地 L1 订阅并删除，L2 Redis 由消费者删除；事件带版本号，旧事件不覆盖新值。
- **P2**：多级缓存 `TieredCache`（L1 `ThreadSafeCache` + L2 远程缓存接口）；热点探测（采样计数 + 阈值上报）；布隆过滤器（可用 `hash` 模块实现）。
- **P2**：CDC 适配器：`BinlogInvalidator` 接口 + Canal/Debezium 的 JSON 事件解析；不把 MySQL 协议塞进本项目，只做"事件 → 失效"的转换。
- **【与现有 distributed 模块的关系】** 缓存失效是"广播/订阅"问题，复用 `storage::Queue` 的持久化与游标，不要用 `Coordinator` 的租约表；跨机房失效用"本地失效 + 异步跨域广播"，不追求强一致。

**【边界】** 不实现 Redis 协议/集群；需要分布式缓存时接 Redis，本项目只提供本地多级缓存与失效协调。

---

## 场景 12：分布式文件/对象存储（第 2 轮补充）

### 12.1 背景与核心问题

对象存储把数据建模为 `bucket + key + value + metadata`，适合图片、视频、备份、日志归档；文件存储（HDFS/CephFS）提供目录树与随机读写。分布式化要解决：**数据如何切分与放置**（分片/副本/纠删码）、**大对象如何上传**（分片上传/断点续传）、**元数据如何保持一致**（目录树/桶索引/版本）、**故障如何重建**（副本修复/EC 重建）。

与 KV 存储不同，对象存储的 value 通常很大（MB–TB），必须避免"整对象重传/整对象校验"；S3 的 multipart upload 与 EC 就是为此设计。另一个关键是**语义**：S3 的强一致、ETag、版本、预签名 URL 已成为事实标准，自研对象存储必须对齐这些语义，否则生态工具无法接入。

### 12.2 工业界主流方案

**方案 A：AWS S3 语义（事实标准）**

- **强一致**：2020-12-01 起，S3 对所有新对象的 PUT/DELETE 以及 LIST 提供强一致读（覆盖同一区域所有 AZ）；此前是最终一致。这一点常被误解，设计文档要写清。
- **分片上传**：`CreateMultipartUpload` 初始化 → `UploadPart(partNumber 1..10000)` → `CompleteMultipartUpload`（按 part 列表合并）。每片大小 5MiB–5GiB（最后一片可小于 5MiB），最多 10000 片，单对象最大 5TiB；分片可并行、可重传，适合大文件/弱网。
- **ETag**：普通 PUT 的 ETag 是 MD5；分片上传的 ETag 是"各分片 MD5 拼接后再 MD5，加 `-<partCount>`"，**不是整个对象的 MD5**，不能拿它做全文件校验。校验应用 `x-amz-checksum-*`（CRC32C/SHA256 等）。
- **其他语义**：预签名 URL（SigV4，带过期时间）、版本控制（versioning）、生命周期（lifecycle，含 `AbortIncompleteMultipartUpload` 清理未完成分片）、存储类别（Standard/IA/Glacier）、跨区域复制（CRR）、事件通知。
- **一致的代价**：S3 内部用强一致的元数据服务（如 AWS 自研的分区日志/复制）实现；外部只能看到语义，不能照搬实现。

**方案 B：Ceph RGW（RADOS + CRUSH + EC）**

RGW 提供 S3/Swift 兼容接口，对象数据存 RADOS（可靠自治分布式对象存储）：CRUSH 算法把 PG 映射到 OSD，副本数通常 3；EC pool 用 k+m 纠删码（如 4+2、8+3、10+4），存储开销 `(k+m)/k`，重建只需 k 片。桶索引（bucket index）用 RADOS omap 维护对象列表，与对象数据分开存储，因此元数据与数据可能短暂不一致，需要 `radosgw-admin` 修复/reshard。Ceph 的优点是统一块/文件/对象、成熟 EC；缺点是运维复杂（OSD/PG/CRUSH 调优）。

**方案 C：MinIO（S3 兼容 + Erasure Coding）**

MinIO 用 erasure coding 做数据冗余：默认 parity=4（8 盘时 4 data + 4 parity，可配），每个对象切成数据块 + 校验块，分布到不同盘/节点；读取时用数据块 + 校验块恢复，支持 bitrot 校验。分布式模式靠 erasure set 组织，单集群可扩；提供 bucket notification、版本、生命周期、IAM。优点是部署简单、S3 兼容好；缺点是元数据强一致依赖单集群协调，跨站点复制能力弱于 Ceph/S3。

**方案 D：HDFS（副本 + NameNode HA + EC）**

HDFS 默认 3 副本，NameNode 管理元数据（editlog + fsimage），JournalNode quorum + ZKFC 做 HA；DataNode 存块（默认 128MiB），定期 block report/心跳。Hadoop 3 支持 EC（6+3、10+4、3+2），降低存储开销；但小文件会给 NameNode 内存造成压力（每个文件/块约 150 字节元数据），不适合海量小对象。HDFS 强在顺序大文件/批处理，不适合低延迟随机读。

### 12.3 关键设计要点

**（1）分片上传状态机：**

```text
init:   upload_id = uuid(); 记录 (bucket, key, upload_id, owner, initiated_at)
upload: 每个 part 独立写临时对象 part/<upload_id>/<n>，记录 size/checksum
complete: 校验 part 连续性（1..N，除最后一片每片 >=5MiB）
          按序合并/建立元数据指针；写 bucket index；返回 ETag = md5(concat(part_md5)) + "-N"
abort:  删除临时 part；lifecycle 定期清理超过 N 天未完成的 upload
```

**（2）纠删码参数与重建。** `k` 个数据块 + `m` 个校验块，可容忍 `m` 块丢失；存储开销 `(k+m)/k`：4+2=1.5×、8+3=1.375×、10+4=1.4×。重建需要至少 `k` 片，重建带宽 = 丢失块数 × 块大小；大规模故障时要做**重建限速 + 优先级**，避免"重建风暴"影响在线读。EC 适合冷/温数据，热数据用副本（低延迟、快速恢复）；小对象做 EC 会放大元数据与 IO，通常先聚合再 EC。

**（3）元数据一致性。** 对象存储的元数据包括 bucket index、对象属性、版本、分片状态。S3 用强一致元数据服务；Ceph RGW 的 bucket index 与对象数据最终一致，需要 repair；MinIO 在 erasure set 内强一致。自研时建议：**元数据走强一致 KV（Raft/etcd 风格），数据走副本/EC**；元数据操作（创建/删除/改名）与数据写入用"先写数据、再提交元数据"的两阶段，失败由 GC 清理孤儿数据。

**（4）并发覆盖语义。** S3 是 last-write-wins（同 key 并发 PUT，后完成者胜）；版本控制开启后每次写生成新 version，删除是加 delete marker。自研要明确：是否支持原子覆盖、是否用 version/ETag 做 CAS（`If-Match`）、并发写是否要租约。多数场景 last-write-wins 可接受，但配置/文档类对象需要 CAS 防丢更新。

**（5）预签名 URL 与安全。** 预签名 URL = 用访问密钥对"方法 + 路径 + 过期时间 + 签名头"做 HMAC；服务端校验签名与过期时间，不暴露长期密钥。注意 clock skew、URL 泄露、桶策略（public/private）、服务端加密（SSE-S3/SSE-KMS）。

**（6）小对象与热点。** 小对象（<1MiB）会放大元数据与 EC 开销；常见做法是"打包成 pack 文件 + 索引"（类似 Git/Lucene）或使用副本；热点桶/前缀会打爆单个元数据分片，需要对 bucket index 分片（按 key 前缀 hash）并支持 reshard。

### 12.4 失败模式与坑

| 失败模式 | 触发条件 | 后果 | 工业界对策 |
|---|---|---|---|
| 分片上传垃圾 | 客户端中断、未调用 abort | 存储泄漏、费用上升 | lifecycle `AbortIncompleteMultipartUpload`；定期清理 |
| ETag 误判 | 用分片 ETag 当整体 MD5 校验 | 校验失败/漏检损坏 | 用 checksum（CRC32C/SHA256）；按分片校验 |
| 元数据与数据不一致 | 元数据提交失败、GC 延迟 | 孤儿对象/索引缺失 | 先数据后元数据；GC 扫描；repair 工具 |
| EC 重建风暴 | 多盘同时故障、重建不限速 | 网络/CPU 打满，影响在线 | 限速、优先级、分批重建；热数据用副本 |
| 小对象放大 | 大量 <1MiB 对象 | 元数据膨胀、IOPS 打满 | 聚合打包；副本；限制最小对象 |
| 热点桶/前缀 | 明星对象、前缀集中 | 单分片过载 | bucket index 分片/reshard；CDN；读缓存 |
| 并发覆盖丢更新 | 同 key 并发 PUT | 后写覆盖先写 | versioning；`If-Match` CAS；租约 |
| 跨区域复制延迟 | CRR 异步 | 异地读到旧对象 | 明确 RPO；读本地；版本对比 |
| 磁盘静默损坏 | bitrot | 读到坏数据 | checksum（每块/每对象）；scrub；EC 校验 |

### 12.5 本项目落点

**【现状】** `storage::KV` 提供单机 LSM 与 WAL；`network` 有 HTTP/1.1、HTTP/2、HTTP/3/QUIC 与 WebSocket；`storage::Queue` 可做事件通知；`distributed::MetadataStore` 有 revision + watch；`net::fec_controller` 是**网络前向纠错**（抗丢包），不是存储纠删码，但 GF(2^8) 运算可复用/参考。项目**没有对象存储模块**。

**【缺口】**（1）无 S3 语义（bucket/key、multipart、ETag、presigned URL、versioning）；（2）无分片上传状态机与临时分片管理；（3）无纠删码/副本放置；（4）无 bucket index/元数据分片；（5）无 lifecycle/GC；（6）无大对象流式读写（避免整对象进内存）。

**【建议】**
- **P2**：新增 `objectstore/`：`ObjectStore` 接口（`Put/Get/Delete/List/Head` + `CreateMultipartUpload/UploadPart/Complete/Abort`）、`S3Gateway`（基于 `network::http`，实现 S3 子集：PUT/GET/DELETE/LIST/multipart/presigned URL）、`LocalObjectStore`（单机：分片文件 + 元数据 KV）。
- **P2**：分片上传：临时分片写 `data/tmp/<upload_id>/<part>`，元数据存 `MetadataStore`（`upload/<id>` 状态机：INITIATED → COMPLETED/ABORTED）；complete 时校验连续性/大小，合并或建立分段索引；lifecycle 清理超时 upload。
- **P2**：纠删码：实现 `ReedSolomon(k, m)`（GF(2^8)，可参考 Backblaze ReedSolomon/Intel ISA-L 的接口设计，不直接拷贝代码）；对象按块编码，块分布到多节点；读取时用任意 k 片重建；重建限速 + 优先级。先做 4+2，验证 1 盘/2 盘故障恢复。
- **P2**：元数据：bucket index 用 `storage::KV` 前缀扫描（`bucket/<name>/<key>`），大桶按 key hash 分片；对象元数据（size/etag/checksum/content-type/version）与数据分离；元数据提交用"先写数据、后写索引 + GC 孤儿"。
- **P3**：与 S3 生态对接：优先实现"能被 aws-cli/MinIO client 访问"的子集，而不是完整 S3 API；跨区域复制、存储类别、IAM 可后置。
- **【与现有模块的关系】** 对象存储是 `storage` 的"大 value 分支"，不要塞进 `KV` 的 MemTable/SSTable（大 value 会撑爆 memtable/compaction）；元数据可复用 `MetadataStore`，数据面独立；HTTP 网关复用 `network::http`，鉴权复用 `rpc`/`crypto`（若有）。

**【边界】** 不自研完整 Ceph/S3；需要企业级对象存储时接 MinIO/Ceph/S3，本项目只做"嵌入式小对象 + S3 子集网关"。

---

## 第 2 轮修订记录（自我审查 + 深化）

> 第 1 轮初稿覆盖场景 1–10；第 2 轮做了三件事：**补漏**（场景 11/12）、**校准**（真实参数/阈值）、**纠偏**（修正过度简化/不准确表述）。以下修改已合并进正文，此处留痕说明"改了什么、为什么"。

### R2.1 补漏

| 补充项 | 原因 |
|---|---|
| 场景 11：分布式缓存一致性 | 第 1 轮只覆盖 1–10，遗漏用户明确要求的缓存方向；`cache` 模块文档已列出"无 TTL/回源/失效总线"的限制，正好可承接 |
| 场景 12：分布式文件/对象存储 | 同上；S3 语义、分片上传、纠删码是独立且高频的工业场景，不能并进场景 6 的 KV 存储 |
| 场景 4 增加 Nacos | 国内服务发现的主流方案之一，支持 AP/CP 切换、HTTP 长轮询/gRPC，遗漏会使对比失真 |
| 场景 7 增加自适应限流 | 静态阈值在流量突变时不够用，Netflix concurrency-limits/Sentinel 系统规则是工业实践 |
| 场景 9 增加时间轮 | 大量定时任务（如百万级延迟消息）用时间轮 O(1) 插入，是调度器实现的常见选择 |
| 02 文档从 4 张表扩到 12 张 + 决策树 | 第 1 轮矩阵只覆盖锁/事务/共识/服务发现，缺 MQ/存储/限流/追踪/调度/ID/缓存/对象存储的横向对比 |

### R2.2 参数校准（第 1 轮写"常见值"，第 2 轮标注来源与默认值）

| 场景 | 第 1 轮 | 第 2 轮校准 |
|---|---|---|
| 1 锁 | RedLock "1% + 2ms 漂移补偿" | 保留，但明确这是 Redis 官方参考实现的补偿方式，不是数学保证；补 Redisson watchdog 默认 30s、每 10s 续期 |
| 1 锁 | ZK "session 4–40s" | 明确 `tickTime=2000ms`，会话超时在 `2×tickTime`–`20×tickTime` 间协商 |
| 2 事务 | "Seata 全局事务超时 60s" | 标注为 Seata 默认 `client.tm.defaultGlobalTransactionTimeout=60000ms`，可配 |
| 2 事务 | "RocketMQ 回查 15 次/60s" | 标注 `transactionCheckMax` 默认 15，检查间隔随版本/配置变化，以目标版本为准 |
| 3 共识 | "Raft 选举超时 150–300ms" | 明确这是 Raft 论文 §5.2 的建议范围；etcd 默认 election timeout 1000ms、heartbeat 100ms；跨机房常调 1–3s |
| 3 共识 | "快照阈值 10000" | 明确为 etcd `--snapshot-count=10000` 默认值 |
| 4 服务发现 | "etcd quota 2GiB、请求 1.5MiB" | 明确为 `--quota-backend-bytes` 与 `--max-request-bytes` 默认值；大规模元数据要分集群 |
| 5 MQ | "min.insync.replicas 生产设 2" | 明确 Kafka 默认 1；`acks=all` + min ISR=2 是 3 副本生产推荐，不是默认 |
| 5 MQ | "Kafka 幂等默认 true" | 明确 Kafka 3.0 起 `enable.idempotence` 默认 true（KIP-679）；旧版本默认 false |
| 5 MQ | "replica.lag.time.max.ms 30s" | 明确为 Kafka 2.5+ 默认值；旧版 `replica.lag.max.messages` 已移除 |
| 5 MQ | "事务超时 60s" | 明确为 `transaction.timeout.ms` 默认 60000ms |
| 6 存储 | "TiKV Region 96MiB / CRDB Range 512MiB" | 保留，标注为默认量级、可配置；不是协议常量 |
| 6 存储 | "Dynamo N=3/R=2/W=2" | 明确这是论文中的常见配置示例，不是唯一配置 |
| 7 限流 | "Sentinel LeapArray 1s/2 桶" | 明确默认 1s 窗口、2 个 500ms 样本；可配 |
| 7 限流 | "Hystrix 10s/20/50%/5s" | 明确为 Hystrix 默认配置项（rollingStats 10s、requestVolumeThreshold 20、errorThresholdPercentage 50、sleepWindow 5s） |
| 8 追踪 | "traceparent 格式" | 补全 `00-<32hex trace_id>-<16hex span_id>-<2hex flags>`；OTLP gRPC 4317 / HTTP 4318 |
| 9 调度 | "K8s CronJob 默认 UTC" | 明确 1.27+ 支持 `.spec.timeZone`；`backoffLimit` 默认 6、history 3/1；错过超过 100 个窗口不再补跑 |
| 10 ID | "Snowflake 41 位 69.7 年" | 补容量计算：1024 worker、4096 ID/ms/worker ≈ 409.6 万/s；41 位时间戳是自定义 epoch 起的毫秒数 |
| 10 ID | "UUIDv7" | 明确 RFC 9562（2024-05）位布局：48 位毫秒 + 4 位版本 + 12 位 rand_a + 2 位 variant + 62 位 rand_b |
| 11 缓存 | — | 新增；补 Caffeine W-TinyLFU、Facebook memcache lease（NSDI 2013）、binlog CDC（Canal/Debezium） |
| 12 对象存储 | — | 新增；补 S3 2020-12-01 起强一致、分片 5MiB–5GiB/10000 片/5TiB、分片 ETag 不是整体 MD5 |

### R2.3 纠偏（修正不准确/过度简化）

1. **"RedLock 保证互斥" → "RedLock 只降低双持概率，不能替代 fencing"**：Kleppmann 的批评针对时钟/GC 假设；Redis 官方文档也承认争议。正确结论是资源端必须校验单调 token。
2. **"ZK 临时节点不会双持" → "客户端长 GC 时仍可能短时自认为持有"**：会话在服务端过期后，客户端恢复前仍可能写；ZK 同样需要 fencing（zxid/顺序号）。
3. **"3PC 非阻塞" → "3PC 降低阻塞，但分区下仍可能不一致/阻塞"**：3PC 不是 2PC 的银弹，工程采用少。
4. **"R+W>N 保证强一致" → "保证读写集合相交，不解决并发写冲突"**：并发写仍需版本/向量时钟/最后写入胜出策略。
5. **"Kafka 端到端 exactly-once" → "事务 + 幂等 + read_committed 只覆盖 Kafka 内部，外部副作用仍需业务幂等"**：跨系统无法靠 Kafka 事务保证。
6. **"ETag 可校验对象完整性" → "分片上传的 ETag 不是整体 MD5，必须用 checksum"**：S3 分片 ETag 是 `md5(concat(part_md5))-N`。
7. **"Snowflake 时钟回拨等待即可" → "分阈值：小回拨等待、大回拨拒绝/切备用 worker"**：无限等待会阻塞发号，且"借用未来"会透支 ID。
8. **"Nacos 只是 AP" → "Nacos 支持 AP/CP 切换"**：临时实例走 Distro（AP），持久实例走 Raft（CP），不能一概而论。
9. **"Eureka 自我保护是缺陷" → "自我保护是可用性取舍"**：它避免网络抖动导致大面积误剔除，代价是可能返回死实例，需客户端容错。
10. **"watch 保证事件不丢" → "watch 需 revision 对齐 + 定期对账"**：etcd compaction 会 `ErrCompacted`，K8s informer 会 relist；客户端必须能全量重建。

### R2.4 第 2 轮新增的跨场景结论

- **fencing token 是贯穿锁/选主/ID/存储的通用原语**：锁（场景 1）、选主 epoch（场景 3）、workerId 代次（场景 10）、对象版本/ETag CAS（场景 12）本质相同——"资源端拒绝更小的代次"。建议在 `distributed` 中抽出通用 `FencingGuard`，而不是每个模块各写一遍。
- **租约是"故障检测 + 资源回收"的统一抽象**：服务发现、锁、选主、workerId、配额切片、调度器选主都可用同一套 `LeaseSession`；但**不要把高频数据面（消息、缓存值、对象数据）塞进租约表**。
- **"至少一次 + 幂等"比"追求 exactly-once"更可落地**：MQ（场景 5）、事务（场景 2）、调度（场景 9）、缓存失效（场景 11）都应默认按至少一次设计。
- **强一致只用在元数据/协调面，数据面用最终一致/Quorum**：这是 S3、Kafka、K8s、Ceph 的共同模式；自研时也应把 Raft 组限制在元数据/小对象，避免所有数据都走共识。
- **所有"时间"假设都要显式化**：RedLock 的时钟漂移、Snowflake 的回拨、Raft 的 election timeout、K8s CronJob 的 UTC、TLS 证书过期——文档必须写"假设什么时钟、失效怎么办"。

## 跨场景落地路线（与现有模块的关系）

```text
阶段 0（1–2 周，低风险、高复用）
  distributed/fencing.hpp        <- 场景 1/3/10/12 共用
  distributed/trace 扩展 Span    <- 场景 8
  governance/ TokenBucket + CircuitBreaker <- 场景 7
  idgen/ Snowflake + UUIDv7      <- 场景 10
  cache/ TTL + loader + singleflight <- 场景 11

阶段 1（1–2 月，单模块增强）
  registry watch + RegistryCache <- 场景 4
  storage::Queue partition + DLQ + 幂等生产者 <- 场景 5
  transaction/ Saga 编排器 + Outbox <- 场景 2
  scheduler/ 选主调度 + 分片广播 <- 场景 9

阶段 2（季度级，需要新基础设施）
  consensus/ 最小 Raft 组 -> Coordinator 接 Raft <- 场景 3
  storage/placement 一致性哈希 + Quorum <- 场景 6
  objectstore/ 分片上传 + EC <- 场景 12
  cache 失效总线 + CDC 适配 <- 场景 11
```

依赖关系：`fencing` 是锁/选主/ID 的公共底座；`Raft` 是 Coordinator 复制、分片存储、对象存储元数据的公共底座；`Queue` 的 partition 是 MQ、事务 Outbox、缓存失效、调度派发的公共底座。建议先做"公共底座"，再做上层场景，避免每个场景重复造轮子。

## 参考清单（真实论文/系统/官方文档）

> 只列本文引用到的来源；参数以官方最新文档为准。

**论文**
- L. Lamport. *The Part-Time Parliament*. ACM TOCS, 1998；*Paxos Made Simple*, 2001.
- D. Ongaro, J. Ousterhout. *In Search of an Understandable Consensus Algorithm (Raft)*. USENIX ATC 2014.
- I. Moraru et al. *There Is More Consensus in Egalitarian Parliaments (EPaxos)*. SOSP 2013.
- F. Junqueira et al. *Zab: High-performance broadcast for primary-backup systems*. DSN 2011.
- G. DeCandia et al. *Dynamo: Amazon's Highly Available Key-value Store*. SOSP 2007.
- H. Garcia-Molina, K. Salem. *Sagas*. SIGMOD 1987.
- D. Skeen. *Nonblocking Commit Protocols*. SIGMOD 1981.
- D. Pritchett. *Base: An Acid Alternative*. ACM Queue, 2008.
- P. O'Neil et al. *The Log-Structured Merge-Tree (LSM-Tree)*. Acta Informatica, 1996.
- L. Lu et al. *WiscKey: Separating Keys from Values in SSD-conscious Storage*. FAST 2016.
- N. Nishtala et al. *Scaling Memcache at Facebook*. NSDI 2013.
- J. Weil et al. *CRUSH: Controlled, Scalable, Decentralized Placement of Replicated Data*. SC 2006.
- J. Corbett et al. *Spanner: Google's Globally-Distributed Database*. OSDI 2012.
- M. Kleppmann. *How to do distributed locking*. 2016；antirez. *Is Redlock safe?*. 2016.

**官方文档/规范**
- Redis: *Distributed Locks with Redis*（RedLock 与争议链接）；Redisson watchdog 文档.
- etcd: *Lease*, *Watch*, *Tuning*, *Raft* 文档；etcd/raft 库.
- Apache ZooKeeper: *Programmer's Guide*（会话、watch、临时/顺序节点）；Zab 论文.
- Consul: *Health Checks*, *Sessions*, *DNS Interface*.
- Netflix Eureka: *Lease renewal*, *Self-preservation*.
- Kubernetes: *Service*, *EndpointSlice*, *CronJob*, *Liveness/Readiness Probes*.
- Apache Kafka: *Replication*, *ISR*, *Idempotent Producer*, *Transactions*, *Producer Configs*.
- RabbitMQ: *Quorum Queues*, *Dead Lettering*, *Publisher Confirms*, *Consumer Prefetch*.
- Apache Pulsar: *Tiered Storage*, *Subscriptions*, *BookKeeper*.
- Alibaba Sentinel: *Flow Control*, *Circuit Breaking*, *System Adaptive Protection*.
- Netflix Hystrix: *Configuration*（滚动窗口/熔断阈值）.
- Envoy: *Rate Limit*, *Circuit Breaking*, *Outlier Detection*.
- OpenTelemetry: *Trace API/SDK*, *W3C Trace Context*, *OTLP*.
- Jaeger: *Sampling*, *Agent deprecation*；Zipkin: *B3 Propagation*.
- Quartz: *Cluster*, *Misfire*；XXL-JOB: *Routing/Sharding*.
- Twitter Snowflake（2010 公告）；美团 Leaf（2017 技术博客）；RFC 9562 *UUIDv7*（2024）.
- Amazon S3: *Multipart Upload*, *Consistency Model*, *ETag*；Ceph: *RGW*, *Erasure Coding*；MinIO: *Erasure Coding*；HDFS: *HA*, *Erasure Coding*.

---

## 附：HEAD 与产出核对

- 开始调研 HEAD：`5a9b8f1f60f38b39d8e9aa6b5e84065a098dd92b`（`feat/isolated`，2026-11-24 21:01:51 +0800，21:04 复核）。
- 收尾复核 HEAD：`b67fd76d451ba0f2496e267fbcf37a5b72705330`（2026-11-24 21:11:22 +0800，期间他人提交；本产出未 commit，`git status` 仅新增 `important_docs/distribution/`）。
- 本文只写 `important_docs/distribution/`，未修改 `src/`、`include/`，未 commit。
- 场景总数：12；每场景均含"背景与核心问题 / 工业界主流方案 / 关键设计要点 / 失败模式与坑 / 本项目落点"五节。
