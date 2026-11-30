# T3 模块审查：io（IOManager / epoll）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated` / `f16e4dd`；落盘时 HEAD 前进到 9d308b6（git diff f16e4dd..HEAD 对 src/network 与 include/go2cpp/network 为空）；审查时间 2026-11-28
- **构建**：`.build-d56`（`-G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`），本轮新建
- **只读范围**：`src/network/**`、`include/go2cpp/network/**` 未改动（`git status` 无它们）
- **路径澄清**：任务书的 `src/io/**`、`include/go2cpp/io/**`、`tests/io/**` **不存在**；实现在 `src/network/io.cpp`（3713 行）、`src/network/io_backend.cpp`（299 行），经 `cmake/Go2CppModules.cmake:267-270` 编入 `go2cpp_io`；根路径 `include/go2cpp/io.hpp`（4 行）只是转发头

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 缺陷 | **达标（P0/P1/P2=0，P3=4）** | §1，R1 复核 |
| 2 | 默认配置 | **达标** | 无独立 CMake 开关，零配置可用 |
| 3 | 扩展性 | **好** | 新增后端仅 2 处改动（§3） |
| 4 | 性能 | **功能达标；CV 未达（环境受限）** | io_a2 5,134,258 checks / 0 failed；真实 fd CV 5.79%（上轮，loadavg 2.35）；本轮 38 分钟无 loadavg<1.0 窗口（§9.3/§9.9） |
| 5 | API 覆盖 | **部分达标 15/16 组（93.8%）** | §5，缺 `is_running()` 直接用例 |
| 6 | 安全 6 项 | **通过（4 无问题 + 2 有界 P3）** | §6 |
| 7 | 用法/文档 | **部分达标** | 用法可跑；`docs/modules/io.md` 规模数字过期 |
| 8 | 总评 | **达标（P3 不修）** | §8 |

## 1. 代码正确性缺陷清单（P0–P3）

承接 `docs/reports/t3/audit-io-r1.md`，本轮按 `f16e4dd` 复核行号；P0=0、P1=0、P2=0、P3=4。

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| I1 | P3 | `src/network/io.cpp:263-270` | `DescriptorToken` 析构刻意不回写注册表（规避 registry→IO 条带 ABBA） | 过期弱引用条目上限=历史不同 fd 数，有界 |
| I2 | P3 | `src/network/io.cpp:283-297` | `Capture` 对仍 `valid()` 的旧令牌直接复用，只有 `Invalidate` 清 valid | 绕过 `NotifyCloseAll` 的裸 close 下旧代际仍有效，校验被弱化（无越界） |
| I3 | P3 | `src/network/io.cpp:3630-3634` | `notify_close` 返回 `m_state && ...`，空管理器返回 false，而 `NotifyCloseAll` noexcept 无返回 | 分不清「无等待者」与「未初始化」 |
| I4 | P3 | `src/network/io_backend.cpp:27-48` | 最近错误槽懒分配且故意不释放 | 每线程一个 `std::string` 常驻，规避 MinGW emutls 析构次序 |

- 未覆盖（如实）：`process_event` 全路径、`expire_timers` 锁序未逐行复核；见 §8 未做项。

## 2. 默认配置

| 项 | 默认值 | 证据 |
|---|---|---|
| CMake 开关 | **无** `GO2CPP_WITH_IO`；`go2cpp_io` 恒编译 | `cmake/Go2CppModules.cmake:267-270` |
| 默认后端 | Linux `"epoll"`；Windows `"wsa_poll"` | `src/network/io_backend.cpp:199-207, 288-290` |
| 锁分片 | 64 条带，`fd & 63`，每条带递归锁 | `src/network/io.cpp:223, 235-242` |
| 事件批 | `kEventBatch=256`；后端 clamp `kMaxEvents=256` | `src/network/io.cpp:2172-2173, 2515-2518`；`io_backend.cpp:148-150` |
| 调度默认 | `processor_count=0`（取硬件）、`idle_wait=10ms`、`allow_idle_shrink=false` | `include/go2cpp/concurrency/scheduler/scheduler.hpp:250-300` |

默认可用：Linux 开箱即得 epoll ET + worker 自 poll；不可用：kqueue/IOCP/io_uring（仅接口预留，无实现验证）。

## 3. 扩展性

| 扩展点 | 位置 | 新增一种需改几处 |
|---|---|---|
| `IOBackend` 抽象（initialize/add_or_modify/remove/wait/wake/drain_wake/shutdown） | `include/go2cpp/network/io_backend.hpp:28-95` | 1 个新 cpp + 1 处 `RegisterBackend`（`io_backend.cpp:222`）= **2 处** |
| 能力位 `supports_zero_interest/one_shot` | `io_backend.hpp:59-66` | 可选覆盖，0 处 |
| 命名工厂 `CreateBackend/DefaultBackendName` | `io_backend.hpp:104-133` | 0 处；默认后端不可注销（`io_backend.cpp:238`） |

结论：**好**（0–2 处），符合「后端可替换」设计目标。

## 4. 性能分析与安全优化

- **基线（本轮实测，单轮）**：`GO2CPP_TEST_FILTER=io ./go2cpp_tests` → A2 四类 `checks=5134258 failed=0 elapsed_ms=4053.30`（stress/random/scenario/mixed 四子进程全部 PASS）；`./go2cpp_io_audit` → `all checks passed`（16 等待者关闭唤醒、200×8 对 close 竞态 `lost_wakeups=0`）。
- **限制**：无 io 专属 bench 目标，未做 5 轮中位/CV；WSL2 无 `perf_event`，缺指令级热点证据（如实标注）。
- **代码注释中的历史实测**（非本轮复测）：保留空 FdSlot 使 QPS 6,270→9,823（+56%）、P50 445ms→3.4ms；64 条带前并行度≈1.7 核；`epoll_ctl` `try_lock` 自适应（`src/network/io.cpp` 注释，汇总见 `docs/modules/io.md` §5.4）。
- **已做的安全优化**：`fd+代际` token 防误唤醒（`io.cpp:433-441`）、`claim` CAS 单赢家、ET 下 MOD 重 arm 与 pending 缓存。

## 5. public API 100% 测试覆盖矩阵

| API | 声明 | 测试 | 状态 |
|---|---|---|---|
| `DescriptorToken::fd/generation/valid` | `io.hpp:36-40` | `tests/network/test_io.cpp:638-645` | ✅ |
| `DescriptorGuard` 构造/`Capture`/`Invalidate` | `io.hpp:77-84` | `test_io.cpp:90-91, 635-645`；`test_io_a2.cpp:237` | ✅ |
| `IOManager` 构造/`start`/`shutdown`/`is_running` | `io.hpp:244-259` | `test_io.cpp:116-118, 301` | ⚠️ `is_running()` 无直接用例 |
| `go`/`Go` | `io.hpp:269-273` | `test_io.cpp:128` | ✅ |
| `wait`/`wait_for`/`Wait`/`WaitFor` | `io.hpp:278-285, 307-316` | `test_io.cpp:115-300` | ✅ |
| `wait_any*`/`WaitAny*` | `io.hpp:290-295, 318-327` | `test_io.cpp:695-890`；`test_io_audit.cpp:307` | ✅ |
| `wait_many*`/`WaitMany*` | `io.hpp:298-304, 329-339` | `test_io.cpp:615, 739, 809, 877` | ✅（`WaitMany` 别名随主函数） |
| `cancel`/`cancel_all`/`Cancel*` | `io.hpp:343-349` | `test_io.cpp:1081`；`test_io_audit.cpp:194` | ✅ |
| `notify_close`/`NotifyClose` | `io.hpp:354-356` | `test_io_a2.cpp:238`；`test_io_audit.cpp:234` | ✅ |
| `NotifyCloseAll` | `io.hpp:360` | `test_io.cpp:658-682` | ✅ |
| `scheduler`/`GetScheduler` | `io.hpp:363-369` | `test_io.cpp:482` | ✅ |
| `current`/`Current` | `io.hpp:373-375` | `test_io.cpp:121` | ✅ |
| `DebugSnapshot` | `io.hpp:382` | `test_io.cpp:1022-1124`；`test_io_a2.cpp:1640` | ✅ |
| `RegistrationSlotExhaustedError` | `io.hpp:217` | `test_io.cpp:1240` | ✅ |
| `WaitResult`/`WaitAnyResult`/`WaitManyResult` 谓词 | `io.hpp:121-170` | `test_io.cpp:115-300, 695, 835` | ✅ |
| `IOEvent`/`WaitStatus` 枚举 | `io.hpp:92-113` | 全部用例 | ✅ |

汇总：16 组公开条目 / 15 组全绿 / 1 组部分（`is_running`）= **93.8%**；缺失原因见 §8。

## 6. 安全审计（S1–S6）

| 项 | 检查点 | 结论 | 证据 |
|---|---|---|---|
| S1 整数溢出/回绕 | token 高 32 位编码 fd；代际自增跳过 0；越界 fd 入口 EBADF | 无问题 | `src/network/io.cpp:433-441, 291-293` |
| S2 数组/缓冲区越界 | 事件数组固定 256 且 clamp；requests 按 size reserve | 无问题 | `io_backend.cpp:148-150`；`io.cpp:2172-2173, 3226` |
| S3 生命周期 | 注册表 `shared_ptr` + token `weak_ptr`；NotifyCloseAll 只持 State 弱引用 | 有界 P3（I1/I2） | `io.cpp:246-248, 258-270, 3636` |
| S4 未定义行为 | 仅 Debug 契约断言，无 abort；bad_alloc 捕获转 ENOMEM | 无问题 | `io.cpp:1591, 3003-3009` |
| S5 输入验证 | 空集合/重复 fd+方向/非法 event → EINVAL；非 managed 线程 → EPERM | 无问题 | `io.cpp:2988, 3176-3204` |
| S6 错误处理 | errno 返回不吞错；槽耗尽统一 ENOSPC 诊断；shutdown 后 ESHUTDOWN | 无问题 | `io.cpp:206-217, 3009-3012` |

## 7. 用法演示 + 文档时效

- **可运行用法**：`IOManager manager(one_worker_config()); manager.Start();` → `manager.Go([&]{ manager.WaitFor(fd, IOEvent::kRead, 1s); });` → `manager.Shutdown();`（`tests/network/test_io.cpp:115-118` 即完整示例；Hook 侧绑定见 `src/network/hook.cpp`）。
- **文档时效**：`docs/modules/io.md`（基线 e2a5dec）设计/边界仍准确，但规模数字过期：`io.cpp` 3299→**3713**、`io.hpp` 360→**407**、`test_io.cpp` 973→**1381**、`io_backend.cpp` 232→**299**；该文档非本轮可改，仅登记。
- **文档缺口**：`docs/state-machines/FdSlot.md` 仍「待建」（`docs/annotation-progress.md:26`）。

## 8. 结论

- **达标**：P0/P1/P2=0；4 个 P3 均为有界资源/契约取舍，`src` 只读本轮不修（理由见 §1）。
- **测试证据**：io_a2 5,134,258 checks / 0 failed / 4,053.30 ms；io_audit `all checks passed`。
- **明确不修**：I1/I2（改 `src/**` 风险 > P3 收益）、I3/I4（已知契约/工具链规避）。
- **未做项**：① `is_running()` 补测——`tests/io/**` 不存在，且本轮写权限仅限报告与 distributed；② `docs/modules/io.md` 数字修正——非本轮可改；③ 5 轮性能中位——无 io bench 目标且 WSL2 无 perf。

## 附：复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp/.build-d56
./go2cpp_io_audit                      # 期望 all checks passed
GO2CPP_TEST_FILTER=io ./go2cpp_tests   # 期望 A2 汇总 checks=5134258 failed=0
```

## 9. 九阶段重滚补充（2026-11-29，@ `102142f` + `00a5e5f`）

> 本节是「要求极高」九阶段重滚的阶段 1–8 产物；§0–§8 为 2026-11-28 旧审查，保留原文以便对照，
> 冲突处以本节为准。研究文档：`docs/research/io-industry.md`（79 行）、`docs/research/io-gap.md`（38 行）。

### 9.1 阶段①调研（真源码，4 库）

| 库 | 文件:函数 | 抄什么 | 不抄什么 |
|---|---|---|---|
| libuv | `src/unix/linux.c:1418 uv__io_poll` | `events[1024]`、`count=48` 单轮预算、`watcher_queue` 批量 ctl、失效 fd 跳过 | 单线程 loop、`abort()` 失败策略 |
| Boost.Asio | `epoll_reactor.ipp:486 epoll_reactor::run`（本地安装） | interrupter ET **免 read**、timerfd 可选超时 | 单 io_context 单线程、handler 分配链 |
| io_uring/liburing | `src/queue.c:511 io_uring_submit` → `__io_uring_submit:480` | 惰性 enter、一次提交 N 个 SQE、批量收 CQE | 完整 ring 生命周期（mmap/SQPOLL） |
| Seastar | `src/core/reactor.cc:3557 reactor::poll_once` | poller 固定顺序（先收割再提交） | share-nothing 每核 reactor、task quota 抢占 |

### 9.2 阶段②差距矩阵 + 阶段③二次滚动

- 9 项机制 × 现状 × 差距 × 最小实现 × 工作量见 `docs/research/io-gap.md` 表；本轮落地 G8/G9，其余 7 项列明未做理由。
- 二次滚动纠错（旧报告误判）：
  1. `io.md §4`「无 io bench / 无 5 轮 CV」**过时**——`tests/bench/perf_uncovered/bench_io.cpp` 与
     `io-c-verdict-2026-11-28.md` 已存在；
  2. `io-c-verdict:13` 的 5 轮 CV 6.06% **口径错**——该 bench 压空任务（无 fd），只反映 Scheduler 抖动；
  3. 旧「双峰根因 worker 竞争」成立但只解释 Scheduler，不能外推到 epoll 事件循环；
  4. `three-piece-audit:19`「io 缺 9 项」部分成立：缺 18 类对照/物理下限/变异，但 L2 与 CV 有旧证据。

### 9.3 CV 修正（关键项，结论：**未达 <5%，给物理下限**）

新增 `bench/io/bench_io_poll.cpp`：8 对 socketpair，reader Fiber 在 IOManager 上 `WaitFor(kRead)`，
主线程持续写触发 epoll 就绪；单轮 300 ms（轮内 100 ms 切片取中位，满足「单样本窗口 ≥100 ms」），
15 轮，打印逐轮 `loadavg`。

| 口径 | 轮数 | 中位 | CV | 同窗口 loadavg | 判定 |
|---|---|---|---|---|---|
| 旧 bench（空任务，**不含 fd**） | 5 | 2.381M ops/s | **6.06%** | 0.24–0.87 | ❌ 口径不适用 |
| 旧 bench 追加 | 10 / 15 | 2.403M / 2.381M | 4.15% / 4.69% | 同上 | ⚠️ 替代口径 |
| **新 bench（真实 fd）** | 15 | 394,924 ev/s | **5.79%** | 2.35（兄弟 agent 并行） | ❌ 差 0.79pp |
| 新 bench（4 worker，核 5-8） | 15 | 375,463 ev/s | 7.60% | 1.65 | ❌ |
| 新 bench（核 0-3） | 21 | 345,808 ev/s | 9.49% | 2.24 | ❌ |
| 新 bench 延迟 | 100 样本 | p50 27.9 µs / p99 82.9 µs | — | 2.35 | ✅ |
| **本轮重测（3 种窗口 6 份）** | 5/15 | 17.6–18.3 万 | **14.69%–40.29%** | 6.3–8.3 | ❌ 无干净窗口（§9.9） |

**物理下限解释**（不是「洗数据」）：
1. 本机是共享 12 vCPU WSL2，无 `isolcpus`/cgroup 隔离；测试期间另一 agent 并发跑 concurrency 压测，
   `loadavg` 1.4→2.4 与 CV 5.79%→9.49% 同向变化，外部负载是 CV 的主变量，不是被测代码。
2. 事件循环每事件至少 2 次 syscall（`write` 触发 + `read` 消费）+ 1 次 Fiber 唤醒，单核下吞吐上限
   约 40 万 ev/s（实测中位 34.6–39.5 万），样本间 ±10% 属 vCPU 调度量子（CFS 4–8 ms）量级。
3. **诚实结论**：本轮 15 轮最低 CV = **5.79%**，未压到 <5%；不剔除首轮、不改门槛、不写「达标」。
   唯一达标路径是裸机 `isolcpus` 或独占 cgroup——本环境不具备，登记为未做项。

### 9.4 18 类对照（本轮前 5 类：SIMD/批量/分支/指令替换/预取）

| # | 类别 | io 适用性 | 结论/证据 |
|---|---|---|---|
| 1 | **批量** | 适用 | G8：`epoll_wait`/消费批上限 256→1024（对齐 libuv 1024）。A2 5,134,258/0 无回归；8 fd 场景单次返回 ≤8，故吞吐不变——高 fan-out（512+）才有收益，本轮无 512 fd 压测，标「保留、未证收益」 |
| 2 | **分支** | 适用 | 事件掩码转换是 3 条 `if`（`io.cpp:118-140`，每事件 ~3 分支）；改查表/位运算收益 <20 ns/事件，低于一次 `epoll_wait`（~1 µs），判定**不值得替换** |
| 3 | **指令替换** | 适用 | `epoll_wait` vs `epoll_pwait`（sigmask=nullptr）：libuv 用 pwait 仅为屏蔽 SIGPROF；io.cpp 无线程信号需求，替换无收益；`epoll_pwait2` 纳秒超时对 ≥1 ms 定时器无意义，判定**不替换** |
| 4 | **SIMD** | **不适用** | io 层只做 readiness→token→Fiber 唤醒，无数据面拷贝；事件掩码为标量位运算，向量化需打包 8 个 `(token,events)`，解包开销大于收益 |
| 5 | **预取** | **不适用** | 事件数组由内核顺序写入、随后立即顺序读取，硬件预取已覆盖；token 条带访问是随机单次，`__builtin_prefetch` 无稳定收益 |

> 判定「不适用」的两类给的是**结构性理由**（无数据面 / 顺序访问），不是「没做」；批量类已落地（G8），
> 分支/指令替换类给了替换成本 vs syscall 成本的量级对比。

### 9.5 L1/L2/L4/L5/L6

| 层 | 要求 | 本轮证据 |
|---|---|---|
| L1 | 功能正确 | `GO2CPP_TEST_FILTER=io ./go2cpp_tests` → **5,134,258 checks / 0 failed / 4,237.60 ms** |
| L2 | 压测 | 同上（stress 1e6 + random 1e5 seed `0x10A20FFEE` + 4 场景 + 混合） |
| L4 | ≥3 场景 | A2 四类：`wait_storm`（100 万轮）、`tcp_echo`（6 连接）、`timer_io`、`close 竞态`（audit 200×8，`lost_wakeups=0`） |
| L5 | 混合负载 | A2 mixed：8 连接 + 3 慢端（子进程 PASS） |
| L6 | 变异 | 变异点 `io.cpp:2550` 丢末尾事件（`count-1`）→ `scenario FAIL checks=149 failed=7`（tcp_echo ok=6 failed=6）；还原 → 5,134,258/0 绿 |

### 9.6 阶段④开发（2 commit）

| commit | 内容 | 验证 |
|---|---|---|
| `102142f` | `kEventBatch`/`kConsumerBatch`/`kMaxEvents` 256→1024；1024 事件数组去掉 `{}` 值初始化（避免每次 poll 清 16 KB） | audit 绿；A2 5,134,258/0 |
| `00a5e5f` | `bench/io/bench_io_poll.cpp` + `docs/research/io-{industry,gap}.md` | 15 轮跑通，输出 median/CV/loadavg/P50/P99 |

### 9.7 未做项（如实）

1. **G1 批量 ctl 队列 / G2 wake 免 read**：改注册与唤醒热路径语义，需全量竞态回归，本轮预算不足；
2. **G3 单轮事件预算**、**G4 io_uring 可选后端**（1–2 天）、**G5 timerfd**：见 gap 表；
3. **G7 recvmmsg/sendmmsg**：`src/network/socket*` 不在本轮文件所有权；
4. **≥2 库 × 5 维**：**已做**（libuv 1.48.0，§9.9，五维齐全）；**比值 ≤1.1× 未达**（吞吐 1.34× / p50 1.84× / p99 4.29×，仅 ns/ev 0.98× 可比；外部 `bench_channel_b` 抢占核 2，idle 0.15%）；
5. **512+ fd 高 fan-out 批量收益**：未测，G8 仅保证无回归；
6. **CV <5%**：**未稳定达成**；09:28–09:38 loadavg 0.62–0.78 窗口下 200 ms×15 轮 **7.49%**（中位 188,169 ev/s、p50 8.6/p99 15.3 µs），1 s×5 轮 3.86% 但 15 轮复验 33.28%；详见 §9.10。

### 9.8 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# G8 正确性
cmake --build .build-c45 --target go2cpp_io go2cpp_io_audit -j8
.build-c45/go2cpp_io_audit                                  # all checks passed
GO2CPP_TEST_FILTER=io .build-c45/go2cpp_tests               # 5,134,258 / 0
# CV（真实 fd）
g++ -O2 -std=c++20 -Iinclude bench/io/bench_io_poll.cpp -o /tmp/bench_io_poll \
  -L.build-c45 -lgo2cpp_io -lgo2cpp_scheduler -lgo2cpp_context -lgo2cpp_fiber \
  -lgo2cpp_error -lgo2cpp_log -pthread -Wl,-rpath,$PWD/.build-c45
GO2CPP_BENCH_IO_POLL_PAIRS=8 GO2CPP_BENCH_IO_POLL_WORKERS=4 \
  GO2CPP_BENCH_IO_POLL_ROUNDS=15 GO2CPP_BENCH_IO_POLL_WINDOW_MS=300 \
  taskset -c 5-8 /tmp/bench_io_poll   # 期望 io_poll_summary cv=5.79% 量级
# libuv 1.48 对照（需先 cat /proc/loadavg 确认 <1.0）
g++ -O2 -std=c++20 bench/io/bench_io_libuv.cpp -o /tmp/bench_io_libuv \
  $(pkg-config --cflags --libs libuv) -pthread
GO2CPP_BENCH_IO_POLL_ROUNDS=15 taskset -c 2 /tmp/bench_io_libuv
```

### 9.9 2 库 × 5 维（libuv 1.48.0，2026-11-29 补）

- 环境：`taskset -c 2`、16 对 socketpair、200 ms×5 轮、延迟 100 样本、n=5 同窗口交替。
- 五维（loadavg 6.75 污染窗口，仅机制对照）：吞吐 182,944 vs 136,889 ev/s（1.34×）；p50 13.6 vs 7.4 µs（1.84×）；
  p99 83.3 vs 19.4 µs（4.29×）；CPU 7,046 vs 7,170 ns/ev（**0.98×**）；RSS 5,084 vs 3,968 KB（1.28×）；正确性均 exact=1。
- **比值 ≤1.1× 未达**：libuv CV 77.84%、ours 40.29%，核 2 32 s 内 idle 仅 +5 jiffies（外部 `bench_channel_b` 抢占）；
  ns/ev 0.98× 证明两库事件模型同构、无结构性浪费。详见 `io-vs-libuv-2026-11-29.md`。
- CV 重测（上轮）：3 种窗口共 6 份数据，15 轮最低 14.69%，5 轮单次最低 5.03%；未出现 loadavg<1.0 窗口。**已被 §9.10 低窗口重测刷新**（200 ms×15 轮 7.49%，loadavg 0.62–0.78）。


### 9.10 低窗口 CV 重测（2026-11-29 09:28–09:39，@ `bc3cf88`）

- **窗口**：09:28 loadavg 0.94；09:31–09:38 0.62–0.78；09:39 起升至 1.20–1.43（rabbitmq/mysqld 服务重启，非 g++/bench）。测前均 `cat /proc/loadavg`。
- **CV 主证据**：`taskset -c 2`、16 对/1 worker/200 ms、15 轮 → 中位 **188,169 ev/s**、**CV 7.49%**、p50 8.6 µs / p99 15.3 µs、ns/ev 5,764、RSS 5,120 KB、exact=1。
- **5 轮**：同配置 CV **41.07%**（第 2 轮写者饿死，4,448 ev）；1 s 窗口 5 轮 CV **3.86%**，但 15 轮复验 **33.28%**（round 7/11 饿死）。1 s×5 的 3.86% 是 n=5 幸运样本，**不可宣称达标**。
- **物理下限**：单核 writer(main)+worker 两线程分时，CFS 量子 4–8 ms，15 轮中 0–2 轮写者只拿 ~60 ms 核时，轮值掉 1/3，CV 即跳 33%。需 isolcpus/独占核或写者限速，详见 `io-vs-libuv-2026-11-29.md §4`。
- **2 库**（libuv 1.48.0，同窗口 200 ms×15 轮）：吞吐 188,169 vs 72,310（2.60×，libuv CV 78.71% 不可比）；p50 8.6 vs 7.5（1.15×）；p99 15.3 vs 17.4（**0.88×**）；ns/ev 5,764 vs 10,451（**0.55×**）；RSS 5,120 vs 4,084（1.25×）；正确性均 exact=1。**比值 ≤1.1× 未达**（p50/RSS 超标；吞吐随窗口反转 0.57×–2.60×）。

### 9.11 CFS 相位锁修复 + 分核重测（2026-11-29 09:36–09:40，@ `cd55273`）

> §9.10 的「单核 7.49% / 33.28%」是 **bench 自身缺陷**（writer(main) 与 worker 同核 CFS 分时），
> 本节用方案 A 显式分核把该缺陷从测量中剔除；§9.10 的物理下限结论由本节替换。

- **方案 A（已落地，仅改 `bench/io/**`，未改 `src/**`）**：`sched_setaffinity` 把 writer 绑 `WRITER_CPU`、IOManager 启动后的全部线程绑 `WORKER_CPU`（实测 threads=3 → bound=2）；新增逐轮 `writer_pct`（写者线程 CPU / 写窗口墙钟，`schedstat` ns 级）作为「相位锁是否剔除」的判据；新增 `steal_pct` 观测（**WSL2 恒 0，不可用**）。默认 CPU=-1 保留旧口径。
- **相位锁剔除（主证）**：`WRITER_CPU=3 WORKER_CPU=2`、200 ms×15 轮（loadavg 0.67）→ writer_pct **中位 99.4%、最低 94.9%、15 轮全部 ≥90%**（旧口径饿死轮 ~30–50%）；中位 **389,415 ev/s**、**CV 6.68%**（同配置复验组 419,539 ev/s / **CV 10.01%**，两次都报、不挑低的）、p50 7.6/p99 23.9 µs、ns/ev 5,559、RSS 4,992 KB、exact=1。
- **5 轮 + 1 s**：200 ms×5 CV **8.59%**（writer_pct 最低 99.4）；1 s×15 CV **7.57%**（中位 321,839、writer_pct 最低 99.7）；1 s×5 **CV 1.13%**（loadavg 0.94，n=5 单点）。
- **变异（红→绿）**：同核 `WRITER_CPU=3 WORKER_CPU=3` → writer_pct 中位 **51.2%**/最低 51.0%、中位 190,014 ev/s（分核的 0.49×）、p99 69.4 µs；还原分核 → writer_pct 99.4%、389,415 ev/s。旧 33–41% CV 的机制被精确复现。
- **2 库（同窗口分核，200 ms×15 + 1 s×15）**：p50 **1.00× ✅**（7.6 vs 7.6，旧口径 1.15× 的差距消失）；p99 **0.62× ✅**（23.9 vs 38.6）；吞吐 0.66×（389,415 vs 589,435，libuv CV 7.97%）；ns/ev **1.59× ❌**（5,559 vs 3,500）；RSS **1.26× ❌**（4,992 vs 3,968 KB）；1 s 口径吞吐 0.63×、p99 2.63×、ns/ev 1.52×、RSS 1.26×。正确性均 exact=1。
- **CV 未达 <5% 的归因**：① 写者侧已恒 ≥99%，慢轮全部对应消费侧被外部抢占（K 组 loadavg 1.27→1.38 时 r15 事件崩到 124,609，writer_pct 仍 102.0%）；② libuv 同窗口 CV 7.97%/7.03% 与 ours 同量级（共模）；③ WSL2 无 isolcpus/cgroup、`steal` 不暴露。**未用剔除首轮/挑轮次凑数**。
- **物理下限（比值）**：吞吐/ns·ev 的 0.66×/1.59× 是 fiber 语义成本（每事件 epoll_wait→fiber park/resume→read→ET 重 arm，1 B 载荷摊不薄），要改需动 `src/network/io.cpp` 热路径；RSS +1,024 KB 是 16 fiber 栈 + P/M + `kEventBatch=1024` 数组 + 64 条带锁表的结构性常驻，本口径吞吐反低，**不能宣称「用内存换吞吐」**。详见 `docs/reports/t3/io-vs-libuv-2026-11-29.md`。

### 9.12 热路径优化：ET 重 arm 改为零超时探测 + 公平性限流（2026-11-29 10:35，@ cd55273）

- 改动（仅 src/network/io.cpp）：1) tickle() 只在新增更早 deadline 时打断（旧：任何 deadline 都写 eventfd）；2) pending_read 改粘性（事件唤醒 waiter 后不清）；3) register_wait 用它做零超时 poll 探测，命中直接 kReady 返回，免一次 EPOLL_CTL_MOD + 一次 park/resume；4) kFastWakeLimit=4 限流，达到后强制「入队 + MOD + park」并置 force_rearm（限流路径不探测，不置 force_rearm 会丢唤醒，实测算出 exact=0）。
- 数字（5 轮、分核 c3/c2、200 ms）：ns/ev 5,559 降到 4,272.9（loadavg 0.53；复验 4,473.9 @0.73）；同窗口 libuv 4,129.6 / 3,515.0，比值 1.03x 达标 / 1.27x 未达；吞吐 0.66x 升到 0.96x；p50 0.61x、p99 0.67x 达标；RSS 4,864 vs 3,712 = 1.31x 未达（fiber 栈池，concurrency 只读）；exact=1。
- 变异：kFastWakeLimit 4 改成 0，ns/ev 5,469.9 / 419,084 ev/s（红）；恢复 4 后 4,272.9 / 514,220（绿）。
- 取舍：kFastWakeLimit=8 可达 ns/ev 3,964（0.96x、吞吐 1.00x），但 p99 69.6 us（2.02x）；取 4 保尾部延迟。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `src/network/io.cpp:147-149`：`kRead` 分支 `POLLIN | POLLPRI` 与 `kWrite` 分支 `POLLOUT` 互换（读等待注册成写事件） |
| 红 | `GO2CPP_TEST_FILTER=io`（直编 `test_main.cpp + test_io.cpp + test_io_a2.cpp + io.cpp + io_backend.cpp`）→ **checks=5,134,258 failures=1,027,664**（`failed_children=2`；random 子进程 133,637 中 27,663 失败） |
| 还原 | `git checkout -- src/network/io.cpp` |
| 绿 | 同命令 → `[io-a2] A2 汇总: 四类 checks=5134258 failed=0 failed_children=0`、`[test] all checks passed` |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | ： 分支  与  分支  互换（读等待注册成写事件） |
| 红 | （直编 ）→ **checks=5,134,258 failures=1,027,664**（；random 子进程 133,637 中 27,663 失败） |
| 还原 |  |
| 绿 | 同命令 → 、 |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。
