# demo 01 · Go2Cpp GMP 全家桶（端口 30301）

> **一个进程、一套代码、七个可交互模块**：调度器 P/M/G、Fiber、并发原语、锁对照、
> GMP vs bento 双运行时、**30201 基座实例只读对照**、一键全场景并排表。
> 全部跑在 Go2Cpp 自己的 GMP 调度器上，暗色仪表盘每 500ms 自刷新。
> 所有数字都来自基座公开只读接口（`/debug/scheduler`、`/debug/events`、
> `Scheduler::metrics()`、`SchedulerObserver`），**没有一个写死的假数字**。

- **代码量**：**6,018 行 C++**（`main.cpp` + `src/*.cpp` + `src/*.hpp`，`wc -l` 实测，2026-12-04）
- **端口**：唯一固定端口 **30301**；bento 对照服务用内核分配的临时端口（每次启动不同）
- **只读**：30080 / 39115（douyin）、**30200 / 30201（gmp_demo 基座实例）**；不启动、不重启、不 kill
- **公网**：`https://8.148.80.173:30001/demo/01/`（前端全部相对路径，无需改配置）
- **UI 截图**：[`screenshot-h80.png`](screenshot-h80.png)（首屏，Playwright 1600×1000）、
  [`screenshot-h80-scenarios.png`](screenshot-h80-scenarios.png)（基座卡 + 一键全场景表）

![demo01 仪表盘](screenshot-h80.png)

---

# A. 如何运行（照着敲就能跑）

## A1. 前置检查（约 1 分钟）

### A1.1 基座与依赖已构建

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ls .build-gmp/libgo2cpp_runtime.a .build-gmp/libgo2cpp_network.a .build-gmp/libgo2cpp_bento_http.a
```

三个目标存在即可。若目录不存在，先执行 A2 的配置命令（会自动编依赖链）。
**bento 必须打开**（`-DGO2CPP_WITH_BENTO=ON`），否则 `go2cpp_bento_http` 不存在，
「GMP vs bento」两张卡不可用。

### A1.2 30201 的基座实例必须在跑（只读！）

本 demo 会通过真实 HTTP 读取 30201 的 `/debug/scheduler` 与 `/debug/events`，
做「**30301 自进程 vs 30201 基座实例**」的双份数据对照。**30201 不是本 demo 启动的**，
本 demo 只读它：

```bash
curl -s -m 2 http://127.0.0.1:30201/debug/scheduler | head -c 200
curl -s -m 2 http://127.0.0.1:30201/debug/events    | head -c 200
ss -ltnp | grep -E ':30200|:30201'
```

看到 `"ok":true` 与 `"pid":<数字>` 即可。正常运行时该 pid 是 **89055**（本次实测；
以你机器上的 `ss` 输出为准）。**不要重启 / 不要 kill 30201**——它是别的 demo 的服务。

> 30201 不可达时，本 demo 仍然能启动：基座卡会显示红色**结构化错误**
> （`error.code / endpoint / message / hint`），页面不白屏、数字保留上一帧。

### A1.3 端口与资源

| 端口 | 用途 | 本 demo 的行为 |
|---|---|---|
| **30301** | 业务 HTTP + Web UI + `/debug/scheduler` | 独占监听 `0.0.0.0:30301` |
| 30200 / 30201 | 基座 `gmp_demo` 的业务/调试端口 | **只读**，用 `http::Client` 拉 JSON |
| 30080 / 39115 | douyin | 不碰 |
| 临时端口 | 进程内 `bento::HttpServer` | `127.0.0.1:0`，内核分配，日志里给出实际端口 |

- CPU：建议 ≥4 核（`SchedulerConfig.processor_count = 4`，4 个常驻 M，另可补 1 个）；
- 内存：Fiber 100 / 1,000 档随便点；**10,000 档**每个 G 预留 1 MiB 虚拟地址、
  初始提交 64 KiB，合计约 **640 MiB 提交 + 10 GiB VA**。内存 < 2 GiB 的机器只点 1,000 档。

## A2. 编译（完整命令，可直接复制）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 配置（首次或根 CMake 改动后跑一次）
cmake -S . -B .build-gmp -DGO2CPP_WITH_BENTO=ON

# 2) 构建（只编 demo 及其依赖）
cmake --build .build-gmp --target demo01_gmp -j4
```

期望最后一行：

```text
[100%] Built target demo01_gmp
```

产物：`.build-gmp/demo01_gmp`。编译选项 `-Wall -Wextra`，本次验收 **0 error 0 warning**：

```bash
cmake --build .build-gmp --target demo01_gmp -j4 2>&1 | grep -c warning   # 期望 0
```

> **为什么编译命令是 `.build-gmp`**：根 `CMakeLists.txt` 的 demo 注册块会把
> `demo/01-gmp` 作为子目录加入主构建（要求顶层 `main.cpp` 存在）；本 demo 的
> 入口因此放在 `demo/01-gmp/main.cpp`，其余实现放 `src/`。

### 可选：完全独立构建（不碰主仓构建目录）

```bash
cmake -S demo/01-gmp -B .build-h80-gmp -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_DEMOS=OFF
cmake --build .build-h80-gmp --target demo01_gmp -j8
./.build-h80-gmp/demo01_gmp
```

## A3. 运行

### A3.1 先确认 30301 空闲

```bash
ss -ltn | grep ':30301' || echo "30301 free"
```

有输出就先停掉占用者（**按 pid kill，不要 `pkill -x`**，见 A6）。

### A3.2 启动（前台或后台）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 前台：Ctrl-C 退出
./.build-gmp/demo01_gmp

# 后台：
setsid ./.build-gmp/demo01_gmp >/tmp/demo01.out 2>/tmp/demo01.err </dev/null &
echo $!
```

**没有必需的环境变量**。唯一可选参数 `--port <n>` 只用于调试（默认 30301；
公网反代按 30301 配置，不要改）。

### A3.3 确认启动成功

```bash
curl -s localhost:30301/healthz
```

期望（gid / tid / uptime 每次不同）：

```json
{"ok":true,"service":"demo01-gmp","gid":257,"os_tid":123004,"uptime_ms":2007,"http_port":30301}
```

启动日志（stderr）末尾三行：

```text
[Scheduler] 检测到 2 个同时运行的 Scheduler；默认契约要求进程级唯一，请优先使用 ...
[demo01] bento 对照服务已启动 http://127.0.0.1:44347
[demo01] gmp demo started: P=4 workers=5 http=0.0.0.0:30301 bento=42401
[demo01] 面板: http://127.0.0.1:30301/  public: https://8.148.80.173:30001/demo/01/
```

> 第一条警告是**真实情况**：bento 的 `HttpServer` 内部也有自己的 `IOManager`（4 个 P），
> 所以进程里同时存在两个 Scheduler。本 demo 把它们当作**两个独立运行时**对照，
> 不假装只有一个。

## A4. 浏览器打开哪个地址

| 环境 | 地址 |
|---|---|
| 本机 | <http://127.0.0.1:30301/> |
| 公网（反代） | <https://8.148.80.173:30001/demo/01/> |

首屏应当看到（1600×1000 截图见 [`screenshot-h80.png`](screenshot-h80.png)）：

- 顶部状态条：`实时`、`P 4 · M 4~5 · G …`、CPU、线程、RSS、端口 30301、运行秒数；
- 14 个操作按钮（顶部两行）+「一键全场景对照」「立即采集」「暂停」「清空曲线」；
- 6 张模块卡片：① 调度器、② Fiber、③ sync::Mutex、④ ConditionVariable、
  ⑤ Channel/Future、⑥ 双对照；**每张卡标题下都标注数据来源 `file:line`**；
- 「基座实例 30201」面板：外部 pid、P/M、runnable、event seq、park/wake、G 创建/完成；
- 「一键全场景对照」表格：锁 + 双运行时并排 7 行；
- 实时曲线大图、Fiber 历史表、运行时对照历史表、P/M 表、原语指标表、事件时间线。

页面每 **500ms** 拉一次 `./api/snapshot`；请求失败时右上角变红「离线」，
**保留上一帧**，不会白屏。

## A5. 每个按钮点下去会看到什么（逐条）

> 所有按钮都是 `POST`（`curl -X POST` 同效），返回 JSON 里有 `note`。
> 点完等 1–3 秒看卡片变化；数字会随机器负载浮动，下表的量级是 4 核 WSL2 实测。

### A5.1 顶部按钮

| 按钮 | 实际请求 | 预期结果（真实字段） |
|---|---|---|
| **＋2000 微任务** | `POST /api/scheduler/work?n=2000` | `accepted=2000`；1–2 秒内 `runnable_total` 冲到几十~几百，`task_runs` 快速增长，曲线起尖峰；约 2–5 秒回落。每个 unit 都是 `Scheduler::spawn` 的 G。 |
| **＋100 Fiber(sleep 20ms)** | `POST /api/spawn?n=100&ms=20` | `accepted=100`；`events.suspended` 增加约 100+；`fibers_alive` 短暂上升；`thread_count` 不涨（M 不被占）。 |
| **＋200 park(80ms)** | `POST /api/park?n=200&ms=80` | `accepted=200, sleep_ms=80`；`park 累计` +200；80ms 后 `fibers_alive` 回落；**M 不被占用**：线程数仍约 14–20。 |
| **Fiber 1000 并发** | `POST /api/fiber?n=1000&mode=io&sleep=5&work=2000` | `accepted=1000`；卡片 `完成 1000`、墙钟约 5–20ms、加速比约 **50–500×**（sleep=5ms 时理论串行 ≈5.3s）；历史表新增一行。 |
| **Fiber 10000 并发** | `POST /api/fiber?n=10000&mode=io&sleep=3&work=1000` | `accepted=10000`；墙钟约 0.3–1s，加速比约 10–40×，`peak_inflight` 接近 10000；内存约 640 MiB 提交。 |
| **Mutex 压测** | `POST /api/primitive?key=mutex&n=5000&concurrency=8` | `ops=5000`、`ops/s` 数万~数十万、`平均等待` < 1ms、`超时` 0（偶尔 1–2 个 100ms 超时正常）。 |
| **CondVar 压测** | `POST /api/primitive?key=condvar&n=3000&concurrency=6` | `ops` 约 3000–6000；`超时` 可能几十（消费者 `WaitFor(20ms)` 醒来队列空，**属正常背压**）。 |
| **Channel 压测** | `POST /api/primitive?key=channel&n=5000&concurrency=8` | `ops` 约 5000–10000；`超时` 可能几百（消费者抢在生产者前 `RecvFor(50ms)` 超时），`note` 说明「已计入指标，不算失败」。 |
| **Future 压测** | `POST /api/primitive?key=future&n=2000&concurrency=8` | 每条链 3 级 `MakePromise`；`ops=2000`，`平均等待` 很小。 |
| **一键压测 5 场景** | `POST /api/preset` | 顺序跑 mutex / rwmutex / condvar / channel / future（各 n=1000、并发 4、预算 5s）；进度 0→100%；最后 `一键压测：5/5 完成`。 |
| **一键全场景对照** | `POST /api/allscenarios` | 后台依次跑「锁对照 → 双运行时对照」，约 3–10 秒出 **7 行并排表**（见 A5.3）。运行中按钮返回 `busy` 不会重复叠加。 |
| **sync vs std::mutex** | `POST /api/lockcompare?n=2000&concurrency=8` | 约 2.6–5 秒出结果。`concurrency=8 > P=4` 时 `std::mutex` 侧常**停摆**：`std 停摆 = 是（M 被卡死）`，verdict 明确写原因。这是刻意展示的必然结果，不是 bug；泄漏线程要重启服务才清（页面标 `thread_leaked=true`，后续不再堆积）。 |
| **GMP vs bento (io)** | `POST /api/bench?conc=16&n=96&kind=io&ms=20&work=20000` | 两侧同时跑，约 2–4 秒；`GMP P50` / `bento P50` 与吞吐；历史表新增一行（倍率 = bento P50 / GMP P50）。**预期接近**：bento 内部也是 fiber 调度器。 |
| **GMP vs bento (work)** | `POST /api/bench?conc=16&n=96&kind=work&ms=0&work=50000` | 纯 CPU；两侧都受 4 P 限制，P50 接近；不预设 GMP 一定赢。 |
| **清零计数** | `POST /api/reset` | 清零 work/park/spawn 计数、调度器事件、曲线、原语指标、Fiber 历史、对照历史、全场景表；**不重置调度器与服务**。 |

### A5.2 面板内按钮

| 按钮 | 实际请求 | 预期结果 |
|---|---|---|
| **立即采集**（基座卡） | `POST /api/baseline` | 同步拉一次 30201；`请求耗时` 约 1–900ms；失败时红色错误块显示 `code / endpoint / 原文 / 排查`，旧数据保留并标 `stale`。 |
| **暂停 / 继续**（曲线） | 纯前端 | 曲线停止重绘，数字仍每 500ms 更新；按钮变「继续」。 |
| **清空曲线** | `POST /api/reset` | 7 个 canvas 立即清空，历史表回到空态；调度器与服务不重启。 |

### A5.3 「一键全场景对照」实测表（2026-12-04 21:48，4 核 WSL2，n=500/32）

点完按钮约 3–10 秒后，表格长这样（数值每次运行不同，字段与算法不变）：

| 场景 | 指标 | 左 | 右 | 单位 | 胜出 | 备注 |
|---|---|---:|---:|---|---|---|
| 锁对照 | ops | 500 | 500 | ops | 平 | 同 n=500，并发=4 |
| 锁对照 | P50 | 5.88 | 0.38 | us | 右 | 每次加锁等待的中位值 |
| 锁对照 | std 线程泄漏 | 否 | 否 | bool | - | 并发=4 未超过 M 数，本次未停摆；concurrency≥8 可观察停摆 |
| 运行时对照 | P50 | 6.671 | 6.599 | ms | 右 | 同端点 `/bench/payload`，conc=8，n=32 |
| 运行时对照 | 吞吐 | 1098.99 | 1157.39 | req/s | 右 | 两侧客户端线程同时压，共享同一台机器 |
| 运行时对照 | 错误率 | 0.00 | 0.00 | % | 平 | bento 短连接偶发 EBADF 会如实计入 |
| 运行时对照 | 完成数 | 32 | 32 | req | - | n=32，ms=5，work=500 |

> 上表由 `AllScenarios::Run`（`src/all_scenarios.cpp:232`）从
> `LockCompare::StatusJson()` / `RuntimeBench::StatusJson()` 解析真实 JSON 生成；
> `params` 会原样回显，任何人可用同一组参数复跑：
> `curl -s -X POST 'localhost:30301/api/allscenarios?lock_n=500&lock_conc=4&bench_n=32&bench_conc=8&bench_ms=5&bench_work=500'`

## A6. 停止与清理

```bash
# 前台：Ctrl-C
# 后台：按 pid 优雅停止
pgrep -x demo01_gmp
kill <pid>            # SIGTERM
# 等 1–2 秒；无响应才 kill -9 <pid>
```

服务收到 SIGINT/SIGTERM 后依次：停全场景执行器 → 停 30201 探针 → 停采样器 →
`io.Shutdown()` → 停 bento → 退出，最后一行日志 `[demo01] stopped`。

清理：

```bash
rm -f /tmp/demo01.out /tmp/demo01.err
# bento 临时端口随进程退出释放；30201 不受影响
```

**不要** `pkill -x demo01_gmp` 批量杀（可能误伤同名进程）；只按 pid 杀。

## A7. 常见问题（排障）

| 现象 | 原因 / 处理 |
|---|---|
| `ListenTCP(0.0.0.0:30301) failed` | 30301 被占。`ss -ltnp \| grep 30301` 找到 pid，按 A6 停掉；不要 `pkill -x`。 |
| 基座卡红色 `unreachable` / `Broken pipe` | 30201 没起或被占。`curl -s localhost:30201/debug/scheduler` 复核；本 demo **只读** 30201，不会替你启动它。 |
| 页面一直「离线」 | 服务没起、端口不对，或反代路径没带尾斜杠。本机先 `curl localhost:30301/healthz`。 |
| 数据不刷新 / 曲线不动 | 检查右上角是否「离线」；是否点了「暂停」（按钮应显示「继续」）；浏览器 Console 是否有 JS 错误（页面会把错误写进底部 verdict 区）。 |
| 点「Fiber 10000」页面卡一下 | 10k G 创建需要 40–100ms，500ms 轮询可能错过峰值；属正常。内存不足时页面会显示创建失败数，不会伪造完成数。 |
| 「std 停摆 = 是」后按钮变慢 | 泄漏的 std::mutex 线程 + 独立 Scheduler 仍在；点「清零计数」不会杀掉它，**重启服务最干净**。 |
| bento 侧 error_rate 约 1% | httpserver 短连接 accept 队列竞态，已如实展示；不影响 GMP 主服务。 |
| 公网 404 | 反代需要把 `/demo/01/` 前缀剥掉后转发到 `127.0.0.1:30301`；前端已用相对路径，无需改 HTML。 |
| 30201 的 pid 不是 89055 | 正常：pid 取决于那台机器上的 gmp_demo 进程。UI 显示的是**实测 pid**，本 README 的 89055 只是 2026-12-04 的样本。 |

## A8. 验收脚本

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/verify_demo01.py            # 全量（含 10k Fiber / 一键压测 / 全场景）
python3 scripts/verify_demo01.py --quick    # 快速冒烟（跳过 10k 与 preset）
```

期望最后一行：

```text
checks=69 failures=0
```

脚本覆盖（≥20 项，实际 69 项）：30201 可达与字段来源、UI 字节/卡片/画布、
snapshot schema 与 P/M/G、曲线、`/debug/scheduler`、负载前后数值变化、三个注入按钮、
Fiber 100/1000/10000、6 个原语、一键压测、锁对照、运行时对照、一键全场景并排表、
30201 结构化错误自检、404、参数夹紧、历史表。

手工复跑：

```bash
curl -s localhost:30301/ | wc -c                                   # > 5000（本次 38588）
curl -s localhost:30301/api/snapshot | head -c 400                 # 真实 JSON
curl -s localhost:30301/api/baseline | head -c 400                 # 30201 双 endpoint 数据
curl -s localhost:30301/api/baseline/selftest                      # 结构化错误样例
curl -s -X POST 'localhost:30301/api/allscenarios?lock_n=100&bench_n=8&bench_ms=2&bench_work=100'
```

---

# B. 讲解意义（给评委 / 面试官看的）

## B1. 这个 demo 展示基座的什么能力

**一句话**：把 Go 风格 GMP 运行时（P/M/G、work-stealing、park/wake、sysmon、
fiber-aware 同步原语）和两套 HTTP 运行时（GMP fiber server vs bento 线程/IO 运行时）
放进**同一个可观测进程**，用真实负载与真实调试接口证明「调度确实发生了」。

3–5 条要点：

1. **调度器是真的**：4 个 P、4 个常驻 M + 1 个补充 M，`Scheduler::metrics()`
   的 `task_runs / local_queue_pops / steal_pops` 与 `SchedulerObserver` 事件
   全部来自基座，不是 demo 自己维护的计数器；
2. **park 是真的**：Fiber 里的 `sleep_for` 被基座 hook 成 `nanosleep` → park G →
   让出 M；200 个 G 同时 sleep 80ms，线程数不涨（用 `/api/park` 现场验证）；
3. **并发原语是 fiber-aware 的**：`sync::Mutex::LockFor` 竞争时 park G，
   而 `std::mutex` 阻塞整个 M——同一个负载、同一并发数，后者会停摆，页面如实标红；
4. **双运行时对照**：同一个业务端点 `/bench/payload`，GMP 版与 bento 版各自测
   P50/P99/P999/吞吐；不预设谁赢，实测值并排展示；
5. **外部基座只读对照**：30201 的 `gmp_demo` 是**另一个真实进程**，本 demo 用
   `http::Client` 拉它的 `/debug/scheduler` 与 `/debug/events`，把「外部 pid /
   event seq / park-wake 累计」和本进程并排展示；30201 挂了，页面显示结构化错误
   而不是白屏或假数据。

## B2. 对应 `src/**` 的哪些文件/类（file:line 表）

### B2.1 demo 调用点 → 基座定义

| 能力 | demo 调用点（file:line） | 基座定义 / 关键实现（file:line） | 作用 |
|---|---|---|---|
| 调度器快照（P/M/G、runqueue、steal、sysmon） | `demo/01-gmp/src/scheduler_probe.cpp:426` `DebugSchedulerJson()` | `include/go2cpp/concurrency/scheduler/scheduler.hpp:1000` `class Scheduler`；`:420` `SchedulerMetrics` | 只读公开接口，不做推测 |
| 调度事件时间线 | `demo/01-gmp/src/scheduler_probe.cpp:35` `DemoObserver::OnEvent` | `include/go2cpp/concurrency/scheduler/scheduler.hpp:183` `SchedulerEvent`；`:201` `SchedulerObserver` | 回调里只原子累加 + 定长环 |
| spawn G（所有负载） | `demo/01-gmp/src/fiber_lab.cpp:161`；`demo/01-gmp/src/primitives_lab.cpp:71`；`demo/01-gmp/main.cpp:704` | `include/go2cpp/concurrency/scheduler/scheduler.hpp:1160` `Scheduler::spawn` | 每个 unit / 每个请求都是 G |
| Fiber 生命周期 | `demo/01-gmp/src/fiber_lab.cpp:126` `sync::WaitGroup` | `include/go2cpp/concurrency/fiber.hpp:283` `class Fiber`；`include/go2cpp/sync.hpp:509` `WaitGroup` | 创建、park、resume、汇合 |
| 调度器注入（CPU 微任务） | `demo/01-gmp/main.cpp:141` `SubmitWork` | `scheduler.hpp:1160` spawn + `:430` `steal_pops` | 制造 runqueue 尖峰 |
| Mutex（fiber-aware） | `demo/01-gmp/src/primitives_lab.cpp:77` `LockFor` | `include/go2cpp/sync.hpp:294` `class Mutex` | 竞争时 park G 而非阻塞 M |
| RWMutex | `demo/01-gmp/src/primitives_lab.cpp:116` `RLockFor` / `:128` `LockFor` | `include/go2cpp/concurrency/rwmutex.hpp:117` `RWMutex`；`:310` `RLockFor` | 读多写少场景 |
| ConditionVariable | `demo/01-gmp/src/primitives_lab.cpp:189` `WaitFor` | `include/go2cpp/sync.hpp:449` `class ConditionVariable` | 有界队列生产/消费 |
| WaitGroup | `demo/01-gmp/src/primitives_lab.cpp:220` | `include/go2cpp/sync.hpp:509` `class WaitGroup` | 并发汇合 |
| Channel | `demo/01-gmp/src/primitives_lab.cpp:250` `MakeChannel` | `include/go2cpp/concurrency/channel_data_plane.hpp:666` `class Channel` | 有界管道 + 背压 |
| Future / Promise | `demo/01-gmp/src/primitives_lab.cpp:323` `MakePromise` | `include/go2cpp/concurrency/future.hpp:1345` `MakePromise` | 三级依赖链 |
| sync vs std::mutex 对照 | `demo/01-gmp/src/lock_compare.cpp:165` sync / `:186` std | `include/go2cpp/sync.hpp:294`；`<mutex>` | 同一负载两种锁语义 |
| GMP HTTP 服务（30301） | `demo/01-gmp/main.cpp:585` 路由注册；`:578` `ListenTCP` | `include/go2cpp/network/http.hpp:743` `class Server`；`include/go2cpp/network/io.hpp:231` `IOManager` | 一连接一 G |
| HTTP 客户端（压测 + 30201） | `demo/01-gmp/src/runtime_bench.cpp:199`；`demo/01-gmp/src/baseline_probe.cpp:142` | `include/go2cpp/network/http.hpp:487` `class Client` | 真实 TCP 请求，不 mock |
| GMP vs bento | `demo/01-gmp/src/runtime_bench.cpp:96` | `include/go2cpp/bento/net/http_server.hpp:176` `class HttpServer` | 同端点、两个独立运行时 |
| 30201 JSON 解析 | `demo/01-gmp/src/baseline_probe.cpp:142` `ProbeOnce` | `include/go2cpp/json/parser.hpp:1021` `Parser::Parse` | 用基座 JSON，不手搓正则 |
| 30201 的调试端点提供方（只读） | 本 demo **不启动** DebugServer | `include/go2cpp/debug/debug_server.hpp:107` `DebugServer`；`:173` `/debug/scheduler`、`/debug/events` 路由 | 30201 的 gmp_demo 用它 |
| sleep → park 的 hook | `demo/01-gmp/CMakeLists.txt:63-67` 直接链接 `go2cpp_hook` | `include/go2cpp/network/hook.hpp:397` `nanosleep_f`；`:257` `SetOpEnabled` | Fiber 里 sleep 不阻塞 M |
| 仪表盘 | `demo/01-gmp/src/dashboard.hpp:22` | — | 内联 HTML/CSS/JS，零外部依赖 |

### B2.2 新增的两个模块（本次 H80）

| 模块 | 文件 | 作用 |
|---|---|---|
| 外部基座探针 | `demo/01-gmp/src/baseline_probe.hpp/.cpp`（145 + 391 行） | 独立线程 + `http::Client` 拉 30201 的两个 endpoint；字段 provenance；结构化错误；`stale` 保留上一帧 |
| 一键全场景 | `demo/01-gmp/src/all_scenarios.hpp/.cpp`（106 + 424 行） | 顺序跑锁对照 + 双运行时；从真实 StatusJson 解析；7 行并排表 + params 回显 |

## B3. 技术难点与设计取舍

1. **为什么用 hook，而不是改业务代码？**
   Go 程序员写 `time.Sleep` 时并不关心「这会阻塞线程」——运行时替他把 G park 掉。
   C++ 没有运行时接管 `nanosleep`，基座用 `LD_PRELOAD` 式符号替换（`go2cpp_hook`）
   把 `nanosleep/clock_nanosleep` 换掉。可执行文件**直接链接** `go2cpp_hook` 并加
   `LINKER:--no-as-needed`（`demo/01-gmp/CMakeLists.txt:63-67`），否则链接器可能
   把 hook 优化掉，Fiber 里的 sleep 就退化成真阻塞。取舍：换来了「业务代码零改动」，
   代价是链接顺序/符号可见性变成硬约束。

2. **为什么持有 `std::mutex` 时不能 park？**
   基座的 `sync::Mutex::LockFor` 在竞争时把当前 G 挂起、让出 M（`sync.hpp:294`）。
   `std::mutex` 只认识 OS 线程：等锁的 G 把整个 M 卡在 `lock()` 上，持锁 G 再也
   排不上队——`lock_compare.cpp` 故意展示这个停摆，并用独立线程 + 超时 detach
   把伤害限制在实验内。**结论**：Fiber 代码里只能用 `sync::Mutex`；这条不是风格
   建议，是正确性约束。

3. **work-stealing 如何降低尾延迟？**
   4 个 P 各自有本地队列；空闲 P 从别的 P 偷 G（`SchedulerMetrics.steal_pops`，
   `scheduler.hpp:430`）。本 demo 的 `/api/scheduler/work` 会制造不均衡负载，
   `steal 占比` 与 `P 状态` 直接显示偷取是否发生。取舍：偷取有原子竞争开销，
   所以基座还有 runnext 快速槽/inbox 亲和（`scheduler.hpp:432-445`），demo 的
   M 表里能看到 `affinity_hits`。

4. **「理论串行」怎么算才不糊弄？**
   单次 800 次浮点累加只有约 1µs，`steady_clock` 分辨率会把样本压成 0，
   导致加速比出现 0.07× 的假象。`fiber_lab.cpp:112-140` 对低于 0.25ms 的样本
   按 2 的幂批量重复取平均（仍是真实执行时间），并把字段命名为
   `serial_estimate_ms`、注释写「外推」。取舍：不追求「看起来很爽的 100×」，
   只保证样本可测、口径可解释。

5. **10,000 个 Fiber 的栈怎么不炸？**
   默认 8 MiB VA/个会让 10k 档直接 80 GiB。`main.cpp:656` 显式设
   `fiber_stack_size=64KiB`、`reserve=1MiB`，10k ≈ 640 MiB 提交 / 10 GiB VA，
   并在 README 里写清内存前提。

6. **为什么要读 30201，而不是在本进程里再 new 一个 Scheduler？**
   本进程里再 new 一个 Scheduler 也能造出「第二个实例」，但那是**同一进程内的
   自证**；30201 是基座自己 `gmp_demo` 的**另一个进程**（pid 89055），它的
   `/debug/scheduler`、`/debug/events` 由基座 DebugServer 提供。用真实 HTTP +
   基座 `json::Parser` 读取，才是「外部基座实例」的证据。取舍：多了一个外部依赖，
   所以 30201 不可达时必须**结构化降级**（`baseline_probe.cpp` 的 error 契约），
   而不是白屏或编造数字。

## B4. 和工业界对标

| 维度 | 本 demo / Go2Cpp 基座 | Go runtime | Linux / 其他 |
|---|---|---|---|
| 调度单元 | G（Fiber）+ P（逻辑处理器）+ M（OS 线程） | 同样是 GMP 模型 | 线程/协程库（如 Java 虚拟线程） |
| 本地队列 + 偷取 | `SchedulerMetrics.local_queue_pops / steal_pops` | 每个 P 一个 runq，空闲 P 偷一半 | work-stealing 线程池（如 TBB） |
| 阻塞系统调用 | hook `nanosleep` → park G，M 去跑别的 G | netpoller / sysmon 把 M 与 P 分离 | epoll/IOCP 事件循环；bento 用固定 worker |
| 定时器 | sleep 被 hook 成 park，由 timer 唤醒 | runtime timer + netpoll | `timerfd` / IOCP timer |
| 监控 | `SchedulerObserver` + `/debug/scheduler` + `/debug/events` | `runtime/trace`、`GODEBUG=schedtrace` | eBPF / perf |
| 同步原语 | `sync::Mutex` 等 park G；`std::mutex` 阻塞 M | `sync.Mutex` 与 goroutine 调度器协作 | 语言无关的 pthread mutex |
| 第二运行时 | bento `HttpServer`（独立 IOManager/worker 线程） | 无（单一 runtime） | 同进程混合事件循环与线程池 |

**同**：GMP 形状、work-stealing、park/wake、sysmon 式监控、fiber-aware 锁。
**异**：Go 的调度器在 runtime 内部、GC 与栈增长全自动；C++ 基座用 hook 替换
阻塞调用、栈大小需显式配置、没有 GC；本 demo 还刻意保留一个「线程阻塞版」
运行时（bento）做对照，Go 里没有对应物。

## B5. 可复算的数字（2026-12-04，4 核 WSL2 实测）

> 这些数字随机器负载变化；字段名与算法固定，按命令可复跑。
> 所有数字来自 `/api/snapshot`、`/debug/scheduler`、30201 的真实响应。

| 指标 | 实测样本 | 复跑命令 |
|---|---|---|
| C++ 行数 | **6,018** | `wc -l demo/01-gmp/main.cpp demo/01-gmp/src/*.cpp demo/01-gmp/src/*.hpp \| tail -1` |
| 首页字节 | **38,588** | `curl -s localhost:30301/ \| wc -c` |
| 编译 | **0 error 0 warning** | `cmake --build .build-gmp --target demo01_gmp -j4 2>&1 \| grep -c warning` |
| 验收 | **69 checks / 0 failures** | `python3 scripts/verify_demo01.py` |
| Fiber 100（io, sleep=3ms） | 墙钟 **5.19ms**、加速 **61.52×** | `curl -s -X POST 'localhost:30301/api/fiber?n=100&mode=io&sleep=3&work=500'` 后读 snapshot |
| Fiber 1,000（cpu, work=20000） | 串行样本 **0.026ms**、理论 **26.02ms**、实际 **8.16ms**、加速 **3.19×** | `curl -s -X POST 'localhost:30301/api/fiber?n=1000&mode=cpu&sleep=0&work=20000'` |
| Fiber 10,000（io） | 墙钟 **333.6ms**、加速 **36.65×**、peak 10000 | `curl -s -X POST 'localhost:30301/api/fiber?n=10000&mode=io&sleep=1&work=100'` |
| 30201 外部 pid | **89055**（外部进程，非本 demo） | `curl -s localhost:30201/debug/scheduler \| python3 -m json.tool \| head -3` |
| 30201 event seq | **119,942**（持续增长） | `curl -s localhost:30201/debug/events \| python3 -m json.tool` |
| 30201 park/wake | **9,668 / 9,667**（近似成对，差值是仍在 park 的 G） | 同上，`totals.park_total / wake_total` |
| 本进程 P/M | **4 P / 4~5 M**（常驻；max_workers=8，阻塞 M 时按需补充） | `curl -s localhost:30301/api/snapshot` 的 `scheduler` 段 |
| 一键全场景 | **7 行**（锁 3 + 运行时 4） | `curl -s -X POST 'localhost:30301/api/allscenarios?lock_n=100&bench_n=8&bench_ms=2&bench_work=100'` |

**为什么这些数字可信**：

- `scheduler.processor_count / worker_count / runnable_total / metrics.task_runs`
  来自 `Scheduler` 的公开只读方法（`scheduler.hpp:1000`），不是 demo 计数器；
- `events.started / suspended / completed` 来自 `SchedulerObserver` 回调
  （`scheduler_probe.cpp:44`），与 `SchedulerEvent` 一一对应；
- 30201 的 `pid/event_seq/park_total` 来自真实 HTTP 响应（`baseline_probe.cpp:142`），
  verify 会直连 30201 比对 pid，并检查 provenance 字段；
- 负载变化验证：verify 注入 `work=800 + spawn=40 + park=40` 前后各读一次
  snapshot，断言 `task_runs / events.started / counters.work_submitted` 都变大
  （`scripts/verify_demo01.py` 的 `data.change.*` 三项）。

---

## 附：目录结构

```text
demo/01-gmp/
├── CMakeLists.txt              # 独立工程 + 可被主工程 add_subdirectory
├── main.cpp                    # 入口 + 路由 + 生命周期（747 行）
├── README.md                   # 本文件
├── screenshot-h80.png          # 1600×1000 Playwright 截图
└── src/
    ├── common.hpp/.cpp                 # 时钟/JSON/查询/响应/分位数/环形缓冲（554 行）
    ├── scheduler_probe.hpp/.cpp        # 调度器探针 + 500ms 采样（596 行）
    ├── fiber_lab.hpp/.cpp              # Fiber 实验 + 批量化串行基线（432 行）
    ├── primitives_lab.hpp/.cpp         # 6 个原语压测 + 一键压测（906 行）
    ├── lock_compare.hpp/.cpp           # sync::Mutex vs std::mutex（451 行）
    ├── runtime_bench.hpp/.cpp          # GMP vs bento 同端点压测（502 行）
    ├── baseline_probe.hpp/.cpp         # 30201 外部基座实例探针（536 行）
    ├── all_scenarios.hpp/.cpp          # 一键全场景并排表（535 行）
    └── dashboard.hpp                   # 内联暗色 UI（759 行）
```

## 附：端点清单

| 方法 | 路径 | 作用 |
|---|---|---|
| GET | `/` | 暗色仪表盘 |
| GET | `/healthz` | 存活探针 |
| GET | `/api/snapshot` | 聚合快照（scheduler + 6 模块 + baseline + allscenarios） |
| GET | `/debug/scheduler` | 只含调度器事实的 JSON |
| GET/POST | `/api/scheduler/work?n=2000` | 注入 CPU 微任务（上限 50000） |
| GET/POST | `/api/spawn?n=100&ms=20` | 起短 Fiber（上限 5000） |
| GET/POST | `/api/park?n=200&ms=80` | 起 park Fiber（上限 2000） |
| GET/POST | `/api/fiber?n=1000&mode=io&sleep=5&work=2000` | Fiber 实验（n ≤ 20000） |
| GET/POST | `/api/primitive?key=mutex&n=5000&concurrency=8` | 单原语压测 |
| GET/POST | `/api/preset` | 一键压测 5 场景 |
| GET/POST | `/api/lockcompare?n=2000&concurrency=8` | sync vs std::mutex |
| GET/POST | `/api/bench?conc=16&n=96&kind=io&ms=20&work=20000` | GMP vs bento |
| GET/POST | `/api/allscenarios?lock_n=100&bench_n=8&...` | 一键全场景并排表 |
| GET/POST | `/api/baseline` | 30201 只读探针（POST 同步刷新） |
| GET | `/api/baseline/selftest` | 坏端点结构化错误自检 |
| GET/POST | `/api/reset` | 清零计数与历史（不重置调度器） |
| GET | `/bench/payload?ms=20&work=20000` | 两侧共用的业务端点 |
