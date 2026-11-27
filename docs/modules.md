# 模块目录与依赖边界

项目保留 `go2cpp` 命名空间和原有根路径头文件，源码按职责拆分。本文件是模块索引；
各模块的语义、兼容性边界与扩展契约分别见 `docs/design.md`、`docs/compatibility.md`
和 `docs/extensibility.md`。

## 1. 源码目录与 CMake target

| 目录 | 职责 | target |
| --- | --- | --- |
| `src/tools`、`include/go2cpp/tools` | 错误链、显式控制流（defer/panic/recover）、`SelectLoop`/`EventBatch`、默认调度器入口 | `go2cpp::error`、`go2cpp::control_flow` |
| `src/concurrency`、`include/go2cpp/concurrency` | Scheduler（G/M/P）、Fiber 与栈、FiberLocal、Context、ContextChannel、同步原语、Future、Timer | `go2cpp::scheduler`、`go2cpp::fiber`、`go2cpp::context`、`go2cpp::channel`、`go2cpp::sync`、`go2cpp::future` |
| `src/network`、`include/go2cpp/network` | IOManager 与 epoll 后端、FD 管理、Socket、Address、ByteArray、Framer、HTTP、SSE、WebSocket、Hook | `go2cpp::io`、`go2cpp::network`、`go2cpp::hook`（仅 Linux 共享库构建） |
| `src/rd_net`、`include/go2cpp/rd_net` | JinShan `rd::net` 网络基础层：非阻塞 UDP/TCP 四态 Socket、单线程事件循环、协议挂载骨架、可靠传输原语（序号回绕、RTT、重传队列、拥塞控制接口） | `go2cpp::rd_net`（静态库，`GO2CPP_WITH_RD_NET` 默认 ON，见 `cmake/Go2CppRdNet.cmake`） |
| `src/os`、`include/go2cpp/os` | 文件句柄（`os::File`：Open/Create/Read/Write/Seek/Stat/Sync/Truncate）、目录遍历（`ReadDir`/`MkdirAll`/`RemoveAll`）、符号链接、环境变量、`Args` | `go2cpp::os` |
| `src/os/monitor`、`include/go2cpp/os/monitor` | 主机指标采集：4 个 `/proc` 采集器（CPU/内存/磁盘/网络）+ 6 个 eBPF 采集器（net/syscall/sched/futex/tcp/fileio），`Aggregator` 周期聚合后经 `Pusher`/`HttpSnapshotSink` 送到 `Manager` 或文件/内存 sink | `go2cpp::os_monitor`（独立库，不并入 `go2cpp::os`；Windows 为空 INTERFACE 库，见 `cmake/Go2CppMonitor.cmake`） |
| `src/logging`、`include/go2cpp/logging` | 日志等级、Formatter/Item、Sink、Logger 父级传播 | `go2cpp::log` |
| `src/config`、`include/go2cpp/config` | `ConfigVar<T>`、INI 快照、变更监听与热加载事务 | `go2cpp::config` |
| `src/bufio`、`include/go2cpp/bufio` | 带缓冲 IO：`Reader`/`Writer`/`Scanner` 三个装饰器，合并小块读写、按 `SplitFunc` 切 token（语义对齐 Go 的 `bufio` 包） | `go2cpp::bufio`（见 `cmake/Go2CppModules.cmake`，无独立 cmake 文件） |
| `src/p2p`、`include/go2cpp/p2p` | STUN（RFC 5389 子集）、四类 NAT 检测、ICE 候选/信令、UDP 打洞、简化 TURN、TCP 同时打开、`P2PChannel` | `go2cpp::p2p`（默认 ON，见 `cmake/Go2CppP2P.cmake`） |
| `src/app`、`include/go2cpp/app` | 应用层流表框架：9B 帧头、流状态机、两级窗口、依赖树 + WFQ、资源分块/校验/续传、KV 流、Bento/HTTP 传输适配 | `go2cpp::app`（默认 OFF，见 `cmake/Go2CppApp.cmake`） |
| `include/go2cpp/cache` | header-only 缓存策略：LRU/LRU-K/2Q/W-TinyLFU/GDSF/ARC/CLOCK + 工厂/分片/线程安全装饰器 | `go2cpp::cache`（INTERFACE，见 `cmake/Go2CppCache.cmake`） |
| 仅头文件 | 聚合 umbrella，导出全部模块 target 与 `include/` 路径 | `go2cpp::runtime`（INTERFACE） |

`GO2CPP_MODULE_TARGETS` 共 24 个常驻 target（`error`/`control_flow`/`context`/`channel`/`scheduler`/`fiber`/
`sync`/`future`/`io`/`network`/`log`/`config`/`reflect`/`os`/`math`/`rand`/`path`/`container`/`compress`/
`encoding`/`hash`/`metrics`/`debug_event`/`debug`），Linux 共享构建再追加条件编译的 `go2cpp_hook`
（25 个）；另有 `go2cpp_p2p`、`go2cpp_app`、`go2cpp_cache` 三个新模块 target，它们不进入
`GO2CPP_MODULE_TARGETS` 与 `install(EXPORT)`。再加 1 个 `go2cpp::runtime` 聚合 target；完整别名清单见
`cmake/Go2CppModules.cmake` 的 `add_library(... ALIAS ...)` 段。转译代码只需包含
`go2cpp/runtime.hpp`。

## 2. 头文件布局

- `include/go2cpp/*.hpp`（部分模块另有同名 `.h`）：根路径**转发头**，仅为兼容旧
  include 而保留，不重复定义类。
- `include/go2cpp/{concurrency,tools,network,logging,config,scheduler}/`：模块真实定义。
- `include/go2cpp/os/`：`file.hpp`（文件句柄与错误码）、`os.hpp`（环境变量 / `Args` / `Exit`）、`dir.hpp`（目录遍历与符号链接）。
- `include/go2cpp/network/http2/`：HTTP/2 全栈 —— `hpack.hpp`（含 Huffman 码表 `huffman_tables.inc`）、`frame.hpp`（帧层）、`stream_state.hpp`（流状态机）、`connection.hpp`（连接层）、`transport.hpp` / `fiber_transport.hpp` / `tls_transport.hpp`（IO 抽象与三种实现）。
- `include/go2cpp/network/quic/`：picoquic 薄封装 —— `picoquic_connection.hpp` / `src/network/quic/picoquic_connection.cpp`（`GO2CPP_WITH_PICOQUIC`，默认 OFF）。自研 varint/packet/frame 已删除，**不要在任何文档或接口里承诺自研 QUIC**。

- `include/go2cpp/core/`：`parking_condition.hpp`、`status.hpp`、
  `timer.hpp`。供同步与 IO 复用的核心设施，**不属于稳定公共 API**。
- `include/go2cpp/detail/`：`context_backend.hpp`，Fiber 上下文后端声明
  （Linux x86_64 为 Go2Cpp 自有 ABI，其他平台回退 Boost.Context），属实现细节。

## 3. 依赖边界

`cmake/Go2CppModules.cmake` 中的 `target_link_libraries` 依赖如下：

| target | PUBLIC 依赖 |
| --- | --- |
| `go2cpp_scheduler` | `go2cpp_fiber`、`go2cpp_log` |
| `go2cpp_context` | `go2cpp_error`、`go2cpp_scheduler` |
| `go2cpp_channel` | `go2cpp_context`、`go2cpp_error` |
| `go2cpp_sync` | `go2cpp_context`、`go2cpp_scheduler` |
| `go2cpp_future` | `go2cpp_context`、`go2cpp_scheduler` |
| `go2cpp_io` | `go2cpp_context`、`go2cpp_scheduler` |
| `go2cpp_network` | `go2cpp_io`、`go2cpp_context`、`go2cpp_scheduler`、`go2cpp_sync` |
| `go2cpp_config` | `go2cpp_scheduler`、`go2cpp_log` |
| `go2cpp_os` | `go2cpp_config`（`src/os/config.cpp` 调 `Config::SaveToFile`） |
| `go2cpp_hook` | `go2cpp_io`、`go2cpp_fiber`、`${CMAKE_DL_LIBS}` |
| `go2cpp_error`、`go2cpp_control_flow`、`go2cpp_log`、`go2cpp_fiber` | 仅 `Threads::Threads`；`go2cpp_fiber` 在非 native 上下文平台额外链接 `Boost::context` |

`go2cpp_network` 不再被 HTTP 业务代码反向依赖。`Socket` 通过 `IOManager::current()`
选择 Fiber 等待，否则使用 poll。地址、字节缓冲和 Framer 不依赖调度器，可在线程
环境单独使用。

## 4. 测试与示例布局

测试和示例按模块放入 `tests/{tools,concurrency,logging,network,os,debug,bufio,bento,p2p,app,cache}`
与 `example/{tools,concurrency,logging,network,app}`。CMake 保持显式文件列表，便于审计和
交叉编译，不使用 glob 隐藏新增源文件。新增测试与示例必须同时登记到
`cmake/Go2CppTests.cmake`（或对应模块的 `Go2Cpp{Bento,P2P,App,Cache}.cmake`）；
运行时会话的测试还须在 `tests/test_main.cpp` 注册以支持 `GO2CPP_TEST_FILTER`，
示例须登记进 `example/README.md` 的速查表。

### 4.1 bench 目标（2026-11-27 新增 8 个）

2026-11-27 新增 8 个 bench 目标，**均不注册 ctest**，按 bench 惯例只构建可执行文件，
手工 `taskset` 绑核运行；目标名、源文件与运行命令见各模块文档的「测试/性能」节：

`go2cpp_fiber_channel_bench`（`tests/concurrency/bench_fiber_channel.cpp`）、
`go2cpp_frame_bench`（`tests/frame/bench_frame.cpp`）、
`go2cpp_bento_link_bench`（`tests/bento/bench_bento_link.cpp`）、
`go2cpp_rd_net_bench`（`tests/rd_net/bench_rd_net.cpp`）、
`go2cpp_config_bench`（`tests/bench/bench_config.cpp`）、
`go2cpp_bench_net_protocols`（`tests/bench/bench_net_protocols.cpp`）、
`go2cpp_bench_p2p_relay`（`tests/bench/bench_p2p_relay.cpp`）、
`go2cpp_bench_debug_overhead`（`tests/debug/bench_debug_overhead.cpp`）。

## 附：`os` 模块的接入状态

**现状（`HEAD e2a5dec` 实测）**：`os` 已是正式模块，早期待办的五个步骤全部落地：

- `add_library(go2cpp_os ...)` 存在（`cmake/Go2CppModules.cmake`，定位
  `grep -n 'add_library(go2cpp_os'`），源文件 13 个
  （`proc/dir/file/os/config/raw_io/io_capability/channel/shm/mq/pty/supervisor/pool.cpp`）；
- `go2cpp_os` 已加入 `GO2CPP_MODULE_TARGETS`（同一文件的列表里，定位 `grep -n '^    go2cpp_os$'`）；
- `add_library(go2cpp::os ALIAS go2cpp_os)`（定位 `grep -n 'go2cpp::os ALIAS'`）；
- `target_link_libraries(go2cpp_os PUBLIC go2cpp_config PRIVATE go2cpp_io)`
  （定位 `grep -n 'target_link_libraries(go2cpp_os'`），与 §3 表中 `go2cpp_os` 一行一致；
- `go2cpp::runtime` umbrella 已导出它（`target_link_libraries(go2cpp_runtime INTERFACE ...)`
  的源列表里含 `go2cpp_os`，定位 `grep -n 'go2cpp_config go2cpp_os'`）。

> 这一节**不写死行号**：`cmake/Go2CppModules.cmake` 正在并行修改，行号持续漂移
> （2026-11-08 实测 `add_library`/`target_link_libraries`/别名/列表/runtime 分别在
> 284/298/414/488/597），一律用上面的 `grep -n` 定位。

> **历史口径（2026-10 早期，勿再引用）**：当时 `src/os/*.cpp` 只被
> `cmake/Go2CppTests.cmake` 的测试 target 直接编译，没有独立库、没有
> `libgo2cpp_os.so`，`go2cpp::runtime` 也不导出，因此下游只 include 头文件会链接失败。
> 当时的接入清单是：1) `add_library(go2cpp_os src/os/dir.cpp src/os/file.cpp src/os/os.cpp src/os/config.cpp)`
> 2) 加进 `GO2CPP_MODULE_TARGETS` 3) 加 `go2cpp::os` 别名
> 4) `target_link_libraries(go2cpp_os PUBLIC go2cpp_config)` 5) 加进 `go2cpp::runtime`。
> 其中第 1 步的旧源文件列表已被现行 13 个文件取代，**不要照抄**。
>
> **验证方式仍然有效**（不要只编译）：写一个只 `#include <go2cpp/os/file.hpp>`、
> 不编译源文件的小目标，链接 `-lgo2cpp_os` 能通过，才算真正接入。
