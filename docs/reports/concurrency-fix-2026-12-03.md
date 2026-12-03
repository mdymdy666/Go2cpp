# A 类并发原语修复（线 2 / H16）— 2026-12-03

- 范围：`feat/isolated`；起点 `0b98e3ff`（父的连接池提交 `60a3928f` 在基线内）；修复 commit `5162d75a`，脚本 commit `a6be61bb`。
- 原理：GMP 每个连接是受管 G，`std::mutex` 的等待者是 OS 线程（M）。持锁 G 若在 handler 内因 hook park，等待者仍把 M 钉死；P 个 M 被占满后调度器无 M 可派（连 accept/healthz 都停）→ 死锁。`std::condition_variable::wait` 更是直接阻塞 M。基座 `go2cpp::sync::Mutex/ConditionVariable` 让 G 等待时 park、普通线程仍原生阻塞。
- 不在本线：`main.cpp:300`（H13 独占）、`store/database_pool.{h,cpp}`（父 `60a3928f`）。

## 逐处 before / after

| 位置 | before | after |
|---|---|---|
| `gmp_http_server.cpp:271` | G 持 `GlobalDbMutex`(std::mutex) 跑整个 handler | `Impl::write_mutex`(sync::Mutex)；锁只包 `router.Dispatch`，静态文件/404 在锁外 |
| `gmp_http_server.cpp:307/319/335/538` | 连接表 `std::mutex` 短锁 | `sync::Mutex`（Impl 成员，未动头文件） |
| `gmp_http_server.cpp:556` | `std::condition_variable::wait_for` 等 active==0 | 5s 上限轮询读同一把锁保护的计数（关闭阶段 CV 重锁会抛） |
| `bento_adapter.cpp:157` | `GlobalDbMutex`(std::mutex) 包 Dispatch | `Serve` 内 `sync::Mutex` 传引用，锁只包 Dispatch |
| `dao_social.cpp:917/2056/2811` | std::mutex 持锁 CREATE TABLE/索引 | `sync::Mutex`（懒建表需改 main/dao.cpp，二者只读，故选换锁） |
| `dao_social.cpp:2415` | std::mutex 持锁节流 + UPDATE/DELETE | `sync::Mutex` |
| `web_server_full/logger.cpp:118` | std::mutex 内 cout/flush | `sync::Mutex` |

## 为什么不会死锁

- 等待方：`sync::Mutex::Lock` 在受管 G 上 park 并释放 M，`Unlock` 直接唤醒等待 G；不再有「M 被 pthread 等待占死」。
- 持锁方：即使持锁 G 在 handler 内 park（上传/日志/静态文件），它占用的是「锁」而非「M」；其他 G 照常跑，hook 的 IO 完成由 IOManager 唤醒，不依赖其他 G。
- 变异对照：写锁回退 `std::mutex` 后，12 并发写 + 1.5s 慢 DB 注入时 healthz 探针被拖到 5004ms（M 耗尽）；正常实现同场景 healthz max 3.0ms。

## 既有问题（非本线引入，已记录）

- 慢写超过 SQLite `busy_timeout(5000)` 时，写请求会被基座「sqlite busy + hook park」挂住（不是 500，是一直不回）。**旧版 `std::mutex` 二进制同样复现**：1 写 + 外部锁 6s → 8s 无响应、事后写也卡；4 写 + 1.8s 两次跑一次成功一次卡。属 hook/sqlite busy 的独立问题，不在 A 类锁修复范围；验收脚本 B 只断言「调度器存活」，并打印该提示。

## 验证（WSL2，`5162d75a`+`a6be61bb`）

- `python3 scripts/verify_gmp.py` → `checks=19 failures=0`（P99 64.6ms vs 30080 61.7ms，ratio 1.05；线程 12）
- `python3 scripts/verify_concurrency_safety.py --skip-soak` → `checks=9 failures=0`（A：100 并发 max 62ms；B：healthz max 3.0ms / 564 样本 / 12 线程）
- 变异：`SAFETY_BIN=<std::mutex 变异二进制>` 同命令 → `checks=9 failures=4`（B1 healthz 5004ms、B5/D1 2s 超时）；还原后 `9/0`
- 10 分钟 soak（`--soak-seconds 600`）→ `checks=12 failures=0`（1,172,841 请求，p50 3.7ms / p99 7.1ms / max 35.2ms，超时 0、错误 0，线程 12）
- `python3 user/modules/app/douyin/scripts/verify_live_concurrency.py` → `checks=28 failures=0`
- `python3 user/modules/app/douyin/scripts/verify_h10.py` → `checks=31 failures=0`（p204 基线同脚本 `31/1`）

## 风险 / 回滚

- GMP 写路径不再与转码线程共用 `GlobalDbMutex`：转码 completion 用独立 sqlite 连接（main.cpp `queue_dao`），跨连接由 WAL + busy_timeout 串行；主连接只被 HTTP handler 使用。
- soak 后 RSS 由 17MB 涨到 2.7GB（600s / 117 万请求）；A/B 阶段稳定，非本次锁改动引入，建议另开线排查内存增长。
- 回滚：`git revert 5162d75a a6be61bb` + 本报告 commit。
- 未做：`database_pool`（父已改）；`main.cpp:300`（H13）。
