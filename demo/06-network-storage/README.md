# demo 06 · 网络 + 存储演示台（端口 30306）

一个**全部调用本项目基座、没有任何 mock** 的 C++ 演示台：

- 用 `go2cpp::http::Server` + `Router` 提供自身 UI/API；
- 用 `go2cpp::http::Client` 对真实目标做 **并发 1/10/50/100** 的 HTTP/1.1 压测，
  对比 **keep-alive vs close**、超时/重试，展示 P50/P99 与延迟分布；
- 用 `go2cpp::net::http2::Connection` 的客户端 + 服务端在内存 `Transport` 上
  做 **HTTP/2 回环**，与基座 `http::Parser` 的 HTTP/1.1 内存回环对比；
- 用 `go2cpp::io` 的 **epoll 后端**（`IOBackend`）注册/等待真实 socket fd，
  统计 `wait()` 唤醒延迟；
- 用 `go2cpp::storage::DB`（SQLite，WAL）做 **1 万条「单事务 vs 逐条」** 写入
  对比、分页查询、WAL/页数统计；
- 用 `go2cpp::storage::KV`（自研引擎）做写入/随机读/全量遍历/Flush，并读取
  引擎内部 `Stats`。

浏览器打开 `http://127.0.0.1:30306/` 就是暗色演示台：**6 张卡片 + 一键全跑 +
实时请求日志表 + 延迟柱状图**，500ms 自刷新。

> 端口固定 **30306**。不要和其它 demo（30301–30305）同时抢。
> 本 demo 只监听 `127.0.0.1`，不对外暴露，也不需要 root。

---

## 1. 六张卡片分别演示什么

| # | 卡片 | 真实调用的基座 | 核心指标 |
|---|------|----------------|----------|
| ① | HTTP/1.1 并发矩阵 | `http::Client`（真实 TCP） | 每档 keep-alive / close 的 P50、P99、吞吐、失败数 |
| ② | HTTP/2 vs HTTP/1.1 | `http2::Connection`、`MemoryTransport`、`http::Parser` | 两侧平均/P99、HTTP/2 线上字节、HPACK 头压缩收益 |
| ③ | epoll IO 多路复用 | `io::IOBackend`（epoll） | wait 次数、就绪事件、超时、唤醒延迟 P50/P99 |
| ④ | SQLite 事务 vs 逐条 | `storage::DB`、`Begin/Commit/Exec/Query` | 1 万条耗时、加速比、WAL 字节、页数、分页 |
| ⑤ | 自研 KV 引擎 | `storage::KV`、`WriteBatch`、`Iterator` | 写入/读取/遍历/Flush、SSTable 段数、compaction |
| ⑥ | 公网只读探针 | `net::DialTCP` | 到 `8.148.80.173:30001` 的 TCP 连接延迟 |

---

## 2. 用到了哪些基座文件（file:line）

### 网络

| 基座 | 位置 | demo 里的用途 |
|------|------|----------------|
| `http::Server` | `include/go2cpp/network/http.hpp:743`，实现 `src/network/http.cpp`（2196 行） | 监听后的连接处理、路由分发 |
| `http::Router` | `include/go2cpp/network/http.hpp:617` | `server.route(...)` 注册 15 条路由 |
| `http::Request/Response` | `include/go2cpp/network/http.hpp:139` / `:223` | 所有 handler 的输入输出 |
| `http::Client` | `include/go2cpp/network/http.hpp:487` | ① 的并发压测、真实 GET |
| `http::Parser` | `include/go2cpp/network/http.hpp:309` | ② 的 HTTP/1.1 内存回环对照 |
| `net::ListenTCP/DialTCP/accept/recv/send` | `include/go2cpp/network/socket.hpp:499-508`，实现 `src/network/socket.cpp`（2353 行） | 进程监听、③ 的本地 socket 对、⑥ 的公网连接 |
| `net::http2::Connection` | `include/go2cpp/network/http2/connection.hpp:243`，实现 `src/network/http2/connection.cpp`（1509 行） | ② 的客户端/服务端握手、HEADERS/DATA、流状态机 |
| `net::http2::MemoryTransport` | `include/go2cpp/network/http2/transport.hpp:121` | ② 的双向字节管道 |
| `io::IOBackend` / `CreateBackend` / `DefaultBackendName` | `include/go2cpp/network/io_backend.hpp:28` / `:121` / `:136`，实现 `src/network/io_backend.cpp`（299 行） | ③ 的 epoll 注册/等待 |

### 存储

| 基座 | 位置 | demo 里的用途 |
|------|------|----------------|
| `storage::DB` | `include/go2cpp/storage/db.hpp:676`，实现 `src/storage/db.cpp`（1218 行） | ④ 的打开/建表/事务/查询/PRAGMA |
| `storage::DB::Begin/Commit/Rollback` | `include/go2cpp/storage/db.hpp:749-758` | ④ 的单事务 1 万条 |
| `storage::Rows` | `include/go2cpp/storage/db.hpp:556` | ④ 的分页与 COUNT(*) |
| `storage::KV` | `include/go2cpp/storage/kv.hpp:195`，实现 `src/storage/kv.cpp`（2125 行） | ⑤ 的 Open/Put/Get/NewIterator/Flush |
| `storage::WriteBatch` | `include/go2cpp/storage/kv.hpp:77` | ⑤ 每 500 条一批写入 |
| `storage::Iterator` | `include/go2cpp/storage/kv.hpp:126` | ⑤ 的全量遍历 |
| `storage::Stats` | `include/go2cpp/storage/kv.hpp:157` | ⑤ 的 SSTable/WAL/compaction 数字 |
| `storage::Transaction` | `include/go2cpp/storage/db.hpp:836` | 说明文档中提及；④ 实际用 `DB::Begin/Commit` 以便精确计时 |

### 本 demo 自身

| 文件 | 行数 | 职责 |
|------|------|------|
| `common.hpp` | 约 380 | 公共类型、延迟统计、全局状态 |
| `common.cpp` | 约 380 | JSON/时间/URL/护栏/分位数/日志环 |
| `net_bench.hpp/.cpp` | 约 700 | HTTP/1.1 矩阵、HTTP/2 回环、epoll 探针、公网探针 |
| `storage_bench.hpp/.cpp` | 约 560 | SQLite 与 KV 基准 |
| `handlers.hpp/.cpp` | 约 830 | 15 条路由、JSON 序列化、后台线程启动器 |
| `webui.hpp` | 约 760 | 内嵌暗色 UI（HTML/CSS/JS 全内联） |
| `main.cpp` | 约 170 | 监听、accept、4 worker 连接池、优雅退出 |

> 总行数用 `wc -l demo/06-network-storage/*.cpp demo/06-network-storage/*.hpp` 复核，
> 当前约 **3500+ 行**（要求 ≥3000）。行数会随注释更新小幅变化。

---

## 3. 编译

### 3.1 主构建（验收路径）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 首次或改了 CMake 之后：
cmake -S . -B .build-gmp -DGO2CPP_BUILD_DEMOS=ON -DGO2CPP_WITH_SQLITE=ON

# 只构建本 demo（依赖链已有缓存时是增量）：
cmake --build .build-gmp --target demo06_netstorage -j8
```

产物：**`.build-gmp/demo06_netstorage`**（CMakeLists 里设置了
`RUNTIME_OUTPUT_DIRECTORY=${CMAKE_BINARY_DIR}`，所以不在子目录里）。

前置条件：

- `GO2CPP_WITH_SQLITE=ON`：④ 需要 `go2cpp_storage`（系统 `libsqlite3-dev`）；
- `GO2CPP_WITH_KV=ON`（默认）：⑤ 需要 `go2cpp_kv`；
- 缺任一 target 时 demo 的 CMakeLists 会 **FATAL_ERROR 明确报错**，不静默降级。

### 3.2 独立构建（不依赖其它 demo 的源码完整性）

如果主工程的其它 demo 目录暂时缺源码导致 `cmake -S .` 失败，可以只构建本 demo：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S demo/06-network-storage -B .build-demo06 -G Ninja \
      -DCMAKE_BUILD_TYPE=Release
cmake --build .build-demo06 --target demo06_netstorage -j8
```

产物：**`.build-demo06/demo06_netstorage`**。这个模式会把主工程
`add_subdirectory` 进来，但关闭测试/示例/其它 demo，只编依赖链。

### 3.3 常见编译问题

| 现象 | 原因 / 解决 |
|------|-------------|
| `No SOURCES given to target: demo02_...` | 其它 demo 的源码未写全；用 3.2 的独立构建，或等对方补齐 |
| `需要 go2cpp_storage` | configure 时没开 `-DGO2CPP_WITH_SQLITE=ON`（且系统要装 `libsqlite3-dev`） |
| `需要 go2cpp_kv` | 显式加了 `-DGO2CPP_WITH_KV=OFF`；改回 ON |
| `ListenTCP(...) 失败（端口被占？）` | 30306 被别的进程占用，见第 10 节 |

---

## 4. 运行

**必须在仓库根目录运行**：数据目录用的是相对路径
`demo/06-network-storage/data/`。

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 主构建
LD_LIBRARY_PATH=.build-gmp ./.build-gmp/demo06_netstorage
```

或独立构建：

```bash
LD_LIBRARY_PATH=.build-demo06/go2cpp ./.build-demo06/demo06_netstorage
```

看到下面几行即启动成功：

```
[demo06] 网络 + 存储演示台已启动
[demo06] UI:     http://127.0.0.1:30306/
[demo06] 健康检查: http://127.0.0.1:30306/healthz
[demo06] 默认压测目标: http://127.0.0.1:30080/healthz（只读 GET）
[demo06] Ctrl+C 停止
```

后台运行（写日志，便于排障）：

```bash
nohup env LD_LIBRARY_PATH=.build-gmp ./.build-gmp/demo06_netstorage \
      > /tmp/demo06.log 2>&1 &
```

可选参数：`--port 30307`（仅用于临时排查；验收固定 30306）。

---

## 5. 浏览器看什么

打开 **<http://127.0.0.1:30306/>**：

- 顶部：状态点（绿=空闲、黄=运行中、红=离线）、`:30306`、**一键全跑**、清空；
- 中间：6 张卡片，每张都有数字卡 + 一个「跑」按钮；
- 底部左：**最近 100 条请求日志**（时间/阶段/状态/耗时/尝试/结果/错误）；
- 底部右：**延迟分布柱状图**（10ms 分桶，canvas）+ 并发矩阵表格。

所有请求都是 `./api/...` 相对路径，因此直接访问 30306、或者反向代理到
`/demo/06/` 都能工作。页面每 500ms 拉一次 `./api/state` + `./api/logs`。

---

## 6. 每个按钮的预期（逐项）

> 下面「预期」是设计行为；具体数字每次不同。任何一项显示 `FAIL`/红色错误，
> 先看页面上的错误行，再按第 11 节排障。

### 6.1 「一键全跑（5 张卡）」

按顺序执行：HTTP/1.1 → HTTP/2 → epoll → SQLite → KV。

- 状态点变黄，`stage` 依次显示 `net → h2 → io → sqlite → kv → done`；
- ⑥ 卡片下方「一键全跑步骤」出现 5 行：`http1 / http2 / epoll / sqlite / kv`，
  每行有耗时与 `OK/FAIL`；
- 其它 5 张卡片都被填满真实数字；
- 总耗时（本机实测）约 **1.5–3 秒**（SQLite 逐条 1 万条约 0.5s，占大头）。

### 6.2 ① 「跑压测」

默认 `并发=1,10,50,100`、每档 100、超时 3000ms、重试 0、目标
`http://127.0.0.1:30080/healthz`。

- 8 行结果（4 档 × keep-alive/close），每行 `done=100`、`fail=0`；
- 延迟柱状图填充，P50/P99 为真实毫秒数；
- 底部日志表出现请求，状态 200、`OK`；
- **预期趋势**：keep-alive 的 P50 明显低于 close；并发越高，close 越慢
  （每请求都要 TCP 三/四次握手）。本机示例：并发 100 时 keep-alive ≈0.16ms、
  close ≈4.2ms。
- 如果目标是本机 30080 且路径不在 `/healthz` 或 `/api/` 前缀，会被 **只读护栏**
  以 HTTP 400 拒绝（页面顶部显示错误）。

### 6.3 ② 「跑对比」

默认每侧 120 或 600 次（输入框可改）。

- `HTTP/1.1 平均`：基座 `Parser` 的内存序列化/解析耗时（通常是 0.001–0.01ms）；
- `HTTP/2 平均`：真实 `Connection` 客户端+服务端的帧/HPACK/流状态机耗时；
- `HTTP/2 线上字节` > 0；`头压缩收益` > 1（示例 2.6x，表示未压缩头字节是
  实际上线字节的 2.6 倍）；
- 卡片底部给出一句可读结论（两侧平均、线上字节、压缩收益）。
- 注意：这是**内存回环**，不含 TCP；卡片 hint 与结论都会如实标注。

### 6.4 ③ 「跑探针」

默认 300 轮。

- `后端=epoll`（Linux；其它平台若拿不到 epoll 会回落并写明）；
- `wait 次数=300`、`就绪事件≥300`、`超时=0`；
- `P50 唤醒` 以微秒显示（本机示例 ≈1µs，因为数据在 `wait` 前已进内核缓冲）；
- 卡片 note 说明「注册一对本地 socket，每轮写 1 字节后等就绪」。

### 6.5 ④ 「跑基准」

默认每种 1 万条（输入框 100–50000）。

- `单事务` 约 30ms、`逐条` 约 540ms（本机示例），`加速比` 约 17x；
- `WAL 大小` > 0（示例 4.1 MB）、`表内行数=20000`（两种写法各 1 万）、
  `页数 × 页大小` 来自 `PRAGMA page_count/page_size`；
- note 显示 `journal=wal · synchronous=… · DB 文件大小 · freelist`；
- **为什么逐条慢**：每条 INSERT 自动提交一次事务（WAL 帧 + 提交开销），
  单事务只有一次提交。
- 逐条 1 万条在新机器上可能需要 1–2 秒，属正常。

### 6.6 ④ 「查第 1 页」

- 执行 `SELECT id,kind,latency_ms,substr(payload,1,24),ts ... LIMIT 20 OFFSET 0`；
- 表格出现 20 行（没跑过基准时表为空，显示「该页无数据（总数 0）」）；
- 分页总数显示在 JSON 的 `page_total`，页面 note 不变。

### 6.7 ⑤ 「跑 KV」

默认 2000–20000 键（输入框 100–200000）。

- `写入 / 随机读 / 遍历 / Flush` 四个耗时都有值（写 2 万键本机 ≈26ms，
  Flush ≈11ms）；
- `SSTable 段≥1`、`Compaction` 直接来自 `KV::GetStats()`；
- note 显示写入键数、命中/未命中、遍历条数、WAL 字节、MemTable 字节、
  flush 次数；
- 每次运行前会清空 `data/demo06-kv/`（路径以 `demo06-kv` 结尾，删除前有校验）。

### 6.8 ⑥ 「探测公网」

- 对 `8.148.80.173:30001` 做真实 `DialTCP`（3s 超时），成功显示「可达 + 延迟」；
- **只建立 TCP 连接并立即关闭，不发送任何应用层字节**；
- 该端口是 TLS，而基座 `http::Client` 只有明文 `http://` 入口，因此不做
  `https GET`；卡片 note 会如实写这一点；
- 失败时显示「失败 + 原因」，不伪造成功。

### 6.9 「清空结果」

- `net.cells` 清空、5 张卡归零、日志表清空、步骤时间线清空；
- 基准运行中会被拒绝（HTTP 409，页面顶部提示「基准运行中，拒绝清空」）。

---

## 7. HTTP API 一览（全部可 curl 复现）

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/` | 暗色 UI |
| GET | `/healthz` | 存活探针：`{"ok":true,"demo":"06-network-storage",...}` |
| GET | `/api/state` | 全部卡片快照（UI 每 500ms 拉一次） |
| GET | `/api/logs` | 最近 100 条网络请求日志 |
| GET | `/api/net/run?concs=1,10,50,100&count=100&timeout=3000&retry=0&url=...` | 启动 HTTP/1.1 矩阵 |
| GET | `/api/h2/run?count=600` | 启动 HTTP/2 对比 |
| GET | `/api/io/run?rounds=300` | 启动 epoll 探针 |
| GET | `/api/sqlite/run?rows=10000` | 启动 SQLite 基准 |
| GET | `/api/sqlite/page?offset=0&limit=20` | 同步分页查询 |
| GET | `/api/kv/run?keys=20000` | 启动 KV 基准 |
| GET | `/api/pub/run` | 公网 TCP 探针 |
| GET | `/api/pub/clear` | 清空公网探针结果 |
| GET | `/api/run-all?concs=1,10,50,100&count=100` | 一键全跑 |
| GET | `/api/reset` | 清空全部结果与日志 |

示例（真实输出，2026-12-04 本机）：

```bash
$ curl -s localhost:30306/healthz
{"ok":true,"demo":"06-network-storage","port":30306,"backends":["http/1.1","http/2(memory)","epoll","sqlite","kv"]}

$ curl -s 'localhost:30306/api/net/run?concs=1,10&count=20&timeout=2000'
{"ok":true,"started":true,"url":"http://127.0.0.1:30080/healthz","count":20,"concs":2}

$ curl -s localhost:30306/api/state | python3 -c 'import json,sys;d=json.load(sys.stdin);print([(c["conc"],c["mode"],c["stats"]["p50_ms"]) for c in d["net"]["cells"]])'
[(1, 'keepalive', 0.12), (1, 'close', 0.315), (10, 'keepalive', 0.259), (10, 'close', 0.972)]
```

> 注意 URL 里的 `&` 在 shell 中要加引号。

---

## 8. 验收脚本

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 先启动 demo（另一个终端），然后：
python3 scripts/verify_demo06.py
```

脚本覆盖 10 组、70+ 项检查，包括：

- UI 首屏 > 5000 字节 + 关键控件；
- `/api/state` 结构；
- HTTP/1.1 矩阵：8 行、每格 40 条、失败 0、P50/P99、直方图 25 桶、
  keep-alive P50 < close P50、日志表；
- HTTP/2：两侧完成数、线上字节、压缩收益；
- epoll：`waits=60`、`ready>0`、`timeouts=0`；
- SQLite：1 万条事务 vs 逐条、加速比、WAL>0、`journal_mode=wal`、
  行数 20000、分页 5 行/总数 20000；
- KV：写入 5000、读全命中、遍历、SST≥1；
- 只读护栏：写语义路径/自压测/非 http 均 400；
- 公网探针：可达或有明确原因；
- reset 清空。

结尾固定输出：

```
checks=76 failures=0
```

退出码：0 = 全过；1 = 有失败；2 = 服务未启动。

---

## 9. 实测数据（2026-12-04，WSL2 / g++ 13.3 / -O3）

| 项目 | 结果 |
|------|------|
| HTTP/1.1 P50 · 并发 1 keep-alive | 0.13 ms |
| HTTP/1.1 P50 · 并发 1 close | 0.33 ms |
| HTTP/1.1 P50 · 并发 100 keep-alive | 0.16 ms |
| HTTP/1.1 P50 · 并发 100 close | 4.24 ms |
| HTTP/2 平均（内存回环） | 0.007 ms（HTTP/1.1 Parser 对照 0.001 ms） |
| HTTP/2 头压缩收益 | 2.65x |
| epoll 唤醒 P50 | 约 1 µs（数据先到内核缓冲） |
| SQLite 1 万条 · 单事务 | 31.7 ms |
| SQLite 1 万条 · 逐条 | 543.1 ms（17.1x） |
| SQLite WAL | 4,132,392 B |
| KV 2 万键写入 / Flush | 26.0 ms / 10.9 ms |
| KV SSTable 段 | 3 |
| 公网 TCP 连接 | 50.6 ms |

> 以上是**示例**，不是性能承诺；不同机器、负载、磁盘会明显不同。

---

## 10. 数据落点与清理

| 路径 | 内容 |
|------|------|
| `demo/06-network-storage/data/demo06.db` | SQLite 主库（WAL 模式） |
| `demo/06-network-storage/data/demo06.db-wal` | WAL 文件 |
| `demo/06-network-storage/data/demo06.db-shm` | WAL 共享内存 |
| `demo/06-network-storage/data/demo06-kv/` | 自研 KV 的 WAL + SSTable |

清理（服务停止后）：

```bash
rm -rf demo/06-network-storage/data/demo06.db*
rm -rf demo/06-network-storage/data/demo06-kv
```

注意：KV 基准每次启动都会自己清空 `demo06-kv/`；SQLite 每次基准会
`DELETE FROM events` 再重写，所以正常使用不会无限增长。

---

## 11. 停止

前台运行：`Ctrl+C`（SIGINT）→ 打印 `[demo06] 已停止` 后退出。

后台运行：

```bash
pgrep -af 'demo06_netstorage'
kill <pid>          # 不要用 -9，先让它收尾
```

服务退出前会等待正在跑的基准线程最多 2 秒（它们看到 `g_stop` 会提前结束）。

---

## 12. 未做项 / 已知限制（如实列出）

1. **HTTP/3 未演示**：仓库里有 `include/go2cpp/network/http3/client.hpp`，但它
   依赖 picoquic（`GO2CPP_WITH_PICOQUIC` 默认 OFF），本构建没有启用；demo 不会
   假装支持。② 卡片展示的是 **HTTP/2**。
2. **公网 https GET 未做**：`8.148.80.173:30001` 是 TLS，基座 `http::Client`
   只有明文 `http://` 入口；⑥ 只做 TCP 连通性探针，不发送应用层字节。
3. **HTTP/2 对比是内存 Transport**：不含 TCP 握手/RTT；这是为了把
   「协议栈自身开销」单独量出来。真实 TCP 上的 HTTP/2 需要 TLS/ALPN，
   不在本 demo 范围。
4. **KV 没有独立的 `Compact()` 公共 API**（当前只有 `Flush()` 触发
   MemTable→SSTable 与内部自动 compaction）。⑤ 的「压缩」列展示的是
   `Stats.compactions` 与 `sstable_count`，没有伪造一个手动压缩接口。
5. **SQLite 的「逐条」是 NORMAL + WAL**：不是最坏情况（`synchronous=FULL`
   会更慢）。想要更极端的对比，可自行把 `storage_bench.cpp` 里的
   `SetSynchronous("NORMAL")` 改掉，再跑。
6. **`--port` 参数仅供排障**：UI 里端口徽标与 README 固定写 30306。

---

## 13. 排障

| 现象 | 排查 |
|------|------|
| 页面打不开 / 状态点红 | `curl -s localhost:30306/healthz`；看进程是否活着、30306 是否被占 |
| `ListenTCP(127.0.0.1:30306) 失败` | `ss -ltnp \| grep 30306`；停掉占用进程，或临时 `--port 30307` 排障 |
| 压测全失败 | 默认目标 30080 是否在跑：`curl -s localhost:30080/healthz`；也可把 URL 换成别的只读 `http://` 目标 |
| SQLite 报 `code=14`（CantOpen） | 当前目录不是仓库根，或 `data/` 不可写；确认从仓库根启动 |
| KV 报 `Open 返回 nullptr` | 目录权限/磁盘满/上一个进程还占着目录锁；停掉旧进程并清理 `data/demo06-kv` |
| `checks=… failures>0` | 脚本会逐条打印 `FAIL`，按失败项回到对应卡片的 API 手工 curl |
| 找不到 `.so` | 没设 `LD_LIBRARY_PATH`；主构建用 `.build-gmp`，独立构建用 `.build-demo06/go2cpp` |

---

## 14. 设计备注（为什么这样写）

- **每个 worker 独占一个 `http::Client`**：该类内部缓存一条空闲连接，
  不可跨线程共享；keep-alive 的收益也只有在「同一实例连续请求」时才成立。
- **HTTP/1.1 矩阵先铺满结果格再并行跑**：`net_cells` 只在启动时 `push_back`，
  之后只改内容，避免 handler 读到半重建的 vector。
- **耗时统计用 `steady_clock`**：不受系统时间跳变影响；日志时间戳才用
  `system_clock`。
- **存储基准不持锁做 IO**：`State().mu` 只在结果提交/单条样本时短暂持有，
  SQLite/KV 的耗时循环全在锁外。
- **UI 不重建 DOM**：500ms 刷新只改文本、宽度、表格 innerHTML；断网时保留
  上一次内容，只把状态点变红（不白屏）。
