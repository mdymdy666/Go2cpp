<p align="center">
  <h1 align="center">Go2Cpp</h1>
  <p align="center"><b>把 Go 运行时的并发与网络语义，用 C++17 重新表达——并在关键路径上跑赢工业实现。</b></p>
  <p align="center">
    <a href=".github/workflows/ci.yml"><img alt="CI" src="https://github.com/mdymdy666/Go2cpp/actions/workflows/ci.yml/badge.svg"></a>
    <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-blue">
    <img alt="License" src="https://img.shields.io/badge/license-MIT-green">
    <img alt="Tests" src="https://img.shields.io/badge/ctest-396%2F396-brightgreen">
    <img alt="Modules" src="https://img.shields.io/badge/modules-33-blueviolet">
    <img alt="Dependencies" src="https://img.shields.io/badge/core%20deps-zero-lightgrey">
  </p>
</p>

---

## 这是什么

Go2Cpp 是一个**可独立链接的 C++17 库**：用 C++ 的类型系统重新表达 Go 运行时的语义
（GMP 调度、Fiber、Channel、Context、netpoll、错误链），并在**关键路径上做可复跑的工业对照**——
不是「感觉更快」，而是**同窗口、5 轮中位、CV<5%、绑核**的比值。

同时附带一个**可直接运行的抖音式短视频应用**（`user/modules/app/douyin/`）：
30 用户 / 60 个全部带音轨的视频 / 23 条 API / 6 页移动端 UI，**headless E2E 全链路 0 错误**。

> **它不是什么**：不是 Go 解析器，不是源码转译器，不是「把 Go 代码翻译成 C++」的代码生成器。
> 它是**在 C++ 里重建 Go 的运行时契约**——协作式调度、固定栈、无 GC（RAII）、显式所有权。

> **历史实验（已退役）**：Go→C++ 转译器（`tools/go2cpp-transpile/`，单包 Go → Typed IR → C++20，
> 278 golden checks）已于 **2026-12-01 退役**：代码保留、**不再开发**、不承诺迁移能力。
> 见 [`docs/plans/transpiler-retired-2026-12-01.md`](docs/plans/transpiler-retired-2026-12-01.md)。

### 关键指标（全部实测，可复跑）

| 指标 | 数值 | 证据 |
|---|---|---|
| **D2 核心比值达标** | **9 项 ≤1.1×** | [终局报告](docs/reports/t3/task1-final-2026-11-30.md) |
| **全量测试** | **396/396** | `ctest --test-dir .build-p204` |
| **验收模块** | **33**（32 模块 + log） | [模块矩阵](docs/longrun/30-module-matrix.md) |
| **独立项目** | **9 个 standalone**（g2c 命名空间） | [split 报告](docs/reports/split/) |
| **核心依赖** | **0 个第三方**（CORE_ONLY `ldd` 仅 libc/libstdc++） | [依赖审计](docs/reports/t3/dependencies-2026-11-30.md) |
| **flaky** | **0**（RUN_SERIAL/看门狗/`sudo -n` SKIP） | 全量 ctest 连续绿 |
| **抖音 E2E** | 注册→上传→发布→Feed→评论→收藏→通知→资料→登出，**0 错误** | `scripts/e2e_flow.py` |

---

## 为什么是 Go2Cpp

### 1. Go 的并发模型好用，但它的运行时是黑盒

`go func()` 一行就并发，但 goroutine 的栈复制、GMP 抢占、netpoll 回调对使用者不可控。
Go2Cpp 把这些**契约显式化**：

- **Fiber** = goroutine，但**固定栈**（默认 128 KiB，可调）、可迁移、带 `FiberLocal`；
- **Channel** = `chan`，但**类型化**（`ContextChannel<T>` / `Channel<T, Cap>`），带 Context 语义；
- **Scheduler** = GMP，但**纯协作式**（无异步抢占）、用 `BlockingRegion` 替代 M。

### 2. 迁移 Go 代码时，语义比语法重要

`context` 取消树、`errors` 链、`sync` 原语、`netpoll` hook——Go2Cpp 让 Go 代码
「几乎不改」就能迁移：`Error/Wrap/Is/As/Unwrap/Join`、`Mutex/RWMutex/Cond/WaitGroup`、
`Context` 取消传播、`select` 多路复用，都是**同名同语义**。

### 3. 性能不是口号，是比值

每个模块都对照**工业实现**做同窗口 A/B：SHA-256 对 OpenSSL、DEFLATE 对 zlib、
spdlog、nginx、libuv、SQLite、Java/Go 标准库。**赢在哪里、输在哪里、输多少**，
都写在报告里（含**未达标项**和**物理下限证据**）。

---

## 特性

### 并发运行时
- **GMP 调度器**：P 本地队列 + 全局队列 + 工作窃取 + sysmon；`BlockingRegion` 处理阻塞系统调用
- **Fiber**：可迁移栈式协程，固定栈 + 栈池，`FiberLocal` TLS，`FiberBin` 回收
- **Channel**：`ContextChannel<T>`（阻塞/关闭/select/Context 注入）、`Channel<T,Cap>`（Vyukov ring）
- **select**：8 指针 vtable（`SelectCase` **64 B**，304→64）、send/receive 转发器、`AfterCaseArm`
- **同步原语**：调度器感知 Mutex/RWMutex/Cond/WaitGroup，parking 机制，无忙等

### 网络与协议
- **epoll IOManager** + 透明 Socket Hook + FD generation 关闭保护（无 fd 复用 ABA）
- **HTTP/1.1 + WebSocket**（bento）：连接级 wire 复用、`to_string_into`、单遍头解析（N1 **1.0987×** nginx）
- **P2P**：STUN/TURN（RFC 5389/5766）、ICE 四类候选、DTLS-SRTP
- **Tunnel**：relay/mux，**eventfd 唤醒**替代 2 ms 轮询（p50 6.838→**0.520 ms**）
- **帧编解码**：`FrameView`/`SplitFrames`/`EncodeInto` 零拷贝（SplitFrames **12.55 ns**，objdump −28.2%）

### 序列化与编码
- **JSON**：DOM/SAX/NDJSON，parse **0.336×** RapidJSON、dump **0.834–0.909×**（含 CRC 口径）
- **base64**：SSSE3 编码 + 批量解码 + 零拷贝 `DecodeTo`（**0.432×/0.703×** Go 时间比）
- **DEFLATE**：动态 Huffman（长度受限 canonical 码 + Kraft 校验 + 码长 RLE），压比 **1.0685×** zlib
- **SHA-256**：SHA-NI 硬件加速，**1.027× OpenSSL**（2,282 MiB/s）

### 存储与服务
- **B+tree/WAL**：N 路 compaction、kv 对 SQLite（Put 563.51 ns vs 660.51）
- **RPC**：`EncodeInto` 直写 thread_local wire；frame/解码；2,728,879 checks
- **分布式**：Raft 快照传输、L3 10 万 mismatch=0、kill -9 恢复 missing=0
- **日志**：编译期裁剪（level 关闭时 **0 指令**）、异步 192×、**0.543× spdlog**

### 工程与可测试性
- **33 模块 × 6 层测试**（L1 API / L2 1e6 / L3 10 万固定种子 / L4 3 场景 / L5 混合 / L6 变异红绿）
- **9 个 standalone**（`g2cjson`/`g2chash`/…）：whole-archive 缝合 **6040 个符号、0 冲突**
- **CI 双 job**（default/enhanced）：`scripts/ci.sh` 一条命令构建 + 全量 ctest

---

## 架构

```mermaid
flowchart TB
    subgraph App["应用层"]
        DOUYIN["douyin（短视频）"]
        APP["app（流表/框架）"]
        BENTO["bento（HTTP/WS/BWE）"]
    end
    subgraph Service["服务与协议"]
        NET["net（协议解析）"]
        NETWORK["network（HTTP/WS/socket）"]
        RPC["rpc"]
        P2P["p2p（STUN/TURN/ICE）"]
        TUNNEL["tunnel（relay/mux）"]
        RELAY["relay"]
    end
    subgraph Runtime["并发运行时"]
        SCHED["scheduler（GMP）"]
        FIBER["concurrency（Fiber/Channel/select）"]
        IO["io（epoll/netpoll）"]
        CTX["context（取消树）"]
        SYNC["sync（Mutex/Cond）"]
    end
    subgraph Data["数据与编解码"]
        JSON["json（DOM/SAX）"]
        FRAME["frame"]
        ENC["encoding（base64）"]
        COMP["compress（DEFLATE）"]
        HASH["hash（SHA-256）"]
        STORE["storage（B+tree/WAL）"]
        CACHE["cache"]
    end
    subgraph System["系统与基础"]
        OS["os"]
        PATH["path"]
        PLATFORM["platform"]
        DEBUG["debug"]
        LOG["log/logging"]
        ERROR["error"]
        REFLECT["reflect"]
        CONFIG["config"]
        TOOLS["tools"]
    end
    DOUYIN --> APP --> BENTO
    BENTO --> NETWORK --> NET
    NET --> IO --> SCHED
    FIBER --> SCHED
    CTX --> FIBER
    SYNC --> SCHED
    STORE --> HASH
    STORE --> COMP
    RPC --> FRAME --> ENC
    P2P --> TUNNEL --> RELAY --> NETWORK
    Data --> Runtime
    System --> Runtime
```

完整架构图（SVG/DOT）：[`ArchitectureDiagram/00-architecture.svg`](ArchitectureDiagram/00-architecture.svg)。

---

## 性能（D2 核心比值，全部 ≤1.1×）

> **方法学**（每项都按此执行）：`taskset -c 2` 绑核；**1 预热 + 5 轮**；报**中位 + CV**；
> **同窗口 A/B**（对照与本体交替跑，同一时间段）；**loadavg <1.5** 才采信；
> 附 **objdump 指令数 / callgrind Ir**（WSL2 无 `perf_event`，用 callgrind 替代）。
> 复跑命令见各模块报告。

| 模块 | 对照 | 核心比值 | 附加证据 |
|---|---|---|---|
| **hash** | OpenSSL 3 / Go 1.23 | SHA-256 **1.027× / 0.930×** | 2,282.66 MiB/s；CRC32 17,436 MiB/s |
| **compress** | zlib 1.3 | 16 B **0.958×**；压比 **1.0685×** | cross 918/0；304,572 checks |
| **kv** | SQLite 3 | Put **563.51 ns** vs 660.51 | L3 10 万 mismatch=0；kill-9 missing=0 |
| **logging** | spdlog / glog | **0.543× / 0.0037×** | 12.44 ns/条；异步 192×；compile_off **0 指令** |
| **network** | nginx 1.24 | **N1 1.0987×** | L3 350,170 checks bad=0；L5 fd 7→7 leak=0 |
| **media** | OpenSSL / 同功能参考 | SRTP **0.745×**；jitter **0.513×/0.213×** | 17,646 checks/0；10 场景逐包对拍 |
| **tunnel** | 直连回环 | 增量 **0.382 ms**（≤2×） | p50 6.838→**0.520 ms**；eventfd 唤醒 |
| **bento** | protobuf/FlatBuffers/msgpack | 同 CRC **0.802×/0.814×** | 2,807,120 checks/0 |
| **container** | `std::unordered_map` | **1.0×**（同类型） | 零依赖；5 种优化尝试均否决（[记录](docs/reports/t3/module/container.md)） |

**如实记录的未达标**（不掩盖）：
- `container` 100k 自研布局 1.51× → 归因「每行槽数」（12 B 槽 5.33 槽/行），已切 `std::unordered_map`；
- `concurrency` select2 **1.118×**（物理下限：须改公共 API 才能 ≤1.1×）；
- `rpc` 64 B「1.44×」是 **A/B 编码收益误读**，已撤销；真实瓶颈 futex/poll（编码占 0.03%）；
- `cachegrind` / L1 perf 在 WSL2 **物理不可得**（`perf_event_paranoid=2`），用 callgrind/objdump 替代。

---

## 快速开始

### 环境

Ubuntu 22.04/24.04（或 WSL2）、`cmake` ≥3.20、`g++` ≥12（C++17/20 特性按模块）。

### 一条命令（CI 口径）

```bash
bash scripts/ci.sh                  # Release + 全量构建 + 全量 ctest（396/396）
bash scripts/ci.sh --full           # 追加 ASAN、并发/网络子集、verify_metrics --quick
bash scripts/ci.sh --build-dir /tmp/go2cpp-ci
```

### 手动构建

```bash
cmake -S . -B .build -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build .build --parallel "$(nproc)"
ctest --test-dir .build --output-on-failure
```

### 最小依赖构建（CORE_ONLY，零第三方）

```bash
cmake -S . -B .build-min -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CORE_ONLY=ON \
      -DGO2CPP_WITH_TLS=OFF -DGO2CPP_ENABLE_EBPF=OFF -DGO2CPP_WITH_SQLITE=OFF
cmake --build .build-min --parallel
ldd .build-min/libgo2cpp_io.so | grep -v go2cpp   # 只剩 libc/libstdc++
```

---

## 用法示例

### 并发：Channel + select（Go 语义）

```cpp
#include "go2cpp/concurrency/scheduler/scheduler.hpp"
#include "go2cpp/go/chan.go.hpp"          // Go 风格 Chan / Select / RecvCase / AfterCase

using go2cpp::scheduler::Scheduler;
namespace go = go2cpp::go;

Scheduler sched(2);                        // 2 个 P（对标 GOMAXPROCS）
sched.Start();

auto ch = go::Chan<int>::Make(16);         // 对标 make(chan int, 16)
sched.spawn([&] {                          // 对标 go func（spawn/go 同义）
    for (int i = 0; i < 10; ++i) ch.Send(i);
    ch.Close();
});

// 单路；多路可加 ch.SendCase(v) / go::AfterCase(d) / go::DefaultCase()
auto r = go::Select({ch.RecvCase()});
(void)r;                                   // 结果访问见 go/chan.go.hpp
sched.Shutdown();
```

### 网络：HTTP 服务（bento）

```cpp
#include "go2cpp/bento/net/http_server.hpp"
using namespace go2cpp::bento;

HttpServerConfig cfg;
HttpServer server;
server.Listen("127.0.0.1", 30080, cfg);      // 绑定 loopback
server.OnRequest([](const ghttp::Request& req) {
    // 返回 ghttp::Response；路由分发见 user/modules/app/douyin/server/bento_adapter.cpp
    return ghttp::Response::Text(200, R"({"hello":"world"})");
});
server.Start();                               // 非阻塞；Stop() 优雅关闭（幂等）
```

### JSON：DOM 与 SAX

```cpp
#include "go2cpp/json/document.hpp"
using namespace go2cpp::json;

auto doc = Document::Parse(R"({"a":[1,2,3],"b":"x"})");
std::string out = doc.Dump();              // 0.834× RapidJSON（含 CRC 口径）
```

### 抖音：启动示例

```bash
cd user/modules/app/douyin
python3 scripts/seed_data.py               # 30 用户 + 60 有声视频 + 24 标签
../../../../.build-douyin/douyin --check   # 数据验收
../../../../.build-douyin/douyin --serve   # 127.0.0.1:30080
```

---

## 模块（33 个）

| 分组 | 模块 |
|---|---|
| **并发与调度** | `concurrency` · `scheduler` · `p` · `app` |
| **网络与协议** | `net` · `network` · `io` · `p2p` · `tunnel` · `relay` · `rd_net` |
| **序列化与编解码** | `json` · `frame` · `encoding` · `compress` · `hash` |
| **存储与缓存** | `storage` · `cache` · `metrics` |
| **系统与平台** | `os` · `path` · `platform` · `debug` · `log` · `logging` |
| **并发原语与工具** | `sync` · `context` · `future` · `reflect` · `error` · `config` · `tools` · `math` · `rand` · `bufio` · `container` |
| **分布式与服务** | `rpc` · `distributed` · `bento` · `media` |

每个模块的**职责、测试、8 节报告**见 [`docs/modules.md`](docs/modules.md)；
**四维证据**见 [`docs/longrun/30-module-matrix.md`](docs/longrun/30-module-matrix.md)。

---

## 抖音应用（`user/modules/app/douyin/`）

| 维度 | 实现 |
|---|---|
| **数据** | 30 用户 · **60 视频（Pexels 实拍画面 + Pixabay/FMA/Incompetech/ccMixter 真实音乐，AAC 128k）** · 24 标签 · 9 表（用户/视频/标签/视频标签/点赞/评论/关注/收藏/通知） |
| **API** | **23 条** `/api/*`：auth（register/login/logout/me）、feed、videos（CRUD/draft/publish/like/comments/favorite）、users（/me/follow/favorites/stats）、notifications（read/read-all）、tags、stats |
| **UI** | **6 页**：Feed / 详情 / 发布 / 个人主页 / 搜索 / 消息；暗色抖音风、底部导航、移动端 390×844；**每页 loading/empty/error 三态** |
| **稳健性** | 登录 5/min·IP、5 次错锁 15 min、上传 10/h、评论 30/min、**幂等键**（上传/评论/收藏）、敏感词 422、昵称重名 409、未登录写接口 401、**SIGTERM 优雅停机** |
| **验证** | `--check` PASS（30/60/AAC 60/标签 24）；**headless E2E 全链路 0 错误**；截图 `static/screenshots/` |

**调试约定（硬性）**：所有 UI 调试/截图**必须 headless**（Playwright `headless: true`、
Chromium `--headless=new`、Puppeteer `headless: "new"`）——**不得弹窗、不得抢焦点**；
测试端口 **30000+**、绑定 `127.0.0.1`。

需求基线（10 业务 + S1–S11 稳健性）：[`docs/plans/douyin-requirements-2026-11-30.md`](docs/plans/douyin-requirements-2026-11-30.md)。

---

## 依赖

| 场景 | 依赖 |
|---|---|
| **CORE_ONLY** | `libc` / `libstdc++` / `libm` / `libgcc_s`（**零第三方**） |
| **默认** | `OpenSSL`（TLS/DTLS/SRTP；`-DGO2CPP_WITH_TLS=OFF` 可去） |
| **可选** | `zlib`（compress）、`SQLite3`（kv 对照，默认 OFF）、`LevelDB`（默认 OFF）、`libbpf`（eBPF，默认 OFF） |
| **抖音媒体** | `ffmpeg`（种子生成与转码，仅运行示例时需要） |
| **bench 对照** | `libuv`、Go 工具链（仅 bench 脚本） |

---

## 测试

| 层 | 内容 | 规模 |
|---|---|---|
| **L1** | API 正确性 + checks | 33 模块全部 |
| **L2** | **≥1e6** 迭代 | 1e6 级（feed/parse/sha256/…） |
| **L3** | **≥10 万固定种子** | 10 万（seed 记录在报告） |
| **L4** | **≥3 真实场景** | 每模块 ≥3 |
| **L5** | **混合故障**（慢客户端/断连/背压/崩溃恢复） | 混合用例 |
| **L6** | **变异红→绿** | **31✅/1🟡/0❌**（8 模块已补） |

**CI**：`.github/workflows/ci.yml` 双 job（default/enhanced）；`scripts/ci.sh` 可本地复跑。

---

## 文档

| 入口 | 内容 |
|---|---|
| [`docs/modules.md`](docs/modules.md) | 33 模块职责/测试/报告索引 |
| [`docs/longrun/30-module-matrix.md`](docs/longrun/30-module-matrix.md) | 模块 × 四维矩阵（33 行） |
| [`docs/reports/t3/task1-final-2026-11-30.md`](docs/reports/t3/task1-final-2026-11-30.md) | **终局报告**（9 项 D2 + 未达标如实） |
| [`docs/reports/t3/task1-gap-audit-2026-11-30.md`](docs/reports/t3/task1-gap-audit-2026-11-30.md) | 缺口审计（必须修/可接受/待复核） |
| [`docs/reports/t3/dependencies-2026-11-30.md`](docs/reports/t3/dependencies-2026-11-30.md) | 依赖分级 + 近零依赖验证 |
| [`docs/plans/douyin-requirements-2026-11-30.md`](docs/plans/douyin-requirements-2026-11-30.md) | 抖音需求基线（10 业务 + S1–S11） |
| [`docs/plans/transpiler-retired-2026-12-01.md`](docs/plans/transpiler-retired-2026-12-01.md) | 转译器**已退役**（历史实验；代码保留，不再开发） |
| [`docs/longrun/99-checkpoint-2026-11-30.md`](docs/longrun/99-checkpoint-2026-11-30.md) | 检查点（恢复入口） |
| [`ArchitectureDiagram/`](ArchitectureDiagram/) | 架构图（SVG/DOT/Mermaid） |

---

## 贡献

1. **性能变更必须带比值**：`taskset` 绑核、5 轮中位 + CV、同窗对照；**不许「感觉更快」**。
2. **测试必须带 L6**：改坏 → 红 → 还原 → 绿（记录命令与输出）。
3. **改公共头必须全量重编**（增量构建 ABI 混合会 `stack smashing`）。
4. **提交指名文件**（禁 `git add -A`），一个逻辑单元一个 commit。
5. **UI 调试 headless**（不弹窗、端口 30000+、绑 loopback）。
6. **依赖**：除 SQLite/LevelDB（对照）外近零依赖；新增第三方需说明理由与可关闭方式。

---

## Roadmap

- [ ] 500 MB 真流式上传（bento body stream）
- [ ] 抖音：HLS 多档转码、定时发布、人审队列
- [ ] ⑥ cachegrind / L1 perf（需裸机 `perf_event` 权限）
- [ ] Windows 实机验证（tunnel/platform/net 分支）
- [ ] 推荐/私信（抖音业务扩展）

---

## License

**MIT** —— 见 [LICENSE](LICENSE)。Copyright (c) 2026 Go2Cpp contributors。

## 致谢

设计参考：Go runtime（`proc.go`/`chan.go`/`netpoll`）、folly（F14/FCA）、absl、nginx、
libuv、SQLite、spdlog、RocksDB/LevelDB（对照与思路）。所有对照数字均为本仓库实测。
