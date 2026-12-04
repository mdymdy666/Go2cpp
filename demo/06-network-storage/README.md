# demo 06 · 网络 + 存储演示台（端口 30306）

一个**全部调用本项目基座、没有 mock** 的 C++ 演示台：

- 网络侧：`http::Server`/`Router` 提供自身 UI/API，`http::Client` 打真实 TCP，
  `http2::Connection` 在同一连接上开多条流，`io::IOBackend`（epoll）等真实 fd，
  `net::DialTCP` 连公网并发送真实 TLS ClientHello；
- 存储侧：`storage::DB`（SQLite WAL）做事务/逐条/索引前后对比，
  `storage::KV`（自研引擎）做写入/读取/遍历/Flush 并观测自动 Compaction；
- 浏览器打开就是**暗色 6 卡演示台 + 一键全跑 + 请求日志 + 延迟柱状图 + 汇总表**，
  每张卡片都标注数据来源 `file:line`。

**入口：**

| 方式 | 地址 |
|------|------|
| 本机（直连 demo 进程） | <http://127.0.0.1:30306/> |
| 公网（网关 TLS 终止后反代到本机 30306） | <https://8.148.80.173:30001/demo/06/> |
| 健康检查 | <http://127.0.0.1:30306/healthz> |

> demo 自身只监听 `127.0.0.1:30306`，不对外暴露；公网入口由 30001 的网关反代，
> 实测 `curl -k https://8.148.80.173:30001/demo/06/` 返回 200。

---

# A. 如何运行（保姆级）

## A.1 前置条件

| 项 | 要求 / 说明 |
|----|-------------|
| 系统 | WSL2 Ubuntu（本机实测），g++ 13.x / CMake ≥ 3.20 |
| 基座 | 主工程已能正常 configure；本 demo 依赖 `go2cpp_network`、`go2cpp_storage`、`go2cpp_kv` |
| SQLite | 编译需要 `libsqlite3-dev`，用 `-DGO2CPP_WITH_SQLITE=ON` |
| 端口 | **30306**（本 demo）；30306 被占时启动会报 `ListenTCP(...) 失败` |
| 只读对照目标 | `127.0.0.1:30080`（本机 douyin 健康检查，只读 GET）；30001 是公网 TLS 探针；30200/30201 属于其它 demo，**不要写**，只读 |
| 数据目录 | `demo/06-network-storage/data/`（SQLite 主库 + KV 目录）；**必须在仓库根目录启动** |

## A.2 编译（两条路，任选一条）

### 路线 1：主构建（验收路径）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 首次或改过 CMake 之后
cmake -S . -B .build-gmp -DGO2CPP_BUILD_DEMOS=ON -DGO2CPP_WITH_SQLITE=ON

# 只构建本 demo（增量）
cmake --build .build-gmp --target demo06_netstorage -j4
```

产物：`.build-gmp/demo06_netstorage`（CMake 里设置了 `RUNTIME_OUTPUT_DIRECTORY`，
所以直接在构建根，不在子目录）。

编译选项带 `-Wall -Wextra`，当前 **0 error 0 warning**。

### 路线 2：独立构建（不依赖其它 demo 的源码完整性）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S demo/06-network-storage -B .build-demo06 -G Ninja \
      -DCMAKE_BUILD_TYPE=Release
cmake --build .build-demo06 --target demo06_netstorage -j4
```

产物：`.build-demo06/demo06_netstorage`。

## A.3 运行

**必须在仓库根目录运行**（数据目录用的是相对路径 `demo/06-network-storage/data/`）。

前台：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
LD_LIBRARY_PATH=.build-gmp ./.build-gmp/demo06_netstorage
```

后台（写日志，便于排障）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
nohup env LD_LIBRARY_PATH=.build-gmp ./.build-gmp/demo06_netstorage \
      > /tmp/demo06.log 2>&1 &
```

启动成功会看到：

```text
[demo06] 网络 + 存储演示台已启动
[demo06] UI:     http://127.0.0.1:30306/
[demo06] 健康检查: http://127.0.0.1:30306/healthz
[demo06] 默认压测目标: http://127.0.0.1:30080/healthz（只读 GET）
[demo06] Ctrl+C 停止
```

然后浏览器打开 <http://127.0.0.1:30306/>（或公网入口）。

可选参数：`--port 30307`（仅供临时排障；验收固定 30306）。

## A.4 每个按钮点下去会看到什么

> 下面写的是**设计行为**；具体数字每次不同（机器、负载、磁盘都会影响）。
> 任何一项如果显示红色错误，先看页面顶部错误徽标，再按 A.6 排障。

### ① 「跑压测」——HTTP/1.1 并发矩阵

默认 `并发=1,10,50,100`、每档 100、超时 3000ms、重试 0、目标
`http://127.0.0.1:30080/healthz`。

- 8 行结果（4 档 × keep-alive/close），每行 `完成=100`、`失败=0`；
- 卡片左侧横条与底部表格出现 8 组 P50/P99/吞吐；
- 延迟柱状图与「请求日志」表实时填充，状态 200、结果 `OK`；
- **预期趋势**：keep-alive 的 P50 明显低于 close；并发越高，close 越慢
  （每请求都要重新 TCP 握手）。本机示例：并发 1 keepalive 0.14ms / close 0.34ms，
  并发 100 keepalive 0.28ms / close 2.20ms。

### ② 「跑对比」——HTTP/2 协议栈 + 多路复用 / 队头阻塞

输入：每侧请求数（默认 600）、流数（默认 8，2..16）、快流 KiB（默认 8，1..16）、
慢流 KiB（默认 128，1..256）。

- 上半部分：同一请求各跑 600 次，`HTTP/1.1 平均`（基座 `Parser` 内存序列化/解析）
  对 `HTTP/2 平均`（基座 `Connection` 真实帧/HPACK/流状态机），并给出线上字节与
  头压缩收益（示例 2.65x）；
- 下半部分（**多路复用子实验**）：一个 HTTP/2 连接上开 8 条流（1 条 128KiB 慢流排最前
  + 7 条 8KiB 快流）。HTTP/1.1 侧是同一条连接串行，慢请求在前时必须等它传完，
  快请求被迫排队；HTTP/2 侧服务端先回快流。指标：
  - `H1 快请求完成`：示例 0.410 ms；
  - `H2 快流完成`：示例 0.052 ms；
  - `快流完成提速`：示例 **7.95x**；
- 下方两句 note 会如实写明：这是**内存回环**（基座 http2 只有 `MemoryTransport`，
  没有 TCP Transport），不含 TCP RTT；不是伪造的 TCP HTTP/2 结果。

### ③ 「跑探针」——epoll IO 多路复用

默认 300 轮。真实创建 `io::IOBackend`（显式要 `epoll`），注册一对本地 socket，
每轮从一端写 1 字节、在另一端等可读。

- `后端=epoll`、`wait 次数=300`、`就绪事件=300`、`超时=0`；
- `P50 唤醒` 以微秒显示（本机示例约 1.0µs）；
- note 说明「注册一对本地 socket，每轮写 1 字节后等就绪」。

### ④ 「跑基准」——SQLite 事务 / 逐条 / 索引前后

默认每种 1 万条（100..50000）。

- `单事务` 约 30ms、`逐条` 约 370ms，`加速比` 约 11–17x；
- `WAL 大小` > 0（示例 5.0 MiB）、`表内行数 = 20000`、`页数 × 页大小` 来自
  `PRAGMA page_count/page_size`；
- **索引对比**（同一聚合查询 `COUNT/AVG/MIN/MAX ... WHERE kind='row'`
  各跑 30 次）：
  - `无索引 P50` 示例 2.269 ms（`EXPLAIN QUERY PLAN` → `SCAN events`）；
  - `有索引 P50` 示例 0.900 ms（`SEARCH events USING COVERING INDEX
    idx_events_kind (kind=?)`）；
  - `索引提速` 示例 2.49x；`建索引` 耗时约 6.4ms；
  - 两张 `plan` 小面板直接显示两条 `EXPLAIN QUERY PLAN` 原文；
- 「查第 1 页」会执行 `ORDER BY id LIMIT ? OFFSET ?` 并显示 20 行 + 总数。

### ⑤ 「跑 KV」——自研引擎 + Compaction 观测

默认 20000 键（100..200000）。

- `写入`（每 500 条一个 `WriteBatch`）、`随机读`（固定 LCG，2000 次）、
  `遍历`、`Flush`（两次 Flush 合计）都有值；
- `SSTable 段`、`Compaction` 直接来自 `KV::GetStats()`；
- 阶段表 4 行：`write → flush → extra-write → final-flush`，每行给出
  `SST 段 / compaction 次数 / flush 次数 / WAL 字节 / 耗时`；
- 追加写一段 key（2 万～6 万，取决于输入）把段数推过 `max_sstables=2`，
  触发**基座内部的自动 Compaction**（没有伪造手动 Compact 接口）；
- 本机示例：写 30.0ms、随机读 1.5ms、遍历 2.3ms、Flush 56.5ms、追加写 81.9ms，
  compaction 5 次，SST 2 段，目录 5.43 MiB。

### ⑥ 「探测公网」——真实 TCP + 真实 TLS 记录

对 `8.148.80.173:30001`：

1. `net::DialTCP` 建 TCP 连接，记录 TCP 延迟（示例 56.4ms）；
2. 发送**手写的 TLS 1.2 ClientHello**（带 SNI / supported_groups /
   signature_algorithms 等扩展），读取服务端 ServerHello 的 TLS 记录头；
3. 若记录类型是 `0x16`（handshake）→ `TLS 记录 = TLS OK`，并显示记录版本
   `TLS record 0x0303` 与 TLS 耗时（示例 312.1ms）；
4. 若失败，如实显示原因（alert / 超时 / 非 TLS），**不伪造 https 成功**；
5. 卡片 note 明确写：「基座 `http::Client` 只有明文 `http://` 入口，因此不做
   https GET」。

### 「一键全跑」——5 张卡 + 汇总表

按顺序执行 HTTP/1.1 → HTTP/2（含多路复用）→ epoll → SQLite → KV。

- 状态点变黄，`stage` 依次为 `net → h2 → io → sqlite → kv → done`；
- ⑥ 卡下方的「一键全跑汇总表」出现 5 行（卡片 / 关键数字 / 耗时 / 结果），
  例如 `http1 | 完成 400 · 失败 0 · 并发100 P50 keepalive 0.31ms / close 1.67ms | 84 ms | OK`；
- 每轮开始会先清空上一轮步骤，汇总表始终只显示本轮；
- 总耗时本机约 0.7–2 秒（SQLite 逐条占大头）。

### 「清空结果」

清空 5 张卡、日志、步骤表、公网结果；基准运行中会返回 409
（页面顶部提示「基准运行中，拒绝清空」）。

## A.5 停止与清理

前台：`Ctrl+C`（SIGINT）→ 打印 `[demo06] 已停止` 后退出。

后台：

```bash
pgrep -x demo06_netstora      # 进程名被截断到 15 字符
kill <pid>                    # 不要 -9，先让它收尾
```

服务退出前会等待正在跑的基准线程最多 2 秒。

清理数据（服务停止后）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
rm -f  demo/06-network-storage/data/demo06.db \
       demo/06-network-storage/data/demo06.db-wal \
       demo/06-network-storage/data/demo06.db-shm
rm -rf demo/06-network-storage/data/demo06-kv
```

注意：KV 每次跑基准前会自己清空 `demo06-kv/`；SQLite 每次基准会
`DELETE FROM events` 再重写，正常使用不会无限增长。

## A.6 常见问题

| 现象 | 排查 |
|------|------|
| 页面打不开 / 状态点红 | `curl -s localhost:30306/healthz`；看进程是否活着、30306 是否被占 |
| `ListenTCP(127.0.0.1:30306) 失败` | `ss -ltnp \| grep 30306`；停掉占用进程，或临时 `--port 30307` 排障 |
| 压测全失败 | 默认目标 30080 是否在跑：`curl -s localhost:30080/healthz`；可换成别的只读 `http://` 目标 |
| SQLite 报 `code=14`（CantOpen） | 当前目录不是仓库根，或 `data/` 不可写；确认从仓库根启动 |
| KV 报 `Open 返回 nullptr` | 目录权限/磁盘满/上一个进程还占着目录锁；停掉旧进程并清理 `data/demo06-kv` |
| 找不到 `.so` | 没设 `LD_LIBRARY_PATH`；主构建用 `.build-gmp`，独立构建用 `.build-demo06/go2cpp` |
| 公网探针失败 | 目标网络不可达或 30001 变更；页面会显示具体原因，不伪造成功 |
| `checks=… failures>0` | 按失败项回到对应卡片的 API 手工 curl，脚本会打印 `FAIL` 行与细节 |

---

# B. 讲解意义（给评委）

## B.1 这个 demo 展示了基座什么能力

**网络栈（`src/network/**`）**

1. **HTTP/1.1 服务端**：`http::Server` + `Router` 承担 UI/API 路由，4 个 worker
   各跑一条连接的 `serve_connection()`，支持 keep-alive；
2. **HTTP/1.1 客户端**：`http::Client` 做真实 TCP 请求，支持 keep-alive、
   超时、重试；并发矩阵把「连接复用 vs 每请求新建」的代价量化出来；
3. **HTTP/2 协议栈**：`http2::Connection` 的客户端/服务端做真实握手、
   HEADERS/DATA 帧、HPACK、流状态机、流控（WINDOW_UPDATE）、多流并发；
4. **IO 多路复用**：`io::IOBackend` 的 epoll 后端注册/等待真实 socket fd，
   统计唤醒延迟；
5. **公网探针**：`net::DialTCP` + 手写 TLS ClientHello，验证远端端口真的在讲 TLS。

**存储（`src/storage/**`）**

6. **SQLite 封装**：`storage::DB` 的 `Begin/Commit/Exec/Query`、`PRAGMA`、
   WAL 模式、分页查询；用同一份数据对比「单事务 vs 逐条自动提交」和
   「无索引全表扫描 vs 覆盖索引」；
7. **自研 KV**：`storage::KV` 的 `WriteBatch`/`Get`/`NewIterator`/`Flush`/
   `GetStats`，观测 MemTable→SSTable 刷盘与内部自动 Compaction 的段数/次数变化。

## B.2 数据来源 file:line 表

### 基座（只读，未改）

| 基座 | 位置 | demo 里的用途 |
|------|------|----------------|
| `http::Server` | `include/go2cpp/network/http.hpp:743`，实现 `src/network/http.cpp` | 监听后的连接处理、路由分发 |
| `http::Router` | `include/go2cpp/network/http.hpp:617` | 注册 14 条路由 |
| `http::Request/Response` | `include/go2cpp/network/http.hpp:139` / `:223` | handler 输入输出、内存回环序列化 |
| `http::Client` | `include/go2cpp/network/http.hpp:487`（`get` 在 `:494`） | ① 的并发压测、真实 GET |
| `http::Parser` | `include/go2cpp/network/http.hpp:309` | ② 的 HTTP/1.1 内存回环 |
| `net::DialTCP` / `ListenTCP` | `include/go2cpp/network/socket.hpp:499` / `:505` | 进程监听、③ 本地 socket 对、⑥ 公网连接 |
| `http2::Connection` | `include/go2cpp/network/http2/connection.hpp:243`，实现 `src/network/http2/connection.cpp` | ② 握手、HEADERS/DATA、多流、流控 |
| `http2::MemoryTransport` | `include/go2cpp/network/http2/transport.hpp:140` | ② 的双向字节管道（**没有 TCP transport**） |
| `io::IOBackend` | `include/go2cpp/network/io_backend.hpp:28` | ③ epoll 注册/等待 |
| `storage::DB` | `include/go2cpp/storage/db.hpp:676`，实现 `src/storage/db.cpp` | ④ 打开/建表/事务/查询/PRAGMA |
| `storage::DB::Begin/Commit` | `include/go2cpp/storage/db.hpp:749` / `:754` | ④ 单事务 1 万条 |
| `storage::Rows` | `include/go2cpp/storage/db.hpp:556` | ④ 分页与聚合 |
| `storage::KV` | `include/go2cpp/storage/kv.hpp:195`，实现 `src/storage/kv.cpp` | ⑤ Open/Put/Get/Iterator/Flush |
| `storage::Stats` | `include/go2cpp/storage/kv.hpp:157` | ⑤ SSTable/compaction/WAL 数字 |
| `storage::WriteBatch` / `Iterator` | `include/go2cpp/storage/kv.hpp:77` / `:126` | ⑤ 批量写与遍历 |

### 本 demo 自身

| 文件 | 行数 | 职责 |
|------|------|------|
| `common.hpp` / `common.cpp` | 435 / 446 | 公共类型、JSON、时间、URL 护栏、分位数、`Fixed()`、全局状态 |
| `net_bench.hpp` / `net_bench.cpp` | 67 / 1220 | HTTP/1.1 矩阵、HTTP/2 回环 + 多路复用、epoll、公网 TCP+TLS |
| `storage_bench.hpp` / `storage_bench.cpp` | 54 / 644 | SQLite（事务/索引/EXPLAIN）与 KV（阶段/compaction） |
| `handlers.hpp` / `handlers.cpp` | 58 / 846 | 14 条路由、JSON 序列化、后台启动器、一键全跑 |
| `webui.hpp` | 617 | 内嵌暗色 UI（HTML/CSS/JS 全内联） |
| `main.cpp` | 178 | 监听、accept、4 worker 连接池、优雅退出 |

> 总行数用 `wc -l demo/06-network-storage/*.cpp demo/06-network-storage/*.hpp`
> 复核，当前 **4562 行**（要求 ≥3000）。

关键实现点：

| 功能 | 位置 |
|------|------|
| HTTP/1.1 并发矩阵 | `demo/06-network-storage/net_bench.cpp:501` `RunHttp1Matrix` |
| HTTP/2 协议栈对比 | `demo/06-network-storage/net_bench.cpp:872` `RunH2Comparison` |
| 多路复用 / 队头阻塞 | `demo/06-network-storage/net_bench.cpp:558` `RunH2MuxExperiment` |
| epoll 探针 | `demo/06-network-storage/net_bench.cpp:1021` `RunIoProbe` |
| 公网 TCP + TLS 探测 | `demo/06-network-storage/net_bench.cpp:1164` `RunPublicProbe` |
| TLS ClientHello 构造 | `demo/06-network-storage/net_bench.cpp:356` `BuildTlsClientHello` |
| TLS 记录头解析 | `demo/06-network-storage/net_bench.cpp:449` `ProbeTlsHandshake` |
| SQLite 事务 + 索引 | `demo/06-network-storage/storage_bench.cpp:196` `RunSqliteBench` |
| 索引查询计时 | `demo/06-network-storage/storage_bench.cpp:128` `TimeQuery` |
| EXPLAIN QUERY PLAN | `demo/06-network-storage/storage_bench.cpp:157` `ExplainPlan` |
| KV 阶段 + compaction | `demo/06-network-storage/storage_bench.cpp:436` `RunKvBench` |
| 状态 JSON 组装 | `demo/06-network-storage/handlers.cpp:135` `BuildStateJson` |
| 一键全跑 | `demo/06-network-storage/handlers.cpp:734` `StartRunAll` |

## B.3 技术难点与设计取舍

### B.3.1 为什么「单事务」比「逐条」快 10–17 倍

- 逐条 `INSERT` 时，每条语句自动提交一次事务。SQLite 每次提交要写 WAL 帧、
  推进 WAL 索引、在 `synchronous=NORMAL` 下周期性 `fsync`；1 万条就是 1 万次
  提交路径。
- 单事务 `BEGIN` 后 1 万条只在最后 `COMMIT` 一次，提交开销从 1 万次降到 1 次。
- 本机示例：单事务 31.9ms vs 逐条 369.1ms（11.6x）；机器安静时能到 17x。
- 取舍：单事务期间持有写锁，事务越大，其它写者等待越久；演示选 1 万条是
  「能明显看出差异、又不至于锁太久」的折中。

### B.3.2 WAL 的写放大与空间回收

- WAL 文件记录每一页的修改（本机 2 万行 + 索引后约 5 MiB），页大小 4 KiB；
- WAL 不会无限增长：SQLite 默认在 WAL 超过约 1000 页时自动 checkpoint
  （把页写回主库并截断 WAL），`PRAGMA wal_checkpoint` 可手动触发；
- demo 的 `synchronous=NORMAL` 意味着提交时只保证 WAL 写入，崩溃可能丢最后
  若干事务，但不会损坏数据库——这是「吞吐 vs 持久性」的取舍。

### B.3.3 keep-alive 与 close 的差异

- `close`：每个请求都 `connect → send → recv → close`，并发 100 时 100 次
  TCP 三次握手/四次挥手，P50 2.20ms；
- `keep-alive`：`http::Client` 在同一实例上复用一条连接，省掉建连与慢启动，
  并发 100 时 P50 0.28ms；
- 注意 `http::Client` 内部只缓存一条空闲连接，**不可跨线程共享**，所以每个
  worker 独占一个实例；这也是 demo 里每个并发 worker 各 `new` 一个 Client 的原因。

### B.3.4 HTTP/2 多路复用 vs HTTP/1.1 队头阻塞

- HTTP/1.1 一条连接上请求是**串行**的：前一个响应没传完，后一个只能排队。
  演示里慢流 128 KiB 排最前，7 个快请求被迫等它，快请求平均完成时刻 0.410ms。
- HTTP/2 同一连接上 8 条流并发：服务端先回 7 条快流，再回慢流；快流平均
  0.052ms，提速 **7.95x**。
- 必须如实说明的边界：基座 `http2` 只有抽象 `Transport` 和 `MemoryTransport`，
  **没有 TCP Transport**，所以这是内存级、可复算的协议行为对照，不含 TCP RTT；
  真实 TCP 上的 HTTP/2 需要 TLS/ALPN，本 demo 不做（见 B.6）。
- 多路复用不是免费的：所有流共享一条连接的拥塞窗口，一条流丢包会拖慢整条
  连接（TCP 层 HOL），这正是 HTTP/3 over QUIC 要解决的问题。

### B.3.5 索引：SCAN 到 COVERING INDEX

- 查询 `SELECT COUNT(*), AVG(latency_ms), MIN(latency_ms), MAX(latency_ms)
  FROM events WHERE kind = ?`；
- 无索引：`EXPLAIN QUERY PLAN` → `SCAN events`，要扫 2 万行、每行带 200B payload；
- 建 `(kind, latency_ms)` 覆盖索引后：`SEARCH events USING COVERING INDEX
  idx_events_kind (kind=?)`，只读索引页、不回表；
- 本机 P50 2.269ms → 0.900ms（2.49x）。索引不是越多越好：每次 INSERT 都要
  维护索引，写入会变慢；demo 特意在插入阶段 `DROP INDEX`，让「事务 vs 逐条」
  与「索引 vs 无索引」两个实验互不污染。

### B.3.6 MemTable→SSTable 与自动 Compaction

- `storage::KV` 写入先进 MemTable（本 demo 设 1 MiB），超过阈值刷成 SSTable；
- `max_sstables=2`：段数超过 2 时，内部 `MaybeCompactLocked` 选相邻段合并
  （默认 2 路），合并会重写数据——这就是写放大；
- 段数变少后每次 `Get` 要检查的 Bloom/SSTable 变少，读放大下降；
- 本机阶段观测：write（SST 0）→ flush（1）→ extra-write（2，compaction 2 次）
  → final-flush（2，compaction 5 次）；
- 基座**没有公开的 `Compact()`**，demo 不伪造手动压缩按钮，只如实展示
  `Stats.compactions` 与 `sstable_count` 的变化。

## B.4 与工业界对标

| 主题 | 本项目 demo | 工业界 |
|------|-------------|--------|
| HTTP/1.1 服务端 | 基座 `http::Server` + 4 worker 连接池 | nginx / Go `net/http`：每连接一个 goroutine/事件循环；demo 的连接池是简化版 |
| keep-alive | `http::Client::set_keep_alive` 单连接复用 | Go `http.Transport` 连接池；nginx upstream keepalive；差异是 demo 只缓存 1 条 |
| HTTP/2 | 基座 `http2::Connection`：帧/HPACK/流状态机/流控 | nginx `ngx_http_v2`、Go `x/net/http2`；本 demo 的对照实验对应「多路复用消除应用层 HOL」 |
| IO 多路复用 | 基座 `io::IOBackend`（epoll） | libevent/libuv/Go netpoll；demo 只量 wait 唤醒延迟，不做完整 reactor |
| SQLite 事务 | `storage::DB`：`BEGIN/COMMIT`、WAL、`synchronous=NORMAL` | SQLite 官方 WAL 文档；demo 的 10–17x 与官方「批量事务」建议一致 |
| SQLite 索引 | 覆盖索引 `(kind, latency_ms)` + `EXPLAIN QUERY PLAN` | SQLite 官方 `EXPLAIN QUERY PLAN`；覆盖索引避免回表是通用优化 |
| 自研 KV | `storage::KV`：MemTable/WAL/SSTable/Bloom/2 路 compaction | LevelDB / RocksDB：同样 LSM 结构；差异是本项目**单版本、无多级 compaction、无快照**，目标是小 value 高吞吐嵌入式场景 |
| Compaction | 自动触发、2 路合并、`max_sstables` 控制 | LevelDB 的 leveled compaction（7 层）；RocksDB 的 universal/leveled 可选；demo 更接近「简化版 universal」 |
| 公网 TLS 探测 | 手写 ClientHello，只读 ServerHello 记录头 | `openssl s_client` / nginx `ssl_handshake`；demo 不完成握手，只验证「端口确实讲 TLS」 |

## B.5 可复算的数字（2026-12-04，WSL2 / g++ 13.3 / Release）

> 以下为**示例**，不是性能承诺；不同机器/负载/磁盘会明显不同。
> 复跑方式：`python3 scripts/verify_demo06.py`（当前 `checks=111 failures=0`），
> 或打开 UI 点「一键全跑」。

| 项目 | 实测 |
|------|------|
| HTTP/1.1 P50 · 并发 1 keep-alive / close | 0.14 ms / 0.34 ms |
| HTTP/1.1 P50 · 并发 100 keep-alive / close | 0.28 ms / 2.20 ms |
| HTTP/2 平均（600 请求，内存回环） | 0.007 ms（HTTP/1.1 Parser 对照 0.001 ms） |
| HTTP/2 头压缩收益 | 2.65x |
| 多路复用（8 流：1×128KiB + 7×8KiB） | 快请求 0.410 ms → 0.052 ms，**7.95x** |
| epoll 唤醒 P50 | 1.0 µs |
| SQLite 1 万条 · 单事务 | 31.9 ms |
| SQLite 1 万条 · 逐条 | 369.1 ms（11.6x；机器安静时 17x） |
| SQLite 索引查询 P50 · 无 / 有 | 2.269 ms → 0.900 ms（2.49x） |
| SQLite 建索引 | 6.4 ms |
| SQLite WAL | 5.05 MiB（2 万行 + 索引） |
| KV 2 万键：写 / 随机读 / 遍历 / Flush | 30.0 / 1.5 / 2.3 / 56.5 ms |
| KV 追加写 2 万键 | 81.9 ms |
| KV compaction / SSTable 段 | 5 次 / 2 段 |
| KV 目录字节 | 5.43 MiB |
| 公网 TCP / TLS ServerHello | 56.4 ms / 312.1 ms |
| 一键全跑（http1/http2/epoll/sqlite/kv） | 120 / 6 / 4 / 554 / 181 ms |

## B.6 未做项 / 已知限制（如实列出）

1. **HTTP/3 未演示**：仓库有 `include/go2cpp/network/http3/client.hpp`，但依赖
   picoquic（`GO2CPP_WITH_PICOQUIC` 默认 OFF），本构建没有启用；demo 不假装支持。
2. **公网 https GET 未做**：基座 `http::Client` 的 `split_url` 只接受 `http://`
   （`src/network/http.cpp:176`），遇到 `https://` 直接返回 `InvalidUrl`；
   ⑥ 只做「TCP + TLS 记录探测」，不发送 HTTP 请求，也不伪造 https 结果。
3. **HTTP/2 对比是内存 Transport**：基座 `http2` 只有 `Transport` 抽象与
   `MemoryTransport`（`transport.hpp:140`），没有 TCP transport，因此不做真实
   TCP 上的 HTTP/2（那需要 TLS/ALPN）。② 的多路复用结论仅代表「单连接内的
   流调度」，不含 TCP RTT。
4. **KV 没有公开的 `Compact()`**：合并由内部 `MaybeCompactLocked` 在写入/刷盘
   路径自动触发（`src/storage/kv.cpp:1739`），⑤ 展示的是 `Stats` 变化，不是
   伪造的手动压缩接口。
5. **SQLite「逐条」是 NORMAL + WAL**：不是最坏情况（`synchronous=FULL` 会更慢）。
   想要更极端的对比，可把 `storage_bench.cpp` 里的 `SetSynchronous("NORMAL")`
   改掉再跑。
6. **`--port` 参数仅供排障**：UI 端口徽标与 README 固定写 30306。
7. **多路复用子实验是单线程回环**：服务端按「先快流、后慢流」调度，用来
   量化「慢请求是否阻塞后续请求」；真实服务器还要考虑连接级流控、优先级、
   TCP 拥塞窗口等，demo 不模拟这些。
