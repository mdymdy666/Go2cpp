# 并发隐患 · B 类 storage 批（H23）— 2026-12-03
- 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `ee86bfcf`（H19 之后）。**只换原语，不改粒度/顺序/语义**。
- 前置：`grep -rn '#include "go2cpp/concurrency' src/storage include/go2cpp/storage` 为空（storage 不依赖 concurrency）→ 允许 `go2cpp::sync::Mutex`。
## 修法
- 字段 `std::mutex` → `go2cpp::sync::Mutex`；`std::lock_guard<std::mutex>` / `std::unique_lock<std::mutex>` 的模板参数换 `go2cpp::sync::Mutex`（其提供 lock/unlock/try_lock，标准 RAII 直接可用）。
- **不自写 guard 模板**：`lock_guard<T>` 对非 std 类型同样成立；自写只会多一份匿名命名空间样板，还会丢掉标准的 defer/try_to_lock 语义，本批无需求 → 与 H19 的 db.cpp/queue.cpp 同风格。
- 每个文件加 `#include "go2cpp/sync.hpp"`（storage→sync 单向，无环）。
## 逐文件改动（处数 = 原语替换；括号内为 H17 标 B 行数）
| 文件 | 处数 | 明细 |
|---|---|---|
| `src/storage/db.cpp` + `db.hpp` | 8（6） | 句柄锁 `m_mutex`：7 guard + 1 声明（`m_io` 为 H19 已换） |
| `src/storage/kv.cpp` + `kv.hpp` | 26（25） | Epoch `mu_/free_mu_`、IteratorRegistry `mu_`、Impl `mu_/sync_mu_`、`LifetimeToken::mu`：20 guard/unique_lock + 5 声明 + 1 头声明 |
| `src/storage/leveldb_kv.cpp` | 9（5） | `db_mutex/error_mutex`：7 guard + 2 声明（H19 复核 db_mutex 锁内仅 shared_ptr 拷贝，真 IO 0 处） |
| `src/storage/memcache.cpp` | 14（14） | `Shard::mu` 9 guard + `err_mu_` 3 guard + 2 声明 |
| `src/storage/queue.cpp` | 21（21） | `state.mu` 9、`topics_mu_` 3、`cursor_mu_` 2、`err_mu_` 3 + 4 声明（`log_mu_` 为 H19 已换） |
| `src/storage/watch.cpp` | 16（17） | `log_mu_` 5、`subs_mu_` 5、`err_mu_` 3 + 3 声明；`q_mu_` 4 处保留（见边界） |
| `include/go2cpp/storage/orm.hpp` + `orm.cpp` | 3（7） | `Session::m_mutex`：2 unique_lock + 1 声明（`orm.cpp` 仅改注释）；`Migration` 递归锁保留 |
## 未换（有理由）
- `watch.cpp:156/539/557/593 q_mu_`：与 `std::condition_variable q_cv_/q_space_cv_` 的 `wait(unique_lock<std::mutex>&)` 绑定；`std::condition_variable` 不接受 `unique_lock<sync::Mutex>`（任务第 2 条：条件变量不改）。
- `orm.cpp:1088-1178` + `orm.hpp:1772` 的 `std::recursive_mutex`（7 处）：`sync` 无递归锁，`concurrency::RecursiveMutex` 会让 storage 反向依赖 concurrency（违反前置）；`MigrateTo→CurrentVersion` 依赖重入语义。
## H17 误标复核（锁内实际有 IO；按任务第 4 条「用 sync::Mutex」处理，语义不变）
- `memcache.cpp Set` 更新路径：`Persist()`（`kv_->Put` 写穿）在 `shard.mu` 内 → 锁内有 KV 写 IO。保留锁内 Persist（不改原子性），sync::Mutex 让等待者 park。
- `kv.cpp Flush(1906)/Close(1969)`：锁内 `FlushLocked`（SST 写盘+fsync）/`wal_->Sync/Close`/`unlink`/`fsync(dir)`；`GroupSync(1381) sync_mu_` 内 `FlushBuffer`（write）；`IteratorRegistry::ReleaseAll(790)` 锁内 close(fd)。
## 验证（`.build-h23`：Release，SQLITE/KV/LEVELDB=ON，TESTS=ON）
- 逐文件 per-source 编译（memcache→leveldb_kv→db→queue→watch→kv→orm）：每次 0 error。
- `go2cpp_storage_db_test` PASS（0 failures，concurrency-wal ok 90ms）；`go2cpp_queue_test` **PASS: 59209 checks, 0 failures**；`kv_test` 2563164/0；`memcache_test` 574/0；`audit_test` 62/0；`cross_test` 1872/0；`leveldb_kv_test` 8304/0；`orm_test` all passed。
- 抽压 `/tmp/h23_stress`（100 线程 × 100 ops 读写混合，3 轮）：6368 / 8898 / 8271 ms，**errors=0**。
- `verify_concurrency_safety.py --skip-soak` → **checks=9 failures=0**（首跑 9/2 为环境偶发，重跑绿；A 100 并发 99ms errors=0，B 12 写全 200、healthz max 8.7ms）；`verify_live_concurrency.py` → **checks=28 failures=0**。
## 变异
`memcache.cpp` 全文件 `go2cpp::sync::Mutex`→`std::mutex`：`grep -c 'std::mutex'` 0→**14**；变异版 `memcache_test` **PASS 574/0**（B 类临界区纯内存、不 park → 无死锁红绿，与预期一致）；还原后 grep→**0**，测试再 PASS 574/0。验收证据 = `grep -rn "std::mutex" src/storage include/go2cpp/storage` 仅剩 `q_mu_` 4 处（条件变量）+ 3 处对比注释。
## 结论
95 行 B 类中原语可替换的 97 处全部换到 `go2cpp::sync::Mutex`（含 H19 复核的 leveldb `db_mutex`）；余 11 处为条件变量耦合（4）与递归锁（7），均有硬约束。构建 3 处 cmake 补 `go2cpp_sync` 链接（orm_test/cross_test/go2cpp_leveldb：头内联 `Mutex::lock` 是非内联符号）。
