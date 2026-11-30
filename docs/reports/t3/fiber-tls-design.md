# fiber emutls 设计试点方案（T3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-23 ｜ 分支 `feat/isolated` ｜ HEAD `48f1a93b`（`git log -1` 复核，工作树 41 项他人改动未触碰）
- 方式：只读侦察（grep + MinGW 13 `.obj` 反汇编），**未改代码、未构建、未提交**
- 目标：消除 MinGW GCC emutls 在 fiber park/wake 热路径上的 `__emutls_get_address` 调用（fiber cap0 3.11×、cap64 2.15×）

## 1. 热点定位

### 1.1 热路径上的平凡 thread_local（`grep -rn 'thread_local' src/concurrency/ include/go2cpp/concurrency/`）

| 变量（实际名） | 定义 | 关键访问点（file:line） | 单次 park | 单次 wake+resume |
|---|---|---|---|---|
| `s_current_fiber`（=任务书 `t_current`） | fiber.cpp:236 | 2515/2589 写；3037 读；2401 | 1 | 2 |
| `t_current_growable_stack` | fiber.cpp:234 | 2372/2402 读；2541/2555/2683 写 | 1 | 3 |
| `t_thread_hash` | fiber.cpp:242 | 2517 | 0 | 1 |
| `s_main_execution`（POD） | fiber.cpp:245 | 2510、2622 | 0 | 2 |
| `t_errno_slot` | fiber.cpp:454（load_errno:457） | 2514/2535/2564/2591、2653 | 1 | 2 |
| `t_scheduler` | scheduler.cpp:229 | 4608、parking_condition.cpp:755、5201 | 2 | 1 |
| `t_task_raw` | scheduler.cpp:264 | 4610、1457、6283/6346 | 2 | 2 |
| `t_task` 的 slot 指针 | scheduler.cpp:239 | 6281/6283/6295/6344 | 0 | 5 |
| `t_machine_id` | scheduler.cpp:265 | 6286/6289/6349、1826 | 0 | 4 |
| `t_processor_id` | scheduler.cpp:266 | 5201-5202、6325 | 0 | 3 |
| `t_in_idle_poll` | scheduler.cpp:338 | 4475 | 0 | 1 |

合计：**单次 park ≈ 7 次、单次 wake+resume ≈ 26 次，一次往返 ~33 次**。cap0 每个 message 是 send 阻塞 + recv 阻塞两个往返，**~60 次 emutls/message**。

### 1.2 反汇编佐证（MinGW 13 `D:\mingw64-13` 的 `.obj`，源码 md5 与真树一致）

- `.obj` 中存在 `__emutls_v.*` 符号（如 `__emutls_v...t_machine_id`）：**`tls_model("initial-exec")` 在 MinGW 上被忽略，仍走 emutls**；每次访问 = `lea .data; call __emutls_get_address; 解引用`。
- 单函数 emutls 调用数：`park_wait` 2（t_scheduler、t_task_raw）、`wake_or_cancel` 2、`Task::park_for_scheduler` 1、`Fiber::SuspendForScheduler` 3（s_current_fiber、t_errno_slot、t_current_growable_stack）、`Impl::resume_from_scheduler` 7、`resume_slow` 8、`worker_loop` 8、`Task::run` 5、`requeue_from_worker` 5。
- 归因测算：cap0 705.6 ns vs MSVC 223.4 ns（差 482 ns）；~60 次 × 8 ns/次 ≈ 480 ns，**与差距同量级**，支持 emutls 为主因（与 Linux callgrind 的 10.5% 指令占比方向一致）。

## 2. 三方案对比

| | A 显式传参 | B 每 worker 缓存（挂 Task） | C TLS 单指针缓存 |
|---|---|---|---|
| 机制 | `park(task,current)` / `wake(task,current)` / `SuspendForScheduler(current)` | 复用已有 `Task::m_fiber_ptr`（scheduler.hpp:835）：`park_wait(task)` 内 `task->m_fiber_ptr.load()` 得 current；切换点更新 | `thread_local ThreadCtx* t_ctx`，11 个热变量并入结构体，字段访问变普通内存 |
| TLS/往返 | **0** | **0–1**（仅保留 1 次 `t_task_raw` 断言，可 debug-only） | **2**（每次 park/wake 各取一次 `t_ctx`） |
| 改动面 | 4–6 函数签名 + ~27 调用点（`grep park_wait\|park_with_reason\|wake_or_cancel` 27 处），跨 6–8 文件 | 5–6 文件（scheduler.hpp/cpp、fiber.cpp、channel/sync 少量），签名不变 | 2–3 文件（fiber.cpp、scheduler.cpp），读点 ~40 处 |
| 风险 | 中高：API 扩散，漏改即回退 TLS；`Fiber::Current()`（30 处引用）无法全部参数化 | 中：`park_wait` 的 `current_scheduler()!=this` 校验需改为「task 正在本线程执行」等价断言 | 低：语义等价，但需保证所有写点同步更新 |
| 业界参照 | Boost.Context：`jump_fcontext` 由调用方持有 current | Go `getg()`：g 在专用寄存器，零调用；libco：per-thread env + `co_curr`（一次 `pthread_getspecific`） | libco 的 env 指针缓存形态 |

## 3. 推荐方案、工作量与收益

**推荐 B 收口，C 先做 1–2 天探针；A 不推荐。**

- 理由：B 零 TLS 且复用现有 `Task::m_fiber_ptr`，不改 27 处调用点；C 改动最小、能快速验证「emutls 归因」这一前提。
- 工作量：C 2 文件 ~120 行 / 1–2 天；B 5–6 文件 ~350 行 / 3–4 天；A 6–8 文件 ~500 行 / 5–6 天。
- 预期收益（cap0 705.6 ns 起）：
  - C：**3.11× → 1.3–1.5×**（~290–340 ns；保留 2 次 emutls/往返）
  - B：**3.11× → 1.2–1.4×**（~270–320 ns）；cap64 2.15× → 1.1–1.25×
  - A：与 B 相当（1.2–1.4×），但调用点扩散、风险更高
- 回滚：B/C 各一个独立 commit，可单条 revert；B 保留 `GO2CPP_FIBER_TASK_CURRENT` 编译开关（默认开），异常时回退 TLS 路径。

## 4. 验证计划

1. **基线同窗口对照**：Windows MinGW 13 + MSVC，绑核、整机 CPU<25%、n=5 进程轮，取 median + CV；同窗口跑未改版作 A/B（协议见 `docs/reports/t3/bench-methodology.md`）。
2. **命令**：`tests/bench/run_win_bench.py --build --rounds 5 --benches "fast"`；`stress_top_opt.exe quick stream`（fiber cap0/cap64 数字来源）；`ctest -R "fiber|park|channel" --output-on-failure`；`fiber_switch_stress`、`fiber_asan_random`。
3. **验收阈值**：阶段目标 cap0 ≤2×（C 后 <1.6× 才继续做 B）；终态 ≤10% 需 B 落地后复测；cap64 ≤1.5×。
4. **变异**：B 中把 `task->m_fiber_ptr.load()` 改为返回 `nullptr` → park 断言/崩溃（红），还原 → 全绿；C 中把 `t_ctx` 置空同样验证。记录每步命令与输出。
5. **停损**：C 落地后 cap0 ≥2× 说明 emutls 归因不足，暂停 B，转查 channel/调度逻辑（perf 或 QPC 分段）。
