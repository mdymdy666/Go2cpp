# 并发隐患修复：app/connection（H21）— 2026-12-03

- 基线：`feat/isolated` @ `e65b4c0e`（含 `249eae53` 后全部提交）；H17 审计 A 类本文件 23 行。
- 只改：`src/app/connection.cpp`、`include/go2cpp/app/connection.hpp`（必要声明）、`tests/app/app_test_a2.cpp`（父 agent 授权的时序断言）。
## 1. 根因
`m_io_mutex`（`std::recursive_mutex`）把「纯内存流表/统计」与 `ITransport::Read/WriteAll` 放进同一临界区：IO owner 锁内 Read/写 socket（hook park），任意线程的 Send*/Ping/Acknowledge/stats 抢同一把锁；`std::mutex` 等待者是 OS 线程、不 park → 持锁 G park 时等待者钉死 M。旧发送 API「锁内直接 WriteFrame」= 任意线程持锁做 socket IO。
## 2. IO owner
`Step()`/`ReadEvent()` 的调用线程/Fiber（`docs/modules/app-framework.md:229`；`m_stepping` 拒绝并发 Step）。它是唯一允许 `ITransport::Read/WriteAll` 的角色；其它线程只入队。
## 3. 修法
- `QueueFrame(Frame)`：锁内只检查 + push 到 FIFO `m_control_queue`，零 IO、不 park；
- `DrainTxQueue()`：IO owner 在 `Step` 内**锁外**写 preface + 队列帧（FIFO），写失败再短暂拿锁 `FailConnection`；
- `Step` 重排：锁内状态机/帧处理（纯内存）→ 锁外写 → 锁外 `Read` → 锁内处理/`FlushLocked`（只入队）→ 锁外写；握手 preface 在阻塞 Read 前写出，避免互等；
- `Start` 只登记 preface + SETTINGS 入队；`FlushLocked`/`EmitWindowUpdates`/`SendPendingPingLocked`/各发送 API 全部改为入队；懒启动不再锁内写 socket；
- 帧序：单一 FIFO，入队顺序 = 写出顺序；`stats/ready/goaway_received/Set*/Acknowledge` 保留短锁（锁内无 IO）。
## 4. 逐处 before/after（23 行）
| 行号 | before | after |
|---|---|---|
| 219,232,237,243,248,1844 | 锁内纯内存，但等待者被 IO 钉住 | 保留短锁（锁内无 park 点） |
| 450 Start | 锁内 `WriteAll(preface)` + 写 SETTINGS | 只登记/入队，IO owner 锁外写 |
| 480 Step | 全程持锁：锁内 `Read` + Flush→`WriteAll` | 锁内纯内存；Read/写队列移到锁外 |
| 1411,1494,1504,1511,1518,1573 | 锁内 CreateLocal + 懒 Start（内含 WriteAll） | CreateLocal；Start 只入队 |
| 1609,1655,1705,1734,1762,1785,1804,1823 | 锁内 `WriteFrame`→`WriteAll` | 锁内状态检查/推进 + 入队；IO owner 写 |
| 648 Close | 锁内 `transport->Close()` | 保留（幂等 shutdown 不 park；锁内仅发布事件） |
## 5. 验证（WSL2 Ubuntu 24.04 / Release）
- 编译：`.build-h21-app` 的 `go2cpp_app` + `app_test_connection` + `app_test_a2`：0 error 0 warning（-Werror）；`.build-gmp --target douyin`：Built target。
- 单测：`app_test_connection = checks=208 failures=0`；`app_test_a2 = checks=214597 failures=0`（连跑 3 次均 0）。
- 抽压（`tests/app/h21_stress.cpp`，50 发送线程 + 单 IO owner）：3/3 PASS，`kv_ok=2000/2000`、`end_streams=50/50`、`seq_bad=0`（同流 100 块帧序）、`protocol_errors=0`。
- 复跑：`g++ -std=c++17 -O2 -pthread -I include tests/app/h21_stress.cpp .build-h21-app/libgo2cpp_app.a -L.build-h21-app -Wl,-rpath,$PWD/.build-h21-app -lgo2cpp_network -lgo2cpp_sync -lgo2cpp_net_addr -lgo2cpp_io -lgo2cpp_context -lgo2cpp_error -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_log -lgo2cpp_platform -lgo2cpp_hash -o /tmp/h21_stress`（变异靶把源文件换成 `h21_guard.cpp`）。
- 回归：`verify_concurrency_safety.py --skip-soak` = `checks=9 failures=0`；`verify_live_concurrency.py` = `checks=28 failures=0`。
## 6. 变异（改回锁内直接 WriteAll）
- 变异：`[guard] VIOLATION: WriteAll from non-IO thread` ×5100 + `[guard] TIMEOUT data=0/5000 end=0/50 violations=5100`（20s 卡死）。
- 还原：`[guard] senders=50 data=5000/5000 end=50/50 violations=0 errors=0 send_failures=0` / `PASS`。
## 7. 语义变化与风险
- 错误码集合不变；唯一时序变化：发送 API 由「调用线程立即写」变为「下一次 Step 写出」，写失败不同步返回（由后续调用看到 kStreamClosed）。
- 队列无界：IO owner 长时间不 Step 时发送队列会增长（旧实现由 socket 背压限制）；IO 循环应保持 ≤20ms 一次 Step。
- `app_test_a2.cpp:478` 原断言 `failed_sends>0` 是「旧实现 SendKv 持锁慢」的时序假设，改为 `attempted-completed>0`（断连期间必有未完成发送，更强且与调度快慢无关）。
