# 并发隐患修复 · storage 批（H19）— 2026-12-03

- 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `a6be61bb`（H17 §3 的 21 行 A）。只修 bug，不加功能。
- 前置：`grep -rn '#include "go2cpp/concurrency' src/storage include/go2cpp/storage` 为空，且 concurrency 不依赖 storage → 依赖单向，允许引入 `go2cpp::sync::Mutex`。

## 根因
原实现只有一把 `std::mutex`，既保护句柄/错误值，又包住 `sqlite3_prepare_v2/step/close_v2`、SegLog `Append/Sync/Close` 等文件 IO。GMP 下持锁 G 在 IO 上 park 时，等待同一把锁的 G 在 `std::mutex` 上 OS 阻塞并占住 M；`Close/IsOpen` 也被长 IO 拖住。

## 修法
`std::mutex m_mutex` 降为**句柄锁**（只读写 `m_db`/`m_last_error`，无 IO）；新增 `go2cpp::sync::Mutex m_io` 作**独立 IO 锁**（串行化同一连接 SQLite 调用，受管 G 等待时 park）；锁序固定 `m_io -> m_mutex`，`Close` 在 `m_io` 内摘 `m_db`、锁外 `close_v2`（失败恢复句柄）。

## 逐处 before / after
**`src/storage/db.cpp`（11 处）**
| H17 行 | 函数 | before | after |
|---|---|---|---|
| 614 | `Close` | `m_mutex` 内 `sqlite3_close_v2` | `m_io` 内摘句柄 + `close_v2`；`m_mutex` 两次短临界区 |
| 702 | `ExecImpl` | 一把锁包 prepare/bind/step/finalize | `m_io` 串行 IO，`LoadHandle` 短锁取句柄，错误 `StoreError` 短锁落盘 |
| 789 | `QueryImpl` | 同上（prepare+bind） | 同上；日志改打印本次 `Error`（原打印上一次值） |
| 825 | `Prepare` | 锁内 `sqlite3_prepare_v2` | `m_io` 内 prepare，`m_mutex` 只取句柄 |
| 873/918/965、999/1026/1075/1089 | `Begin/Commit/Rollback`、`Set*` 四 PRAGMA | 锁内 `sqlite3_exec`/IO | `m_io` 内 exec，`m_mutex` 只取句柄/存错误 |

另 `InTransaction/LastInsertRowId/Changes`（H17 未标）从 `m_mutex` 改走 `m_io`，保持原串行语义。

**`src/storage/leveldb_kv.cpp`（4 处，复核后不改）**：249 `LoadDb` 锁内仅 `shared_ptr` 拷贝；344 `Open` 锁内仅赋值；556 `Close` 锁内仅 move；560 `cache/filter_policy.reset()` 为内存释放。真 IO 点 `leveldb::DB::Open`（331）与 `closing.reset()`（558）已在锁外（既有 P1-d 修复）→ H17 按「锁行」误判，真 IO 0 处。

**`src/storage/queue.cpp`（6 处）**：120/125 `Close`、146 `Append`、169 `Append(sync_on_append)`、284 `RefillLocked`、523 `Flush`——`log_mu_` 由 `std::mutex` 换 `go2cpp::sync::Mutex`，`lock_guard` 换模板；仍串行 SegLog 写端，等待者 park。`state.mu -> log_mu_` 嵌套保留（不再钉死 M）。

## 构建 / 测试（可复跑）
- `cmake --build .build-gmp --target douyin -j8` → 0 error / 0 warning；`--target go2cpp_kv` → 0 error；`.build-h19`（`-DGO2CPP_WITH_SQLITE=ON -DGO2CPP_STORAGE_TESTS=ON`）的 `go2cpp_storage`/`go2cpp_storage_db_test` 0 error。
- `./go2cpp_storage_db_test` → `PASS (0 failures)`（8 项，含 `concurrency-wal ok (96 ms, 4 写 × 25000 + 2 读)`）；`queue_test`（直编链 `libgo2cpp_kv.so`）→ `PASS: 59209 checks, 0 failures`。
- 抽压 `/tmp/h19_stress`（100 线程 × 100 ops 读写混合，单 DB）：3 轮 `2312/2265/2233 ms`，`errors=0`，无超时。
- `verify_concurrency_safety.py --skip-soak` → `checks=9 failures=0`（A 100 并发 102ms p99=54.7ms；B 慢 DB healthz max=4.1ms）；`verify_live_concurrency.py` → `checks=28 failures=0`。

## 变异（红/绿）
- 变异：`QueryImpl` 改回「句柄锁包住 SQL 执行」（先 `m_mutex` 再 `m_io`），与其余函数 `m_io -> m_mutex` 形成 ABBA。
- 红：`timeout 90 /tmp/h19_stress` → `TIMEOUT: 60s 未完成（死锁/卡死）`；还原（`cp /tmp/db.cpp.h19.bak` + 重编）→ 3 轮 `errors=0`（2312/2265/2233 ms）。

## 风险与边界
- `db.hpp` 新增 `#include "go2cpp/sync.hpp"` 与 `m_io`：storage 单向依赖 concurrency，无环；构建声明补 3 处（`Go2CppStorage.cmake`/`Go2CppKv.cmake` 的 `if (TARGET go2cpp_sync)`、`douyin/CMakeLists.txt` 兜底）。
- `leveldb_kv.cpp` 未改故未编译验证（无 leveldb 头、`GO2CPP_WITH_LEVELDB=OFF`）；`seglog.cpp` 未改，串行化仍由 `log_mu_` 保证。
