# 并发原语审计（线 2 / H14）— 2026-12-03

- 范围：`user/**` 业务与示例（重点 `modules/app/douyin`）；不含 `src/**`、`include/**`、`mcp/**`。基线 `feat/isolated` @ `d0935e2f`；工作区含他人 `douyin/main.cpp` 未提交改动，行号取 17:20 最新树。
- 口径：`grep -rEn 'std::X([^_a-zA-Z0-9]|$)' user` 剔除整行注释；`276` 个唯一 `file:line`、`365` 次 token 出现；同行多 token 各计一次，A/B/C 按 `file:line` 判定。

## 1. 汇总

| 原语 | 文件数 | 出现次数 | A | B | C |
|---|---|---|---|---|---|
| `std::mutex` | 31 | 120 | 17 | 58 | 45 |
| `std::condition_variable` | 5 | 6 | 1 | 3 | 2 |
| `std::lock_guard` | 21 | 76 | 6 | 48 | 22 |
| `std::unique_lock` | 8 | 14 | 2 | 1 | 11 |
| `std::thread` | 21 | 43 | 0 | 0 | 43 |
| `std::atomic` | 40 | 106 | 0 | 0 | 106 |
| **合计** | — | **365** | **26** | **110** | **229** |

A 列 26 为 token 行，物理使用点 **8 处**（另 10 行为锁对象定义）；`recursive_mutex/timed_mutex/condition_variable_any/scoped_lock/jthread/async/future/promise` 全为 0。
## 2. A 类明细（8 处，全列）

| file:line | 原语 | 上下文（函数） | 风险说明 | 建议替换 |
|---|---|---|---|---|
| `douyin/server/gmp_http_server.cpp:271` | unique_lock | `GmpHttpServer::Impl::HandleRequest` | 默认 GMP 路径在受管 G 内先锁 `GlobalDbMutex`，再跑 `router.Dispatch`（完整 handler：SQLite、上传落盘、日志 flush）；临界区内任一 hook park 即持锁 park，其他写 G 阻塞在 `std::mutex` 的 OS 等待上，调度器救不回 → 死锁 | `sync::Mutex` + 锁收窄到 DB 写事务 |
| `douyin/store/database_pool.cpp:14` | unique_lock+cv | `DatabasePool::Acquire` | 池空时 `cv.wait` 直接阻塞当前 M（不是 park），该 M 上其他 G 全停；并发 GET 超池大小即成串行闸门 | `sync::ConditionVariable::Wait`（等待 G park） |
| `douyin/main.cpp:300` | lock_guard | transcode `Completion` lambda | 转码 worker（native）持 `GlobalDbMutex`，`sleep_for(50..250ms)` 仍在锁内；GMP 写请求 G 在同一锁上等 → M 阻塞，与第 1 处构成跨线程锁链 | 锁只包 DB，退避移锁外；或 `sync::Mutex` |
| `douyin/store/dao_social.cpp:917` | lock_guard | `Dao::EnsureSocialSchema` | 首次请求持锁跑多条 `CREATE TABLE`/索引 + `EnsureReportsTargetTypes`（sqlite IO/可能 fsync）；并发首请求 G 全阻塞 | `sync::Mutex`，或启动期建表去掉懒建 |
| `douyin/store/dao_social.cpp:2056` | lock_guard | `Dao::EnsureEngageSchema` | 同上，持锁建 watch_history/watch_later/comment_likes 三表 | 同上 |
| `douyin/store/dao_social.cpp:2415` | lock_guard | `Dao::SweepStaleLiveSessions` | **GET 读路径**每次调用（2516/2714/2753），持锁做 1s 节流 + UPDATE/DELETE；读 G 阻塞在写锁上 | `sync::Mutex`，或移到后台 G |
| `douyin/store/dao_social.cpp:2811` | lock_guard | `Dao::EnsureLiveHideSchema` | 评论列表路径持锁 `CREATE TABLE`/索引 | 启动期建表 |
| `web_server_full/logger.cpp:118` | lock_guard | `app::LogMessage` | G 可经 `SseHub::TickLoop→Publish→LogWarn` 进入；锁内 `cout<<flush` + 文件 flush，`write` 是 `HookOp::kWrite`（`hook.hpp:189`，注释称会「白 park 一次」）→ 持锁 park | 异步日志队列；锁只入队 |
## 3. B 类前 20（G 内短锁，当前纯内存；临界区一旦加 IO 即升级 A）

| file:line | 原语 | 函数 | 备注 |
|---|---|---|---|
| `douyin/server/bento_adapter.cpp:157` | unique_lock | `HandleRequest` | native worker 持 GlobalDbMutex 跑 Dispatch，风险高于普通 B |
| `douyin/server/gmp_http_server.cpp:307` | lock_guard | `AcceptLoop` | 连接表短锁 |
| `douyin/server/gmp_http_server.cpp:319` | lock_guard | `AcceptLoop` | catch 清理 |
| `douyin/server/gmp_http_server.cpp:335` | lock_guard | `RunConnection` | 摘连接 |
| `douyin/server/auth.cpp:61` | lock_guard | `IssueToken` | token epoch map |
| `douyin/server/auth.cpp:110` | lock_guard | `VerifyToken` | 吊销/epoch 查表 |
| `douyin/server/auth.cpp:124` | lock_guard | `RevokeUserTokens` | epoch 自增 |
| `douyin/server/auth.cpp:134` | lock_guard | `RevokeToken` | 吊销表写入 |
| `douyin/server/auth.cpp:172` | lock_guard | `Allow` | 限流桶 |
| `douyin/server/auth.cpp:192` | lock_guard | `RecordLoginFailure` | 失败计数 |
| `douyin/server/auth.cpp:204` | lock_guard | `IsLocked` | 锁定查表 |
| `douyin/server/auth.cpp:219` | lock_guard | `ResetLoginFailures` | 删除记录 |
| `douyin/server/router.h:39` | lock_guard | `Router::Dispatch` | 锁内拷贝 handler，锁外调用 |
| `web_server_full/router.cpp:80` | lock_guard | `Router::Match` | 锁内匹配 + 拷贝 handler |
| `web_server_full/sse_hub.cpp:76` | lock_guard | `SseHub::Publish` | 锁内拷贝队列指针，发送在锁外 |
| `web_server_full/sse_hub.cpp:98` | lock_guard | `SseHub::Serve` | 订阅表增删 |
| `douyin/media/transcode_queue.cpp:77` | lock_guard | `TranscodeQueue::Submit` | 纯内存入队/幂等表 |
| `douyin/media/transcode_queue.cpp:273` | lock_guard | `TranscodeQueue::Get` | 任务快照拷贝 |
| `douyin/store/database_pool.cpp:24` | lock_guard | `DatabasePool::Return` | 归还连接，短锁 |
| `chat_server_simple/main.cpp:169` | lock_guard | `Chat`（PeerHub 回调） | 昵称表读取 |
## 4. 结论

- A 类 **8 处**：`GlobalDbMutex` 2 处（271、300）+ 连接池 1 + schema/清理 4 + 日志 1；B 类 110 个 token 行集中于 auth/router/sse/chat 纯内存锁。
- 最危险与顺序：① `gmp:271`（默认路径持锁跑整个 handler）② `database_pool:14`（G 内 cv.wait 挂死 M）③ `main:300`（持锁 sleep 与 G 争锁）④ `dao_social:2415`（GET 高频持锁 UPDATE）⑤ `dao_social:917`（并发首请求建表）；修复按 ①→②→③→④⑤→logger→B 类批量。根因：`std::mutex` 的等待者是不可被 park 的 OS 线程，G 持锁 park 后锁永不释放。
## 5. 基座替代原语（读真实头文件确认）

| std::X | go2cpp::Y | 头文件:行 |
|---|---|---|
| `std::mutex` | `go2cpp::sync::Mutex`（Lock/Unlock/TryLock，G 等待时 park） | `include/go2cpp/sync.hpp:294` |
| `std::condition_variable` | `go2cpp::sync::ConditionVariable`（Wait/WaitFor/Notify） | `include/go2cpp/sync.hpp:449` |
| `std::recursive_mutex` | `go2cpp::concurrency::RecursiveMutex` | `include/go2cpp/concurrency/recursive_mutex.hpp:90` |
| `std::timed_mutex` | `go2cpp::concurrency::TimedMutex`（LockFor） | `include/go2cpp/concurrency/timed_mutex.hpp:59` |
| `std::thread` | `go2cpp::Scheduler::spawn` / `go` | `include/go2cpp/concurrency/scheduler/scheduler.hpp:1155/1177` |
| `std::future`/`std::promise` | `go2cpp::concurrency::Future` / `Promise` | `include/go2cpp/concurrency/future.hpp:1107/989` |
| `std::lock_guard`/`std::unique_lock` | 无同名 guard：`Mutex::Lock/Unlock` + RAII；CV 用 `Wait(Mutex&)` 免 unique_lock | `include/go2cpp/sync.hpp:294/449` |
