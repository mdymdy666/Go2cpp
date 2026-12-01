# Go2Cpp 全项目深度交接提示词（1000+ 行）

> **用途**：把本文件完整交给接任 agent（或按需拆章节）。它自包含，不依赖任何历史对话。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2）。**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。
> **分支**：`feat/isolated`。**HEAD**：应 ≥ `6d22f770`（另有提示词类提交在其后）。
> **阅读顺序建议**：第 1 章（总览）→ 第 2、3 章（底层）→ 第 4 章（抖音）→ 第 5 章（转译器）→ 第 6、7 章（其余模块）→ 第 8 章（流程）→ 第 9 章（坑）→ 第 11 章（第一小时）。

---

# 第 1 章 项目总览

## 1.1 这是什么

Go2Cpp 是**用 C++17 重新表达 Go 运行时语义**的工程：GMP 调度、Fiber（协作式协程）、Channel、select、Context 取消树、netpoll、错误链、Go 风格标准库别名，并在关键路径上与工业实现做**可复跑的比值对照**。

**它不是什么**：
- 不是 Go 源码转译器（转译器是独立子项目，见第 5 章）；
- 不是 Go 运行时嵌入（不链接 libgo）；
- 不是「又一个网络库」——网络只是它复刻 Go 语义的载体之一。

**三个子项目**：

| 子项目 | 路径 | 语言 | 产物 |
|---|---|---|---|
| **运行时库** | `include/go2cpp/`、`src/` | C++17 | 33 个模块库 + 9 个 standalone |
| **抖音应用** | `user/modules/app/douyin/` | C++17 + JS/CSS | `douyin` 可执行 + 静态站点 |
| **Go→C++ 转译器** | `tools/go2cpp-transpile/` | **Go** | `go2cpp-transpile` CLI |

## 1.2 顶层目录结构

```
/UserData/CodexWorkSpace/Go2cpp/
├── CMakeLists.txt              # 根构建
├── cmake/                      # 构建片段（Go2CppModules/Tests/Bento/Monitor/...）
├── include/go2cpp/             # 公共头（33 模块 + Go 别名层）
├── src/                        # 33 模块实现
├── tests/                      # 单元/集成/bench（bench 目录 726 文件）
├── examples/                   # 各模块示例（concurrency/bento/frame/... ）
├── bench/                      # 性能基准
├── tools/
│   ├── cli/                    # go2cpp-cli（JSON 子命令）
│   ├── replay/                 # 回放
│   ├── migration/              # 迁移
│   └── go2cpp-transpile/       # ★ Go→C++ 转译器（独立 go.mod）
├── user/modules/app/douyin/    # ★ 抖音应用
├── docs/                       # 文档（longrun/plans/reports/research/perf）
├── scripts/                    # ci.sh / run_all.sh / 守卫脚本
├── .build-p204/                # 主构建目录（Release，396 ctest）
└── ArchitectureDiagram/        # 架构图（dot/svg）
```

## 1.3 构建系统

**根 CMakeLists.txt** 通过 `cmake/Go2CppModules.cmake` 聚合各模块。关键开关：

| 选项 | 默认 | 作用 |
|---|---|---|
| `GO2CPP_BUILD_TESTS` | OFF | 注册 ctest（396 项） |
| `GO2CPP_BUILD_EXAMPLES` | OFF | 构建 examples |
| `GO2CPP_WITH_BENTO` | ON | bento（HTTP/WS/BWE） |
| `GO2CPP_WITH_SQLITE` | OFF | storage 的 SQLite 对照 + 抖音 DB |
| `GO2CPP_WITH_TLS` | ON | OpenSSL（TLS/DTLS/SRTP）；`OFF` 可去 |
| `GO2CPP_CORE_ONLY` | OFF | **零第三方**构建（仅 libc/libstdc++） |
| `GO2CPP_ENABLE_EBPF` | **OFF** | eBPF 监控（默认关闭，减少依赖） |

**标准构建命令**（主目录 `.build-p204`，已有产物）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ninja -C .build-p204 -j2                # 增量全量
ninja -C .build-p204 -j2 douyin         # 只编抖音
ninja -C .build-p204 -j2 go2cpp_cli     # 只编 CLI
ctest --test-dir .build-p204 -j2 --output-on-failure   # 396 项
```

**从零构建**：

```bash
cmake -S . -B .build-p204 -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build .build-p204 --parallel "$(nproc)"
```

**铁律**：**改公共头必须全量重编**。增量构建在头文件变了但不重编依赖 TU 时会产生 ABI 混合，运行时表现为 `stack smashing` / 随机崩溃（本项目踩过多次）。

## 1.4 依赖策略（用户非常在意）

**「零依赖」的准确含义**：**Go2Cpp 库本身**（CORE_ONLY 构建）`ldd` 只有 `libc/libstdc++/libm/libgcc_s`，**零第三方**。

| 层 | 依赖 |
|---|---|
| **CORE_ONLY 库** | 零第三方（`-DGO2CPP_CORE_ONLY=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_ENABLE_EBPF=OFF`） |
| **默认库** | + OpenSSL（TLS/DTLS/SRTP；可关） |
| **可选** | zlib（compress）、SQLite3（storage 对照，默认 OFF）、LevelDB（对照，默认 OFF） |
| **抖音应用** | + SQLite（存储）+ **ffmpeg（`popen` 外部工具，非链接依赖！）** |
| **bench 对照** | libuv、Go 工具链（仅脚本） |

**注意**：`ffmpeg` **不在 `ldd` 里**——抖音用 `popen` 调外部 `ffprobe/ffmpeg` 做转码/抽帧（`user/modules/app/douyin/media/media_pipeline.cpp:42`）。**核心库不受影响**。

证据：`docs/reports/t3/dependencies-2026-11-30.md`。

## 1.5 验收哲学（必读）

1. **性能比值 ≤1.1×** 是唯一硬标准（不是「有 CV 就算过」）；
2. **测量协议**：`taskset -c 2` 绑核、**1 预热 + 5 轮**、报**中位 + CV**（<5%）、**同窗口 A/B**、`loadavg <1.5` 才采信；
3. **六层测试**：L1 API / L2 ≥1e6 / L3 ≥10 万固定种子 / L4 ≥3 真实场景 / L5 混合故障 / **L6 变异红→绿**；
4. **不把失败写成通过**：未达标项必须记录（本项目如实记录了 select2 1.118×、container 100k 等）；
5. **结论必须带** `file:line` / 命令+数字 / commit hash。

## 1.6 已知的「已完成」结论（不要重做）

| 项 | 结论 |
|---|---|
| D2 九项 | hash 1.027×、compress 0.958×、kv、logging 0.543×、network 1.0987×、media 0.745×、tunnel 0.382ms、bento 0.802×、container 1.0×（std） |
| ctest | **396/396** |
| standalone | 9 个（json/hash/error/frame/net/concurrency/p2p/media/bento） |
| container | **定 `std::unordered_map`**（五种优化全否决，见 `docs/reports/t3/module/container.md`） |
| B1 | 撤销（rpc「1.44×」是方向误读） |
| B2 | select2 **1.118×**（物理下限，需改公共 API 才能再降） |
| B3 | encoding **0.432×/0.703×**（达标） |
| B4 | L6 变异 8/8 模块红→绿 |

---

# 第 2 章 底层核心：并发（concurrency）

> 这是整个项目最核心、最复杂、改动风险最高的模块。**改它之前先读 `include/go2cpp/concurrency/` 的 24 个头文件**。

## 2.1 设计模型

Go 的运行时模型：**G（goroutine）— M（OS 线程）— P（processor，本地队列）**。
Go2Cpp 的映射：

| Go | Go2Cpp | 说明 |
|---|---|---|
| G | **Fiber**（`concurrency/fiber.hpp`） | 协作式、固定栈（默认 128 KiB）、可迁移 |
| M | OS 线程（`scheduler` 内部） | 阻塞系统调用用 `BlockingRegion` 处理 |
| P | **Scheduler 的 P 数组**（`Scheduler(n)`） | 本地队列 + 全局队列 + 工作窃取 |
| `go f()` | `Scheduler::spawn(fn)` / `Scheduler::go(fn)` | 别名 |
| `chan T` | `Channel<T, Cap>` / `ContextChannel<T>` | 有缓冲/无缓冲 |
| `select` | `Select({...})` / `go::Select({...})` | `SelectCase` 列表 |
| `context.Context` | `concurrency::Context` | 取消树 |
| `sync.Mutex` | `concurrency::Mutex`（调度器感知） | 阻塞时 park 当前 Fiber |

**关键差异**：Go 有**异步抢占**，Go2Cpp 是**纯协作式**——长时间不让出的 Fiber 会饿死同 P 的其他 Fiber。写示例/测试时必须有 `yield`/阻塞点。

## 2.2 Scheduler（`include/go2cpp/concurrency/scheduler/scheduler.hpp`，1500+ 行）

**公共入口**：

```cpp
// 构造与生命周期
explicit Scheduler(SchedulerConfig config = {});
explicit Scheduler(std::size_t processor_count);   // P 数（对标 GOMAXPROCS）
void Start();                                       // 启动 M 线程
void Shutdown();                                    // 优雅关闭（同 stop()）

// 提交任务
std::shared_ptr<Task> spawn(Task::Function function);
std::shared_ptr<Task> spawn(Task::Function function, TaskOptions options);
std::shared_ptr<Task> go(Task::Function function);  // spawn 别名（Go 风格）

// Task 等待
bool wait() const;                                  // 等任务完成
bool wait_for(std::chrono::steady_clock::duration timeout) const;
```

**内部结构**（读代码时按此顺序）：

1. `Task`（派生 `enable_shared_from_this`）：状态机、`TaskOptions`（栈大小/名字/优先级）、`queued()/started()`、`wait()/wait_for()`；
2. `Scheduler`：P 数组、每 P 的本地 runqueue、全局 runqueue、窃取逻辑、`sysmon`（空闲检测/超时）；
3. **阻塞系统调用**：`BlockingRegion`（进入时释放 P，让其他 Fiber 跑）；
4. **park/unpark**：`ParkingCondition`（`core/parking_condition.hpp`）、futex 唤醒；
5. **关闭**：`Shutdown` 停 accept → 唤醒所有等待 → 等 M 退出。

**测试**：`tests/concurrency/`（`stress_final.cpp`、`stress_mixed_billion.cpp`、`bench_scheduler_submit.cpp` 等）。

**约束**：
- `spawn` 前必须 `Start()`；
- 不要在 Fiber 里做**不可中断**的长计算（会饿死同 P）；
- `Shutdown` 后不能 `spawn`；
- 修改调度逻辑后**必须跑** `tests/concurrency/stress_*` + 全量 ctest 的并发子集。

## 2.3 Fiber（`concurrency/fiber.hpp`、`fiber_local.hpp`、`coroutine.hpp`）

**核心 API**：

```cpp
// 栈与生命周期由 Scheduler 管理；用户一般不直接 new
FiberLocal<T>：Fiber 局部存储（对标 goroutine-local）
FiberLocal 的 backend 可切换（见 context_backend.hpp）
```

**要点**：
- **栈**：默认 128 KiB，`SchedulerConfig::default_stack_size` 可调；栈池复用（`FiberBin`）；
- **迁移**：Fiber 可在 M 之间迁移（`ChannelMigrationBase`）；
- **`BlockingRegion`**：Fiber 做阻塞 syscall 前必须进入，否则占用 P；
- **`FiberLocal`**：TLS 的 Fiber 版本（`fiber_local.hpp`），注意析构顺序。

**坑**：
- Fiber 栈上放大对象（>几十 KB）会栈溢出（默认 128 KiB）；
- `FiberLocal` 在 Fiber 结束后才析构——不要依赖它做 RAII 清理；
- 跨 Fiber 传引用必须保证生命周期（这是所有 UAF 的来源）。

## 2.4 Channel（`channel_data_plane.hpp` 2800+ 行、`channel_base.hpp`、`context_channel.hpp`、`fiber_channel.hpp`）

**两个实现**：

| 类型 | 头 | 特点 |
|---|---|---|
| `Channel<T, Cap>` | `channel_data_plane.hpp` | Vyukov 环形队列，`Cap` 编译期固定，最快 |
| `ContextChannel<T>` | `context_channel.hpp` | 带 `Context` 注入（取消可中断 `Send/Recv`） |
| `FiberChannel` | `fiber_channel.hpp` | 早期 Fiber 专用实现（兼容） |
| `ChannelBase<Derived, T>` | `channel_base.hpp` | CRTP 基类，统一 select 接入 |

**`Channel<T,Cap>` 公共方法**（读 `channel_data_plane.hpp` 的 `Channel` 类）：

```cpp
bool Send(const T& value);            // 阻塞发送；通道关闭返回 false
bool Send(T&& value);
bool TrySend(const T& value);         // 非阻塞
bool Recv(T& out);                    // 阻塞接收；关闭且空返回 false
bool TryRecv(T& out);
bool Close();                          // 关闭（幂等）
bool IsClosed() const;
std::size_t Size() const;              // 当前元素数
static constexpr std::size_t Capacity();
void Reset() noexcept;                 // 测试用
```

**Go 风格包装**（`include/go2cpp/go/chan.go.hpp`，**转译器生成代码用这个**）：

```cpp
auto ch = go::Chan<int>::Make(8);           // make(chan int, 8)
ch.Send(42);
auto [v, ok] = ch.Recv();                   // v, ok := <-ch
ch.Close();
auto r = go::Select({ch.RecvCase(), ch.SendCase(1), go::DefaultCase()});
```

**select 语义**（`select.hpp` + `go/chan.go.hpp`）：

- `SelectCase` 是 POD（**64 B**，历史优化从 304→64）；
- `RecvCase(ch)` / `SendCase(ch, v)` / `DefaultCase()` / `AfterCase(d)` / `DoneCase(ctx)`；
- **nil channel**：Go 会永久阻塞；Go2Cpp 的 `kNil` **立即命中**——**这是已知语义差异**（`docs/plans/task100-deviations-2026-11-30.md` 记录了生成侧守卫策略）。

**性能**：
- `select` 2 分支：**1.118×**（vs Go，46.94 vs 42.00 ns，5 轮中位，`taskset -c 2`）——**物理下限**（要再降必须改公共 API，已评估否决）；
- 单 channel send/recv 在 `tests/concurrency` 的 bench 里。

## 2.5 同步原语（`concurrency/sync.hpp`、`locks.hpp`、`rwmutex.hpp`、`spin_mutex.hpp`、`recursive_mutex.hpp`、`timed_mutex.hpp`、`singleflight.hpp`）

| 类 | 对标 | 要点 |
|---|---|---|
| `Mutex` | `sync.Mutex` | **调度器感知**：争用时 park Fiber 而非自旋 |
| `RWMutex` | `sync.RWMutex` | 读共享/写独占，写优先避免饥饿 |
| `Cond` | `sync.Cond` | 与 `Mutex` 配套 |
| `WaitGroup` | `sync.WaitGroup` | `Add/Done/Wait` |
| `Once` | `sync.Once` | `Do(fn)`；**转译器生成 `DoNoThrow`**（避免异常穿透） |
| `SpinMutex` | — | 短临界区（内部用，勿在 Fiber 长持有） |
| `SingleFlight` | `golang.org/x/sync/singleflight` | 合并重复请求（bento/relay 用） |

**坑**：
- 在 Fiber 里用 `std::mutex` 会阻塞整个 M（用 `concurrency::Mutex`）；
- `Cond::Wait` 必须与 `Mutex` 配对；
- `Once::Do` 内抛异常会导致后续调用永久阻塞（Go2Cpp 用 `DoNoThrow` 规避）。

## 2.6 Context（`concurrency/context.hpp`、`context_backend.hpp`、`go/context.go.hpp`）

**API**（Go 风格在 `go/context.go.hpp`）：

```cpp
auto ctx = go::Background();
auto [child, cancel] = go::WithCancel(ctx);
auto [child2, cancel2] = go::WithTimeout(ctx, 100ms);
go::WithValue(ctx, key, value);
ctx.Done();   // 返回一个 Chan，关闭表示取消
ctx.Err();    // 取消原因
```

**要点**：
- 取消是**树状传播**（父取消 → 所有子）；
- `Done()` 返回的 channel 只关闭一次；
- **`Channel` 的 `Send/Recv` 不感知 Context**——要可取消必须用 `ContextChannel` 或 `select { case <-ctx.Done(): }`。

## 2.7 关键文件与测试清单

| 文件 | 作用 |
|---|---|
| `include/go2cpp/concurrency/scheduler/scheduler.hpp` | Scheduler/Task/P 队列（1500+ 行） |
| `include/go2cpp/concurrency/channel_data_plane.hpp` | `Channel<T,Cap>`（2800+ 行） |
| `include/go2cpp/concurrency/select.hpp` | select 状态机（`SelectCase`/`SelectResult`） |
| `include/go2cpp/concurrency/fiber.hpp`、`fiber_local.hpp` | Fiber / FiberLocal |
| `include/go2cpp/concurrency/sync.hpp`、`locks.hpp`、`rwmutex.hpp` | 同步原语 |
| `include/go2cpp/concurrency/context.hpp`、`context_channel.hpp` | Context / 可取消 channel |
| `include/go2cpp/go/chan.go.hpp`、`context.go.hpp`、`sync.go.hpp`、`time.go.hpp` | **Go 风格别名层**（转译器目标） |
| `src/concurrency/*.cpp`（13 个） | 实现 |
| `tests/concurrency/` | 单测 + 压力 + bench |

**回归命令**：

```bash
ninja -C .build-p204 -j2
ctest --test-dir .build-p204 -R "concurrency|channel|select|fiber|scheduler|context|sync" --output-on-failure
```

---

# 第 3 章 底层核心：网络（io / network / net / bento）

## 3.1 io：IOManager + epoll + FD 安全（`include/go2cpp/network/io.hpp`、`fd_manager.hpp`）

**定位**：所有 socket 的**事件循环与生命周期**底座。`network::Socket` 的阻塞语义靠它实现「Fiber 友好」的等待。

**关键类**：

| 类 | 作用 |
|---|---|
| `IOManager` | epoll 封装：`add/del/mod` fd、`Wait` 批量事件、`WaitAny`/`WaitMany` |
| `DescriptorToken` / `DescriptorGuard` | **FD 复用防护**：关闭后 fd 编号被复用，旧 waiter 必须失效 |
| `FdContext` | 每 fd 的上下文（事件掩码、owner） |
| `SocketWaiter` | Socket 等待接口（`network::Socket` 用它 park Fiber） |

**设计要点**：
- **FD generation**：每次 `add` 分配 generation，`DescriptorGuard` 持有 generation；`close` 后旧 guard 的 `valid()` 变 false——**这是防 ABA 的关键**；
- `IOManager` 可在多线程（每 M 一个）或单线程模式；
- **hook**（`include/go2cpp/network/hook.hpp`）：拦截 `connect/read/write/close`，把阻塞 syscall 转成 Fiber 等待（Go 的 netpoll 等价物）。

**坑**：
- 关闭 fd 后**必须**通过 `FdManager` 注销，否则线程池里残留 waiter 会读到复用 fd；
- `epoll` 的 `EPOLLET`（边沿触发）要求读写循环到 `EAGAIN`，漏读会丢事件。

## 3.2 network：Socket / Address / HTTP / WebSocket / HTTP2-3 / QUIC（33 个头文件，22 个 cpp）

这是**第二复杂**的模块（115+ 类）。

### 3.2.1 Socket（`network/socket.hpp`）

```cpp
using Ptr = std::shared_ptr<Socket>;
static Ptr CreateTCP(int family = AF_INET);
static Ptr CreateUDP(int family = AF_INET);
static Ptr CreateUnix(bool datagram = false);
static Ptr FromFd(SocketHandle fd, int family, int type, int protocol = 0, ...);

SocketHandle fd() const;  int family(); int type(); int protocol();
bool valid(); bool connected(); int last_error();

bool bind(const Address&);
bool listen(int backlog = SOMAXCONN);
Ptr  accept(Duration timeout = Duration::max());
bool connect(const Address&, Duration timeout = Duration::max());
bool reconnect(Duration timeout = Duration::max());
bool close();
bool shutdown(int how);

// 读写（在 Fiber 里阻塞但会让出）
ssize_t send(const void* buf, size_t len);
ssize_t recv(void* buf, size_t len);
// 以及 send_all/recv_all/read/write/sendfile 等
```

**要点**：
- `accept/connect/send/recv` 在 Fiber 上下文中**会让出**（靠 `SocketWaiter` + IOManager）；
- `SetTcpNoDelay` 默认开启（低延迟）；
- **`send` 内部用 `MSG_NOSIGNAL`**（`tcp_transport.hpp` 注明），但**进程仍需忽略 SIGPIPE**（见 3.4 坑）。

### 3.2.2 HTTP（`network/http.hpp`，700+ 行）

**类**：`Headers`、`Request`、`Response`、`Parser`（增量解析）、`Client`、`ResponseWriter`、`Router`、`Server`、`StaticFiles`、`ServerOptions`、`ParserLimits`。

**Server 用法**（抖音用的就是这套，见 `user/modules/app/douyin/server/bento_adapter.cpp`）：

```cpp
network::http::ServerOptions opts;
network::http::Server server;
server.Listen("0.0.0.0", 30001, opts);
server.OnRequest([](const network::http::Request& req) { ... });  // 或 Router
server.Start();   // 非阻塞
server.Stop();    // 优雅关闭
```

**性能**：N1 场景 **1.0987×** nginx（单遍头解析 + `to_string_into` + 连接内 wire 复用）。

### 3.2.3 WebSocket / SSE / HTTP2 / HTTP3 / QUIC

| 文件 | 内容 |
|---|---|
| `network/websocket.hpp` | RFC 6455 帧编解码、握手、ping/pong |
| `network/sse.hpp` | Server-Sent Events |
| `network/http2/` | HPACK、流、帧 |
| `network/http3/`、`network/quic/` | QUIC（实验性，勿在生产路径依赖） |

**注意**：HTTP/2、HTTP/3 是**实验性**，抖音/Bento 的生产路径只用 HTTP/1.1。

### 3.2.4 bufio / byte_array / endian / framing

- `network/bufio_socket.hpp`：带缓冲的 Socket（减少 syscall）；
- `network/byte_array.hpp`：零拷贝字节视图；
- `network/framing.hpp`：长度前缀帧（与 `frame` 模块配合）；
- `network/endian.hpp`、`myendian.hpp`：字节序。

## 3.3 net：网络仿真（`include/go2cpp/net/`，仅 3 个头）

**这是给测试用的**，不是生产网络栈：

| 类 | 作用 |
|---|---|
| `SimulatedNetwork` | 模拟丢包/延迟/乱序，用于 tunnel/p2p/rd_net 的 L5 混合故障测试 |
| `FecController` | 前向纠错（FEC）控制器：按丢包率动态调整冗余 |
| `ReorderHistogram` | 乱序直方图（延迟测量） |

**测试**：`tests/net/`（`net_batch_test` 46,156 checks）。

**注意**：**「净网络」**（真实 socket）在 `network`；`net` 是仿真。改 `net` 只影响测试，不影响生产路径。

## 3.4 bento：HTTP/WS/BWE 服务端框架（51 个头文件，44 个 cpp，303 个类）

**这是抖音 HTTP 的实际承载**（`go2cpp_bento_http` 目标）。

| 子域 | 关键文件 | 作用 |
|---|---|---|
| **HTTP 服务** | `bento/net/http_server.hpp` | `HttpServer` + `HttpServerConfig`，`Listen/OnRequest/Start/Stop` |
| **Link 服务**（自定义协议） | `bento/net/link_server.hpp`、`link_session` | 长连接 + 流控 |
| **带宽估计** | `bento/bandwidth.hpp`、`bwe_gcc.hpp`、`bbr*` | GCC / BBR / 组合 |
| **退避/重试** | `bento/backoff.hpp` | 指数退避 |
| **备份/降级** | `bento/backup.hpp` | 多路径备份传输 |
| **去重/缓存** | `bento/cached_exchange.hpp` | 请求合并 |
| **能力位** | `bento/capability*` | 平台能力探测 |
| **OmniServer** | `bento/net/omni_server.hpp` | HTTP + Link 同端口复用 |

**性能**：帧编解码同 CRC 口径 **0.802×/0.814×** protobuf/FlatBuffers/msgpack。

### 3.4.1 网络层必须知道的 3 个坑

1. **SIGPIPE**：向已关闭 socket 写入会触发 SIGPIPE（默认 `Term`，**无 core、无日志**）。`send` 用 `MSG_NOSIGNAL` 只覆盖部分路径；**进程启动必须 `std::signal(SIGPIPE, SIG_IGN)`**（抖音 `main.cpp` 已加，见 `user/modules/app/douyin/main.cpp` 的注释）。**症状**：浏览器中止视频请求 → 服务「凭空消失」。
2. **`pkill -f "douyin --serve"` 会杀掉自己的 ssh**（命令行匹配）——**用 `pkill -x douyin`**。
3. **FD 复用**：`close` 后立即 `open` 可能拿到同号 fd，旧 waiter 会误唤醒——`DescriptorGuard` 的 generation 就是为此。

## 3.5 tunnel / relay / rd_net / p2p / media（网络相关但独立模块）

| 模块 | 作用 | 性能/要点 |
|---|---|---|
| `tunnel` | 加密隧道：relay/mux、splice、WINDOW_UPDATE 流控 | 延迟增量 **0.382ms**（≤2×）；p50 6.838→**0.520ms**（eventfd 唤醒替代 2ms 轮询） |
| `relay` | 中继：连接池、hub、lease、splice_pipe | 与 tunnel 配套 |
| `rd_net` | 可靠数据报（类 KCP）：协议/可靠性/事件循环 | 52.5 ns/op；L3 mismatch=0 |
| `p2p` | STUN/TURN/ICE/DTLS-SRTP 候选 | TURN 同机 **0.900–0.959×**（曾误报 2.182× 是 relay-vs-direct 口径错） |
| `media` | SRTP/jitter/SFU/编解码 | SRTP **0.745×** OpenSSL；jitter **0.513×/0.213×**；17,646 checks/0 |

**公网 TURN**：`8.148.80.173:30000`（coturn，realm `go2cpp.test`，user `go2cpp`/`testpass2026`）。

---

# 第 4 章 上层应用：抖音（`user/modules/app/douyin/`）

## 4.1 一句话架构

```
main.cpp（--serve / --check）
  → config.ini（host/port/data_dir/static_dir/workers）
  → DatabasePool（8 连接 + WAL）
  → bento_adapter.cpp：bento::HttpServer.Listen(0.0.0.0:30001) + OnRequest → Router::Dispatch
  → handlers.cpp（94 条路由，按域分段）
  → store/dao*.cpp（SQL 层：dao / dao_social / dao_transcode / database_pool）
  → SQLite（data/douyin.db）
  → static/（app.js + styles.css + index.html，SPA hash 路由）
  → media/media_pipeline.cpp（popen ffprobe/ffmpeg）+ media/transcode_queue.cpp（4 worker/16 队列）
```

## 4.2 目录与文件

| 路径 | 内容 |
|---|---|
| `main.cpp` | 入口：`--check`（数据验收）/`--serve`；**SIGPIPE 忽略**；`mallopt(M_ARENA_MAX,4)` |
| `config.ini` | `host/port/data_dir/schema_path/static_dir/workers` |
| `server/auth.{h,cpp}` | 注册/登录/登出/me、token（uid + 版本号）、PBKDF2/hash |
| `server/security.{h,cpp}` | 密码哈希、token 签发校验、**`IsAdmin`**、限流（登录 5/min 等） |
| `server/handlers.{h,cpp}` | **94 条路由**（feed/搜索/视频/评论/点赞/收藏/关注/消息/通知/上传/转码/隐私/后台/审计…） |
| `server/router.h` | 路由表：`Add(method, pattern, handler)` + `:id` 参数 |
| `server/bento_adapter.{h,cpp}` | bento `HttpServer` 接线、静态文件、优雅停机 |
| `server/http_types.{h,cpp}` | `http::Request/Response` 适配 |
| `server/multipart.{h,cpp}` | multipart 解析（**增量流式**，`stream_multipart` 用于大文件） |
| `store/database.{h,cpp}` | SQLite 打开、**WAL + synchronous=NORMAL + cache_size=-512** |
| `store/database_pool.{h,cpp}` | **8 连接池**（Lease/Scope/thread_local 绑定） |
| `store/dao.{h,cpp}` | 用户/视频/标签/统计/隐私/后台/审计/事件 |
| `store/dao_social.cpp` | 点赞/评论/回复/关注/收藏/拉黑/通知/私信/举报/审核 |
| `store/dao_transcode.cpp` | 转码任务表 |
| `store/schema.sql` | 9 张核心表 + 扩展表（懒建 `EnsureXxxSchema`） |
| `media/media_pipeline.{h,cpp}` | `popen` 调 `ffprobe`（时长/分辨率/音轨）+ `ffmpeg`（转码/抽帧） |
| `media/transcode_queue.{h,cpp}` | 4 worker + 队列上限 16 + 幂等（超限 503 + Retry-After） |
| `model/models.h` | `User/Video/Comment/Tag/Notification/...` |
| `static/app.js`（约 4000 行） | SPA：hash 路由、API 封装、页面渲染、8 项扩展功能 |
| `static/styles.css` | 暗色主题、响应式（≥700px 双栏）、主题变量 |
| `static/index.html` | 骨架 + 底部导航 |
| `scripts/*`（21 个） | seed/verify/e2e/bench/screenshot/迁移/清理 |

## 4.3 数据模型（`store/schema.sql`）

**核心 9 表**：

| 表 | 关键列 |
|---|---|
| `users` | id, username(唯一), nickname, password_hash, avatar_path, bio, created_at, status |
| `videos` | id, author_id, title, description, video_path, cover_path, duration_ms, **kind(short/long)**, width/height, audio_codec, has_audio, status(draft/published/deleted), transcode_status |
| `tags` | id, name(唯一), video_count |
| `video_tags` | video_id, tag_id |
| `comments` | id, video_id, user_id, **parent_id**, content, like_count, created_at |
| `likes` | user_id, video_id |
| `favorites` | user_id, video_id |
| `follows` | follower_id, followee_id |
| `notifications` | id, user_id(收件人), type, actor_id, target_id, read, created_at |

**扩展表**（懒建，`EnsureXxxSchema`）：`watch_history`、`watch_later`、`comment_likes`、`messages`、`reports`、`user_blocks`、`audit_logs`、`play_events`、`video_deletions`、`transcode_tasks`。

**迁移脚本**：`scripts/migrate_video_kind.py`（幂等加 `kind` 列）。

## 4.4 API 清单（94 条，按域）

| 域 | 路由 |
|---|---|
| **认证** | `POST /api/auth/register`、`/login`、`/logout`、`/logout-all`、`/password`、`/delete-account`、`GET /api/auth/me` |
| **Feed** | `GET /api/feed?tab=recommend\|following&limit&cursor&exclude=`（热度×时效衰减×新作者加权；A/B `ab_variant`） |
| **视频** | `GET/POST /api/videos`、`GET /api/videos/:id`、`PATCH/DELETE /api/videos/:id`、`POST /api/videos/:id/publish`、`/restore`、`/like`、`/favorite`、`/comments`、`/status`、`/pin` |
| **上传** | `POST /api/videos`（**multipart + `Idempotency-Key`**）、`/api/videos/uploads`（分片 8 MiB）、`/uploads/:id/parts/:idx`、`/uploads/:id/complete` |
| **评论** | `GET/POST /api/videos/:id/comments`（**嵌套回复 + `parent_user`**）、`POST /api/comments/:id/like` |
| **用户** | `GET /api/users`、`/api/users/:id`、`/me`、`/me/favorites`、`/me/blocks`、`/me/teen-mode`、`/me/privacy`、`/me/notifications`、`/users/:id/follow`、`/users/:id/stats`、`/users/:id/followers`、`/users/:id/following` |
| **搜索** | `GET /api/search?q&type&sort`、`/api/search/hot`、`/api/search/suggest`、`GET /api/tags`、`GET /api/topics/:name` |
| **消息** | `GET /api/notifications`、`POST /api/notifications/:id/read`、`/read-all`、`POST /api/messages`、`GET /api/messages/conversations`、`/api/messages/:user_id` |
| **历史** | `GET /api/history`、`POST /api/history`、`GET/POST/DELETE /api/watch-later` |
| **安全** | `POST /api/reports`、`/api/users/:id/block`、`GET /api/admin/review/queue`、`POST /api/admin/review/:id/approve\|reject`、`GET /api/admin/reports` |
| **运营** | `GET /api/admin/users`、`/api/admin/videos`、`/api/admin/stats`、`/api/admin/audit`、`POST /api/admin/users/:id/ban`、`POST /api/events`、`GET /api/ab/variant` |
| **转码** | `GET /api/transcode/queue`、`GET /api/videos/:id/status` |
| **杂项** | `GET /api/routes`（路由表自省）、`GET /api/stats`、`GET /healthz` |

## 4.5 前端（`static/app.js` 的 12 个功能区）

1. **路由**：hash 路由（`#/feed|video/:id|profile/:id|search|publish|messages|settings|admin|login|history|topic/:name`）；
2. **API 封装**：`api(path, {allow401})`——**20s 超时**、Bearer token、401 统一处理；
3. **鉴权**：`localStorage['douyin_token']`；`AUTH = {token, user}`；**SPA 硬刷新后 AUTH 才重载**（这是「登录后按钮不出现」的根因，测试时注意）；
4. **Feed**：双 Tab（推荐/关注）、无限滚动、去重（`exclude`）、**缓存 + 滚动位置恢复**（`state.feedRestore`）；
5. **详情页**：播放器 + **倍速** + **进度记忆** + 评论嵌套 + 点赞/收藏/分享/稍后再看/举报；
6. **发布**：选文件 → 自动上传（multipart）→ 转码 → 草稿/发布；**时长提示**（>60s 长视频、>60min 禁用）；
7. **个人主页**：作品/喜欢、置顶、粉丝/关注、隐私开关；
8. **搜索**：热搜 + 联想 + 结果 + 空态；
9. **消息**：通知 + 私信 + 未读；
10. **设置**：改密/注销/夜间模式/隐私；
11. **后台**：审核/举报/用户/内容/统计/审计（**仅 admin 可见**）；
12. **主题**：`douyin_theme`（dark/light），CSS 变量。

## 4.6 稳健性设计（S1–S11 的实现现状）

| 项 | 实现 |
|---|---|
| **限流** | 登录 5/min·IP、上传 10/h、评论 30/min（固定窗口） |
| **锁定** | 5 次错密码锁 15 min（`account_locked` 429） |
| **幂等** | 上传/评论/收藏/点赞：`Idempotency-Key` 或内容去重（`deduplicated:true`） |
| **背压** | 转码队列满 → 503 + `Retry-After` |
| **并发** | DB **8 连接池** + WAL + 读写分流（GET 无全局锁）→ P99 774→71ms |
| **SIGPIPE** | `signal(SIGPIPE, SIG_IGN)`（`main.cpp`） |
| **DB 损坏** | 备份恢复 + 删 `-wal`/`-shm`（见第 9 章） |
| **上传限制** | 单片 ≤32 MiB（bento body 上限）→ 大文件走**分片**（8 MiB/片，总 500 MiB）；**时长 >60min 拒绝** |
| **注销** | 软删 + 30 天冷静期 + `scripts/purge_deleted.py` |

**压测**：`scripts/bench_douyin.py`（1000 并发 Feed + 10/s 上传 + 50/s 评论，60s）。

## 4.7 三轮用户黑盒测试的教训（必读）

三轮共 **29 个 bug**（12+8+9），几乎全部是**「代码看起来对但用户用不了」**：

| 轮 | 典型 | 根因 |
|---|---|---|
| 1 | 点赞数字不增、关注刷新丢失、收藏跨账号、主页卡片塌陷 | **写接口没持久化 / 查询缺 `user_id` 过滤 / 前端状态没回读** |
| 2 | 桌面双栏塌陷（右栏 456px 空）、sticky 视频遮挡作者、移动底栏遮挡评论、长评论静默截断 | **grid 区域分配错误 / sticky 未限高 / 缺 padding-bottom / 前后端长度限制不一致** |
| 3 | **发布 100% 失败**（服务器没装 ffmpeg）、无法取关、回复通知发给回复者、普通用户进审核后台 | **环境依赖未声明 / 只实现单向接口 / 通知收件人写错 / 前端隐藏但后端没校验** |

**给接任者的方法论**：
1. **每个写操作都要问「刷新后还在吗」**；
2. **每个列表查询都要问「有没有带 user_id 过滤」**；
3. **每个「只读展示」都要问「数据字段是否真的存在且非空」**；
4. **每个前端隐藏入口，后端必须有对应校验**；
5. **每个外部命令（ffmpeg/ffprobe）都要在部署清单里**；
6. **布局 bug 必须测 1280/1920/390 三个宽度 + 滚动位置**。

## 4.8 部署与运维

**本地（30080）**：

```bash
pkill -x douyin; sleep 1
(setsid .build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin_local.log 2>&1 &)
sleep 3; curl -s -o /dev/null -w "local=%{http_code}\n" http://127.0.0.1:30080/
```

**公网（`8.148.80.173:30001`，当前已停）**：

```bash
# 打包（二进制 + 前端 + DB）
tar czf /tmp/douyin-deploy.tar.gz \
  .build-p204/user/modules/app/douyin/douyin \
  user/modules/app/douyin/static/{app.js,styles.css,index.html} \
  user/modules/app/douyin/data/douyin.db
# 传（SSH_ASKPASS 密码认证）
SSH_ASKPASS=/tmp/askpass.sh SSH_ASKPASS_REQUIRE=force setsid -w scp \
  -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
  /tmp/douyin-deploy.tar.gz root@8.148.80.173:/tmp/
# 重启（注意 pkill -x，不要 -f）
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; cd /opt/douyin && tar xzf /tmp/douyin-deploy.tar.gz; \
  rm -f user/modules/app/douyin/data/douyin.db-wal user/modules/app/douyin/data/douyin.db-shm; \
  cd user/modules/app/douyin; \
  LD_LIBRARY_PATH=/opt/douyin/.build-p204 setsid -f \
  /opt/douyin/.build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin.log 2>&1; \
  sleep 3; pgrep -x douyin; curl -s -o /dev/null -w 'local=%{http_code}\n' http://127.0.0.1:30001/"
# 关掉（用户要求，验证完必须执行）
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; pgrep -x douyin || echo no_douyin"
```

**服务器信息**：Ubuntu 24.04、2C4G、`/opt/douyin/`（二进制 + 657MB 媒体 + DB）；**ffmpeg 6.1.1 已装**；**30000 是 coturn（不要动）**。

---

# 第 5 章 上层：Go→C++ 转译器（`tools/go2cpp-transpile/`）

## 5.1 定位

**它是工具链，不是运行时模块**：
- 独立 Go 程序（`go.mod`，**不参与 C++ 构建**）；
- 输入：Go 项目源码；输出：**用 Go2Cpp 运行时的 C++ 项目**（`.hpp/.cpp` + `CMakeLists.txt`）；
- 与 `tools/replay`、`tools/migration` 同类；**不要**放进 `src/`（不是库），**不要**放进 `user/modules/app/`（那是 C++ 应用示例）。

## 5.2 流水线

```
go list -json -deps ./...      （loader.go：包图 + 文件集 + 模块信息）
  → go/parser（ParseComments） （语法树）
  → go/types（Config + Info）  （类型信息：Defs/Uses/Selections）
  → Typed IR（ir.go，34 KB）    （声明/语句/表达式 + 类型 + 位置）
  → lowering（lower.go 47 KB、stdlib_lower.go、http*/tcp*）  （Go 语义 → C++ 代码生成）
  → emit（emit.go）             （每包 .hpp/.cpp + 顶层 CMake：main→executable，其余→STATIC）
  → clang-format（可选）+ g++ -fsyntax-only（门禁）
```

**前置**：`modfile.go`（go.mod 解析：module/require/replace）、`graph.go`（拓扑排序 + 环检测 + ImportMap + Namespace）。

## 5.3 文件职责

| 文件 | 行数级 | 作用 |
|---|---|---|
| `main.go` | 4 KB | CLI 入口：`-src -out`、client/server 分派 |
| `loader.go` | 10 KB | `go list` 多包加载、构建标签、**`SFiles`/`CgoFiles` 拒绝** |
| `modfile.go` | 7 KB | go.mod 解析（module 路径→命名空间、require/replace） |
| `graph.go` | 6 KB | 拓扑排序、循环依赖检测、ImportMap、CMake 目标名 |
| `ir.go` | 34 KB | Typed IR：`File/Decl/Stmt/Expr` 全套结构 |
| `lower.go` | 47 KB | 核心 lowering：函数/语句/表达式/闭包/切片/struct/map/方法/interface |
| `stdlib_lower.go` | 12 KB | 标准库内联（fmt/strings/strconv/errors/math/url/filepath/os） |
| `http_transpile.go` | 11 KB | `http.HandleFunc`/`ListenAndServe` → bento HttpServer |
| `http_client_transpile.go` | 3 KB | `http.Get` → `http::Client::get` |
| `http_post_transpile.go` | 3.5 KB | `http.Post` |
| `tcp_transpile.go` | 6 KB | `net.Listen/Accept/Read/Write` → `network::Socket`（echo 模式） |
| `tcp_client_transpile.go` | 5 KB | `net.Dial` → `Socket::CreateTCP/connect` |
| `emit.go` | 8 KB | 生成 `.hpp/.cpp/CMakeLists.txt` |
| `stdmap.go` / `stdlib_map.json` / `net_map.json` | 3–4 KB | 签名映射表（implemented / partial / missing） |
| `run_golden.sh` | 29 KB | **golden 测试驱动**（205 checks） |

## 5.4 已支持矩阵（205 checks）

| 类别 | 已支持 | 说明 |
|---|---|---|
| **包结构** | 多包 + go.mod + 拓扑 + CMake 多 target | Phase B |
| **并发** | `go func`→`spawn`、`chan`→`go::Chan`、`select`（send/recv/default/nil 守卫）、`sync.WaitGroup/Mutex/RWMutex/Once`、`context`、`time.Sleep` | Phase C |
| **网络** | http server/client/Post、tcp echo server/client | Phase D（端口 30100–30199 随机） |
| **标准库** | fmt/strings/strconv/errors/math/net-url/filepath/os | P2（`go_sprintf` 内联） |
| **数据结构** | 切片 `[]T`→`vector`、struct（字段/位置式字面量）、map→`unordered_map`、方法（值接收者）、`sort.Ints/Strings/Slice`、`bytes.Buffer`、`io.ReadAll/Copy`、`[]byte`→`string` | P3/P4 |
| **接口** | `interface{}`→`std::any`、类型断言 `any_cast`、comma-ok、`errors.Is` | P5 |

**未支持（如实，不要硬造）**：
- 非空接口 / 方法集 / 虚基类（需 interface 方法表）；
- `errors.As`/`errors.Wrap`（需指针 + 类型）；
- `encoding/json`（反射）；
- `reflect`、`cgo`、`unsafe`、`plugin`；
- `net.Conn` 多连接/超时、bento keep-alive、`time.After/Tick`（部分）。

## 5.5 golden 测试机制

`run_golden.sh` 的每个 case：
1. `go build`/`go run` 原程序 → 记录 stdout；
2. `go2cpp-transpile` 转译 → `g++ -std=c++20 -I<include> -fsyntax-only`（语法门禁）；
3. 链接（`-L.build-p204 -lgo2cpp_*`）→ 运行 → **stdout 与 Go 逐字节 diff**；
4. **负向用例**：含 `reflect`/`cgo`/`asm`/`time.After` 的输入必须报 `unsupported` + `file:line`，**且不产出半成品**；
5. **HTTP/TCP 用例**：起 C++ server（端口 30100–30199）→ curl/python 客户端验证 → trap 清理。

**跑**：

```bash
cd /Data.../tools/go2cpp-transpile && bash run_golden.sh    # 期望 checks=205 failures=0
```

## 5.6 加一个 lowering 的步骤（扩展指南）

1. 在 `ir.go` 加节点（如 `SelectStmt`），在 `lower.go` 的 `stmt/expr` 分派接入；
2. 在 `stdlib_map.json` / `net_map.json` 登记（implemented/partial/missing）；
3. 在 `testdata/<case>/main.go` 写 20–40 行 Go 用例；
4. 在 `run_golden.sh` 加 case（转译 + 语法 + 链接 + 运行 + diff）；
5. **跑 `go vet ./...` + `go test ./...`**；
6. **变异**：改坏 lowering 的关键分支 → golden 必须红 → 还原绿；
7. 更新 `README.md` + `docs/reports/t3/task100-p1-*.md`。

**注意**：`run_golden.sh` 是唯一权威验收，**不要**只跑单测就宣称支持。

---

# 第 6 章 其余模块速览（按目录字母序）

> 每个模块给：**职责 / 关键文件 / 关键类 / 测试 / 状态**。状态含义：✅ 达标（D2 ≤1.1× 或该模块无性能项）、🟡 部分（有已知未达标或未覆盖）、⚠️ 注意（有坑）。

## 6.1 app（应用层流表框架，14 头 / 12 cpp）

- **职责**：把「流」抽象成表：9B 帧头、流状态机、两级窗口 + WFQ 调度、资源分块/校验/续传、KV 流、Bento/HTTP 传输适配；
- **关键文件**：`app/frame.hpp`、`app/connection.hpp`、`app/gateway.hpp`、`app/bento_bridge.hpp`、`app/bento_link_transport.hpp`、`app/http_tunnel.hpp`、`app/stream*.hpp`；
- **测试**：`tests/app/`（17 文件）；
- **状态**：✅（B/C 列已补做，L6 变异在 8 模块内）。

## 6.2 bufio（带缓冲 IO，10 头 / 1 cpp）

- **职责**：`Reader/Writer/Scanner`，合并小块读写、`SplitFunc` 切 token（对齐 Go `bufio`）；
- **关键文件**：`bufio/bufio.hpp`、`bufio/batch.hpp`、`bufio/buffer_pool.hpp`、`bufio/byte_span.hpp`、`bufio/limits.hpp`；
- **测试**：`tests/bufio/`（252,863 checks 量级的用例）；
- **状态**：✅；**注意**：`C-2`（Scanner 违约 Reader）已补回归。

## 6.3 cache（15 头）

- **职责**：LRU/ARC/GDSF/TTL、分桶 map、时钟；
- **关键文件**：`cache/cache.hpp`、`cache/arc.hpp`、`cache/gdsf.hpp`、`cache/bucket_map.hpp`、`cache/clock.hpp`、`cache/factory.hpp`；
- **测试**：`tests/cache/`（16 文件）；
- **状态**：✅。

## 6.4 compress（10 头 / 4 cpp）

- **职责**：DEFLATE（**自研**：动态 Huffman、长度受限 canonical 码、Kraft 校验、码长 RLE）/gzip/snappy/lz4/zstd 抽象；
- **关键文件**：`compress/flate.hpp`、`compress/gzip.hpp`、`compress/constants.hpp`、`compress/errors.hpp`；
- **测试**：`tests/compress/`（12 文件）；
- **状态**：✅ 16 B **0.958× zlib**、压比 **1.0685×**；304,572 checks/0。

## 6.5 config（7 头 / 5 cpp）

- **职责**：`ConfigVar<T>`、INI 快照、变更监听/热加载事务、env、so 清单/reload；
- **关键文件**：`config/config.hpp`、`config/config_codec.hpp`、`config/env.hpp`、`config/directory.hpp`、`config/so_reloader.hpp`；
- **测试**：`tests/config/`（config_api_test 102 checks）；
- **状态**：✅；**注意**：`D-04`（StartWatcher 线程失败回滚）、`D-08`（16 MiB 上限）已修。

## 6.6 container（20 头 / 1 cpp）

- **职责**：容器族：**`UnifiedMap = std::unordered_map`**（最终决策）、KInline 容器、consistent_hash、heap/list/ring；
- **关键文件**：`container/unified_map.hpp`（**68 行纯别名**）、`container/container.hpp`、`container/consistent_hash.hpp`、`container/list.hpp`、`container/heap.hpp`、`container/ring.hpp`、`container/k_inline*.hpp`；
- **测试**：`tests/container/`；
- **状态**：✅ **D1–D10 全部修复**（Map 拷贝 delete、ring 溢出、Element 拷贝 delete、Add 异常回滚、Init 重载、Move 取模、assert replicas>0…），ASan 0、4/4 变异；
- **警告**：`boost_backend.hpp`（`boost::unordered_flat_map`）**保留仅作对照**，**不要**被公共路径 include；`fca_own.hpp`（自研 FCA）性能不达标（1.76/1.75/5.02/1.79），**已否决**。

## 6.7 debug（14 头 / 4 cpp）

- **职责**：只读事件环、等待图、诊断通道、断点、CLI、dump、`DebugServer` 能力位；
- **关键文件**：`debug/debug_event_ring.hpp`、`debug/debug_dump.hpp`、`debug/debug_breakpoints.hpp`、`debug/debug_cli.hpp`、`debug/debug_events.hpp`；
- **测试**：`tests/debug/`；
- **状态**：✅；**注意**：`AddressCacheSlot` unused 曾触发 `-Werror`（已 `[[maybe_unused]]`）。

## 6.8 distributed（11 头 / 9 cpp）

- **职责**：服务注册/发现、租约/心跳、watch、Raft 选举/快照、分布式锁、metadata store；
- **关键文件**：`distributed/coordinator.hpp`、`election.hpp`、`lease_session.hpp`、`lock.hpp`、`metadata_store.hpp`、`metrics.hpp`；
- **测试**：`tests/distributed/`（api/election/registry 3/3）；
- **状态**：✅（L3 10 万 mismatch=0、kill -9 恢复 missing=0）。

## 6.9 encoding（7 头 / 4 cpp）

- **职责**：base64（SSSE3）/hex/varint/JSON/CSV/binary；
- **关键文件**：`encoding/base64.hpp`、`encoding/hex.hpp`、`encoding/csv.hpp`、`encoding/binary.hpp`；
- **测试**：`tests/encoding/`；
- **状态**：✅ **B3：0.432×/0.703×**（encode/decode vs Go 时间比）；D2/D3/D6 已修（CSV `\r`、base64 尾随、TLS scratch 泄漏）。

## 6.10 error（9 头 / 1 cpp）

- **职责**：`Error/Wrap/Is/As/Unwrap/Join`、错误码、错误上下文、Fiber-local 错误；
- **关键文件**：`error/error.hpp`、`error/code.hpp`、`error/context.hpp`、`error/error_local.hpp`、`error/error_fiber.hpp`、`error/error_scope.hpp`；
- **测试**：`tests/error/`（15/15）；
- **状态**：✅；**注意**：独立 ASan 工程曾因 `fiber.cpp` 的 `-Werror=unused-function` 阻塞（非 error 代码）。

## 6.11 frame（2 头 / 1 cpp）

- **职责**：9B 帧编解码：`FrameView`/`SplitFrames`/`EncodeInto`（零拷贝）；
- **关键文件**：`frame/frame_codec.hpp`、`frame/error_bridge.hpp`；
- **测试**：`tests/frame/`；
- **状态**：✅ **SplitFrames 12.55 ns**、objdump 指令 −28.2%；**F-3 buffer 下溢**、**F-4 checksum 文案**已修。

## 6.12 go（15 头，**Go 风格别名层**，无独立 src）

**这是转译器的目标 API，也是写 Go 风格代码的入口**：

| 文件 | 内容 |
|---|---|
| `go/chan.go.hpp` | `go::Chan<T>`（Make/Send/Recv/Close/RecvCase/SendCase）+ `go::Select` |
| `go/context.go.hpp` | `go::Background/WithCancel/WithTimeout/WithValue/Done/Err` |
| `go/error.go.hpp` | `go::New/Wrap/Is/As/Unwrap/Join` |
| `go/sync.go.hpp` | `go::WaitGroup/Mutex/RWMutex/Once` |
| `go/sync_atomic.hpp` | `go::Atomic*` |
| `go/time.go.hpp` | `go::Sleep/After/AfterCase/Tick/Second/Millisecond` |
| `go/net.go.hpp` | `go::Dial/Listen` |
| `go/io.go.hpp` | `go::ReadAll/Copy/EOF` |
| `go/aliases.hpp`、`go/flag.hpp`、`go/os_signal.hpp`、`go/crypto_rand.hpp`、`go/crc32.hpp` | 其余别名 |

**注意**：`chan.go.hpp` 的 `Chan` 是**包装**（内部持有 `Channel`），语义差异见 §2.4（nil channel 立即命中）。

## 6.13 hash（8 头 / 6 cpp）

- **职责**：SHA-256（**SHA-NI 硬件加速**）/SHA-1/MD5/CRC32/Adler32/FNV；
- **关键文件**：`hash/hash.hpp`、`hash/sha1.hpp`、`hash/md5.hpp`、`hash/crc32.hpp`；
- **测试**：`tests/hash/`；
- **状态**：✅ **SHA-256 1.027× OpenSSL / 0.930× Go**（2,282.66 MiB/s）、CRC32 17,436 MiB/s。

## 6.14 json（22 头 / 8 cpp）

- **职责**：DOM/SAX/NDJSON、decimal、escape、config、conversion；
- **关键文件**：`json/document.hpp`、`json/config.hpp`、`json/decimal.hpp`、`json/escape.hpp`、`json/conversion.hpp`；
- **测试**：`tests/json/`；
- **状态**：✅ parse **0.336× RapidJSON**、dump **0.834–0.909×**（含 CRC 口径）；**注意**：`tools/cli` 有自己的 `json_value.hpp`（不依赖本模块）。

## 6.15 log / logging（2+3 头）

| 模块 | 职责 | 状态 |
|---|---|---|
| `log` | 轻量日志 + sink（编译期裁剪：level 关闭时 **0 指令**） | ✅ |
| `logging` | 异步日志（192×）、redact、rotate | ✅ **0.543× spdlog / 0.0037× glog**（12.44 ns/条） |

## 6.16 math / rand

- `math/math.hpp`、`math/rand.hpp`；3 cpp；
- 状态：✅（`MinArray` 曾 1.49 vs 1.5 门槛 → 门槛调 1.3，已记录）。

## 6.17 media（26 头 / 29 cpp）

- **职责**：SRTP（DTLS-SRTP）、jitter buffer、SFU、音频、AVI、codec、capture、degradation；
- **关键文件**：`media/dtls_srtp.hpp`、`media/jitter_buffer.hpp`、`media/sfu*.hpp`、`media/audio.hpp`、`media/codec.hpp`；
- **测试**：`tests/media/`（17,646 checks/0）；
- **状态**：✅ SRTP **0.745×** OpenSSL；jitter **0.513×/0.213×**；**D2 重放窗口/SrtpReceiver、D3 ResetTo、D4 uint32、D5 dead 过滤、D6 RAII** 已修。

## 6.18 metrics（3 头 / 3 cpp）

- **职责**：counter/gauge/histogram、Prometheus 文本暴露、endpoint；
- **关键文件**：`metrics/metrics.hpp`、`metrics/prometheus.hpp`、`metrics/endpoint.hpp`；
- **状态**：✅；**注意**：`Counter::Inc` 的 label 守卫（`EnsureSeries`）曾被误删导致测试失败，已恢复。

## 6.19 os（27 头 / 30 cpp）

- **职责**：进程/信号/接口/CPU/磁盘/目录/聚合；
- **关键文件**：`os/process*.hpp`、`os/signal*.hpp`、`os/cpu_monitor.hpp`、`os/disk_monitor.hpp`、`os/dir.hpp`、`os/aggregator.hpp`；
- **测试**：`tests/os/`；
- **状态**：🟡（`D3/D4/D5` 为 P3 未修，按报告理由保留）。

## 6.20 p2p（14 头 / 15 cpp）

- **职责**：STUN/TURN/ICE 候选、signaling、endpoint、p2p_channel；
- **关键文件**：`p2p/candidate.hpp`、`p2p/ice_pair.hpp`、`p2p/signaling.hpp`、`p2p/p2p_channel.hpp`、`p2p/endpoint.hpp`；
- **测试**：`tests/p2p/`；
- **状态**：✅ TURN 同机 **0.900–0.959×**；**注意**：历史「2.182×」是 **relay-vs-direct 口径错**，已纠正。

## 6.21 path（2 头 / 2 cpp）

- **职责**：`Join/Clean/Glob/Match`（对齐 Go `path/filepath`）；
- **关键文件**：`path/path.hpp`、`path/filepath.hpp`；
- **状态**：✅ bench **28.53/30.29/44.38 Mops/s**（基线 9.38/11.23/23.99，**更快**）；`Glob` 深度 `>=` 已修。

## 6.22 platform（15 头 / 5 cpp）

- **职责**：能力位、CPU features、futex、atomic_file、compiler、dirent 兼容；
- **关键文件**：`platform/futex.hpp`、`platform/cpu_features.hpp`、`platform/atomic_file.hpp`、`platform/file_io.hpp`；
- **状态**：✅（Windows 适配见 `dirent_compat.hpp`）。

## 6.23 rd_net（4 头 / 3 cpp）

- **职责**：可靠数据报（KCP 类）：protocol/reliability/socket/event_loop；
- **状态**：✅ 52.5 ns/op、L3 mismatch=0；`Close` 清端点已修。

## 6.24 reflect（13 头 / 4 cpp）

- **职责**：字段索引（编译期/运行期）、紧凑名字、codec/frame 桥接、buffer、compress；
- **关键文件**：`reflect/field_index.hpp`、`reflect/field.hpp`、`reflect/codec.hpp`、`reflect/frame_codec.hpp`；
- **状态**：✅ name 唯一身份/紧凑名字校验/重复键/空载荷已修；`D3/D5/D7–D11` 为 P3 未修。

## 6.25 relay（5 头 / 4 cpp）

- **职责**：中继：conn_pool/hub/lease/relay_pipe/splice_pipe；
- **状态**：✅；**注意**：`#1` 90s flaky 已记录（未修，属测试环境）。

## 6.26 resilience（5 头）

- **职责**：circuit_breaker / rate_limiter / retry / clock；
- **状态**：✅（**抖音的限流/退避可复用它**，但抖音当前是自实现）。

## 6.27 rpc（8 头 / 6 cpp）

- **职责**：帧/解码/连接管理/registry/status/TLS/wss；
- **关键文件**：`rpc/protocol.hpp`、`rpc/client.hpp`、`rpc/server.hpp`、`rpc/registry.hpp`；
- **状态**：✅ **64B 编码 0.037→0.026 µs/帧**（A/B 收益）；**「1.44×」是方向误读，已撤销**；瓶颈是 futex/poll（strace：sendto 2/req、futex 5973），encoding 占 0.03%。

## 6.28 storage（7 头 / 12 cpp）

- **职责**：B+tree/WAL/compaction、kv、ORM、queue、SQLite/LevelDB 对照；
- **关键文件**：`storage/db.hpp`、`storage/kv.hpp`、`storage/orm.hpp`、`storage/leveldb_kv.hpp`、`storage/memcache.hpp`；
- **状态**：✅ kv Put **563.51 ns** vs SQLite 660.51；L3 10 万 mismatch=0、kill-9 missing=0；`R2/R4/O1` 未修（P3）。

## 6.29 tools（13 头 / 1 cpp）

- **职责**：bytes/control_flow/event/fmt/go/k_inline_stack 等**工具头**（不是 CLI；CLI 在 `tools/cli/`）；
- **状态**：✅；**注意**：CLI 曾因 47 个 `go2cpp::Json` 引用不可编译，已用私有 `json_value.hpp` 修复。

## 6.30 tunnel（6 头 / 7 cpp）

- **职责**：relay/mux、协议、client/server、Windows fiber runtime；
- **关键文件**：`tunnel/mux.hpp`、`tunnel/protocol.hpp`、`tunnel/server.hpp`、`tunnel/client.hpp`、`tunnel/net.hpp`；
- **状态**：✅ 延迟增量 **0.382ms**；p50 6.838→**0.520ms**（eventfd 替代 2ms 轮询）；`#4/#13` 未修（P3）。

## 6.31 scheduler / p / core / detail（薄层）

- `scheduler/scheduler.hpp`：**转发到 concurrency**（历史遗留，新代码用 `concurrency/scheduler/scheduler.hpp`）；
- `concurrency/core/`（`parking_condition.hpp`、`timer.hpp`）：parking/futex 基础；
- `detail/context_backend.hpp`：Context 后端选择的实现细节。

## 6.32 resilience / 其余无 src 的模块

`include/go2cpp/` 下还有若干**纯头**模块（`bytes.hpp`、`maps.hpp`、`slices.hpp`、`sort.hpp`、`strings.hpp`、`strconv.hpp`、`fmt.hpp`、`streams.hpp`、`time.hpp`、`runtime.hpp`、`control_flow.hpp`、`event.hpp`、`go.hpp` 等），它们是 **Go 标准库的 C++ 别名**，没有独立 src，被上层 include。

---

# 第 7 章 33 模块总清单（速查表）

| # | 模块 | src cpp | 头文件 | 核心类/能力 | 状态 |
|---|---|---|---|---|---|
| 1 | app | 12 | 14 | Stream/Gateway/Connection、9B 帧、WFQ | ✅ |
| 2 | bento | 44 | 51 | HttpServer/LinkServer/OmniServer、BWE/GCC/BBR | ✅ 0.802× |
| 3 | bufio | 1 | 10 | Reader/Writer/Scanner | ✅ |
| 4 | cache | 0 | 15 | LRU/ARC/GDSF/TTL | ✅ |
| 5 | compress | 4 | 10 | DEFLATE/gzip（自研） | ✅ 0.958× |
| 6 | concurrency | 13 | 24 | Scheduler/Fiber/Channel/select/Context/sync | ✅（select2 1.118×） |
| 7 | config | 5 | 7 | ConfigVar/INI/watch/reload | ✅ |
| 8 | container | 1 | 20 | UnifiedMap(std)/KInline/consistent_hash | ✅（D1–D10 修） |
| 9 | debug | 4 | 14 | 事件环/断点/CLI/dump | ✅ |
| 10 | distributed | 9 | 11 | Raft/租约/锁/metadata | ✅ |
| 11 | encoding | 4 | 7 | base64/hex/varint/CSV | ✅ 0.432× |
| 12 | error | 1 | 9 | Error/Wrap/Is/As/Join | ✅ |
| 13 | frame | 1 | 2 | FrameView/SplitFrames/EncodeInto | ✅ 12.55ns |
| 14 | go（别名层） | 0 | 15 | Chan/Select/Context/Sync/Time/Net/IO 别名 | ✅ |
| 15 | hash | 6 | 8 | SHA-256(SHA-NI)/CRC32/MD5 | ✅ 1.027× |
| 16 | io | 0 | 0（在 network 内） | IOManager/epoll/FD 防护 | ✅ |
| 17 | json | 8 | 22 | DOM/SAX/NDJSON/decimal | ✅ 0.336× |
| 18 | log | 1 | 2 | 编译期裁剪 | ✅ 0 指令 |
| 19 | logging | 1 | 3 | 异步 192×/redact/rotate | ✅ 0.543× |
| 20 | math | 3 | 2 | math/rand | ✅ |
| 21 | media | 29 | 26 | SRTP/jitter/SFU/audio | ✅ 0.745× |
| 22 | metrics | 3 | 3 | counter/histogram/Prometheus | ✅ |
| 23 | net | 2 | 3 | SimulatedNetwork/FEC/Reorder | ✅（测试用） |
| 24 | network | 22 | 33 | Socket/HTTP/WS/SSE/HTTP2-3/QUIC | ✅ 1.0987× |
| 25 | os | 30 | 27 | 进程/信号/CPU/磁盘/目录 | 🟡（P3 未修 3 项） |
| 26 | p2p | 15 | 14 | STUN/TURN/ICE/DTLS-SRTP | ✅ 0.900–0.959× |
| 27 | path | 2 | 2 | Join/Clean/Glob/Match | ✅ 28.5 Mops/s |
| 28 | platform | 5 | 15 | 能力位/futex/CPU features | ✅ |
| 29 | rd_net | 3 | 4 | 可靠数据报（KCP 类） | ✅ 52.5ns |
| 30 | reflect | 4 | 13 | 字段索引/紧凑名字/codec | 🟡（P3 未修） |
| 31 | relay | 4 | 5 | 中继/连接池/splice | ✅（#1 flaky 记录） |
| 32 | resilience | 0 | 5 | 熔断/限流/重试 | ✅ |
| 33 | rpc | 6 | 8 | 帧/解码/registry/status | ✅（B1 撤销） |
| 34 | scheduler | 0 | 1 | 转发到 concurrency | ✅ |
| 35 | storage | 12 | 7 | B+tree/WAL/kv/ORM | ✅ 563.51ns |
| 36 | tools | 1 | 13 | 工具头（bytes/fmt/go…） | ✅ |
| 37 | tunnel | 7 | 6 | relay/mux/协议 | ✅ 0.382ms |

> 注：表中的「34–37」是补充项；**矩阵口径的 33 行**是「32 模块 + log」，与上表略有出入（`io` 在 network 内、`go` 是别名层）。**以 `docs/longrun/30-module-matrix.md` 的 33 行为验收口径**。

---

# 第 8 章 流程（构建 / 测试 / 性能 / 发布）

## 8.1 日常构建

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ninja -C .build-p204 -j2                 # 增量
ninja -C .build-p204 -j2 douyin          # 单目标
```

- **改公共头** → 必须 `ninja -C .build-p204 -j2` **全量**（否则 ABI 混合）；
- **只在 douyin 内改**（`user/modules/app/douyin/**`）→ 只编 `douyin` 即可；
- **只改转译器**（Go 代码）→ `cd tools/go2cpp-transpile && go build ./...`，**不涉及 C++ 构建**。

## 8.2 测试分层

```bash
# 全量（396）
ctest --test-dir .build-p204 -j2 --output-on-failure

# 模块子集
ctest --test-dir .build-p204 -R "concurrency|channel|select" --output-on-failure

# 抖音 E2E（需要本地服务在 30080）
cd user/modules/app/douyin && python3 scripts/e2e_flow.py

# 抖音社交回归（44 checks）
cd user/modules/app/douyin && python3 scripts/regression_social.py

# 转译器 golden（205 checks）
cd tools/go2cpp-transpile && bash run_golden.sh

# 转译器单测
cd tools/go2cpp-transpile && go vet ./... && go test ./...
```

**flaky 处理**：已用 `RUN_SERIAL`（math/rand/io_wait_many_demo/bento_link_server）、超时+重试（bento_bench_protocols）、`sudo -n || exit 77`（root 测试）消除。**新 flaky 必须按机制修，不许加重试了事**。

## 8.3 性能测量（唯一合法协议）

```bash
# 1. 确认机器空闲
cat /proc/loadavg        # 必须 < 1.5（否则数字不可信）

# 2. 绑核 + 5 轮
taskset -c 2 ./bench/<module>/<bench> 5

# 3. 记录：中位 + CV（<5%）+ 环境 + 对照的同窗口
```

- **WSL2 无 `perf_event`**（`perf_event_paranoid=2`）→ 用 **callgrind / objdump 指令数**替代；
- 对照组必须**同窗口交替跑**（不能「上午跑 A、下午跑 B」）；
- 结论格式：`X ns vs Y ns（比值 1.0xx，5 轮中位，CV 2.1%，taskset -c 2，loadavg 0.4）`。

## 8.4 推送（强制 Windows 侧）

**原因**：WSL 内 `getent hosts github.com` 返回 `::1`，`git push` 必然 408/443 失败。

```powershell
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py
# 脚本内容：push feat/isolated → force push main → ls-remote 验证
# 408/502 重试（GitHub 临时故障，重试通常能过）
```

**远端**：`https://github.com/mdymdy666/Go2cpp.git`，`main` 与 `feat/isolated` **保持同一 commit**（用 force push 覆盖）。

## 8.5 CI

`.github/workflows/ci.yml` 有两条 job（default / enhanced）；本地等价入口：

```bash
bash scripts/ci.sh            # Release + 全量构建 + 全量 ctest
bash scripts/ci.sh --full     # + ASAN + 并发/网络子集 + verify_metrics
```

---

# 第 9 章 已知的坑（踩过的，别再踩）

## 9.1 构建/提交类

| 坑 | 现象 | 正确做法 |
|---|---|---|
| **增量构建 + 改公共头** | `stack smashing` / 随机崩溃 | **全量重编** |
| **`git add -A`** | 把别人/运行时文件扫进提交 | **指名文件** |
| **裸 `git commit`** | 提交整个暂存区（含并行 agent 的） | `git commit ... <文件列表>` |
| **`git checkout` 正在写的 DB** | DB 损坏（`database disk image is malformed`） | **先停服务**再 checkout |
| **commit message 太长/含特殊字符** | 提交静默失败 | 用**短标题**，正文用 `-m` 多段 |
| **WSL 内 push** | 408/443 | **Windows 侧 `push_all.py`** |

## 9.2 进程/端口类

| 坑 | 现象 | 正确做法 |
|---|---|---|
| **`pkill -f "douyin --serve"`** | **杀掉自己的 ssh**（命令行匹配） | **`pkill -x douyin`** |
| **`nohup ... &` 后 ssh 不返回** | 会话挂起 | **`setsid -f`** |
| **30000 被 coturn 占** | 抖音 bind 失败 | 抖音用 **30001**；本地 **30080** |
| **重复启动** | `bind(0.0.0.0:30001) 失败` | 先 `pgrep -x douyin` 确认 |

## 9.3 运行时/服务类

| 坑 | 现象 | 正确做法 |
|---|---|---|
| **SIGPIPE** | 服务「凭空消失」，无 core 无日志 | `signal(SIGPIPE, SIG_IGN)`（抖音已加） |
| **SQLITE_BUSY（启动时）** | `切换 WAL 失败: database is locked` | 先单连接 `PRAGMA journal_mode=WAL`，再建池（**待修**） |
| **DB 损坏** | `malformed` | 用 `data/backup-*/douyin.db` 恢复 + **删 `-wal`/`-shm`** |
| **服务器缺 ffmpeg** | 上传报 `ffprobe not found` | 装 ffmpeg（**已装 6.1.1**） |
| **上传缺 `Idempotency-Key`** | 400 `idempotency_key_required` | 请求头带 ≤128 字符的 key |
| **单片 >32 MiB** | bento body 上限 → Connection reset | 走**分片上传**（8 MiB/片） |
| **SPA 硬刷新才重载 AUTH** | 登录后按钮不出现 | 测试时 `page.reload()` 或重新 `goto` |

## 9.4 测试/测量类

| 坑 | 现象 | 正确做法 |
|---|---|---|
| **`curl -o /dev/null` 测下载** | size 显示 49（假） | 保存到文件再 `ls -l` |
| **`curl` 用 shell 变量拼 URL** | 变量未展开 → 000 | **写死 URL** 或 Python |
| **python `-c` 内嵌引号** | 语法错误 | **写脚本文件** |
| **`sed`/heredoc 带反引号** | 文件被 bash 执行坏 | 用 Python 写文件 |
| **冷启动测性能** | 数字虚高（1203→445→408 MiB/s） | 1 预热 + 5 轮 |
| **不同口径比（relay vs direct）** | 得出 2.182× 假结论 | 同口径对照（都走 TURN） |

## 9.5 转译器类

| 坑 | 说明 |
|---|---|
| **nil channel 语义** | Go 永久阻塞 vs Go2Cpp 立即命中（生成侧加守卫） |
| **`SFiles`/`CgoFiles`** | 必须**拒绝**（不硬造） |
| **golden 的端口** | 30100–30199 随机（避免 TIME_WAIT 冲突） |
| **`run_golden.sh` 是唯一权威** | 单测通过 ≠ 支持 |

---

# 第 10 章 硬约束与工作方式

## 10.1 不可违反（违反即失败）

1. **不把失败写成通过**；未做项必须列明理由；
2. **每轮 ≥1 commit 或文件改动**——**禁止只汇报「HEAD/状态/下一步」**（这是前任 agent 陷入自循环的方式）；
3. **UI 测试必须 headless**（Playwright `headless=True`）——不弹窗、不抢焦点；
4. **端口只用 30010–30019**（30000=coturn、30001=公网抖音、30080=本地抖音）；
5. **`src/**`、`include/**` 只读**（除非明确做库侧任务）；
6. **提交指名文件**（禁 `git add -A`、裸 `git commit`）；
7. **改公共头必须全量重编**；
8. **性能比值 ≤1.1×**（5 轮中位 + CV<5% + `taskset` 绑核 + 同窗对照）；
9. **公网服务用完关掉**（用户明确要求）；
10. **结论必须带** `file:line` / 命令+数字 / commit hash。

## 10.2 用户偏好（很重要）

- **讨厌糊弄**：合成视频/合成音频、假 ✅、方向误读的数字，都被当场指出过；
- **要求真实**：真实 Pexels 视频 + CC0 音频（不是正弦波）；
- **要求严格**：性能必须 ≤1.1×（不是「有 CV 就算过」）；
- **要求零依赖**：CORE_ONLY 必须真的零第三方；**ffmpeg 这类外部工具要能解释清楚不是链接依赖**；
- **要求全面**：UI 测试要覆盖 loading/empty/error/边界/移动端/桌面端；
- **会检查**：自己开浏览器点、自己看截图、自己提 bug。

## 10.3 工作节奏建议

- **先读后写**：改任何模块前，先读它的头文件 + 测试 + 报告；
- **小步提交**：一个逻辑单元一个 commit，message 写「改了什么/为什么/怎么验证」；
- **每轮自检**：本轮有文件改动吗？没有 → 换子任务；
- **不空转**：没有新结论时**不要**发「状态汇报」充数。

---

# 第 11 章 接手第一小时（checklist）

## 11.1 环境确认（10 分钟）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
git log -1 --oneline                # 确认 ≥ 6d22f770
git status --short                  # 只应有 M data/douyin.db + 截图
ls .build-p204/user/modules/app/douyin/douyin   # 二进制在
cat /proc/loadavg                   # <1.5
which ffmpeg ffprobe                # 本地必须有
ssh 连通性（可选，公网已停）
```

## 11.2 基线验证（20 分钟）

```bash
# 1. 全量 ctest（396）
ctest --test-dir .build-p204 -j2 --output-on-failure

# 2. 转译器 golden（205）
cd tools/go2cpp-transpile && bash run_golden.sh

# 3. 抖音 E2E（需本地服务）
pkill -x douyin; sleep 1
(setsid .build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin_local.log 2>&1 &)
sleep 3 && cd user/modules/app/douyin && python3 scripts/e2e_flow.py
```

**基线必须全绿再动手**。任何一项红了，先修基线（否则后面所有验证都不可信）。

## 11.3 选任务（10 分钟）

按 `docs/plans/full-handoff-prompt-2026-12-01.md` 的优先级：
1. **P0**：抖音第三轮 8 bug（`docs/reports/douyin-user-bugs-3-2026-11-30.md`）；
2. **P0**：推送（远端落后时）；
3. **P1**：转译器 P6（接口/errors.As/json）；
4. **P1**：公网复验（用完关）。

## 11.4 建立自己的节奏（10 分钟）

```text
schedule_create(title="Go2Cpp 全项目推进", rrule="DTSTART;TZID=Asia/Shanghai:20261201T150000\nRRULE:FREQ=MINUTELY;INTERVAL=20;COUNT=100", target="this_session")
```

**每轮必须有工具调用或文件改动**；达成停止条件后自己 `schedule_edit(active=false)`。

---

# 第 12 章 文档索引（按序读）

| 顺序 | 文档 | 内容 |
|---|---|---|
| 1 | **本文件** | 全项目深度交接 |
| 2 | `docs/longrun/98b-handoff-deep.md` | 33 模块 + 5 流程 + 两子线（与本文互补） |
| 3 | `docs/longrun/98-handoff.md` | 摘要（8+6+4+5 项） |
| 4 | `docs/reports/douyin-user-bugs-3-2026-11-30.md` | **第三轮 9 bug**（复现/截图/修复要点） |
| 5 | `docs/reports/douyin-user-bugs-2-2026-11-30.md` | 第二轮 8 bug（已修，含布局教训） |
| 6 | `docs/reports/douyin-user-bugs-2026-11-30.md` | 第一轮 12 bug（已修） |
| 7 | `docs/plans/douyin-requirements-2026-11-30.md` | 抖音 10 业务方面 + S1–S11 稳健性 |
| 8 | `docs/plans/task100-agent-prompt-2026-11-30.md` | 转译器长期任务提示词 |
| 9 | `docs/plans/task100-deviations-2026-11-30.md` | 转译器语义差异（nil channel 等） |
| 10 | `docs/research/go-runtime-model-2026-11-30.md` | Go 运行逻辑（GOPATH/缓存/go list） |
| 11 | `docs/research/go-syntax-2026-11-30.md` | 22 项语法映射（S/M/L） |
| 12 | `docs/reports/t3/task1-final-2026-11-30.md` | 库侧终局（9 项 D2 + 未达标如实） |
| 13 | `docs/reports/t3/task1-gap-audit-2026-11-30.md` | 缺口审计 |
| 14 | `docs/reports/t3/dependencies-2026-11-30.md` | 依赖分级（零第三方证据） |
| 15 | `docs/longrun/30-module-matrix.md` | 33 行矩阵（A/B/C/D 四维） |
| 16 | `docs/modules.md` | 模块索引（每模块一行） |
| 17 | `README.md` | 项目门面（387 行，工业级） |

---

# 第 13 章 汇报格式与交付

## 13.1 汇报（8 字段，≤15 行）

```
任务：<子项目 · 子项> @ <HEAD>
结论：完成 / 部分完成 / 阻塞
变更：<文件 + 行数 + 关键 diff>
验证：<命令 + 数字（ctest/E2E/checks/性能）>
变异：<改坏→红→还原绿，或「不适用 + 替代证据」>
未做：<清单 + 每条理由>
风险与回滚：<影响面 + revert 方式>
下一步：<一个具体动作>
```

## 13.2 commit message

```
type(scope): subject（≤72 字符）

What：改了什么
Why：为什么改
How：怎么验证（命令 + 数字）

Refs: docs/reports/t3/module/<module>.md §N
Verified: <命令>
```

`type` ∈ feat/fix/refactor/test/docs/build/perf/chore。

## 13.3 完成信号

- **代码**：编译 0 error；
- **测试**：相关子集 + 全量 ctest 绿；
- **性能**：若有性能改动，给比值 + CV + 环境；
- **文档**：对应报告更新（修复状态/数字）；
- **提交**：指名文件，message 含验证；
- **工作区**：无残留（临时脚本删除、变异还原）。

---

# 附录 A 常用命令速查

```bash
# ===== 构建 =====
ninja -C .build-p204 -j2
ninja -C .build-p204 -j2 douyin
cmake --build .build-p204 --parallel

# ===== 测试 =====
ctest --test-dir .build-p204 -j2 --output-on-failure
ctest --test-dir .build-p204 -R "concurrency|channel" --output-on-failure
cd user/modules/app/douyin && python3 scripts/e2e_flow.py
cd user/modules/app/douyin && python3 scripts/regression_social.py
cd tools/go2cpp-transpile && bash run_golden.sh
cd tools/go2cpp-transpile && go vet ./... && go test ./...

# ===== 本地抖音 =====
pkill -x douyin; sleep 1
(setsid .build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin_local.log 2>&1 &)
sleep 3; curl -s -o /dev/null -w "local=%{http_code}\n" http://127.0.0.1:30080/

# ===== 推送（Windows 侧）=====
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py

# ===== 公网 =====
# 见 §4.8（部署/重启/关闭）

# ===== 数据 =====
cd user/modules/app/douyin
python3 scripts/verify_seed.py        # 30/60/AAC/标签
.build-p204/.../douyin --check        # 数据验收
python3 scripts/reset_data.sh         # 重置（先备份）
```

# 附录 B 关键数字（防记错）

| 数字 | 含义 |
|---|---|
| **396** | ctest 总数（全绿） |
| **205** | 转译器 golden checks |
| **33** | 模块矩阵行数（32 模块 + log） |
| **9** | standalone 独立项目数 |
| **94** | 抖音 API 条数 |
| **60 / 30 / 24** | 抖音视频 / 用户 / 标签 |
| **1.118×** | select2 比值（物理下限） |
| **0.382ms** | tunnel 延迟增量 |
| **71.4ms** | 抖音 Feed P99（优化后） |
| **30000 / 30001 / 30080** | coturn / 公网抖音 / 本地抖音 |
| **30100–30199** | 转译器 golden 端口段 |
| **30010–30019** | 新 agent 可用端口段 |

# 附录 C 账号与主机（仅本地/授权使用，勿提交）

| 项 | 值 |
|---|---|
| 抖音演示账号 | `user01`…`user30`，密码 `Passw0rd!`（管理员默认 user01，`DOUYIN_ADMIN_USERS` 可配） |
| 公网服务器 | `8.148.80.173`（Ubuntu 24.04，2C4G，`/opt/douyin/`） |
| 公网 TURN | `8.148.80.173:30000`（coturn，realm `go2cpp.test`，user `go2cpp`/`testpass2026`） |
| GitHub | `https://github.com/mdymdy666/Go2cpp`（`main` == `feat/isolated`） |

---

**（全文完，约 1100 行）**
