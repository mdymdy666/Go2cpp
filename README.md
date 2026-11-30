# Go2Cpp

把 Go 运行时的并发与网络语义（GMP 调度、Fiber、Channel、Context、netpoll）复刻到 C++17，
在关键路径上提供可复跑的工业对照；同时附带一个可直接运行的**抖音式短视频应用示例**
（`user/modules/app/douyin/`：30 用户 / 60 有声视频 / 15 条 API 路由 / 6 页移动端 UI）。

- **不是** Go 解析器或源码转译器，而是可独立链接的 C++ 库：用 C++ 类型系统重新表达 Go 运行时语义，
  工程化取舍为 **纯协作式调度、固定栈、无 GC（RAII）**。
- **依赖近零**：CORE_ONLY 构建的 `ldd` 只有 `libc` / `libstdc++`；`container` 最终选择
  `std::unordered_map`（**不再依赖 Boost**）。
- **验收以实测为准**：全量 ctest **396/396**、9 个 standalone 独立项目、D2 核心比值 9 项达标。

---

## 快速开始

### 1. 构建与测试（Linux / WSL2）

```bash
cmake -S . -B .build -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build .build --parallel
ctest --test-dir .build --output-on-failure
```

一条命令等价流程（CI 口径，含构建 + 全量 ctest）：

```bash
bash scripts/ci.sh              # 默认 Release + 全量构建 + 全量 ctest
bash scripts/ci.sh --full       # 追加 ASAN、并发/网络子集、verify_metrics --quick
bash scripts/ci.sh --build-dir /tmp/go2cpp-ci
```

### 2. 跑抖音示例

```bash
# 构建（需要 bento HTTP + SQLite；bento 目标存在时 douyin 自动接线 HTTP）
cmake -S . -B .build-douyin -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_SQLITE=ON \
      -DGO2CPP_BUILD_EXAMPLES=ON -DGO2CPP_BUILD_TESTS=OFF
cmake --build .build-douyin --parallel --target douyin

cd user/modules/app/douyin
python3 scripts/seed_data.py          # 30 用户 + 60 有声视频 + 标签/互动
../../../../.build-douyin/douyin --check    # 数据验收：30/60/全部有声/1–5 标签
../../../../.build-douyin/douyin --serve    # 默认 127.0.0.1:30080，浏览器打开 /#/feed
```

UI 测试/截图**必须 headless**（Playwright `headless: true`、Chromium `--headless=new`），
脚本见 `user/modules/app/douyin/scripts/`。

---

## 模块一览（33 行 = 32 模块 + log）

> 判定口径：A 跨平台、B 测试增强（4 类）、C 性能（5 轮中位 CV<5%）、D 正确性（≥3 轮审查）。
> 逐模块证据与 file:line 见 [`docs/modules.md`](docs/modules.md) 与
> [`docs/longrun/30-module-matrix.md`](docs/longrun/30-module-matrix.md)。

| # | 分组 | 模块 | 职责 |
|---:|---|---|---|
| 1 | 并发/基础 | `concurrency` | Scheduler（G/M/P）、Fiber/栈池、Context、ContextChannel、同步原语、Future、Timer |
| 2 | 并发/基础 | `error` | 错误链 `Error/Wrap/Is/As/Unwrap/Join`、错误码 |
| 3 | 网络 | `io` | epoll `IOManager`、FD generation 关闭保护、tickle 唤醒 |
| 4 | 网络 | `network` | Socket/Address/HTTP/SSE/WebSocket/HTTP2/QUIC 薄封装、Hook |
| 5 | 网络 | `net` | 地址、字节缓冲、Framer、FEC、模拟网络 |
| 6 | 协议 | `frame` | 9B 帧编解码、`FrameView`/`SplitFrames`/`EncodeInto` |
| 7 | 协议 | `relay` | 中继管道、半关闭、心跳/租约、连接注册表 |
| 8 | 协议 | `tunnel` | TCP/HTTP 隧道、TLS 控制面、跨平台 `SetEnv` |
| 9 | 协议 | `rd_net` | 四态 UDP/TCP Socket、EventLoop、协议注入、可靠性骨架 |
| 10 | RPC/P2P/分布式 | `rpc` | 服务端/客户端/注册表、protobuf 风格编解码、流式 |
| 11 | RPC/P2P/分布式 | `p2p` | STUN/TURN/打洞/ICE 候选、`P2PChannel` |
| 12 | RPC/P2P/分布式 | `distributed` | 服务注册/发现、租约/心跳、watch |
| 13 | 存储 | `storage` | SQLite（DB/ORM/迁移）、LevelDB 兼容 KV、memcache、队列（`kv` 归此） |
| 14 | 序列化 | `encoding` | JSON/CSV/binary/base64/hex、reflect codec 桥接 |
| 15 | 序列化 | `json` | JSON 解析/序列化、数字精度契约、错误路径 |
| 16 | 序列化 | `reflect` | 字段反射、编译期元信息、codec 桥接 |
| 17 | 工程化 | `logging` | 分级日志、Formatter/Sink、异步批量写、脱敏/滚动 |
| 18 | 工程化 | `log` | 编译期裁剪宏 + `SinkRegistry`（compile_off 0 指令） |
| 19 | 工程化 | `config` | INI 快照、`ConfigVar<T>`、热加载事务 |
| 20 | 工程化 | `metrics` | 计数器/直方图/标签、Prometheus 导出 |
| 21 | 工程化 | `compress` | gzip/snappy/lz4/zstd 抽象 + DEFLATE 实现 |
| 22 | 工程化 | `bufio` | `Reader`/`Writer`/`Scanner`，语义对齐 Go `bufio` |
| 23 | 工程化 | `hash` | SHA-256（SHA-NI）/CRC32、`DigestMany` 批量 |
| 24 | 工程化 | `container` | **`UnifiedMap = std::unordered_map`**（零依赖）+ KInline 容器族 |
| 25 | 工程化 | `math` | Go `math` 语义的数学函数与常量 |
| 26 | 工程化 | `path` | Go `filepath` 语义：Join/Clean/Match/Rel |
| 27 | 平台/调试 | `os` | 文件句柄、目录遍历、符号链接、环境变量、`Args`、`StatMany` |
| 28 | 平台/调试 | `platform` | 平台能力位、syscall 封装、跨平台差异显式化 |
| 29 | 平台/调试 | `debug` | 只读事件环、等待图、诊断通道 |
| 30 | 应用 | `app` | 流表框架（9B 帧/两级窗口/WFQ/资源续传/KV 流）+ Gateway/RoomHub |
| 31 | 应用 | `bento` | LinkServer/HttpServer/OmniServer、BWE/帧编解码/流控 |
| 32 | 应用 | `tools` | 错误链工具、defer/panic/recover、`SelectLoop`/`EventBatch` |
| 33 | 媒体 | `media` | SRTP/DTLS、jitter buffer、视频编解码管线 |

> **口径**：33 行 = 32 模块 + `log`（`kv` 归 `storage`，`cache` 是 header-only 辅助 target，
> 不占矩阵行）；逐格证据见矩阵。`douyin` 是 `user/modules/app/douyin/` 下的**应用示例**，
> 不占矩阵行（见下节）。

---

## 抖音应用（`user/modules/app/douyin/`）

2026-11-30 交付：骨架 + 种子数据 + bento HTTP 接线 + 暗色移动端 6 页 UI。

| 项 | 数字/事实 |
|---|---|
| 数据契约 | **30 用户**、**60 有声视频**（AAC 音轨）、每视频 1–5 标签 |
| API | **15 条路由**（HEAD `4f39aed`）：`/api/feed`、`/api/videos`、`/api/videos/:id`、`/api/users/:id`、点赞/评论/关注、`/api/stats` 等 |
| UI | **6 页**：Feed / 搜索 / 发布 / 消息 / 个人主页 / 视频详情（hash 路由，无框架） |
| 存储 | SQLite（WAL）+ 9 张表 + `user_version=1` |
| 启动 | `--serve`（默认 `127.0.0.1:30080`）、`--check`（数据验收）、`--config`/`--data-dir` |
| 媒体 | ffmpeg lavfi 合成 + 抽帧 + ffprobe 验收 |

需求基线：[`docs/plans/douyin-requirements-2026-11-30.md`](docs/plans/douyin-requirements-2026-11-30.md)；
使用说明：[`user/modules/app/douyin/README.md`](user/modules/app/douyin/README.md)。

---

## 依赖（CORE_ONLY 近零依赖）

| 级别 | 依赖 | 用途 |
|---|---|---|
| **必需** | `libc`、`libstdc++`（C++17；douyin 为 C++20） | CORE_ONLY 构建的全部依赖 |
| 可选 | OpenSSL | TLS/DTLS、SHA-256 对照基准 |
| 可选 | zlib | gzip/DEFLATE 对照与压缩 |
| 可选 | SQLite3 | `storage` 的 DB/ORM、抖音持久化 |
| 可选 | LevelDB | KV 对照实现（测试/基准） |
| 可选 | ffmpeg | 抖音媒体生成与验收（`ffprobe`） |
| **已移除** | ~~Boost.Context~~ / ~~Boost FCA~~ | 上下文用自有 ABI；`container` 定 `std::unordered_map` |

构建工具：`cmake` ≥ 3.20、`g++`（C++17/20）、`ninja`（可选）。
依赖分级与实测见 [`docs/reports/t3/dependencies-2026-11-30.md`](docs/reports/t3/dependencies-2026-11-30.md)。

---

## 性能与验收

### D2 核心比值（≤1.1×，9 项达标）

| 项 | 数字 | 对照 |
|---|---|---|
| hash | SHA-256 **1.027×** / Go 0.930× | OpenSSL 3.0.13 |
| compress | 16 B **0.958×**、压比 1.0685× | zlib |
| kv | Put **563.51 ns** | SQLite 660.51 ns |
| logging | **0.543×** / glog 0.0037× | spdlog |
| network | **N1 1.0987×**（L3/L4/L5 绿） | 工业 HTTP 栈 |
| media | SRTP **0.745×**、jitter 0.513×/0.213× | OpenSSL / 参考实现 |
| tunnel | 延迟增量 **0.382 ms**（≤2×） | 直连 |
| bento | 同 CRC 对等 **0.802×/0.814×** | protobuf/msgpack |
| container | **std 1.0×**（零依赖、语义一致） | `std::unordered_map` |

### 工程验收

| 项 | 结果 |
|---|---|
| 全量 ctest | **396/396 全绿**（`.build-p204`，`ctest -N` 实测 396） |
| flaky | **0**（RUN_SERIAL/看门狗/合规 SKIP） |
| 模块矩阵 | **33 行** = 32 模块 + log（kv 归 storage） |
| standalone | **9 个**：json/hash/error/frame/net/concurrency/p2p/media/bento |
| 依赖 | CORE_ONLY `ldd` 仅 `libc`/`libstdc++` |

**未达标如实登记**：rpc 64 B 1.44×、concurrency select2 同窗 1.118×（历史 1.48×）、
严格三件套 15 项 **0/32**（⑥ cachegrind 与 ⑦ 18 类全表为物理/文档级限制）。
详见 [`docs/reports/t3/task1-final-2026-11-30.md`](docs/reports/t3/task1-final-2026-11-30.md)。

---

## 文档索引

| 主题 | 入口 |
|---|---|
| 全量文档索引 | [`docs/README.md`](docs/README.md) |
| 模块索引（33 行） | [`docs/modules.md`](docs/modules.md) |
| 模块矩阵（四维证据） | [`docs/longrun/30-module-matrix.md`](docs/longrun/30-module-matrix.md) |
| 终局报告（D2 9 项） | [`docs/reports/t3/task1-final-2026-11-30.md`](docs/reports/t3/task1-final-2026-11-30.md) |
| 抖音需求基线 | [`docs/plans/douyin-requirements-2026-11-30.md`](docs/plans/douyin-requirements-2026-11-30.md) |
| 恢复检查点 | [`docs/longrun/99-checkpoint-2026-11-30.md`](docs/longrun/99-checkpoint-2026-11-30.md) |
| 性能台账 | [`docs/metrics-ledger.md`](docs/metrics-ledger.md) + `tools/verify_metrics.sh` |
| 测试地图 | [`docs/testing.md`](docs/testing.md) |
| 新手入门 | [`docs/getting_started.md`](docs/getting_started.md) |

---

## 开发约定

- **UI 调试/测试必须 headless**：Playwright `headless: true`、Chromium `--headless=new`；
  不弹有头浏览器、不抢焦点；测试端口 **30000+**，绑定 `127.0.0.1`。
- **改公共头必须全量重编**：增量构建会出现 ABI 混合（stack smashing），改 `include/go2cpp/**`
  后 `cmake --build .build` 全量。
- **性能判定比值 ≤1.1×**：5 轮中位 + 绑核 + 同窗口对照；CV<5% 只证明可测，
  不代表赢过工业库；未达标必须如实写「未达标」。
- **提交指名文件**：`git commit -- <files>`；禁止 `git add -A` / 裸 `git commit`。
- **ctest 并发 ≤ `-j2`**（2 核机）；跑性能前 `loadavg < 1.0`。
