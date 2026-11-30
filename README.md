# Go2Cpp

把 Go 运行时的并发与网络语义（GMP 调度、Fiber、Channel、Context、netpoll）复刻到 C++17，
在关键路径上提供**可复跑的工业对照**；同时附带一个可直接运行的**抖音式短视频应用**
（`user/modules/app/douyin/`：**30 用户 / 60 有声视频 / 23 条 API 路由 / 6 页移动端 UI**）。

- **不是** Go 解析器或源码转译器，而是可独立链接的 C++ 库：用 C++ 类型系统重新表达 Go 运行时语义，
  工程化取舍为**纯协作式调度、固定栈、无 GC（RAII）**。
- **依赖近零**：CORE_ONLY 构建的 `ldd` 只有 `libc` / `libstdc++`；`container` 最终选择
  `std::unordered_map`（**不再依赖 Boost**）。
- **验收以实测为准**：全量 ctest **396/396**、**9 个 standalone** 独立项目、**D2 核心比值 9 项达标**。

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
# 构建（bento HTTP + SQLite 打开时 douyin 自动接线 HTTP；否则 --serve 明确报错）
cmake -S . -B .build-douyin -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_SQLITE=ON \
      -DGO2CPP_BUILD_EXAMPLES=ON -DGO2CPP_BUILD_TESTS=OFF
cmake --build .build-douyin --parallel --target douyin

cd user/modules/app/douyin
python3 scripts/seed_data.py            # 30 用户 + 60 有声视频 + 24 标签 + 互动
../../../../.build-douyin/douyin --check # 数据验收：30/60/全部有声/1–5 标签
../../../../.build-douyin/douyin --serve # 127.0.0.1:30080，浏览器打开 /#/feed
```

**调试约定（硬性）**：所有 UI 调试/截图**必须 headless**
（Playwright `headless: true`、Chromium `--headless=new`、Puppeteer `headless: "new"`）——
**不得弹出有头浏览器、不得抢焦点**；测试端口用 **30000+**、绑定 `127.0.0.1`；
脚本见 `user/modules/app/douyin/scripts/`（`e2e_flow.py` / `screenshot_ui.py` / `smoke_http.sh`）。

---

## 模块一览（33 个，按功能分组）

> 判定口径：A 跨平台、B 测试增强（4 类）、C 性能（5 轮中位 CV<5%）、D 正确性（≥3 轮审查）。
> 逐模块证据与 `file:line` 见 [`docs/modules.md`](docs/modules.md) 与
> [`docs/longrun/30-module-matrix.md`](docs/longrun/30-module-matrix.md)。

| 分组 | 模块 |
|---|---|
| **并发与调度** | `concurrency`（select/channel/fiber）· `scheduler`（GMP）· `p`（P/本地队列）· `app`（框架） |
| **网络与协议** | `net`（协议解析）· `network`（HTTP/WS/socket）· `io`（epoll/netpoll）· `p2p`（STUN/TURN/ICE）· `tunnel`（relay/mux）· `relay`（中继）· `rd_net`（可靠数据报） |
| **序列化与编解码** | `json`（DOM/SAX/NDJSON）· `frame`（帧编解码）· `encoding`（base64/hex/varint）· `compress`（deflate/gzip）· `hash`（SHA-256/CRC32） |
| **存储与缓存** | `storage`（B+tree/WAL）· `cache`（LRU/TTL）· `metrics`（counter/histogram） |
| **系统与平台** | `os`（进程/信号/接口）· `path`（Join/Clean/Match）· `platform`（能力位/抽象表）· `debug`（事件环/owner）· `log`/`logging`（日志） |
| **并发原语与工具** | `sync`· `context`· `future`· `reflect`（字段索引）· `error`（错误链）· `config`（watch/reload）· `tools`（CLI/子命令）· `math`· `rand`· `bufio`· `container`（std::unordered_map） |
| **分布式与服务** | `rpc`（帧/解码）· `distributed`（Raft/快照）· `bento`（HTTP/WS/BWE）· `media`（SRTP/jitter/编解码） |

> 注：`include/go2cpp/` 下另有 `core`/`detail`/`go`/`resilience` 等**基础设施目录**（非独立验收模块）。

---

## 抖音应用（`user/modules/app/douyin/`）

| 项 | 内容 |
|---|---|
| **数据** | **30 用户** · **60 视频（全部 AAC 有声）** · **24 标签** · 9 表 schema（用户/视频/标签/视频标签/点赞/评论/关注/收藏/通知） |
| **API** | **23 条** `/api/*` 路由（feed/详情/点赞/评论/收藏/关注/搜索/通知/登录/上传/发布/资料） |
| **UI** | **6 页**：首页 Feed / 视频详情 / 发布 / 个人主页 / 搜索 / 消息（暗色抖音风、底部导航、移动端 390×844） |
| **三态** | 每页 loading（骨架屏）/ empty（空态引导）/ error（重试） |
| **稳健性** | 登录 5/min·IP、5 次错锁 15 min、上传 10/h、评论 30/min、**幂等键**（上传/评论/收藏）、敏感词 422、昵称重名 409、未登录写接口 401 |
| **验证** | `--check` PASS（30/60/AAC 60/标签 24）；**headless E2E 全链路 0 错误**（注册→上传→发布→Feed→评论→收藏→通知→资料→登出）；截图 `static/screenshots/09–12` |

---

## 依赖

| 场景 | 依赖 |
|---|---|
| **CORE_ONLY** | `libc` / `libstdc++` / `libm` / `libgcc_s`（**零第三方**） |
| **默认（TLS）** | `OpenSSL`（TLS/DTLS/SRTP；`-DGO2CPP_WITH_TLS=OFF` 可去） |
| **可选** | `zlib`（compress）、`SQLite3`（kv 对照，默认 OFF）、`LevelDB`（默认 OFF） |
| **抖音媒体** | `ffmpeg`（种子生成与转码；仅运行示例时需要） |
| **bench 对照** | `libuv`、Go 工具链（仅 bench 脚本） |

> 依赖分级与实测见 [`docs/reports/t3/dependencies-2026-11-30.md`](docs/reports/t3/dependencies-2026-11-30.md)。

---

## 性能与验收（D2 核心比值 ≤1.1×，9 项达标）

| 模块 | 核心数字 |
|---|---|
| `hash` | SHA-256 **1.027× OpenSSL** / 0.930× Go（2,282 MiB/s） |
| `compress` | 16 B **0.958× zlib**、压比 **1.0685×** |
| `kv` | Put 563.51 ns vs SQLite 660.51 |
| `logging` | **0.543× spdlog** / 0.0037× glog（12.44 ns/条） |
| `network` | **N1 1.0987×**（L3/L4/L5 绿） |
| `media` | SRTP **0.745× OpenSSL**、jitter **0.513×/0.213×** |
| `tunnel` | 延迟增量 **0.382 ms**（D2 ≤2×；p50 6.838→0.520 ms） |
| `bento` | 同 CRC 对等 **0.802×/0.814×** |
| `container` | **`std::unordered_map` 1.0×**（零依赖、语义与 std 一致） |

**测试**：全量 ctest **396/396**；**flaky 0**（RUN_SERIAL/看门狗/`sudo -n` SKIP）；
**6 层测试**（L1 API/L2 1e6/L3 10 万固定种子/L4 3 场景/L5 混合/L6 变异红绿）。

> 详细清单与未达标项见 [`docs/reports/t3/task1-final-2026-11-30.md`](docs/reports/t3/task1-final-2026-11-30.md)。

---

## 文档索引

| 文档 | 内容 |
|---|---|
| [`docs/modules.md`](docs/modules.md) | 33 模块的职责/测试/报告索引 |
| [`docs/longrun/30-module-matrix.md`](docs/longrun/30-module-matrix.md) | 模块 × 四维矩阵（33 行） |
| [`docs/reports/t3/task1-final-2026-11-30.md`](docs/reports/t3/task1-final-2026-11-30.md) | **终局报告**（D2 9 项 + 未达标如实） |
| [`docs/reports/t3/task1-gap-audit-2026-11-30.md`](docs/reports/t3/task1-gap-audit-2026-11-30.md) | 未达标审计（必须修/可接受/待复核） |
| [`docs/plans/douyin-requirements-2026-11-30.md`](docs/plans/douyin-requirements-2026-11-30.md) | 抖音需求基线（10 业务 + S1–S11 稳健性） |
| [`docs/longrun/99-checkpoint-2026-11-30.md`](docs/longrun/99-checkpoint-2026-11-30.md) | 暂停检查点（恢复入口） |
| [`docs/reports/t3/dependencies-2026-11-30.md`](docs/reports/t3/dependencies-2026-11-30.md) | 依赖分级 + 近零依赖验证 |

---

## 开发约定

1. **性能标准**：比值 **≤1.1×**（不是「有 CV 就算过」）；5 轮中位 + CV<5% + `taskset` 绑核 + 同窗对照。
2. **测试标准**：L1–L6 六层；L6 = 改坏 → 红 → 还原 → 绿。
3. **改公共头必须全量重编**（增量构建 ABI 混合会 `stack smashing`）。
4. **UI 调试全部 headless**（不弹窗、不抢焦点、端口 30000+、绑 `127.0.0.1`）。
5. **提交**：指名文件（禁 `git add -A`）；一个逻辑单元一个 commit。
6. **依赖**：除 SQLite/LevelDB（对照）外近零依赖；新增第三方需在 PR 说明理由。
