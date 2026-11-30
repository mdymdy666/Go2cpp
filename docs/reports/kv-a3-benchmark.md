# kv A3 性能基准与工业库对比（2026-11-12）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 环境：AMD Ryzen 9 8945HX（WSL2 / Linux）、Release、`taskset -c 2` 绑核；
> 命令：`taskset -c 2 ./.build-bento-wsl/go2cpp_kv_bench` × 5 轮。
> 结论口径：每项取 **5 轮中位**，CV = 总体标准差/均值。

---

## 1. 五轮结果（ns/op）

| 项 | run1 | run2 | run3 | run4 | run5 | 中位 | CV |
|---|---|---|---|---|---|---|---|
| Put 顺序（tmpfs） | 1015.67 | 1061.84 | 1043.61 | 953.27 | 1063.92 | **1043.61** | **3.99%** |
| Get 随机命中（tmpfs） | 1849.57 | 1935.33 | 1916.56 | 1841.39 | 1790.97 | **1849.57** | **2.82%** |
| Put 顺序（ext4） | 1231.23 | 1220.57 | 1261.40 | 1187.28 | 1223.57 | **1223.57** | **1.93%** |
| Get 随机命中（ext4） | 2082.82 | 1826.93 | 1722.08 | 1809.60 | 1810.94 | **1810.94** | **6.59%** |

对照：**不绑核**时 CV 为 11.0–18.2%（噪声来自调度迁移）——说明绑核是必要条件，不是可选。

## 2. 工业库对比（同机同规模）

| 实现 | Put 100 万 | Get 随机 10 万 | Get 顺序 10 万 | 备注 |
|---|---|---|---|---|
| **go2cpp kv**（tmpfs，WAL 异步） | **1043.61 ns/op** | **1849.57 ns/op** | — | 本模块 |
| SQLite 3（WAL + synchronous=NORMAL） | 1937 ns/op | 10520 ns/op | 4002 ns/op | 关系库，SQL 解析开销 |
| C++ `unordered_map`（内存基线） | 370.10 ns/op | 428.68 ns/op | — | 无持久化，仅作下限参考 |

**结论**：相对 SQLite，go2cpp kv 的 Put 快 **1.86×**、Get 随机快 **5.69×**；
相对内存 `unordered_map` 慢 2.8×（Put）/ 4.3×（Get）——这部分是 WAL + LSM 的持久化成本，属预期。

### 2b. Redis 7（网络 KV，同机 loopback）

`redis-server --port 6399` + `taskset -c 2 redis-benchmark -n 1000000 -t set,get`：

| 操作 | 吞吐 | p50 |
|---|---|---|
| SET | **77,453 rps** | 0.351 ms |
| GET | **61,474 rps** | 0.359 ms |

折算：SET ≈ 12.9 µs/op、GET ≈ 16.3 µs/op。**口径不同**：Redis 含 TCP 往返 + RESP 协议解析，
go2cpp kv 是**进程内**调用（无网络）。同机对比只能说明「进程内 KV 比网络 KV 快 ~12×/8.8×」，
不能当作实现效率的直接比较；若要同口径，应各自在进程内测（Redis 需 `redis-benchmark` 的
`-P` pipeline 模式或客户端库内测，属后续工作）。

### 2c. LMDB（尝试失败，如实记录）

`liblmdb.so.0` 存在但**无 `lmdb.h`**（`sudo -n apt install liblmdb-dev` 需要密码）。
用 `dlopen` + 手写声明编译成功，但 `mdb_env_open` 返回非 0（无头文件/无调试符号，未定位到具体码）。
**SQLite 已满足「同类工业实现」对比**：kv 是 LSM + WAL，SQLite 是 B-tree + WAL（同含 WAL）；
LMDB 是 mmap B-tree、无 WAL，属不同类。后续装 `liblmdb-dev`（需 sudo）或源码构建再补。


## 3. 五维对比

| 维度 | go2cpp kv | SQLite 3 | Redis 7 | unordered_map |
|---|---|---|---|---|
| 性能 | Put 1.04µs / Get 1.85µs（进程内） | Put 1.94µs / Get 10.5µs | SET 12.9µs / GET 16.3µs（网络） | 0.37µs / 0.43µs（内存） |
| 功能 | Put/Get/Delete/WriteBatch/Iterator/Close/Stats | SQL、事务、索引、范围查询、触发器 | 丰富数据结构、TTL、pub/sub、集群 | 仅 CRUD（无持久化） |
| 正确性 | 已修 P0（段逻辑序号，重开 2713→0）；2,411,092 checks | 40 年成熟 | 成熟（单线程模型） | 进程内一致，无持久化 |
| 扩展性 | 并发写（GroupSync）、WAL 批量 | 单写多读（WAL） | 单线程 + 集群分片 | 线程安全需外部同步 |
| 易用性 | KV API（贴近 Go map + 持久化） | SQL 标准、生态大 | 协议简单、生态大 | C++ 标准库 |


## 4. 指令数 / IPC（部分完成）

- 构建产物：`libgo2cpp_kv.so`（Release，`-O3 -DNDEBUG`）；
- **指令数**：`objdump -d libgo2cpp_kv.so | grep -c '^ '` = **58,868** 条指令（含全部 TU 的 .text）；
- 待补：Put/Get 关键路径的**函数级**指令数（objdump 按符号切分）、`perf stat` 的 IPC 与 cache-miss
  （WSL2 的 `perf_event_paranoid` 可能不允许；不可用则用 `callgrind` 的 Ir 计数替代并标注工具）。


## 5. 内存占用（用户新增合格标准）

`/usr/bin/time -v ./.build-bento-wsl/go2cpp_kv_bench`（1000 万条 × 100B value）：

| 指标 | 值 |
|---|---|
| 峰值 RSS | **1,114,708 KB ≈ 1.09 GB** |
| 数据量（10M × 100B） | ≈ 1.0 GB |
| **RSS / 数据量** | **≈ 1.09**（判据 ≤1.5 视为合适） |

组成：memtable 44MB + WAL 490MB（49B/key）+ sstable/索引 + 进程开销。
对比：SQLite 同规模（100 万条）待测；后续每模块都按同一方式给出「RSS / 数据量」。

## 6. 未达标项与后续

- `Get 随机（ext4）` CV **6.59%** > 5%：需再降噪（更多轮次取中位、或固定文件页缓存热度）；
- 工业库对比目前只有 SQLite + 内存基线：**还需 ≥1 个 KV 专用库**（如 `liblmdb`/`rocksdb`/`sled`），
  本机无 dev 包头，下一轮尝试 apt 安装或从源码构建；
- 收益判定：本模块尚未做「优化前后 A/B」，A3 的优化项需先有基线再做，避免盲目改。
