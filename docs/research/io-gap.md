# io 模块差距矩阵（阶段②）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp` @ `9e328d7`；实测环境 WSL2 6.6.87、12 vCPU、`taskset -c 5-8`。
- 现状路径：`src/network/io.cpp`（3713 行，`IOManager`/`State`/单 poller 队列）、
  `src/network/io_backend.cpp`（299 行，epoll/wsa_poll）、`include/go2cpp/network/io_backend.hpp`（133 行）。
- 说明：任务书写的 `src/io/**`、`include/go2cpp/io/**`、`tests/io/**` **不存在**；`include/go2cpp/io.hpp`
  只有 4 行转发，实现在 `src/network/io.cpp`（CMake `cmake/Go2CppModules.cmake:267-270` 编为 `go2cpp_io`）。

| # | 机制（来源） | 现状 file:line | 差距 | 最小实现 | 工作量 | 本轮 |
|---|---|---|---|---|---|---|
| G1 | 批量 ctl 队列（libuv `watcher_queue` / io_uring `EPOLL_CTL`） | 每次注册/改兴趣直接 `epoll_ctl`：`io.cpp:1629-1634`（`add_or_modify` 同步调用） | 每事件至少 1 次 syscall；无同 fd 合并；无 poll 前批处理 | `State` 增「待提交 ctl 队列 + 每 fd 最后期望兴趣」，注册只写队列，`poll_once` 前 flush；同一 fd 多次变更只留最后一次 | M（2–3h） | ❌ 未做（改注册语义，需全量回归） |
| G2 | wake 免 read（Asio `interrupter_` + EPOLLET + MOD 重 arm） | 每次看到 wake token 就 `drain_wake_fd()`（read eventfd）：`io.cpp:2166-2172` | 每轮 poll 至少 1 次 read syscall（wake 常发时更多） | eventfd 注册 `EPOLLIN|EPOLLET`，wake 只 `EPOLL_CTL_MOD` 重 arm，不读；pending 用原子标志 | S（1h） | ❌ 未做（丢唤醒风险，需压测） |
| G3 | 单轮事件预算（libuv `count=48`） | 一次 `epoll_wait` 最多 256 且全处理：`io.cpp:2515-2517`、`1813` | 热 fd 可占满一轮，长尾被推迟到下一轮 | `kEventBatch` 保留 256，但 `process_events_batch` 每轮最多派发 `budget` 个，其余留在队列 | S（0.5h） | ❌ 未做（需先有长尾场景证据） |
| G4 | 惰性批量提交 / io_uring 可选后端（liburing `__io_uring_submit`） | 无 io_uring 后端；后端只有 epoll / wsa_poll：`io_backend.cpp:199-207` | 缺可选 completion 后端；`add_or_modify` 同步返回错误与异步提交语义冲突 | 仅用 `IORING_OP_EPOLL_CTL` 做批量 ctl（wait 仍 epoll_wait），后端名 `epoll_uring`，探测失败降级 | L（1–2d） | ❌ 未做（WSL 支持未验证到 QEMU 层） |
| G5 | timerfd 驱动超时（Asio `do_timerfd_create`） | `epoll_wait` 超时 + `poll_timeout_ms()` 每次取堆锁：`io.cpp:2130-2165` | 每轮 poll 一次定时器堆加锁/换算；短超时只有 ms 精度 | timerfd 注册 + `expire_timers` 由 timerfd 事件驱动 | M（2h） | ❌ 未做（收益 <1%，风险中） |
| G6 | poller 固定顺序（Seastar `poll_once`） | `poll_once` 顺序为 wait→process→expire：`io.cpp:2495-2545` | 无「先收割完成、再提交新 ctl」显式阶段 | `poll_once` 拆为 `reap → dispatch → expire → flush_ctl` 四段 | S（0.5h） | ⚠️ 部分（现状顺序已正确，仅缺 flush 段，依赖 G1） |
| G7 | 批量数据面 `recvmmsg`/`sendmmsg` | io 层只做 readiness；数据面在 `src/network/hook.cpp` 与 socket 封装 | 数据面每包 1 次 `recv`/`send`；io 模块不搬数据 | 在 socket 层加 `RecvMMsg/SendMMsg`，io 层只提供批量 wait_many | M（跨模块） | ❌ 未做（`src/network/socket*` 不在本轮所有权） |
| G8 | 事件数组 1024（libuv）vs 256（现状） | `io.cpp:2515` `kEventBatch=256`；后端 clamp 256：`io_backend.cpp:148-150` | 高并发时单次收割上限低，轮次多 | 两处常量提到 1024，栈占用 16KB（可接受） | XS（10min） | ✅ 本轮做（参数对照，见 io.md） |
| G9 | 真实事件循环基准（三件套 C 组要求） | 只有 `tests/bench/perf_uncovered/bench_io.cpp`（空任务吞吐，不含 fd） | 旧 CV 6.06% 反映 Scheduler 抖动，不是 io | 新增 `bench/io/bench_io_poll.cpp`：socketpair readiness 往返，200ms 窗口 × 15 轮 + P50/P99 | S（1h） | ✅ 本轮做（CV 证据） |

## 裁剪理由（为什么本轮只做 G8/G9）

1. **G1/G2 是真正的架构收益**，但都改「注册/唤醒」热路径语义，必须配全量 `io_a2` + `io_audit` + 竞态回归；
   本轮预算 75 分钟无法同时完成「改 + 变异 + 5 轮 CV + 报告」，硬做会把未验证改动写进 src。
2. **G4 工作量 1–2 天**：`io_uring` 在 WSL2 的 seccomp 放行未验证（只有 UAPI 头 + `io_uring_disabled=0`），
   且 `add_or_modify` 同步错误语义与异步 SQE 冲突，需要改后端协议（返回 future/callback），属重构级。
3. **G7 跨模块**：`src/network/socket*` 不在本任务文件所有权内，只登记不动手。
4. **G8/G9 是本轮「可验证交付」**：G9 直接解决「旧 CV 口径不含 fd」的评审问题；G8 给「批量」维度一个可复跑的 A/B。

## 阶段③二次滚动：旧报告误判 / 过时项

| 旧结论 | 位置 | 复核结果 | 处置 |
|---|---|---|---|
| 「无 io 专属 bench 目标，未做 5 轮中位/CV」 | `io.md §4`（2026-11-28） | **过时**：`tests/bench/perf_uncovered/bench_io.cpp` + `.build-c45/go2cpp_bench_perf_io` 已存在；`io-c-verdict-2026-11-28.md` 已有 5/10/15 轮 | 本轮改写 §4 |
| 「tests/io/** 不存在，is_running 无法补测」 | `io.md §8` | 成立（路径确实不存在），但测试可加在 `tests/network/test_io*.cpp`；本轮不动测试（所有权外） | 保留并注明 |
| 「5 轮 CV 6.06%」 | `io-c-verdict:13` | 数值成立，但**口径错**：bench 压的是空任务，不含 fd；不能代表 io 事件循环 | 新增 G9 真实 bench 替代，并在 io.md 双口径并列 |
| 「默认 12 worker 双峰根因是 worker 竞争」 | `io-c-verdict` 结论 1 | 成立但只解释 Scheduler；与 epoll 无关 | 保留为「Scheduler 侧结论」，io 侧另给 |
| 「io 缺 9 项、最差模块之一」 | `three-piece-audit-2026-11-29.md:19` | 部分成立：缺 18 类对照、物理下限、变异；但 L2（5.13M checks）与 CV 有旧证据 | 本轮补 G9/CV 双口径 + 变异 + 前 5 类对照 |
