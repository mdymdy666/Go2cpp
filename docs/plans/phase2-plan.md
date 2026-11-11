# 阶段二：跨平台收尾与全量验收（自动驾驶计划）

> **主线**：对跨平台任务**极其高质量**的收尾。
> **启动**：2026-11-10 13:50（用户指令）。
> **定时**：`schedule-73c82977` 每 30 分钟一轮。

---

## 0. 硬约束（来自 `PROJECT_RULES.md` + 本任务要求）

| # | 约束 |
|---|---|
| 1 | **不许声称未经验证的事**——每个结论必须有命令 + 输出 + commit hash |
| 2 | **压测单样本 100 ms – 1 s**，**5 轮 CV < 5%**，绑核 + 低负载门禁 |
| 3 | **真实场景 ≥5 个**，**覆盖全部待验证功能**，不得遗漏 |
| 4 | **复用优先**——先检索开源，再自己写 |
| 5 | **变更记录到 `AI_COLLAB.md`** |
| 6 | 提交**指名文件**，禁止 `git add -A` / 裸 commit |
| 7 | 子 agent 独立 build 目录、不 commit、共享头文件同一时刻只 1 个 |

---

## 1. 摸底盘结果（2026-11-10 13:50 实测）

### 1.1 测试接线（`tests/` 37 目录 / 457 cpp）

| 状态 | 目录 |
|---|---|
| ✅ **已接线 31 个** | `bench`/`bento`/`bufio`/`cache`/`compress`/`concurrency`/`config`/`container`/`debug`/`encoding`/`error`/`frame`/`hash`/`json`/`logging`/`math`/`metrics`/`net`/`network`/`os`/`p2p`/`path`/`platform`/`rd_net`/`reflect`/`relay`/`replay`/`resilience`/`storage`/`tools`/`windows` |
| ❌ **未接线 6 个** | `app` **12 cpp**、`distributed` **14**、`go_api` **7**、`media` **15**、`rpc` **5**、`tunnel` **2** |

### 1.2 上层接口（`ErrorPtr` 覆盖率）

| 模块 | `ErrorPtr` | 自有码 | `Result<` | 判定 |
|---|---:|---:|---:|---|
| `os` | **0** | 15 | **105** | ⚠️ 用 `Result<>` + 自有码，**未接 `ErrorPtr`** |
| `network` | 1 | 0 | 0 | ⚠️ 几乎裸用 |
| `storage` | 0 | 0 | 29 | ⚠️ 用 `Result<>` |
| `app` | 0 | 0 | 20 | ⚠️ 用 `Result<>` |
| `distributed` | 0 | 0 | 22 | ⚠️ 用 `Result<>` |
| `media` | 0 | 0 | 0 | ❌ **无统一错误类型** |
| `rpc` | 0 | 0 | 0 | ❌ **无** |
| `p2p` | 0 | 0 | 0 | ❌ **无** |
| `relay` | **15** | 0 | 0 | ✅ |
| `tunnel` | **39** | 0 | 0 | ✅ |

### 1.3 能力位（`supports_*`）

**只有 3 处**：`supports_zero_interest` / `supports_one_shot`（`io_backend.hpp`）/ `supports_kernel_probe`（`monitor.hpp`）。
**其余模块（`os`/`storage`/`media`/`rpc`/`p2p`）没有能力位**。

### 1.4 性能文档

**完全没有**——`docs/` 下 0 个 `*perf*` / `*bench*` 文件。

### 1.5 高强度测试

**没有框架**——现有测试是单元/功能级，**无压测 / 随机 / 混乱场景**。

---

## 2. 任务队列

### 任务 0 · Windows 真机跨平台修复（**当前主线**，用户 2026-11-10 直接指令）

> 为什么插在 1.1 前面：用户原话「为什么之前这么多轮次的跨平台任务，做的还是如何垃圾」
> 「旧的实现全部都是垃圾，赶紧全部删掉」「在现在的基础上打回重做」。
> 根因是**本机一直有 MSVC，但从来没跑过 Windows 真机构建**，跨平台只活在文档里。

#### 已完成（按 commit 记录，数字可复跑）

| 项 | 结果 | commit |
|---|---|---|
| Windows 真机构建打通 | 0 编译 / 0 链接错误 | `660f3b1` |
| `FiberTrampoline` 读错 Transfer 源 | 失败 69 → 43 | `644438f` |
| `E:` 盘 exe 不能写 `C:` 盘 `%TEMP%` | 43 → 37 | `95df0a7` |
| `tools-*` 把 ctest 带崩 + `if errorlevel` 假绿灯 | ctest 可用 | `a729e23` |
| **测试隔离器**（Job Object：1 核 / IDLE / 内存 / UI / 超时） | 主机不再被拖垮 | `133de71` + `3a32311` |
| `/tmp` 硬编码（85 处中已修 4 处） | encoding/bufio 转绿 | `d08d988` / `102130e` |
| `path` + `io_backend`（3 个真 bug，含 `wsa_poll` 从未注册） | 3 个用例转绿 | `fdc86f7` |
| JSON 4 个 + `config_watch` | 5 个用例转绿 | `7e4cbb1` |
| `CreateFiber` 从不 `DeleteFiber`（句柄泄漏 621→0） | 显著减少失败 | `8a78153` |
| **`net` 层从未 `WSAStartup`** | 3 个 distributed 转绿 | `5c0ed17` |
| fiber 线程绑定 × G 跨 M 迁移（双信号判 NO-OP + 拒绝跨线程 resume） | 崩溃 14 → 3 | `48741cd` |
| Go 1.4 源码调研（该学什么 / 不该照搬什么） | — | `5a86421` / `e1fd511` |
| 自研栈切换 POC（**跨线程迁移 PASS**） | 方案成立 | `e1fd511` |
| `WindowsCantDo/`（实测限制 + 10 条接入硬约束） | — | `50e1672` / `c78a45c` / `0b103eb` |
| **R1 永久忙循环**（修前 5s 内 CPU 5000ms，修后 5µs） | 消除整机卡死 | `9b8eb21` |
| R6 前缀饥饿（300 fd 时永远收不到第 300 个） | 778ms → 22ms | `9b8eb21` |
| `WSAPoll` 收敛（业务层不再直连） | — | `93a6114` |
| `DeleteFileIfExists` 的 `ERROR_PATH_NOT_FOUND` 误判 | — | `bba1c11` |
| `steady_clock` 改 `std::chrono`（消除双时钟源） | — | `5e645a6` |

#### 当前基线

| 指标 | 值 |
|---|---|
| 测试数（隔离跑，每测试独占 Job） | 175 |
| 通过 | **154（88%）** |
| 失败 | 21（`0xC0000409` 从 14 降到 3，`TIMEOUT` 从 1 升到 4） |

#### 跨平台模块清单（2026-11-11 盘点，17 个 / `_WIN32` 共 365 处）

按平台分支密度排序。这是「每个跨平台模块新增跨平台测试 + Linux 回归」的任务底盘。

| # | 模块 | src 行 | include 行 | `_WIN32` | 已有测试文件 | 备注 |
|---|---|---:|---:|---:|---:|---|
| 1 | `platform` | 959 | 2535 | **72** | 5 | **核心适配层**，`mmap`/`futex`/`wake_event`/`socket_option` 都在这 |
| 2 | `bento` | 37806 | 15792 | **61** | 110 | 规模最大，含 `net/`（GCC/FEC/QUIC 路径） |
| 3 | `os` | 15527 | 5943 | **43** | 34 | 进程/文件/信号；**Windows 进程后端仍缺失（~2200 行）** |
| 4 | `network` | 20248 | 7066 | **36** | 33 | `io_backend` / `socket` / `address_resolve` |
| 5 | `concurrency` | 21648 | 13620 | **34** | 129 | fiber / scheduler / channel；**自研栈切换 POC 待接入** |
| 6 | `path` | 1936 | 565 | **33** | 9 | `CleanWindows` / `ScanChunk` 已修 |
| 7 | `p2p` | 6717 | 2283 | **21** | 14 | STUN/TURN/ICE + `tcp_punch` |
| 8 | `rd_net` | 3981 | 895 | **16** | 11 | 独立的一套 socket 封装 |
| 9 | `media` | 10273 | 4168 | **14** | 18 | jitter buffer / codec |
| 10 | `storage` | 9438 | 2954 | 8 | 17 | kv / sstable，`DeleteFileW` 语义 |
| 11 | `debug` | 11110 | 5614 | 7 | 52 | DebugServer 是 Unix socket + /proc，Windows 已排除 |
| 12 | `logging` | 1248 | 2433 | 7 | 6 | 日志轮转 |
| 13 | `app` | 8073 | 3647 | 6 | 16 | |
| 14 | `distributed` | 4472 | 2625 | 3 | 16 | 曾因 `WSAStartup` 缺失全灭，已修 |
| 15 | `tools` | 354 | 6870 | 2 | 17 | |
| 16 | `rpc` | 2967 | 2195 | 1 | 7 | **Windows 下 CMake 整个关掉**（`CMakeLists.txt:70-74`） |
| 17 | `tunnel` | 5378 | 1892 | 1 | 3 | **Windows 下 CMake 整个关掉** |

**不含平台分支的 14 个模块**（无需跨平台测试，但需 Linux 回归）：
`bufio`、`compress`、`config`、`container`、`encoding`、`error`、`frame`、`hash`、
`json`、`math`、`metrics`、`net`、`reflect`、`relay`。

> **注意**：`rpc` 与 `tunnel` 在 Windows 下被 CMake 整体排除（`GO2CPP_WITH_RPC=OFF`）。
> 这不是「已适配」，是「**未适配且未验证**」——按七条要求第 1 条「不留半成品」，
> 这两个要在收尾时明确处理：要么适配，要么在文档里标注为「Windows 不支持」并给出理由。

#### 七条硬要求的实时进度（2026-11-11 第 10 轮）

| 要求 | 状态 | 证据 |
|---|---|---|
| **(1) 参考 Go 1.4 对齐** | 🟡 调查完成，实现部分 | `net` 248 项 API（有 72/缺 176）；`os` 132 项（有 42/缺 90）。`net` 结构化错误类型**已实现**（两平台 94/91 checks 全过）；`os` Windows 缺口 **~4540 行**待补 |
| **(2) 文档↔代码核对** | 🟡 进行中 | 3 份只读审计完成（约 187 条声明、约 105 条不一致）；已修 **11 处文档** + **2 个代码 bug**（目录 fsync 静默成功、`MEM_RESERVE` 过滤） |
| **(3) 每模块新增测试** | 🟡 4/17 | ✅ `platform`（900 行）、`network`（703 行）、`os`（607 行）；🔄 `path` 进行中。**剩 13 个模块** |
| **(4) 完成后只读审查** | ⬜ 未开始 | 依赖 (1)(2)(3) |
| **(5) 二次增强测试** | ⬜ 未开始 | 需压测/随机/场景/混合，各 ≥5 场景、≥100 万数据、CV<5% |
| **(6) 每 30 分钟自动推进** | ✅ 执行中 | 定时任务 `schedule-73c82977` |
| **(7) 数字可复跑** | ✅ 执行中 | 每个 commit 附命令 + 实测输出 |

#### 全量 ctest 基线（Linux，2026-11-11）

```
cmake --build .build-p3 --target all -j8
ctest --test-dir .build-p3 -j4
```

| 项 | 数 |
|---|---:|
| 总用例 | **272** |
| 通过 | **269（99%）** |
| 失败 | 2（**均 flaky**：`media_capture`、`go2cpp_os_kernel_monitor_root`/`go2cpp_debug_module_demo`，单独重跑均 Passed） |
| Skipped | 3（`tools-migration`/`tools-cli`/`tools-replay`，缺 CLI 产物，设计如此） |

**每轮必须跑这个作为回归门禁**——不是 `--target go2cpp_tests`。
`tests/error/`、`tests/rd_net/`、`tests/distributed/` 这类独立工程各有自己的 target，
大杂烩目标带不上它们（已因此漏掉两次：`error_enhanced_test` 漏三轮、`error_platform_ability` 漏一轮）。

#### 已修的 bug 累计（跨平台主线）

| # | bug | 影响 |
|---|---|---|
| 1 | `FiberTrampoline` 读错 Transfer 源 | 26 个并发用例恢复 |
| 2 | `E:` 盘 exe 不能写 `C:` 盘 `%TEMP%` | 失败 43→37 |
| 3 | `wsa_poll` 从未注册 | Windows io 后端为空 |
| 4 | `ScanChunk` 无条件把 `\` 当转义符 | Windows 上所有含 `\` 的 Glob 返回空 |
| 5 | `CleanWindows` 的 `..` 回退残留分隔符 | 产出 `a\\c` |
| 6 | `CreateFiber` 从不 `DeleteFiber` | 句柄泄漏 621→0 |
| 7 | `net` 层从未 `WSAStartup` | 3 个 distributed 用例全灭 |
| 8 | **R1 永久忙循环** | `wait(0)` 5 秒烧满 CPU |
| 9 | R6 前缀饥饿 | 300 fd 时永远收不到第 300 个 |
| 10 | 目录 fsync 静默成功 | 承诺「掉电后仍在」但未刷目录项 |
| 11 | `MEM_RESERVE` 未计入可寻址范围 | arena 预留区的合法指针被误判野指针 |
| 12 | `go2cpp_distributed_trace_test` 缺 `go2cpp_rpc` 链接 | 全量构建失败（既有 bug） |
| 13 | Windows `os` 五组 API **零符号** | 引用即 `LNK2019`，比返回错误更糟 |

#### 待办（按 ROI 排序）

| # | 项 | 估算 | 说明 |
|---|---|---|---|
| 0.1 | **验证 R1 是否消掉 4 个 `TIMEOUT`** | 1 轮回归 | `channel_full`/`sync_demo`/`sync_full`/`tests` |
| 0.2 | **MASM 栈切换接入** | ~400 行 | POC 已验证跨线程 PASS；需遵守 10 条接入硬约束 |
| 0.3 | **失败传播** | ~100 行 | 让挂起的 fiber 报错而不是静默等待（`sync` 现在 300s 超时） |
| 0.4 | `go_api_net` 的 `accept()` 返回 nullptr | 待查 | `test_go_net.cpp:157` |
| 0.5 | R2（`wait` 返回 WSA 码 vs `EINTR` 域不一致） | 待评估 | |
| 0.6 | Linux 全量回归（本轮改了 6 个共享文件） | 1 轮 | **必须补**：`net_types.hpp`/`io.cpp`/`socket.cpp`/`steady_clock`/`atomic_file` |
| **延后** | **IOCP 后端** | ~400 行 | `wsa_poll` 能用；IOCP 是性能优化；`Scheduler`/`IOManager` **不用改**（接口已支持 `one_shot`），**但监听 fd 需 `AcceptEx` 才能进 IOCP** |
| **延后** | **Windows 进程后端** | **~2200 行** | Windows 上 `Process`/`Run` **完全缺失**（`proc.cpp` 2455 行全在 `#if !defined(_WIN32)` 里）。**但不影响任何现有测试**，属功能缺口而非 bug |
| 延后 | `WSAPoll` → IOCP 的性能对比 | — | 先测 `wsa_poll` 的真实性能，再决定值不值 400 行 |

#### 本轮明确否决的两件事（避免后来者重走）

1. **不允许用 10ms `WSAPoll` 轮询监听 fd 来实现 IOCP**——那正是 R1 忙循环的同类问题；
   要么 `AcceptEx`，要么监听 fd 不进 `io_backend`。
2. **不允许把 `futex.hpp` 换成 `std::condition_variable`**——它已用 `WaitOnAddress`
   （Win8+ 内核级 futex）+ 动态探测 + Win7 降级，**优于 Go 1.4 的事件模拟**；
   且 `wake_event.cpp` 的 `NativeHandle` 被 `io_backend_wsa_poll.cpp` 当内核句柄用，
   `condition_variable` 没有句柄可返回。

### 任务 1.1 · Linux 遗留测试全检查 + 修

| 子项 | 状态 |
|---|---|
| 1.1.1 **6 个未接线目录接入根 ctest** | ⏳ |
| 1.1.2 **每个目录的用例实际跑一遍**，记录通过/失败 | ⏳ |
| 1.1.3 **失败的修**（真 bug 修代码，环境问题标注） | ⏳ |
| 1.1.4 **全开配置**（`BENTO=ON`+`BENCHMARKS=ON`）全量跑 | ⏳ |

### 任务 1.2 · Windows 性能数据 + 分平台文档

| 子项 | 状态 |
|---|---|
| 1.2.1 **建分平台性能文档骨架**：`docs/perf/README.md` + `linux.md` + `windows.md` | ⏳ |
| 1.2.2 **Linux 基线**：跑现有 benchmark，按「100ms–1s / 5 轮 / CV<5% / 绑核」记录 | ⏳ |
| 1.2.3 **Windows 数据**：**K1 已解除**（MSVC 14.44 + VS2022 可用，构建已通过）。性能数据待测 | 🔄 |
| 1.2.4 **性能文档与 `#44` 等已有数据对齐** | ⏳ |

### 任务 1.3 · 上层接口规范化（Error / 日志 / 能力对齐）

| 子项 | 状态 |
|---|---|
| 1.3.1 **`os` 的 `Result<>`/`OsError` → `ErrorPtr` 桥接**（105 处 `Result<>`） | ⏳ |
| 1.3.2 **`storage`/`app`/`distributed` 的 `Result<>` → `ErrorPtr` 桥接** | ⏳ |
| 1.3.3 **`media`/`rpc`/`p2p` 补统一错误类型** | ⏳ |
| 1.3.4 **能力位补全**：为依赖系统调用的模块加 `supports_*()` | ⏳ |
| 1.3.5 **日志规范化**（统一入口、错误必带上下文） | ⏳ |


### 任务 1.4 · `json` 性能深挖（用户 2026-11-10 直接提问触发）

**问题**：「为什么 Json 还退化了，之前做的 SIMD 优化在哪？」

**已查清（R3）**：
| 位置 | 内容 | 状态 |
|---|---|---|
| `json/parser.hpp:312-317` | **SSE2 SIMD**（`_mm_loadu_si128` 一次 16 字节） | ✅ **在用** |
| `json/scan.cpp:75-182` | **AVX2**（一次 32 字节） | ❌ **死代码**——`#if defined(__AVX2__)` 包住，**CMake 无 `-mavx2`** |
| `json/scan.hpp` | `ScanAvx2` 声明 | ❌ **无任何调用方** |
| `tools/json.hpp:1165` | `ParseJson` = `json::Parser`（SIMD）+ **`Json::detail_from_value`（转树）** | 慢在**转树** |

**根因**：`Json` 是 `std::vector<Json>` + **`std::map<std::string, Json>`**——每节点一次堆分配 + 红黑树；
`Document`（arena + 扁平池）快，但 `ParseJson` **必须转成 `Json`**（API 契约）。

**候选方案**（按性价比排序）：
| # | 方案 | 收益 | 代价 |
|---|---|---|---|
| **4** | **新增 `ParseJsonView`（返回 `Document`，不转 `Json`）** | **跳过转树，可能 2-3×** | **小**（新增 API，不改现有） |
| **1** | 给 `ScanAvx2` 开 `-mavx2` + 接进 `Parser` | 可能 -20~30% | 中（改 `Parser` 用 `ScanResult`） |
| **2** | **`object_t` 从 `std::map` 换 `flat_map`** | **红黑树是大头**，可能 -30% | 中（改 `Json` 定义） |
| **3** | `array_t`/`object_t` 换 arena 分配（`#44` 的 `B-min`） | 可能 -40% | 大 |

**本轮先做方案 4**（低风险、收益最确定）。

### 任务 4 · 公网 P0（WebRTC 类）—— **暂停中**，恢复时从下述缺口开始

> 2026-11-10 用户为优先跨平台而暂停。2026-11-11 做了一次功能点审计（词边界匹配，
> 避免 `TURN` 命中 `return`、`ICE` 命中 `slice` 这类误统计）。

#### 已经有实现的

| 功能 | 覆盖 | 主要文件 |
|---|---|---|
| **FEC** | 16 文件 | `net/fec_controller.hpp`、`bento/net/fec.hpp` |
| NACK / retransmit | 1 / 22 文件 | `net/fec_controller.hpp` |
| **GCC 拥塞控制** | 17 文件 | `bento/net/bwe_gcc.hpp` |
| Pacer / REMB | 3 / 1 文件 | `bento/net/bwe_gcc.hpp` |
| **JitterBuffer** | 5 文件 | `media/jitter_buffer.hpp` |
| **STUN / TURN / ICE** | 17 / 14 / 11 文件 | `p2p/candidate.hpp`、`media/signaling.hpp` |
| DTLS / RTP | 4 / 4 文件 | `media/signaling.hpp` |

#### **完全没有**的（按缺口优先级）

| 优先级 | 功能 | 现状 | 为什么重要 |
|---|---|---|---|
| **P0** | **TWCC** | **0 文件** | WebRTC 传输层拥塞反馈的核心。没有它 GCC 只能靠 REMB，带宽估计精度差一个档次 |
| **P0** | **SRTP** | **0 文件** | DTLS 有但 SRTP 没有 → **媒体流是明文**，这是安全缺陷而非功能缺失 |
| **P1** | **RTCP** | **0 文件** | 只有 RTP，没有控制协议；TWCC 也需要 RTCP 承载 |
| **P1** | **QoS（DSCP / ECN）** | **DSCP 0、ECN 0** | 用户原话里的 QoS 要求，现在**几乎是空的**（只有 `mqtt` 文档提过 QoS 等级，与网络层标记无关） |
| P2 | playout | **0 文件** | jitter buffer 有，但播放调度没有 |
| P2 | RTX | **0 文件** | 只有通用 retransmit，没有独立的重传流 |

#### G1 / G2 / G4 三个代号的实际状态

- **G2**（乱序过滤 / 累积确认 / SACK 空洞判定）：逻辑在 `src/bento/net/channel.cpp:720/788/872/909`，
  **开关默认 OFF**（`BENTO_REORDER_FILTER=1` 才开）；
- **G4**（自适应 FEC）：有，**默认 OFF**（`BENTO_ADAPTIVE_FEC=1` 才开）；
- **G1**：**代码里搜不到**；`important_docs/platform_diff_code/` 里的 `G1/G2` 是**另一套编号**
  （指 `kSendFlags` / `MSG_NOSIGNAL` 等平台分支），与公网这三个代号**不是同一套**，容易混淆。

#### 恢复时的建议顺序

1. **TWCC + RTCP**：两者要一起做（TWCC 反馈走 RTCP 扩展），否则带宽估计起不来；
2. **SRTP**：安全优先，接在 DTLS 之后；
3. **QoS（DSCP/ECN）**：`setsockopt(IP_TOS)` / `IPV6_TCLASS` 在两平台都可用，
   属低风险补齐；
4. **playout / RTX**：体验优化，最后做。

#### 一个必须先决策的问题

`BENTO_REORDER_FILTER` / `BENTO_ADAPTIVE_FEC` **默认 OFF** 意味着 G2/G4 的代码**从未在
默认配置下被验证过**。恢复公网 P0 前应先回答：**这两个开关该不该默认开？**
如果开，需要先跑一轮带开关的回归；如果不开，那这些代码等于死代码，要评估是否删除。

### 任务 2.1 · 文档全量对齐 + 代码纠错

| 子项 | 状态 |
|---|---|
| 2.1.1 **逐模块核对**：文档说「已修」的，代码**实际是否改了** | ⏳ |
| 2.1.2 **代码逻辑纠错**（文档指出的问题，代码是否真修） | ⏳ |
| 2.1.3 **文档修正**（代码已改但文档没更的） | ⏳ |

### 任务 2.2 · 高强度测试（**≥5 场景 + 高数据量**）

| # | 场景 | 数据量 | 状态 |
|---|---|---|---|
| 1 | **高强度数据压测**（吞吐/延迟 P50/P95/P99） | 待定 | ⏳ |
| 2 | **高强度随机数据压测**（fuzz/属性测试，≥100 万） | ≥100 万 | ⏳ |
| 3 | **多场景混乱压测**（短连接风暴 + 慢连接 + OOM 同时发生） | 待定 | ⏳ |
| 4 | **GMP 真实场景**（1 秒大量短连接 + 断不掉的半包连接 + 内存不足） | 待定 | ⏳ |
| 5 | **bufio 真实场景**（高并发读写 + 部分写 + 刷盘失败） | 待定 | ⏳ |
| 6 | （备选）**跨模块联合**（network + storage + concurrency） | 待定 | ⏳ |

### 任务 2.3 · 全模块验收（**不能漏任何一个**）

| 子项 | 状态 |
|---|---|
| 2.3.1 **60 模块 / 452 文件逐个核对**：文档判定 vs 代码实际 | ⏳ |
| 2.3.2 **产出验收矩阵**（模块 × 文档判定 × 代码状态 × 测试覆盖 × 结论） | ⏳ |
| 2.3.3 **漏掉的补**（没有测试的模块补测试，没有文档的补文档） | ⏳ |

---

## 3. 卡点

| # | 卡点 | 影响 | 处理 |
|---|---|---|---|
| **K1** ✅ | ~~Windows 真机（无 MSVC 运行环境）~~ **已于 2026-11-10 证伪** | MSVC 一直在 `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools`，此前只做 MinGW `-fsyntax-only` 从未真机构建 | **已解除**：真机构建 0 错误通过，`ctest` 178 用例（135 通过 / 43 失败），见 `WINDOWS-BRANCH-AUDIT.md` 附录 C |
| **K2** | `/tmp/refsrc/` 已丢失 | 「开源库对比」无法就地复核 | 按 `12-reference-projects.md 附录 A` 重下 |
| **K3** | `#42`/`#43` 上游 API 限制 | `io.cpp` token / `SSL_set_fd(int)` | 不修，记录 |
| **K4** | 55 个 build 目录占磁盘 | 可能影响构建 | 清理到 3-5 个 |

---

## 4. 轮次记录

| 轮 | 时间 | 内容 | commit |
|---|---|---|---|
| **R0** | 11-10 13:50 | 建定时任务 + 摸底盘 + 写本计划 | 待提交 |
| **R1** | 11-10 13:50 | 验收矩阵骨架（60 模块 × 文档判定 × 测试覆盖）+ 3 个 agent 并行（1.1 接线 / 1.2 性能 / 1.3 os 桥接） | 待提交 |
| **R2** | 11-10 14:20 | 接线完成 **239 → 267**（`255f34b`）；分平台性能文档 **936 行**（`f643b78`）；`os` 桥接 **1090 行**（`5f1c70c`）；`json` 1 MB 对标（`5841b07`） | 已提交 |
| **R3** | 11-10 14:25 | **`json` SIMD 真相查清**：`json/parser.hpp` 有 SSE2 在用；`json/scan.cpp` 的 AVX2 **是死代码**（无 `-mavx2`、无调用方）；`ParseJson` = Parser(SIMD) + **转 `Json` 树**（慢在这步） | 待提交 |

### 轮次记录 · 2026-11-10 18:00（Windows 真机构建打通）

- **K1 解除**：本机一直有 MSVC（`...2\BuildTools\VC\Tools\MSVC.44.35207`），
  此前所有「跨平台」只在 MinGW `-fsyntax-only` 层面验证过，从未真机构建。
- **构建**：`cmake -G "Visual Studio 17 2022" -A x64` + `--build --config Release`
  → **0 编译错误 / 0 链接错误**（`660f3b1`）。
- **ctest 首跑**：178 用例 / 109 通过（`660f3b1`）。
- **首个真 bug**：`FiberTrampoline` 读 `EntryContext::initial`（恒空）而非
  `thread_local g_payload`，导致所有协程路径 NULL 解引用 → **69 → 43 失败**
  （135 通过，76%，`644438f`）。
- **下一步**：剩余 43 = 16 个 `0xc0000409`（`/GS` 栈保护，疑 fiber 栈尺寸/
  `CreateFiber` 保留提交不匹配）+ 1 SEGFAULT + 26 个普通 `Failed`。

## 5. 暂停状态（2026-11-10 18:35，用户要求「先停止任务」）

**定时任务已暂停**（`schedule-73c82977` 状态 `paused`），不再自动推进。
恢复时把它 `active: true` 即可，本节的「下一步待办」就是恢复点。

### 当前基线（可复跑）

| 项 | 值 |
|---|---|
| HEAD | `3c3c117` |
| Windows 构建 | **通过**，0 编译错误 / 0 链接错误 |
| Windows ctest | 178 用例 / **135 通过 / 43 失败**（含 1 个 flaky：`go2cpp_primitives_cancel`） |
| Linux 基线 | `ctest -j1` 268 用例 / 0–2 失败 / 3 skipped |

复跑命令（Windows）：
```
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_f2.py
```
它做三件事：`robocopy /IS` 同步真树 → `cmake` VS2022 构建 → `ctest -C Release -j4`。

### 已确认的事实

1. 本机**一直有** MSVC 14.44 + VS2022 Generator —— 此前所有「跨平台」只在 MinGW
   `-fsyntax-only` 层面验证过，从未真机构建。K1 卡点（「无 MSVC 运行环境」）已作废。
2. 首个真 bug 已修：`FiberTrampoline` 读 `EntryContext::initial`（恒空）而非
   `thread_local g_payload`，导致所有协程路径 NULL 解引用 → 修后 **69 → 43 失败**。
3. `Exit code 0xC0000409` **不是崩溃**：MSVC 的 `abort()` 退出码就是它，而测试框架的
   `REQUIRE` 失败即 `abort()`。所以那 16 个是「有 REQUIRE 断言失败」。
4. 至少 `go2cpp_hash_test` 的失败根因是**环境**：同一路径、同一用户，Python 能写
   `%TEMP%`，而该 exe 用 `ofstream` 和 `fopen` **都**报 `EACCES`。路径本身合法
   （Python 用完全同名路径写成功）。疑为 Defender/ACL 拦截。

### 下一步待办（按优先级，恢复后从这里继续）

| # | 任务 | 判据 |
|---|---|---|
| 1 | 写一个**最小独立 exe**（几行 `fopen`）试写 `%TEMP%` | 它也 EACCES → 环境限制，把这批从「跨平台 bug」剔除，改到 `E:\` 下临时目录重跑；它成功 → 才是该 exe 特有 |
| 2 | 逐个看 16 个 `0xC0000409` 用例的**输出末行**（`REQUIRE failed: ...`） | 每个都要给「哪条断言 + 为什么」，不允许笼统归类 |
| 3 | 26 个 `Failed` 里的明确项：`go2cpp_platform_test`（`TempDir` 创建失败）、`go2cpp_json_test_number_contract`（Decimal 解析）、`go2cpp_io_backend_demo`（输出正常但退出码非零） | 各自定位到具体断言 |
| 4 | `go2cpp_sync_full` 的**真 SEGFAULT**（唯一一个） | 单跑拿崩溃点 |
| 5 | 旧实现删除（`tools/json.hpp`、`tools/error.hpp`、49 个死头文件、9 个死 .cpp） | `grep` = 0 |

### 未验证 / 不得声称的

- **Windows 侧性能数据**：一个都没有，仍为空白。
- **43 个失败的性质**：只有 `hash_test` 那条确认是环境，其余未逐个确认，
  不能笼统说「都是环境问题」，也不能说「都是跨平台 bug」。
- **Linux 侧回归**：本轮改动（`context_backend_win32.cpp` 只在 Windows 编译；
  `test_hash_scenarios.cpp` 改了 `TempFile::Write`）**未跑 Linux 全量回归**，
  恢复后应补一次 `ctest -j1` 确认 268 用例基线不变。
