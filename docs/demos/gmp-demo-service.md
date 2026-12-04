# Go2Cpp 基座能力演示服务（gmp-demo）

> 位置：`examples/gmp_demo/main.cpp`　构建目标：`gmp_demo`　验证时间：2026-12-04 20:2x（WSL2）
> 基线：`feat/isolated` @ `8572bbf3`　构建目录：`.build-gmp`（Release, `GO2CPP_BUILD_EXAMPLES=ON`, `GO2CPP_DEBUG_DUMP=ON`）

## 1. 这是什么

一个**完全不依赖 douyin / MediaMTX / 隧道 / 生产 DB** 的独立进程，用基座 API 同时演示三件事：

1. **GMP 调度**：`IOManager(SchedulerConfig{processor_count=4})` 起 4 个 P、4 个常驻 worker；
   HTTP 接入、业务 handler、`/spawn` 发出的子任务全部是 G（Fiber）；
2. **Hook 协作式阻塞**：`/park`、`/hold` 里的 `std::this_thread::sleep_for` 被 hook 拦截成
   `nanosleep -> IOManager::WaitFor -> Fiber park`，park 期间 M 被释放给其它 G；
3. **DebugServer 只读探针**：`RegisterScheduler` / `RegisterIOManager` / `RegisterMutex`
   把运行中的调度器、IOManager、互斥锁暴露到 `127.0.0.1:30201/debug/*`。

代码只写 `examples/gmp_demo/main.cpp` 一个文件（约 640 行，含注释），没有改 `src/`、`include/`、`user/`。

## 2. 端口分配（与 douyin 硬隔离）

| 端口 | 用途 | 绑定 | 说明 |
|---|---|---|---|
| **30200** | 业务 HTTP | `0.0.0.0` | 本 demo 新增；douyin 不监听此端口 |
| **30201** | Debug HTTP | `127.0.0.1` | 由 `DebugServer::DefaultHttpPort()` 读取 `GO2CPP_DEBUG_HTTP_PORT=30201`；默认值是 39101 |
| 30080 | douyin 业务 | `127.0.0.1` | **未触碰**（启动前后 `ss` 确认仍是 pid 4494） |
| 39115 | douyin debug | `127.0.0.1` | **未触碰**；代码里显式检查 `debug_port == 39115` 就拒绝启动 |

> `DebugServer` 的默认端口是 **39101**（见 `include/go2cpp/debug/debug_server.hpp:170` 注释），
> 不是 39115。启动命令用环境变量把 debug 端口固定成 **30201**，避免与任何 39xxx 服务混淆。

## 3. 构建

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-gmp          # 复用既有配置：Release + EXAMPLES=ON + DEBUG_DUMP=ON
cmake --build .build-gmp --target gmp_demo -j4
```

真实结果（`.build-gmp` 已存在时的增量构建）：

```text
[100%] Building CXX object CMakeFiles/gmp_demo.dir/examples/gmp_demo/main.cpp.o
[100%] Linking CXX executable gmp_demo
[100%] Built target gmp_demo
```

- 0 error；`-Wall -Wextra -Wpedantic` 下 0 warning；
- 只追加了 `cmake/Go2CppModules.cmake` 末尾一个 `gmp_demo` 目标（`GO2CPP_BUILD_EXAMPLES` 保护），
  未改任何既有目标的语义；
- 链接 `go2cpp_runtime`（INTERFACE 聚合库，含 scheduler/fiber/sync/io/network/debug/hook）。

## 4. 启动 / 停止

```bash
# 启动（业务 30200，debug 30201；日志 /tmp/gmp-demo.log）
cd /UserData/CodexWorkSpace/Go2cpp
setsid nohup env GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo \
  > /tmp/gmp-demo.log 2>&1 < /dev/null &
echo $! > /tmp/gmp-demo.pid

# 就绪确认（两个都应返回 200）
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:30200/healthz
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:30201/debug/scheduler

# 停止（只杀自己起的 pid，不使用 pkill -x）
kill "$(cat /tmp/gmp-demo.pid)"
```

本次启动的真实日志（pid=10851）：

```text
[gmp-demo] scheduler started: P=4 workers=4
[gmp-demo] debug: registered scheduler=1 io=1 mutex=1; socket_started=1 http_port=30201 running=1
[gmp-demo] http listening on 0.0.0.0:30200
[gmp-demo] ready (pid=10851)
```

端口确认（`ss -ltnp`，节选）：

```text
LISTEN 0 1024 127.0.0.1:30080 0.0.0.0:* users:(("douyin",pid=4494,fd=27))
LISTEN 0    8 127.0.0.1:30201 0.0.0.0:* users:(("gmp_demo",pid=10851,fd=6))
LISTEN 0    8 127.0.0.1:39115 0.0.0.0:* users:(("douyin",pid=4494,fd=4))
LISTEN 0 4096 0.0.0.0:30200   0.0.0.0:* users:(("gmp_demo",pid=10851,fd=8))
```

## 5. 端点表

### 业务（30200）

| 方法 | 路径 | 作用 | 关键返回字段 |
|---|---|---|---|
| GET | `/` | 纯文本自描述：服务名/端口/调度器实时状态/端点表/Notes | `P=`, `workers=`, `debug_http` |
| GET | `/healthz` | 存活探针 | `status`, `pid`, `uptime_ms`, `fiber_id`, `scheduler` |
| GET | `/work?n=N` | 当前 Fiber 内做 N 次依赖链浮点乘加（noinline，不可向量化） | `elapsed_ms`, `ns_per_iter`, `sum`, `fiber_id`, `os_tid` |
| GET | `/park?ms=M` | `std::this_thread::sleep_for(M)`，触发 hook park/wake | `actual_ms`, `drift_ms`, `os_tid_before/after`, `migrated` |
| GET | `/spawn?n=N&work=W` | 起 N 个 Fiber 各做 W 次累加，`sync::WaitGroup` 汇合 | `elapsed_ms`, `fibers_per_sec`, `completed_fibers`, `checksum`, `fiber_ids_sample` |
| GET | `/hold?ms=M&contenders=K` | 持 `sync::Mutex` 睡眠，K 个 Fiber 竞争同一把锁 | `lock_hold_ms`, `actual_sleep_ms`, `contenders_started`, `contenders_drain_ms` |

参数上限：`N<=20,000,000`（/work）、`N<=10,000`（/spawn），防止误传把连接挂死；越界会被夹到上限。

### Debug（30201，只读）

| 路径 | 说明 |
|---|---|
| `/debug/scheduler` | `go2cpp.dump.scheduler/1`：`processor_count`/`worker_count`/`runnable_total`/`runqueue`/`processors`/`machines`/**`tasks`（G 列表）** |
| `/debug/sync` | 注册的同步原语：`primitives`、`total_waiters`、每个组件的 `held`/`waiters`/`owner_gid` |
| `/debug/fibers` | `DebugRegistry` 显式注册的 fiber + `scheduler_summary` |
| `/debug/resources` | 进程 RSS/线程/fd、资源按 kind 计数、栈采样、事件环统计 |
| `/debug/events?limit=N` | 调度器事件环（park/wake/enqueue/steal/mutex 等 totals） |
| `/debug/dump` | 所有组件的聚合 dump（JSON，`?format=text` 可加文本） |

## 6. 真实验证输出

### 6.1 `GET /`（完整 40 行，节选前 26 行）

```text
$ curl -s http://127.0.0.1:30200/ | head -26
Go2Cpp GMP Demo Service (independent, no douyin dependency)
===========================================================
service      : gmp-demo
pid          : 10851
uptime_ms    : 7528
build        : Dec  4 2026 20:16:26
base         : Go2Cpp runtime (feat/isolated) -- scheduler + hook + debug
http         : http://0.0.0.0:30200
debug_http   : http://127.0.0.1:30201 (DebugServer::DefaultHttpPort)
scheduler    : P=4, workers=4, running=true
hooks        : nanosleep/usleep/clock_nanosleep -> Fiber park
debug_dump   : running

Business endpoints
------------------
GET /                       this text
GET /healthz                liveness probe (JSON)
GET /work?n=100000          CPU-bound float accumulation in current Fiber
GET /park?ms=50             std::this_thread::sleep_for -> hook park/wake
GET /spawn?n=100&work=100000  start n Fibers, WaitGroup join, report total
GET /hold?ms=20&contenders=2  sleep while holding sync::Mutex (contenders park)
```

### 6.2 `GET /healthz`

```json
{"status":"ok","service":"gmp-demo","pid":10851,"uptime_ms":18685,"requests_total":0,"fiber_id":516,"os_tid":10854,"scheduler":{"processor_count":4,"worker_count":4,"running":true}}
```

### 6.3 `GET /work?n=1000000` → 200

```text
HTTP=200 wall=0.001594s
{"endpoint":"/work","n":1000000,"workload":"dependent double mul-add chain (no vectorization)","sum":0.125013500682,"elapsed_ns":1201243,"elapsed_ms":1.201,"ns_per_iter":1.201,"fiber_id":513,"os_tid":10854,"scheduler":{"processor_count":4,"worker_count":4,"running":true}}
```

`ns_per_iter≈1.2`：每步是 `acc = acc*1.0000000001 + 1e-12` 的依赖链，约 4 个 CPU cycle，符合 3GHz 级单核吞吐；
`sum` 与迭代数相关，证明循环真的执行过（不是被优化成常量）。

### 6.4 `GET /spawn?n=100` → 200

```text
HTTP=200 wall=0.004004s
{"endpoint":"/spawn","fibers":100,"work_per_fiber":100000,"total_iterations":10000000,"elapsed_ns":3607872,"elapsed_ms":3.608,"fibers_per_sec":27717.2,"wait_group_joined":true,"completed_fibers":100,"checksum":12500135000700,"fiber_ids_sample":[770,771,803,804,836,772,773,837],"caller_fiber_id":769,"caller_os_tid":10855,"scheduler":{"processor_count":4,"worker_count":4,"running":true}}
```

`1e7` 次累加在 4 个 P 上 3.6ms 完成（单 fiber 约 12ms；并行加速比约 3.3x），
`fiber_ids_sample` 是真实并发创建的 8 个 G，`checksum` 是 100 个子 Fiber 的结果汇总。

### 6.5 `GET /park?ms=50` → 200

```text
HTTP=200 wall=0.049800s
{"endpoint":"/park","requested_ms":50,"sleep_call":"std::this_thread::sleep_for","hook":"nanosleep -> IOManager::WaitFor -> Fiber park (M released)","actual_ms":50.558,"drift_ms":0.558,"elapsed_ns":50557682,"fiber_id":259,"os_tid_before":10856,"os_tid_after":10854,"migrated":true,"scheduler":{"processor_count":4,"worker_count":4,"running":true}}
```

`actual_ms` 与请求一致（漂移 0.56ms），且 `os_tid_before != os_tid_after`：Fiber 在 park 后被唤醒到**另一台 M**，
这是 G 可迁移的直接证据（hook 没有阻塞线程）。

### 6.6 `GET /hold?ms=20&contenders=2` → 200

```text
HTTP=200 wall=0.022130s
{"endpoint":"/hold","requested_ms":20,"contenders":2,"contenders_started":2,"actual_sleep_ms":20.163,"lock_hold_ms":22.314,"lock_acquire_ms":0.002,"contenders_drain_ms":0.012,"mutex":"demo-hold","mutex_registered":true,"wait_group_joined":true,"fiber_id":1025,"scheduler":{"processor_count":4,"worker_count":4,"running":true}}
```

### 6.7 `/debug/sync`：空闲 vs `/hold` 进行中

空闲时（`primitives` 已 ≥1，因为启动时 `RegisterMutex("demo-hold", ...)`）：

```json
{"version":1,"pid":10851,"endpoint":"/debug/sync","schema":"go2cpp.debug.sync/1","ok":true,"primitives":1,"total_waiters":0,"components":{"demo-hold":{"schema":"go2cpp.dump.mutex/1","version":1,"held":false,"has_waiters":false,"waiters":0,"native_waiters":0,"fiber_waiters":0,"state_bits":"0x0","locked":false,"waiter_flag":false,"starving":false,"woken":false,"owner_gid":0,"owner_known":false}},"resources":{"kIoManager":1,"kMutex":1,"kParkingCondition":2},"resource_alive":4}
```

并发发起 `GET /hold?ms=500&contenders=3`，在持锁睡眠期间抓 `/debug/sync`：

```json
{"version":1,"pid":10851,"endpoint":"/debug/sync","schema":"go2cpp.debug.sync/1","ok":true,"primitives":1,"total_waiters":3,"components":{"demo-hold":{"schema":"go2cpp.dump.mutex/1","version":1,"held":true,"has_waiters":true,"waiters":3,"native_waiters":0,"fiber_waiters":3,"state_bits":"0x3","locked":true,"waiter_flag":true,"starving":false,"woken":false,"owner_gid":0,"owner_known":false}},"resources":{"kIoManager":1,"kMutex":1,"kParkingCondition":3,"kWaitGroup":1},"resource_alive":6}
```

`held=true`、`fiber_waiters=3`、`state_bits=0x3`：3 个竞争 Fiber 真实 park 在 `demo-hold` 上，
且 `kWaitGroup=1` 说明 `/hold` 内部正在等竞争者退出。

### 6.8 `/debug/scheduler` → 200（真实 JSON，截断到 2.6KB）

```json
{"version":1,"pid":10851,"endpoint":"/debug/scheduler","schema":"go2cpp.debug.scheduler/1","ok":true,"scheduler":{"schema":"go2cpp.dump.scheduler/1","version":1,"consistent":"per_call","seq_at_start":1851,"seq_at_end":1851,"changed_during_dump":false,"running":true,"processor_count":4,"worker_count":4,"runnable_total":0,"runnable_global":0,"runqueue":{"local_total":0,"global":0},"sysmon_running":true,"sysmon_passes":1075,"metrics":{"task_runs":0,"task_completions":0,"fiber_resume_ns":0,"local_queue_pops":0,"steal_pops":0},"processors":[{"id":0,"state":"kIdle","queued":0},{"id":1,"state":"kIdle","queued":0},{"id":2,"state":"kIdle","queued":0},{"id":3,"state":"kIdle","queued":0}],"machines":[{"id":1,"state":"kParked","processor":0,...},{"id":2,"state":"kParked","processor":1,...},{"id":3,"state":"kParked","processor":2,...},{"id":4,"state":"kParked","processor":3,...}],"tasks":[{"id":1,"state":"kWaiting","queued":false,"started":true,"last_processor_id":2,"task_class":0,"failed":false,"cancellation_requested":false}]},"components":{"demo":{...}},"available":true}
```

在 `/hold?ms=400&contenders=3` 进行中再抓同一个端点，`tasks` 同时列出 5 个 G（1 个 accept + 1 个持锁 G + 3 个锁竞争者）：

```json
"tasks":[{"id":1,"state":"kWaiting",...},{"id":1026,"state":"kWaiting","last_processor_id":0,...},{"id":1027,"state":"kWaiting",...},{"id":1028,"state":"kWaiting","last_processor_id":2,...},{"id":1029,"state":"kWaiting",...}]
```

**字段名说明（重要）**：基座 `/debug/scheduler` 的 G（fiber）列表字段名是 **`tasks`**
（源码 `src/debug/debug_dump.cpp:341-357`，`include/go2cpp/debug/debug_scheduler.hpp:108`
注释为「全部仍在注册表里的 G」）。`/debug/scheduler` 的顶层没有 `fibers` 键；
`fibers` 是 `/debug/fibers` 端点的顶层数组（见下）。本 demo **没有伪造** `fibers` 字段。

### 6.9 `/debug/fibers`

```json
{"version":1,"pid":10851,"endpoint":"/debug/fibers","schema":"go2cpp.debug.fibers/1","fibers":[],"ok":true,"fiber_count":1,"registry_count":0,"scheduler_summary":{"schema":"go2cpp.dump.scheduler/1",...,"processor_count":4,"worker_count":4,...}}
```

`fibers: []` 是因为 demo 没有显式 `debug::RegisterFiber(...)`（作用域内没有长期存活的 Fiber 对象）；
`fiber_count=1` 来自 scheduler 的 `tasks`。若需要顶层 `fibers` 非空，业务需显式注册 Fiber。

### 6.10 `/debug/resources`

```json
{"version":1,"pid":10851,"endpoint":"/debug/resources","schema":"go2cpp.debug.resources/1","process":{"vm_size_kb":601120,"vm_hwm_kb":17404,"vm_rss_kb":15408,"threads":8,"fd_count":14,"fd_limit":10240},"resources":{"alive_count":4,"by_kind":{"kIoManager":1,"kMutex":1,"kParkingCondition":2},"stack_samples":10,"fiber_chain_samples":8},"event_ring":{"enabled":true,"threads":6,"dropped_threads":0,"published_events":2843},"ok":true}
```

### 6.11 `/debug/events?limit=5`（节选 totals）

```json
{"endpoint":"/debug/events","schema":"go2cpp.debug.events/1","enabled":true,"published_events":2843,"events":{"schema":"go2cpp.dump.events/1","capacity":256,"critical_capacity":64,"threads":6,"dropped_threads":0,"event_count":5,"totals":{"total_events":2843,"park_total":205,"park_return_total":204,"park_rejected_total":0,"wake_total":204,"wake_pending_total":0,"wake_rejected_total":0,"enqueue_total":17,"enqueue_rejected_total":0,"claim_ok_total":41,"claim_fail_total":0,"steal_ok_total":13,"mutex_lock_total":4,"mutex_unlock_total":5,...}}}
```

`park_total>0`、`wake_total>0`、`steal_ok_total>0` 是 hook park/wake 与 work-stealing 真实发生的计数。

## 7. 自检数字（本次验证）

| 项 | 期望 | 实际 |
|---|---|---|
| 编译 | 0 error | `Built target gmp_demo`，0 warning |
| `/healthz` | 200 | 200 |
| `/work?n=1000000` | 200 + 耗时 | 200，1.201ms，1.201ns/iter |
| `/spawn?n=100` | 200 + 总耗时 | 200，3.608ms，100/100 Fiber 完成 |
| `/park?ms=50` | 200 | 200，50.558ms，migrated=true |
| `/debug/scheduler` | 含 P/worker/runnable/runqueue/G 列表 | 4/4/0/{0,0}/tasks（hold 中 5 个 G） |
| `/debug/sync` | primitives ≥1 | primitives=1；hold 中 waiters=3、held=true |
| 30080/39115 | 不被占用/干扰 | douyin pid 4494 保持不变 |

## 8. 设计取舍：为什么独立 demo 比复用 douyin 更能展示基座能力

1. **证据链干净**：douyin 进程里有业务 DB、静态资源、BFF 路由，面试官看到的是「业务效果」；
   这个 demo 只有 1 个 .cpp、4 个 handler，所有数字都能直接归因到 GMP / hook / debug 三层。
2. **隔离风险**：douyin 占着 30080 与 39115，且工作区有未提交 DB 改动；独立进程用 30200/30201，
   不碰任何 douyin 文件与端口，验证结果不会被业务状态污染。
3. **可一键复跑**：构建目标 `gmp_demo` 与启动命令写死在本文档，任何人 `cmake --build` + `curl`
   就能复现同样的 JSON；douyin 的复跑依赖 DB/静态资源/登录态。
4. **能暴露基座细节**：`/debug/sync` 的 `fiber_waiters=3`、`/debug/scheduler` 的 `tasks` 5 个 G、
   `/park` 的 `migrated=true`，这些在业务 demo 里会被业务日志淹没；独立服务里是主输出。
5. **失败可归因**：如果 Park/调度出问题，只有基座三条路径可怀疑；douyin 里还要先排除业务代码。

## 9. 未做项（本阶段）

- 压测对照（GMP vs thread+epoll）、MCP 接入、录屏：按要求留到后续阶段；
- `/debug/fibers` 顶层 `fibers` 数组为空：未显式 `RegisterFiber`（基座行为，已在 §6.9 说明）；
- 服务不处理 HTTPS/TLS、不做鉴权：只监听本机/内网，供演示；
- 未注册 ctest：它是长期运行服务，不是一次性测试用例。
