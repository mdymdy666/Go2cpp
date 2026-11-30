# 模块索引（33 行 = 32 模块 + log）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `4f39aed`。
> 口径：**33 行 = 32 模块 + log（kv 归 storage）**；`douyin` 是 `user/` 下的应用示例，
> 不占矩阵行。四维（A 跨平台 / B 测试增强 / C 性能 / D 正确性）逐格证据见
> [`longrun/30-module-matrix.md`](longrun/30-module-matrix.md)；D2 核心比值结论见
> [`reports/t3/task1-final-2026-11-30.md`](reports/t3/task1-final-2026-11-30.md)。
> 全量 ctest **396/396**（`.build-p204`）；9 个 standalone 项目见 [`reports/split/`](reports/split/)。

## 1. 模块表（每模块一行）

| # | 模块 | 职责 | 主报告 |
|---:|---|---|---|
| 1 | `app` | 应用层流表框架：9B 帧头、流状态机、两级窗口 + WFQ、资源分块/校验/续传、KV 流、Bento/HTTP 传输适配 | [app.md](reports/t3/module/app.md) |
| 2 | `bento` | LinkServer / HttpServer / OmniServer，BWE、帧编解码、UDP 批量 | [bento.md](reports/t3/module/bento.md) |
| 3 | `bufio` | 带缓冲 IO：`Reader`/`Writer`/`Scanner`，合并小块读写、`SplitFunc` 切 token（对齐 Go `bufio`） | [bufio.md](reports/t3/module/bufio.md) |
| 4 | `compress` | gzip/snappy/lz4/zstd 抽象 + DEFLATE 实现、压比与吞吐对照 | [compress.md](reports/t3/module/compress.md) |
| 5 | `concurrency` | Scheduler（G/M/P）、Fiber 与栈、FiberLocal、Context、ContextChannel、同步原语、Future、Timer 的**实现层** | [concurrency.md](reports/t3/module/concurrency.md) |
| 6 | `config` | `ConfigVar<T>`、INI 快照、变更监听与热加载事务 | [config.md](reports/t3/module/config.md) |
| 7 | `container` | **`UnifiedMap = std::unordered_map`**（零依赖、语义一致）+ KInline 容器族 | [container.md](reports/t3/module/container.md) |
| 8 | `debug` | 只读事件环、等待图、诊断通道、`DebugServer` 能力位 | [debug.md](reports/t3/module/debug.md) |
| 9 | `distributed` | 服务注册/发现、租约/心跳、watch、批量采集 | [distributed.md](reports/t3/module/distributed.md) |
| 10 | `encoding` | JSON/CSV/binary/base64/hex、reflect codec 桥接 | [encoding.md](reports/t3/module/encoding.md) |
| 11 | `error` | 错误链 `Error/Wrap/Is/As/Unwrap/Join`、错误码 | [error.md](reports/t3/module/error.md) |
| 12 | `frame` | 9B 帧编解码、`FrameView`/`SplitFrames`/`EncodeInto` | [frame.md](reports/t3/module/frame.md) |
| 13 | `hash` | SHA-256（SHA-NI 汇编）/CRC32、`DigestMany` 批量 | [hash.md](reports/t3/module/hash.md) |
| 14 | `io` | epoll `IOManager`、FD 管理、FD generation 关闭保护、tickle 唤醒 | [io.md](reports/t3/module/io.md) |
| 15 | `json` | JSON 解析/序列化、数字精度契约、错误路径 | [json.md](reports/t3/module/json.md) |
| 16 | `logging` | 日志等级、Formatter/Sink、Logger 父级传播、异步批量写 | [logging.md](reports/t3/module/logging.md) |
| 17 | `log` | 编译期裁剪宏 + `SinkRegistry`（`compile_off` 0 指令） | [log.md](reports/t3/module/log.md) |
| 18 | `math` | Go `math` 语义的数学函数与常量 | [math.md](reports/t3/module/math.md) |
| 19 | `media` | SRTP/DTLS、jitter buffer、视频编解码管线 | [media.md](reports/t3/module/media.md) |
| 20 | `metrics` | 计数器/直方图/标签、Prometheus 导出 | [metrics.md](reports/t3/module/metrics.md) |
| 21 | `net` | 地址、字节缓冲、Framer、FEC、模拟网络 | [net.md](reports/t3/module/net.md) |
| 22 | `network` | Socket/Address/HTTP/SSE/WebSocket/HTTP2/QUIC 薄封装、Hook | [network.md](reports/t3/module/network.md) |
| 23 | `os` | 文件句柄、目录遍历、符号链接、环境变量、`Args`、`StatMany` | [os.md](reports/t3/module/os.md) |
| 24 | `p2p` | STUN（RFC 5389 子集）、NAT 检测、ICE、打洞、简化 TURN、`P2PChannel` | [p2p.md](reports/t3/module/p2p.md) |
| 25 | `path` | Go `filepath` 语义：Join/Clean/Match/Rel | [path.md](reports/t3/module/path.md) |
| 26 | `platform` | 平台能力位、syscall 封装、跨平台差异显式化 | [platform.md](reports/t3/module/platform.md) |
| 27 | `rd_net` | 非阻塞 UDP/TCP 四态 Socket、单线程 EventLoop、协议注入、可靠性骨架 | [rd_net.md](reports/t3/module/rd_net.md) |
| 28 | `reflect` | 字段反射、编译期元信息、codec 桥接 | [reflect.md](reports/t3/module/reflect.md) |
| 29 | `relay` | 中继管道、半关闭、心跳/租约、连接注册表 | [relay.md](reports/t3/module/relay.md) |
| 30 | `rpc` | 服务端/客户端/注册表、protobuf 风格编解码、流式 | [rpc.md](reports/t3/module/rpc.md) |
| 31 | `storage` | SQLite（DB/ORM/迁移）、LevelDB 兼容 KV、memcache、队列、watch（`kv` 归此） | [storage.md](reports/t3/module/storage.md) |
| 32 | `tools` | 错误链、defer/panic/recover、`SelectLoop`/`EventBatch`、默认调度器入口 | [tools.md](reports/t3/module/tools.md) |
| 33 | `tunnel` | TCP/HTTP 隧道、TLS 控制面、`SetEnv` 跨平台 | [tunnel.md](reports/t3/module/tunnel.md) |

## 2. 应用示例：douyin（不占矩阵行）

| 项 | 内容 |
|---|---|
| 路径 | `user/modules/app/douyin/` |
| 数据契约 | 30 用户、60 有声视频（AAC）、每视频 1–5 标签 |
| API | 15 条路由（HEAD `4f39aed`）：feed/videos/users/评论/点赞/关注/stats 等 |
| UI | 6 页：Feed / 搜索 / 发布 / 消息 / 个人主页 / 视频详情 |
| 存储/服务 | SQLite WAL（9 表）+ `bento::HttpServer`，默认 `127.0.0.1:30080` |
| 入口 | `--config` / `--data-dir` / `--check` / `--serve`；种子 `scripts/seed_data.py` |
| 文档 | [douyin README](../user/modules/app/douyin/README.md)、[需求基线](plans/douyin-requirements-2026-11-30.md) |

## 3. 源码目录与 CMake target

| 目录 | 职责 | target |
| --- | --- | --- |
| `src/tools`、`include/go2cpp/tools` | 错误链、显式控制流（defer/panic/recover）、`SelectLoop`/`EventBatch`、默认调度器入口 | `go2cpp::error`、`go2cpp::control_flow` |
| `src/concurrency`、`include/go2cpp/concurrency` | Scheduler（G/M/P）、Fiber 与栈、FiberLocal、Context、ContextChannel、同步原语、Future、Timer | `go2cpp::scheduler`、`go2cpp::fiber`、`go2cpp::context`、`go2cpp::channel`、`go2cpp::sync`、`go2cpp::future` |
| `src/network`、`include/go2cpp/network` | IOManager 与 epoll 后端、FD 管理、Socket、Address、ByteArray、Framer、HTTP、SSE、WebSocket、Hook | `go2cpp::io`、`go2cpp::network`、`go2cpp::hook`（仅 Linux 共享库构建） |
| `src/rd_net`、`include/go2cpp/rd_net` | 非阻塞 UDP/TCP 四态 Socket、单线程事件循环、协议挂载骨架、可靠传输原语 | `go2cpp::rd_net`（静态库，`GO2CPP_WITH_RD_NET` 默认 ON） |
| `src/os`、`include/go2cpp/os` | 文件句柄、目录遍历、符号链接、环境变量、`Args` | `go2cpp::os` |
| `src/os/monitor`、`include/go2cpp/os/monitor` | 4 个 `/proc` 采集器 + 6 个 eBPF 采集器、`Aggregator`/`Pusher`/`Manager` | `go2cpp::os_monitor`（独立库；Windows 为空 INTERFACE 库） |
| `src/logging`、`include/go2cpp/logging` | 日志等级、Formatter/Item、Sink、Logger 父级传播 | `go2cpp::log` |
| `src/config`、`include/go2cpp/config` | `ConfigVar<T>`、INI 快照、变更监听与热加载事务 | `go2cpp::config` |
| `src/bufio`、`include/go2cpp/bufio` | `Reader`/`Writer`/`Scanner` 三个装饰器 | `go2cpp::bufio` |
| `src/p2p`、`include/go2cpp/p2p` | STUN、NAT 检测、ICE 候选/信令、打洞、TURN、`P2PChannel` | `go2cpp::p2p`（默认 ON） |
| `src/app`、`include/go2cpp/app` | 应用层流表框架 + Gateway/RoomHub/singleflight/一致性哈希 | `go2cpp::app`（默认 OFF） |
| `include/go2cpp/cache` | header-only 7 种缓存策略 + 工厂/分片/线程安全装饰器 | `go2cpp::cache`（INTERFACE） |
| 仅头文件 | 聚合 umbrella，导出全部模块 target 与 `include/` 路径 | `go2cpp::runtime`（INTERFACE） |

`GO2CPP_MODULE_TARGETS` 共 24 个常驻 target（`error`/`control_flow`/`context`/`channel`/
`scheduler`/`fiber`/`sync`/`future`/`io`/`network`/`log`/`config`/`reflect`/`os`/`math`/`rand`/
`path`/`container`/`compress`/`encoding`/`hash`/`metrics`/`debug_event`/`debug`），Linux 共享构建
再追加条件编译的 `go2cpp_hook`；另有 `go2cpp_p2p`、`go2cpp_app`、`go2cpp_cache` 三个模块 target，
它们不进入 `GO2CPP_MODULE_TARGETS` 与 `install(EXPORT)`。完整别名清单见
`cmake/Go2CppModules.cmake`。

## 4. 头文件布局

- `include/go2cpp/*.hpp`（部分模块另有同名 `.h`）：根路径**转发头**，仅为兼容旧 include 保留。
- `include/go2cpp/{concurrency,tools,network,logging,config,scheduler}/`：模块真实定义。
- `include/go2cpp/os/`：`file.hpp`、`os.hpp`、`dir.hpp`。
- `include/go2cpp/network/http2/`：HPACK（含 Huffman 表）、帧层、流状态机、连接层、传输抽象。
- `include/go2cpp/network/quic/`：picoquic 薄封装（`GO2CPP_WITH_PICOQUIC`，默认 OFF）；
  **自研 varint/packet/frame 已删除，不要承诺自研 QUIC**。
- `include/go2cpp/core/`：`parking_condition.hpp`、`status.hpp`、`timer.hpp`（非稳定公共 API）。
- `include/go2cpp/detail/`：`context_backend.hpp`（Linux x86_64 用自有 ABI；
  **Boost.Context 回退路径已移除**，见 `container` 最终选择）。

## 5. 依赖边界

`cmake/Go2CppModules.cmake` 中的 `target_link_libraries` 依赖：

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
| `go2cpp_os` | `go2cpp_config` |
| `go2cpp_hook` | `go2cpp_io`、`go2cpp_fiber`、`${CMAKE_DL_LIBS}` |
| `go2cpp_error`、`go2cpp_control_flow`、`go2cpp_log`、`go2cpp_fiber` | 仅 `Threads::Threads`（**无 Boost**） |

`go2cpp_network` 不再被 HTTP 业务代码反向依赖；`Socket` 通过 `IOManager::current()` 选择
Fiber 等待，否则使用 poll。

## 6. 测试、示例与 bench

测试和示例按模块放入 `tests/{tools,concurrency,logging,network,os,debug,bufio,bento,p2p,app,cache}`、
`tests/{frame,json,hash,encoding,reflect,math,path,platform,rd_net,relay,rpc,storage,tunnel,container}`
与 `example/{tools,concurrency,logging,network,app}`。CMake 保持显式文件列表，不使用 glob；
新增测试必须登记到 `cmake/Go2CppTests.cmake`（或 `Go2Cpp{Bento,P2P,App,Cache}.cmake`），
运行时会话的测试还须在 `tests/test_main.cpp` 注册。

bench 目标（8 个，均不注册 ctest，手工 `taskset` 运行）：`go2cpp_fiber_channel_bench`、
`go2cpp_frame_bench`、`go2cpp_bento_link_bench`、`go2cpp_rd_net_bench`、`go2cpp_config_bench`、
`go2cpp_bench_net_protocols`、`go2cpp_bench_p2p_relay`、`go2cpp_bench_debug_overhead`。
