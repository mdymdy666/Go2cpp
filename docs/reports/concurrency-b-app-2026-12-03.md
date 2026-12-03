# B 类 app 剩余批（H28）—— `std::mutex`/`shared_mutex` → `go2cpp::sync`

- 基线：`feat/isolated` @ `3cfa9ec5`（开工 HEAD 一致；工作区仅 user/ 既有脏文件，未触碰）。
- 范围：H17 报告 §4 的 `src/app/` 剩余 B 类 17 行（connection 5 + gateway 12）。
- 口径：只换基座原语，锁粒度/顺序/临界区不变；`std::thread`/`std::atomic`/`std::condition_variable` 全保留。

## 逐文件改动（3 文件，+54/−17）
| 文件 | 改动 | 行 |
|---|---|---|
| `src/app/connection.cpp` | 5 处事件队列 `lock_guard` → `lock_guard<go2cpp::sync::Mutex>` | +5/−5 |
| `include/go2cpp/app/connection.hpp` | `m_event_mutex` 换类型；+`go2cpp/sync.hpp`；cv 用途注明 | +3/−2 |
| `src/app/gateway.cpp` | `routes_mutex` → `sync::RWMutex` + 2 个 RAII 守卫（4 写/4 读） | +46/−10 |

## 核心判断
- connection 的 A 段（H21，`m_io_mutex` 23 行）与 B 段（`m_event_mutex` 5 行）按「锁内有无 park/IO 点」区分：A 段锁内含 `ITransport::Read/WriteAll`（socket→hook park），H21 改成 IO owner 锁外读写、锁内只入队；B 段锁内只有 `deque` 增删，`notify_all` 在锁外，无任何 IO。
- `m_event_cv` 只 `notify_all`、无 `wait`（`connection.cpp:285,399`），故 `m_event_mutex` 可换；gateway `queue_mutex` 与 `queue_cv.wait(unique_lock<std::mutex>&)` 绑定（`WorkerLoop` 为 native 线程），保留。
- `routes_mutex` 原为 `std::shared_mutex`（读多写少），用 `sync::RWMutex` 而非 `sync::Mutex`，读共享语义不变；本地 RAII 守卫覆盖 `Match()` 内 4 处提前 return。

## 复核（B→A）
- 8 个 routes 读/写锁体逐个体检：索引查表、`resolver`/`middlewares`/upstream 文本拷贝，无 socket/文件 IO；**B→A 0 处**。

## 验收（HEAD `3cfa9ec5` + 本轮未提交改动）
- `cmake --build .build-h21-app --target go2cpp_app app_test_connection app_test_a2 app_test_gateway -j8` → 0 error 0 warning（两 TU 重编 `grep -ci warning` = 0）。
- `app_test_connection` → `checks=208 failures=0`；`app_test_a2` → `checks=214597 failures=0`；`app_test_gateway` → `checks=85 failures=0`。
- `cmake --build .build-gmp --target douyin -j8` → `Built target douyin`（0 error）。
- `tests/app/h21_stress.cpp`（50 发送线程 + 单 IO owner）→ `PASS`：`kv_completed=2000/2000`、`end_streams=50/50`、`seq_bad=0`、`protocol_errors=0`。
- `python3 scripts/verify_concurrency_safety.py --skip-soak` → `checks=9 failures=0`。
- `U26_BIN=.build-gmp/user/modules/app/douyin/douyin python3 user/modules/app/douyin/scripts/verify_live_concurrency.py` → `checks=28 failures=0`（U26_PORT=30097，未触碰 30080）。

## 未换项（4 行，H17 均记 B）
- `gateway.cpp:1372,1403,1572,1968` 的 `queue_mutex`：与 `condition_variable::wait(std::unique_lock<std::mutex>&)` 绑定，按规则保留并在成员处注明；换 `sync::ConditionVariable` 属换运行时耦合，超出本轮。

## 变异
- `connection.cpp:279` 回退 `std::lock_guard<std::mutex>`：grep `lock_guard<std::mutex> lock(m_event_mutex)` 0→1；编译报 `no known conversion from 'go2cpp::sync::Mutex' to 'std::mutex&'`（红）。恢复后 1→0、0 error、`app_test_connection` 复跑 `208/0`（绿）。
- 终态 grep：`src/app/connection.{cpp,hpp}` 的 `std::mutex` 命中 **0**；`gateway.cpp` 的 `std::shared_mutex` 命中 **0**（`std::mutex` 仅剩 4 处 cv 绑定 guard + 成员 + 注明注释）。

## 风险 / 未做
- `sync::RWMutex` 无竞争路径为单次原子读改写，写者优先语义来自 RWMutex 实现；app 已按 H21 结论不在 routes 锁内做 IO。
- 未跑 `.build-gmp` 全量 ctest（其 `GO2CPP_WITH_APP=OFF` 不含 app 库；app 测试全部在 `.build-h21-app`）。
- 回滚：单 commit，`git revert` 即回 std 原语。
