# demo 05 · 分布式能力演示（H84）

> 5 个逻辑节点共用一套 `src/distributed` 基座，把**选主、租约、分布式锁、读己之写、故障注入**
> 全部做成可以点、可以复算的 Web 演示。**没有自写 Raft，没有 mock**：leader、term、租约表、
> 锁持有者、恢复耗时都来自真实运行。

- 本机地址：<http://127.0.0.1:30305/>
- 公网地址：<https://8.148.80.173:30001/demo/05/>（反向代理前缀 `/demo/05/`）
- 验收脚本：`python3 scripts/verify_demo05.py` → `checks=49 failures=0`
- 截图：`screenshots/dashboard.png`（暗色、SVG 拓扑、6 卡片、事件日志）

---

## A. 如何运行（保姆级）

### A1 前置条件

| 项 | 说明 |
|---|---|
| 代码树 | `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**不是** Windows 侧旧副本） |
| 进程模型 | **单进程**；进程内起 5 个逻辑节点，每个节点一条独立 TCP 连接 |
| 端口 | 业务 HTTP **30305**（独占）；协调者端口由内核分配（启动日志会打印） |
| 数据目录 | **不需要**。租约/锁/KV 全在内存，`reset` 即回到干净状态 |
| 多进程 | **不需要**。5 个节点是 5 条线程 + 5 条 socket，不是 5 个进程 |
| 依赖 | 已配置好的 `.build-gmp`（基座 `go2cpp_distributed` + `go2cpp_network`） |

> 节点数可选 3 或 5：`--nodes 3`。默认 5，UI 的拓扑图与租约表会同步变化。

### A2 编译（完整可复制）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-gmp --target demo05_distributed -j4
```

预期输出结尾：

```
[100%] Linking CXX executable demo05_distributed
[100%] Built target demo05_distributed
```

产物：`.build-gmp/demo-05-distributed/demo05_distributed`。

如果 `.build-gmp` 还没配置过（新机器），先配置一次主工程：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-gmp -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_DEMOS=ON
cmake --build .build-gmp --target demo05_distributed -j4
```

### A3 运行

```bash
cd /UserData/CodexWorkSpace/Go2cpp
./.build-gmp/demo-05-distributed/demo05_distributed --port 30305
```

正常启动会打印三行：

```
[demo05] cluster ready: nodes=5 coordinator=127.0.0.1:42815
[demo05] UI: http://127.0.0.1:30305/  (公网前缀 /demo/05/)
[demo05] ready (pid=151395)
```

浏览器打开 <http://127.0.0.1:30305/>；公网走 <https://8.148.80.173:30001/demo/05/>。
页面每 **500ms** 自动刷新，不需要手动 F5。

常用参数：

```bash
./.build-gmp/demo-05-distributed/demo05_distributed --nodes 3   # 3 节点模式
./.build-gmp/demo-05-distributed/demo05_distributed --verbose   # stderr 打印 Start/Stop/Reset 分段耗时
./.build-gmp/demo-05-distributed/demo05_distributed --help
```

### A4 每个按钮点下去会看到什么

| 位置 | 按钮 | 实际请求 | 预期现象（可复算） |
|---|---|---|---|
| 顶部 | **▶ 一键跑全部场景** | `POST /api/actions/scenario` | 场景卡片进度 0/8 → 8/8，8 步依次变绿；约 30s 完成 |
| 顶部 | **重置** | `POST /api/reset` | **1ms** 内返回「重置已开始」；后台约 100ms 重建，页面短暂显示空数据后恢复 5 节点 |
| 选主卡片 | **Kill 当前 leader** | `POST /api/actions/kill-leader` | 当前 leader 掉线 → 约 **1.6s** 后选主切换：term +1、leader 变号、顶部「选主切换」显示毫秒数 |
| 选主卡片 | （自动） | `GET /api/snapshot` | 每 500ms 更新 hero 区 leader / term / 切换次数 |
| 锁卡片 | **跑 3 轮竞争** | `POST /api/actions/lock?rounds=3` | 授予记录 +3，fencing token 严格递增（1,2,3…），失败者显示等待毫秒数 |
| 锁卡片 | **跑 5 轮** | `POST /api/actions/lock?rounds=5` | 同上，授予 +5 |
| 锁卡片 | **查看租约表** | `GET /api/leases` | 租约列表刷新（service / lock / election 三类行） |
| 租约卡片 | 节点下拉 + **暂停续约** | `POST /api/actions/lease?node=…&paused=1` | TTL 1800ms 到期后该节点从租约表消失；再点「恢复续约」拿到**新 lease id** |
| 租约卡片 | **查看租约表** | `GET /api/leases` | 立即刷新租约行 |
| 一致性卡片 | **写 leader** | `POST /api/actions/write?key=…&value=…` | 记录显示 `revision>0`、`读己之写 ✓`、`acked=[node-a,node-c,…]` |
| 一致性卡片 | **全量同步** | `POST /api/actions/sync` | 协调者水位快照导出→各节点 `InstallSnapshot`；`snapshot_installs` / `snapshot_bytes` 增长 |
| 一致性卡片 | **读取** | `POST /api/actions/read?node=…&key=…` | 从指定节点读回刚写的值（follower 读己之写） |
| 故障注入 | **断网（分区）** | `POST /api/actions/partition?node=…&on=1` | 节点 `phase=partitioned`、socket closed；TTL 到期后从选举/租约表剔除 |
| 故障注入 | **恢复网络** | `POST /api/actions/partition?node=…&on=0` | 节点重新建连、重新注册，`分区恢复` 显示毫秒数 |
| 故障注入 | **重启节点** | `POST /api/actions/restart?node=…` | `restarts+1`，节点重新加入选举（排在候选队列末尾） |
| 故障注入 | **⚡ 一键故障注入** | kill-leader + 轮询 snapshot | 自动 kill 当前 leader、等待新 leader，toast 显示 `old → new（耗时 ms，term N）` |
| 事件日志 | **导出 JSON** | 前端生成 | 下载 `demo05-events-*.json`，含 leader / term / counters / 全部事件 |
| 场景卡片 | **▶ 跑全部** | `POST /api/actions/scenario` | 与顶部按钮相同 |

### A5 验收脚本（推荐先跑这个）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/verify_demo05.py
```

- 前置：demo05 已在 30305 运行（脚本不会自己拉起进程）。
- 覆盖：UI 首屏 / 暗色 / 500ms 刷新、节点与 term、kill→重选耗时、租约过期与重新注册、
  锁竞争与 fencing 单调、写→follower 读、全量同步、事件分类、拓扑一致、一键场景 8 步。
- 期望结尾：`checks=49 failures=0`（退出码 0）。
- 可用 `DEMO05_BASE` 改地址、`DEMO05_TIMEOUT` 改单项超时（默认 45s）。

### A6 停止 / 清理

```bash
# 前台运行时
Ctrl+C
```

停止后**没有残留**：不落盘、不占数据目录、协调者端口随进程释放。
代码/数据无需清理；`reset` 只重建内存状态，不用重启进程。

### A7 常见问题（排障）

| 现象 | 原因 | 处理 |
|---|---|---|
| `ListenTCP(0.0.0.0:30305) 失败：端口被占用` | 已有 demo05 实例在跑 | `pgrep -x demo05_distribu` 找到 PID 后 `kill <pid>`；确认 `ss -ltn \| grep 30305` 为空再启动 |
| 页面顶部红色「离线」横幅 | 后端未起 / 端口不通 / 请求失败 | 先 `curl -s localhost:30305/healthz`；正常返回 `{"ok":true,"demo":"05-distributed",...}` |
| 页面不白屏但全是「—」 | 首次快照还没回来 | 等 1 个刷新周期（500ms）；若持续，看后端 stderr |
| 节点一直 `starting` | 节点线程建连失败（协调者端口未起） | 看启动日志第一行 `coordinator=127.0.0.1:xxxxx`；确认进程未被防火墙拦 |
| `reset` 后页面短暂空数据 | reset 是**后台异步**重建（约 100ms） | 等 1~2 个刷新周期自动恢复；这是为了避免阻塞 HTTP fiber |
| `curl localhost:30305/ \| wc -c` 很小 | 访问到了错误端口或反向代理 404 | 本机 30305 直连；公网必须带 `/demo/05/` 前缀 |
| 公网 404 | 反向代理未映射 `/demo/05/` | 用本机地址验证 demo 本身，再查反代配置 |

---

## B. 讲解意义（给面试官 / 评委）

### B1 这个 demo 展示了基座的什么能力

| 能力 | 一句话 | 真实基座 |
|---|---|---|
| 多节点拓扑 | 5 个节点各持一条 TCP 连接，断线/重连是真实网络动作 | `CoordinatorServer` + `CoordinatorClient` |
| 选主 | 候选者抢同一个 election 的租约，TTL 到期自动改选，term 单调推进 | `LeaderElection` / `Candidate` / `Coordinator::QueryElection` |
| 租约 | 服务注册带 TTL，节点每 300ms 续约；停止续约后协调者剔除 | `ServiceRegistry` / `Registration::Renew` |
| 分布式锁 | 多节点争抢，失败排队；授予时发严格单调 fencing token | `DistributedLock` / `LockHandle` |
| 一致性 | leader 写 KV → 复制到 follower → follower 读己之写；全量快照传播 | `MetadataStore` + `Coordinator::ExportSnapshot/InstallSnapshot` |
| 故障注入 | kill leader / 网络分区 / 重启，全部可观察、可计时 | `KillLeader` / `SetPartition` / `RestartNode` |

### B2 对应 `src/distributed/**` 的 file:line 表

| 能力 | 基座类 / 方法（定义位置） | demo 调用点（`demo/05-distributed/`） |
|---|---|---|
| 协调者服务端 | `CoordinatorServer`（`include/go2cpp/distributed/transport.hpp:69`） | `cluster.cpp:259` 构造、`cluster.cpp:263` `Start()` |
| 节点连接 | `CoordinatorClient`（`transport.hpp:124`） | `cluster.cpp:484` 构造、`cluster.cpp:486` `Connect()` |
| 选主加入 | `LeaderElection::Join`（`election.hpp:137`） | `cluster.cpp:498`（首次）、`cluster.cpp:661`（重新加入） |
| 候选续约 | `Candidate::Renew`（`election.hpp:65`） | `cluster.cpp:552` |
| 查询选主 | `Coordinator::QueryElection`（`coordinator.hpp:204`） | `cluster.cpp:876`、`1080`、`1226`、`1280` |
| 服务注册 | `ServiceRegistry::Register`（`registry.hpp:126`） | `cluster.cpp:507`、`cluster.cpp:685` |
| 服务续约 | `Registration::Renew`（`registry.hpp:65`） | `cluster.cpp:569` |
| 服务发现 | `Coordinator::LookupService` | `cluster.cpp:930`、`1087`、`1791` |
| 租约枚举 | `ListServices` / `ListLocks` / `ListElections` / `Stats` | `cluster.cpp:1085` / `1101` / `1124` / `1152` |
| 分布式锁 | `DistributedLock::Acquire`（`lock.hpp:136`） | `cluster.cpp:740` |
| 锁续约 / 释放 | `LockHandle::Renew` / `Release`（`lock.hpp:69`） | `cluster.cpp:721` / `cluster.cpp:799` |
| KV 状态机 | `MetadataStore::OpenMemory`（`metadata_store.hpp:152`） | `cluster.cpp:289` |
| KV 写 / 读 | `MetadataStore::Put` / `Get` | `cluster.cpp:1524`、`1543` / `1617` |
| 水位快照导出 | `Coordinator::ExportSnapshot`（`coordinator.hpp:309`） | `cluster.cpp:1667` |
| 水位快照安装 | `Coordinator::InstallSnapshot`（`coordinator.hpp:334`） | `cluster.cpp:1684` |
| HTTP 路由 | `go2cpp::http::Server` | `main.cpp:1086-1133`（`/`、`/api/*`、`/api/actions/*`、`/api/reset`） |

### B3 技术难点与设计取舍

**1. 为什么用租约，而不是纯心跳？**
心跳只能说明「刚才还活着」；租约把「活着」变成了**有截止时间的授权**：协调者不需要主动探活，
只要 TTL 到期就单方面收回。好处是分区/进程卡死时不会出现「双方都以为自己活着」的长期双主，
代价是故障发现时间 = TTL（本 demo 选主 TTL **1600ms**，服务租约 **1800ms**，锁 **1200ms**）。
续约间隔取 TTL/5（**300ms**），留 3 次重试余量。

**2. leader 宕机后的 term 推进**
kill leader 后：节点线程停续约、socket 断开 → 监控线程 100ms 一轮发现候选过期 → 协调者按
「编号最小的有效候选」改选 → `epoch/term +1`。实测切换耗时 **≈1.6~1.7s**，主要由 TTL 决定，
不是代码轮询慢。UI 顶部「选主切换」直接显示最近一次的毫秒数（来自 `counters.last_failover_ms`）。

**3. 读己之写 vs 线性一致**
本 demo 实现的是**读己之写（read-your-writes）**：leader 写入并复制到多数节点后，再从 follower
读回同一个 key，验证「刚写完的读一定能看到」。它**不是**线性一致：没有 quorum read、没有
read-index，follower 的本地 KV 允许短暂落后。这是刻意的取舍——演示重点是「写后读」这条最常见的
一致性契约，而不是实现一套完整 Raft。

**4. 脑裂下的保护**
两道闸：① 租约到期后协调者不再把旧 leader 当有效候选，新 leader 的 term 更大；② 分布式锁的
**fencing token 严格单调递增**，即使旧持有者在分区期间「以为还持有锁」，它带旧 token 的写会被
下游拒绝。demo 的锁竞争记录直接展示 token 1,2,3… 递增，不是随机数。

**5. 单进程 5 节点，为什么不是 5 个进程？**
单进程可以在一条命令里复现全部故障（kill/分区/重启），且不需要 5 份数据目录与端口编排；每个
节点仍是**独立线程 + 独立 TCP 连接 + 独立状态机**，网络动作是真的（`CoordinatorClient` 真连
`CoordinatorServer`），不是函数调用模拟。真实多进程部署时只需把 `NodeLoop` 拆成独立进程，
基座 API 不变。

**6. H84 实测踩坑：HTTP fiber 内持 `shared_mutex` 写锁 → `EDEADLK`**
最初 `reset` 在请求 fiber 里持 `m_life_mutex` 独占锁做「停旧 + 起新」，同线程上的快照 fiber 再取
读锁，glibc 的 `PREFER_WRITER_NONRECURSIVE` 直接抛 `Resource deadlock avoided`，表现为
`/api/snapshot` 空体 500、reset 卡死、verify 超时。修复：① `reset` 改为**后台线程**执行
（`ResetAsync`，`cluster.cpp:441`），HTTP 立即返回；② 动作函数不再持 `m_life_mutex`——它们已经由
`m_action_mutex` 串行化，且 `Stop/Reset` 也持该锁，节点容器生命周期安全。修复后 10 轮并发
reset 压测：**0 次 500**，snapshot p50 **1.6ms**。

### B4 与工业界对标

| 系统 | 共识/协调 | 与本 demo 的相同点 | 不同点 |
|---|---|---|---|
| etcd（Raft） | 日志复制 + 随机超时重选 + term | term 单调、leader 租约、故障自动重选 | etcd 用 Raft 日志复制保证线性一致；本 demo 只有水位快照 + 读己之写 |
| ZooKeeper（ZAB） | epoch + 事务日志 + session | 临时节点≈租约、watch≈事件流、epoch≈term | ZK 是树形命名空间 + 顺序一致性；本 demo 是扁平 KV + 服务/锁/选举三类租约 |
| Redis Sentinel | 主观/客观下线 + 投票 | 定时探活、主从切换、配置纪元 | Sentinel 用投票与 quorum；本 demo 用协调者统一裁决 + TTL |
| Kubernetes Lease | `coordination.k8s.io/Lease` 续约 | 租约对象、`renewTime`、过期即失效 | K8s 把租约交给 apiserver；本 demo 协调者在进程内 |

### B5 可复算的数字（全部来自真实运行）

| 指标 | 值 | 采集方式 |
|---|---|---|
| 逻辑节点数 | **5**（可 `--nodes 3`） | `GET /api/topology` 的 `nodes` 长度；UI 拓扑 SVG 圆点数 |
| 当前 term | 启动 1，每次 kill leader +1 | `GET /api/snapshot` 的 `epoch` |
| 选主切换耗时 | **≈1600–1700ms** | `counters.last_failover_ms`；verify 的 `failover_within_5s` |
| 租约 TTL | 候选 1600ms / 服务 1800ms / 锁 1200ms | `cluster.hpp:137-141` |
| 租约过期→剔除 | ≤ TTL + 100ms 监控周期 | 暂停续约后轮询 `/api/leases` |
| 锁 fencing | 严格递增 1,2,3… | `GET /api/locks` 的 `fencing`；verify 的 `lock_fencing_strictly_increasing` |
| 读己之写 | `read_back=true`、`acked>=2` | `GET /api/consistency` 的最近写记录 |
| 全量同步 | `snapshot_installs>=1`、`snapshot_bytes>0` | `counters.snapshot_installs` / `snapshot_bytes` |
| reset 响应 | **≈1ms** 返回，后台 ≈100ms 重建 | 压测脚本；UI 的「重置已开始」 |
| 首屏体积 | **>45KB**（暗色 + SVG + 全部卡片） | `curl -s localhost:30305/ \| wc -c` |
| 验收 | **checks=49 failures=0** | `python3 scripts/verify_demo05.py` |

### B6 目录与文件

```
demo/05-distributed/
├── CMakeLists.txt        # demo05_distributed 目标（链 go2cpp_distributed + go2cpp_network）
├── main.cpp              # HTTP 路由 / JSON 序列化 / 动作分发 / 信号处理
├── cluster.hpp/.cpp      # 集群编排：5 节点线程、monitor、选主/租约/锁/一致性/故障注入
├── dashboard_html.hpp    # 内嵌单页 UI（暗色 + SVG 拓扑 + 6 卡片 + 事件日志 + 导出）
├── README.md             # 本文件
└── screenshots/          # Playwright 验收截图
```

配套：`scripts/verify_demo05.py`（49 项验收）。
