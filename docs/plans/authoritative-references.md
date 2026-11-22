# 权威参考索引（工业库 / Go 源码）

> 原则（用户 2026-11-22 提醒）：**遇到暂时解决不了的，先查工业库与 Go 源码，再考虑自研**。
> 本文是「问题 → 权威实现 → 可借鉴点」的索引；新增实现前先查这里，避免重复造轮子。

## 1. 协程 / 调度（对应：fiber、CoroutineRuntime、T-04、Windows 协程）

| 问题 | 权威实现 | 可借鉴点 |
|---|---|---|
| 当前 fiber 指针的快速访问 | **Go runtime**：`src/runtime/asm_amd64.s` 的 `getg()`（Linux `MOVQ (TLS), AX`；Windows `MOVQ (TLS), AX` 读 TEB TLS 槽）；`runtime·g` 结构 | C++ 无 ABI 寄存器可用 → **把「当前 fiber」作为参数显式传递**（libco/boost.context 风格），或每调度线程缓存到**局部变量**（避免每次 TLS 调用） |
| 栈切换 | **Boost.Context**（fcontext：`jump_fcontext/make_fcontext`）、**libco**（微信，汇编 setjmp/longjmp 变体）、**folly fibers** | 项目已内置 fcontext（`context_backend_win32*.cpp`）——**优先复用**，不再自研 |
| Windows 协程 | **Go runtime** 的 `g0`/`m` 绑定（Windows 用 TEB + R14）；**Boost.Context** 的 Win64 MASM | 项目 `ctx_switch_win64.asm` 已是同路子；**不要再写第三套** |
| TLS 的协程化 | **libuv**（`uv__io_poll` + 非阻塞 BIO）、**seastar**（`tls.cc`）、**Boost.Asio**（`ssl::stream` 的 async_*） | 非阻塞 socket + `SSL_ERROR_WANT_READ/WRITE` 循环（方案 A）；`BIO_new_bio_pair` 是备选 |
| 等待队列（多 waiter） | **Go runtime** 的 `sudog`（每等待一个节点）、**libuv** 的 `uv__io_t`（每 fd 一个 watcher + 队列）、**folly** 的 `WaitList` | `WaitFd` key 必须含 **waiter 身份**（fd+events+fiber），不能只 fd+events |

## 2. 网络 / 隧道（对应：tunnel、T-03/T-04/T-05）

| 问题 | 权威实现 | 可借鉴点 |
|---|---|---|
| 隧道/反向代理架构 | **frp**（Go，`pkg/proxy`、`client/control.go`）、**ngrok**（Go）、**rathole**（Rust） | 控制连接 + 多路复用（yamux/smux）；子域鉴权；限流 |
| 流多路复用 | **yamux**（HashiCorp）、**smux**（xtaci）、**HTTP/2 帧** | 帧头 flags 2B vs HELLO flags 4B 的明确区分；窗口/流控 |
| TLS 后端（Windows 无 OpenSSL） | **libcurl** 的 `lib/vtls/schannel.c`（Schannel 封装）、**mbedTLS**、**wolfSSL** | Schannel 的 `InitializeSecurityContext/AcceptSecurityContext` 完整流程；或静态编译 OpenSSL（libcurl 的 OpenSSL 后端） |
| 1000+ 并发 | **seastar**（每核一个 reactor + 协程）、**libuv**（事件循环） | 避免每连接线程；accept 单线程 + 协程（T-04 已做） |

## 3. 配置（对应：config 目录化原子更新）

| 问题 | 权威实现 | 可借鉴点 |
|---|---|---|
| 目录原子替换 | **Kubernetes ConfigMap**（tmpfs + symlink 原子切换）、**Nix**（store 路径 + symlink）、**etcd**（MVCC 快照） | `renameat2(RENAME_EXCHANGE)` 或「新目录 + symlink switch」；读者永远看完整快照 |
| 读多写少 | **RCU**（Linux 内核）、**folly RCU**、**seastar** 的 `shared_ptr` 快照 | 读路径零锁（原子指针 + 宽限期回收）——已实现 |

## 4. Go API 语义（对应：Go API 覆盖率、sync/atomic、channel、context）

| 问题 | 权威实现 | 可借鉴点 |
|---|---|---|
| `sync/atomic` 语义 | **Go** `src/sync/atomic/doc.go`（memory model：seq_cst）、`src/runtime/internal/atomic` | 用 `std::atomic_ref` + `memory_order_seq_cst`；`Add` 返回新值；`CompareAndSwap` 返回 bool |
| channel | **Go** `src/runtime/chan.go`（hchan、sudog、select） | 有界队列 + 等待队列 + 唤醒策略（已实现 channel） |
| context | **Go** `src/context/context.go` | cancel/timeout/deadline 传播（已实现） |
| errors.Is/As | **Go** `src/errors/wrap.go` | 错误链遍历（已实现 error 模块） |
| 时间/定时器 | **Go** `src/runtime/time.go`（四叉堆） | 定时器堆（已实现 timer） |

## 5. 性能测量（对应：05-PERF、bench 方法论）

| 问题 | 权威实现 | 可借鉴点 |
|---|---|---|
| 基准方法论 | **Google Benchmark**、**JMH**、**BenchmarkDotNet**、**Criterion** | warmup/median/CV/p99/outlier（已在 `bench-methodology.md` 落地） |
| 跨平台性能差异 | **Google Benchmark** 的 `--benchmark_min_time`、**Brendan Gregg** 的 Active Benchmarking | 绑核/负载门禁/原始数据（已落地） |

## 6. 使用规则（写入开发流程）

1. **新增/替换实现前**：先在本索引找权威实现，**读其源码/文档**，记录「借鉴了哪一部分」；
2. **禁止**在没有查过权威实现的情况下自研（如第二套协程、第三套原子层）；
3. **无法移植时**：在报告里写明「参考了 X，但受 Y 限制无法直接采用，采用 Z 折中」；
4. **Go 源码路径**：`/usr/local/go/src/...`（本机 Go 1.27.1）；**工业库路径**：见各条目。
