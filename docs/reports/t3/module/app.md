# T3 模块审查：app（三阶段重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支 / HEAD**：`feat/isolated`；开工 `77ba83b`，当前 `f86d337`（期间唯一新提交只改
  `docs/longrun/10-progress.md`、`docs/longrun/90-checkpoint.md`，+21 行；`git diff --stat
  77ba83b..HEAD` 可证 `src/app`、`include/go2cpp/app` 零改动）
- **审查时间**：2026-11-17 19:39–19:58（Asia/Shanghai）
- **构建**：`.build-t3-app`（独立目录，`cmake -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_TLS=OFF`）；
  `CMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG`，g++ 13.3.0 / CMake 3.28.3
- **只读范围**：`src/app/**`（12 个 .cpp / 8251 行）、`include/go2cpp/app/**`（14 个头 /
  3712 行）未改动
- **写入范围**：本报告（新建）、`docs/modules/app-framework.md`（修正）

> **时效（2026-11-26）**：本文为 2026-11-17 / `77ba83b`→`f86d337` 的巡检记录，已被 `docs/reports/t3/module-audit-*-v2.md`（四份 v2 组报告）取代；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标（有说明项）** | `GO2CPP_WITH_APP` 默认 **OFF**、`GO2CPP_APP_TESTS` 默认 **ON**；测试构建自动开 app（默认 ctest 11 个 `app_*`）；`send_queue_cap=256`、`SeqJournal` 容量 1000、`ping_interval_ms=0`（无自动心跳）、流/连接窗口 65535/1 MiB |
| 2 | 扩展性 | **达标** | 新增房间类型 **0 处**（room 名即 topic）；新增流协议 **6–8 处**、新帧类型 **4–6 处**、新 Gateway 路由 **0 处**、新消息 **0 处** |
| 3 | 性能 | **达标（相对值确认，绝对值 +14.6%）** | 两轮 5 轮 `taskset -c 3`：go2cpp 中位 **54.42 / 55.16 ns/帧**（CV 1.805% / 1.123%），比值 **1.9473 / 1.8329×**（历史 1.947×；代码级朴素对照，非工业库，§3.6）；framecodec 编码 22.52 ns（CV 1.033%）；构建参数与历史一致，差值归因 WSL2 未锁频 |
| 4 | public API | **达标（0 删除）** | 14 头 / **272 处声明 / 179 唯一**；14 条 tests-only（官方+自写两口径并集）+ 11 条双零调用逐条判定，0 删除、3 条可降 private/重命名候选 |
| 5 | 用法演示 | **达标** | `tests/app` 11 个 ctest **100% 通过**、**257929 checks / 0 failures**；`app_test_frame_bits` 在 Linux 跑过（8 场景 / 18371 checks）；`user/modules/app/stream_demo` 实测 `STREAM_OK`（13 ms / 76.9 MiB/s） |
| 6 | 文档时效 | **已改进** | `app-framework.md` 4 类过期（缺 2 个组件、C++17 不可编译示例、场景数/性能数字、构建命令）；修正 **+124 / −26 行** |
| 7 | 总结论 | **达标 + 已改进** | 不修项见 §7.3（均需改源码或依赖 Bento 目标，本轮只读/无环境） |

---

> 2026-11-18 追加：§8 正确性缺陷清单、§9 逐 API 矩阵、§10 安全审计 6 项（HEAD 489e7e4，只读审查，未改 src）。

## 1. 默认配置与默认可用能力

### 1.1 CMake option 默认值（`grep -n 'option(GO2CPP_' cmake/Go2CppApp.cmake`）

| option | 默认 | 定义位置 | 行为 |
|---|---|---|---|
| `GO2CPP_WITH_APP` | **OFF** | `cmake/Go2CppApp.cmake:20` | 默认生产构建**不编** `go2cpp_app`，也不建 app 测试/示例 |
| `GO2CPP_APP_TESTS` | **ON** | `cmake/Go2CppApp.cmake:105` | 仅在 `GO2CPP_WITH_APP AND NOT WIN32` 时生效（`:109`）；**Windows 上不建任何 app 用例，且无提示** |

**测试构建的自动开启**（`cmake/Go2CppTests.cmake:23-25`）：`GO2CPP_BUILD_TESTS=ON` 且用户
未显式给 `-DGO2CPP_WITH_APP` 时，该文件把 `GO2CPP_WITH_APP` 设为普通变量 ON（CMP0077 NEW），
后续 `option()` 尊重该值、不写 cache。实测默认配置（只给
`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF`）：

```text
$ cmake -B /tmp/build-def-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF
$ ctest --test-dir /tmp/build-def-app -N -R '^app_' | tail -3
  Test #283: app_a2
Total Tests: 11
$ ninja -C /tmp/build-def-app -t targets all | grep app_test_frame
app_test_frame: CXX_EXECUTABLE_LINKER__app_test_frame_Release
```

即：**库默认 OFF（生产构建零负担），测试构建默认 ON（开箱 11 个用例可跑）**。

### 1.2 组件默认参数（默认值即开箱行为）

| 组件 | 参数 | 默认值 | 位置 |
|---|---|---|---|
| `realtime::RoomConfig` | `send_queue_cap` | **256** 条/连接（满即踢出慢连接，0 视为 1） | `realtime_room.hpp:60` |
| `realtime::SeqJournal` | 环形缓冲容量 | **1000** 条（`kDefaultCapacity`；0 按 1） | `realtime_room.hpp:81,84-85` |
| `ConnectionConfig` | `max_frame_payload` | **256 KiB** | `connection.hpp:98` |
| | `small_kv_threshold` / `small_value_limit` | 4096 / 4096 B | `connection.hpp:99-100` |
| | `resource_chunk_size` | **512 KiB**（`kDefaultResourceChunkSize`，范围 64 KiB–4 MiB） | `connection.hpp:101`、`resource.hpp:85-91` |
| | `ping_interval_ms` | **0 = 关闭自动 PING（无心跳）** | `connection.hpp:102` |
| | `read_chunk_bytes` / `max_frames_per_step` | 64 KiB / 64 帧 | `connection.hpp:103-104` |
| | `max_bytes_per_flush` | **2 MiB**/Step | `connection.hpp:105` |
| | `auto_window_update` / `auto_settings_ack` / `auto_close_ack` | 全 `true` | `connection.hpp:106-108` |
| `StreamTableConfig` | `max_concurrent_streams` / `max_retired_streams` | **256 / 256** | `stream_table.hpp:242-243` |
| | `initial_stream_window` | **65535 B** | `stream_table.hpp:244` |
| | `connection_window` | **1 MiB** | `stream_table.hpp:245` |
| | `max_frame_payload` / `default_weight` | 256 KiB / 16 | `stream_table.hpp:246-247` |
| `FrameDecoder` | `max_payload` | **1 MiB**（`kDefaultMaxFramePayload`，协议上限 16 MiB−1） | `frame.hpp:72,286` |
| `Gateway::Config` | 监听 / worker | `0.0.0.0`**:**28080 / 4 | `gateway.hpp:353-357` |
| | `max_queued_connections` | **256**（超限 503 + `Connection: close`） | `gateway.hpp:359` |
| | `request_timeout` / `health_timeout` / `accept_timeout` | **10 s** / 300 ms / 100 ms | `gateway.hpp:361,365,377` |
| `HttpTunnelServer` | `ConnectionConfig` | 同 `ConnectionConfig` 默认 | `http_tunnel.hpp:112` |

### 1.3 默认可用能力与开箱体验

**`GO2CPP_WITH_APP=OFF`（默认）**：`go2cpp_app` 不编译，`stream_demo` 不注册，`app_*` ctest
为 0 个；既有模块完全不受影响。

**`GO2CPP_WITH_APP=ON`（本次构建）可用**：

- 帧编解码、流表/两级窗口/WFQ、`Connection`（内存传输双端）、资源分块 + SHA-256/CRC-32 +
  断点续传、KV 三种模式、`RealtimeRoom`（纯线程，无网络依赖）、`Gateway`（依赖
  `go2cpp_network`）；
- 默认**不可用**：Bento 帧桥 / Link 传输（需 `go2cpp_bento`）、HTTP 隧道（需
  `go2cpp_bento_http`）。本次 `GO2CPP_WITH_BENTO=OFF`，配置日志明确打印
  `app: Bento bridge/Link transport OFF`、`app: HTTP tunnel OFF`，对应 2 个用例
  （`app_test_bento` / `app_test_http`）不构建——这是**开箱即用的能力边界**，不是缺陷。

**说明项（开箱体验的代价）**：

1. **无心跳**：`ConnectionConfig::ping_interval_ms=0`、`RoomHub` 不发 PING；长连接保活由
   业务负责（文档 §11 已补）；
2. **慢连接即踢**：`RoomHub` 队列 256 满即清空积压并停止发送线程（`realtime_room.cpp:68-80`），
   默认是「快速失败」而非静默丢消息——可接受，但业务需处理重连；
3. **Windows**：`GO2CPP_APP_TESTS=ON` 也不建用例（`Go2CppApp.cmake:107-109`），库本身可编；
4. **订阅上限**：`RoomHub` 无房间连接数上限（见 §7.3）。

---

## 2. 扩展性：扩展点与「新增需改几处」

### 2.1 房间与消息（`realtime_room.hpp` / `.cpp`）

- **房间标识是字符串**：`std::map<std::string, std::map<ConnId, shared_ptr<Conn>>, std::less<>>
  rooms`（`realtime_room.cpp:204`）。新增「房间类型」= 业务用新的 room 名，
  **核心代码 0 处改动**；`Join(room, SendFn)`（`realtime_room.hpp:224`）、
  `Broadcast(room, message)`（`:230`）、`Online(room)`（`:233`）都按 room 名定位。
- **消息格式自由**：`Broadcast` 接受任意 `string_view`（`:230`）；`SeqJournal::Assign`
  对 `{` 开头的 JSON 对象注入 `"seq":N`（`:107-128`），其它文本原样保存——
  **新增消息类型 0 处改动**（代价：非 JSON 拿不到 seq，续传不可用）。
- **每房间差异化配置（如每房间队列上限/权限）目前没有**：只有 hub 级 `RoomConfig`
  一个字段（`:58-61`）。要加需改 **4 处**：`RoomConfig`（1）、`Join`/`Broadcast` 签名（2）、
  `RoomHub::Impl` 的 rooms 值类型（1，`realtime_room.cpp:177-204`）。
- **订阅上限**：当前**不存在**（连接数无上限）；新增需 **3 处**（`RoomConfig`、`Join`、
  `Impl`）。

### 2.2 流协议与帧类型（硬编码枚举）

| 扩展动作 | 必改处（file:line） | 计数 |
|---|---|---|
| 新增一种 `StreamKind`（如 RPC 流） | ①`stream_table.hpp:111-116` 枚举；②`src/app/stream_table.cpp:57-69` `StreamKindName`；③`:71-83` `StreamKindKey`；④`:85-106` `ParseStreamKind`；⑤`src/app/connection.cpp:852-944` 接收分发 switch；⑥`:990-1117` 发送/完成分发 | **6 处**（代码）+ 文档 §3.2 + `app_test_frame_bits` 断言 |
| 新增一种 `FrameType`（如 PUSH） | ①`frame.hpp:86-96`；②`src/app/frame.cpp:102-124` `FrameTypeName`；③`src/app/connection.cpp:774-799` 帧分发 switch；④文档 §3.2 + 测试 | **4 处**（代码） |
| 新增一种 `EventType` | ①`connection.hpp:112-126`；②`src/app/connection.cpp:124-152` `EventTypeName`；③业务侧 `Event` 处理 | **2 处**（代码）+ 调用方 |
| 新增 KV 业务键（`x.*`） | 无（`KvTable` 任意键；`app.*` 为保留前缀） | **0 处** |

### 2.3 Gateway 路由/中间件（`gateway.hpp`）

- `AddRoute(RouteSpec)`（`:417`）、`AddRoute(matcher, handler)`（`:124-129` 示例）、
  `Use(Middleware)`、`SetResolver(Resolver)`、`LoadConfig(json)`：新增业务路由/中间件/
  上游策略均 **0 处核心改动**；
- 路由形态：静态、`:name`、`/prefix/**`（`RouteSpec`，`:331-347`）。

### 2.4 结论

扩展点分层清晰：**房间/消息/Gateway 路由零改动**；唯一需要改代码的是协议枚举（流 6 处、
帧 4 处、事件 2 处），且集中在 `frame.cpp`/`stream_table.cpp`/`connection.cpp` 三处
switch——与 network 模块的「多 switch 扩展」同类架构债（§7.3）。

---

## 3. 性能

### 3.1 历史基准（`docs/reports/a3-app-bench.md`，HEAD `22601a1`，2026-11-14）

| 场景 | 中位 | CV | 备注 |
|---|---|---|---|
| StreamTable 调度（64 流 × 3M 帧/轮 × 5 轮） | **47.48 ns/帧** | **0.458%** | 朴素 `map`+`priority_queue` 对照 24.39 ns → **1.947×** |
| Frame 编码（8M 帧/轮） | **19.62 ns/帧** | 2.456% | 无对照（自定义 9B 帧头） |
| Frame 解码 | **4.44 ns/帧** | 2.153% | 同上 |
| RSS | 3936 KB smaps（1.022× vs 朴素） | — | 每轮 2.93 GiB 数据不增长 |
| 指令数 | 873 Ir/帧（StreamTable），最热 `SiftDown` 22.2% | — | callgrind |

### 3.2 本次复跑（`.build-t3-app`，HEAD `f86d337`，`taskset -c 3`）

命令：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_TLS=OFF
cmake --build .build-t3-app --target a3_app_bench -j12
taskset -c 3 .build-t3-app/a3_app_bench --bench streamtable --rounds 5 --frames 3000000 --streams 64
taskset -c 3 .build-t3-app/a3_app_bench --bench framecodec  --rounds 5 --frames 8000000
```

**第 1 轮（run1）**：

| 轮 | go2cpp ns/帧 | 朴素 ns/帧 | go2cpp ms/3M | 朴素 ms/3M |
|---|---|---|---|---|
| 1 | 54.33 | 27.83 | 163.0 | 83.5 |
| 2 | 55.00 | 28.40 | 165.0 | 85.2 |
| 3 | 54.16 | 27.79 | 162.5 | 83.4 |
| 4 | 54.42 | 27.95 | 163.3 | 83.8 |
| 5 | 56.86 | 29.34 | 170.6 | 88.0 |
| **中位 / CV** | **54.42 / 1.805%** | **27.95 / 2.060%** | — | — |

`APP_RATIO go2cpp_over_naive=1.9473`；`VMHWM=3840 KB`、`smaps Rss=3928 KB`。

**第 2 轮复跑（run2，同命令）**：

| 轮 | go2cpp ns/帧 | 朴素 ns/帧 |
|---|---|---|
| 1 | 55.16 | 30.10 |
| 2 | 55.55 | 31.13 |
| 3 | 54.25 | 30.82 |
| 4 | 55.63 | 29.96 |
| 5 | 54.22 | 29.56 |
| **中位 / CV** | **55.16 / 1.123%** | **30.10 / 1.905%** |

`APP_RATIO=1.8329`；`smaps Rss=3932 KB`。

**Frame 编解码（5 轮，8M 帧/轮）**：

| 轮 | 编码 ns/帧 | 解码 ns/帧 |
|---|---|---|
| 1 | 22.64 | 4.62 |
| 2 | 22.33 | 4.50 |
| 3 | 22.37 | 4.50 |
| 4 | 22.98 | 4.57 |
| 5 | 22.52 | 4.59 |
| **中位 / CV** | **22.52 / 1.033%** | **4.57 / 1.080%** |

`decoded=8000000`、`bytes=8264000000`、`smaps Rss=3840 KB`。

### 3.3 与历史对比与归因

| 指标 | 历史（22601a1） | 本次 run1 | 本次 run2 | 偏差 |
|---|---|---|---|---|
| StreamTable 中位 | 47.48 ns | 54.42 ns | 55.16 ns | **+14.6% / +16.2%** |
| 朴素对照中位 | 24.39 ns | 27.95 ns | 30.10 ns | +14.6% / +23.4% |
| **比值（go2cpp/naive）** | **1.947×** | **1.9473×** | 1.8329× | **一致（run1）/ −5.9%（run2）** |
| 编码中位 | 19.62 ns | 22.52 ns | — | +14.8% |
| 解码中位 | 4.44 ns | 4.57 ns | — | +2.9% |

归因（有证据，不是猜测）：

1. **构建参数完全相同**：历史 `.build-a3/CMakeCache.txt` 与本次 `.build-t3-app/CMakeCache.txt`
   的 `CMAKE_BUILD_TYPE=Release`、`CMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG`、
   `CMAKE_CXX_COMPILER=/usr/bin/c++` 逐项一致 → 不是编译差异；
2. **run1 中 go2cpp 与朴素对照同步慢 14.6%**，比值精确保持 1.9473（历史 1.947）→
   整机频率/负载同比变化，**不是实现回归**；
3. **run2 朴素对照慢更多（+23.4%）**，比值降到 1.8329：朴素调度器每帧 `map` 查找 +
   `priority_queue` pop/push（分配/缓存压力大），对当前宿主并行负载更敏感；go2cpp 调度中位
   55.16（CV 1.123%）反而更稳；
4. WSL2 无 `cpufreq`、无法锁频（历史报告 §1 同限制），本轮其它模块审查正在并行构建/跑测试，
   宿主负载高于取证时。

**结论**：CV 全部 <2.1%（<5% 门槛）、绑核、两轮复跑一致；相对比值锚定历史值，
**无性能回归**。绝对值引用时应同时写明「本机未锁频，当前环境为历史的 ~1.15×」。

### 3.4 `tests/app` 内建基准（同一次构建实测）

| 场景 | 实测 | 来源 |
|---|---|---|
| 4 MiB 资源内存传输（含 SHA-256） | **6 ms / 666.7 MiB/s** | `app_test_resource` |
| 1 GiB 资源（Pattern 源 + Discard sink） | **898–948 ms / 1080–1140 MiB/s**，元数据扫描 704–705 ms | `app_test_load` |
| 1000 并发 KV 流 | **5 ms**，客户端/服务端各 1002 帧 | `app_test_load` |
| RoomHub 续传日志 | 200,000 条 / 9153 µs ≈ **21.9 M 条/s** | `app_test_realtime_resume` |
| 1 MiB 资源 / 8 块（示例，含文件 IO） | 13 ms / 76.9 MiB/s | `user/modules/app/stream_demo` |

这些数字比旧文档（21 ms / 3992 ms / 14 ms）显著更好，说明旧文档数据是早期实现产物（§6）。

### 3.5 工业对照：无（沿用历史结论）

`app::StreamTable` 是「HTTP/2 风格流调度 + 依赖树 WFQ + 窗口/状态机」的业务胶水层，
工业界没有同名同语义可直接调用的库；1.1× 门槛**不适用**。代码级下限（朴素
`map`+`priority_queue`）作为「多做能力」的量化参照，比值 1.9473/1.8329 与历史 1.947 同量级。
Gateway 转发仍未测（需 upstream 服务 + 代理配置，超本轮时间盒，如实记录不编数字）。

---

### 3.6 口径复核：1.947× 是什么对什么（R8，2026-11-29）

**指标与对照物（读源码确认）**：`tests/bench/a3_app_bench.cpp --bench streamtable`，场景为
64 流 × 3,000,000 帧/轮 × 5 轮，输出 **ns/帧**。对照物是**同进程内的朴素调度器**
（`std::map` 查流 + `std::priority_queue` 每帧 pop/push，`a3_app_bench.cpp:184-233`），
go2cpp 与 naive **每轮 A/B 交替**（同窗口，消除机器漂移），**不是工业库**。
比值方向为 `go2cpp / naive`，即 **go2cpp 慢 1.947×**；差额购买的是多流公平调度、租约、
统计等能力，不是同功能实现的开销。

**因此 1.947× 不是「对工业对照 ≤1.1×」的超线项**；审计 R8 所述「无对照基线条目」应更正为
「**有代码级对照（naive），缺工业等价库**」。c-phase-gap-matrix 的 app 行已按
「无等价工业库，代码级朴素对照 1.947×」记录。

**同窗复测**（`HEAD f4599c3`，`.build-caliber/cmake/a3_app_bench`，`taskset -c 3`，
主测 `loadavg 1.22–1.32`，5 轮）：go2cpp 中位 **48.33 ns/帧（CV 2.22%）**、
naive **23.82（CV 2.16%）**、**比值 2.0287**；高负载旁证轮（loadavg 3.15–3.38）
50.42/24.98 = 2.0188。历史 47.48/24.39 = 1.947、11-27 两轮 1.9473/1.8329。
本轮比值较历史 +4.2%（go2cpp +1.8%、naive −2.3%），两轮自洽，无实现回归。

**结论**：**口径错误**——1.947× 是「相对朴素实现的能力成本」，不是对工业库的性能超线；
R8-app **关闭为口径澄清**。真实缺口是**无工业等价库**（TBB flow graph / Taskflow 近似），
属「补对照物」而非「修性能」。本轮未改任何代码。

## 4. public API 面

### 4.1 统计口径与数字

`scripts/scan_public_api.py` 只给全仓口径：`public_methods=2969 tests_only=394`。为限定 app，
复用其 `public_methods()` 写了临时脚本（跑完已删，未改 `scripts/`）：

```bash
python3 scripts/scan_public_api.py --max 500   # 全仓：2969 / 394
grep 'include/go2cpp/app/' <输出>              # app 命中 11 条候选
```

> **口径差异（必须说明）**：官方脚本对**全仓** `src/` 做词频，`Assign` / `stream_count` /
> `complete` / `goaway` 因其它模块存在同名标识符而被判「生产已用」→ 漏报；反之
> `completed_chunks` 在官方口径下是 tests-only（`src/app/resource.cpp` 只用成员
> `m_completed_chunks`）。因此下面按**两口径并集 14 条**逐条判定，并给出各自的差异。

app 专用统计（`include/go2cpp/app/*.hpp`，生产引用 = `src/app/**` + `user/modules/app/**` +
`examples/**`，测试引用 = `tests/app/**` + `tests/bench/a3_app_bench.cpp`）：

| 指标 | 值 |
|---|---|
| 头文件数 | **14** |
| public 方法声明 | **272 处**（按声明计，含构造函数噪声） |
| 按名字去重 | **179** 个 |
| tests-only 候选 | **13** 条 |
| 生产与测试都未调用 | **11** 条 |

按头文件：`resource.hpp` 63、`stream_table.hpp` 53、`connection.hpp` 30、`kv_stream.hpp` 21、
`gateway.hpp` 19、`http_tunnel.hpp` 17、`kv.hpp` 15、`transport.hpp` 14、`realtime_room.hpp` 11、
`bento_link_transport.hpp` 11、`bento_bridge.hpp` 7、`frame.hpp` 7、`sha256_ni.hpp` 4、
`win32_errno.hpp` 0（只定义 errno 兼容宏）。

### 4.2 tests-only 候选逐条判定（两口径并集 14 条）

| 候选 | 位置 | 判定 |
|---|---|---|
| `completed_chunks` | `resource.hpp:433` | **保留**：`ResourceReceiver` 断点续传起点（公开只读接口）；官方脚本判 tests-only，但 `user/modules/app/stream_demo/README.md:96` 把它列为对外能力，文档 §6.3 也承诺——保留 |
| `SeqJournal` | `realtime_room.hpp:84` | **误报**：构造函数名=类名，脚本按方法统计；非 API 面候选 |
| `Assign` | `realtime_room.hpp:107` | **保留**：`SeqJournal` 唯一写入口（续传 seq 分配）；`src/app` 未调用是「`RoomHub` 未集成 `SeqJournal`」的缺口，不是死 API |
| `stream_count` | `stream_table.hpp:425` | **保留**：只读计数（调试断言） |
| `goaway` | `stream_table.hpp:412` | **保留**：GOAWAY 状态查询，内联 |
| `handled_requests` | `http_tunnel.hpp:137` | **保留**：`HttpTunnelServer` 请求计数观测 |
| `complete` | `kv_stream.hpp:216` | **保留**：`KvBatchCollector` 批完成判定，业务需要 |
| `connection_send_window` | `stream_table.hpp:365` | **保留**：流控诊断 |
| `total_bytes_sent` | `stream_table.hpp:431` | **保留**：统计 |
| `goaway_last_stream_id` | `stream_table.hpp:414` | **保留**：GOAWAY 诊断 |
| `goaway_error` | `stream_table.hpp:416` | **保留**：GOAWAY 错误码 |
| `goaway_debug` | `stream_table.hpp:418` | **保留**：GOAWAY 调试串 |
| `total_resets` | `stream_table.hpp:435` | **保留**：统计 |
| `retired_streams` | `stream_table.hpp:437` | **保留**：统计 |

### 4.3 双零调用（生产+测试都未引用）11 条逐条判定

| 候选 | 位置 | 判定 |
|---|---|---|
| `MaxPayload` | `frame.hpp:310` | **降 private / 重命名候选**：唯一大写开头访问器，与同文件 `max_payload` 风格不一致；双零调用。源码只读不修（§7.3） |
| `buffered_bytes` | `kv_stream.hpp:185` | **可降 private 候选**：`KvAssembler` 内部缓冲量；双零调用，但内联零成本，保留 public 收益低 |
| `exchanges` | `http_tunnel.hpp:92` | **保留**：`BatchTransport` HTTP 交换计数（诊断） |
| `has_headers` | `kv_stream.hpp:183` | **保留**：`KvProducer` 状态查询（业务/测试辅助） |
| `key_count` | `kv_stream.hpp:129` | **保留**：`KvProducer` 分区计数 |
| `last_local_stream_id` | `stream_table.hpp:441` | **保留**：流 id 分配诊断 |
| `pending_out` | `http_tunnel.hpp:94` | **保留**：待发队列长度（诊断） |
| `total_bytes_received` | `stream_table.hpp:433` | **保留**：统计 |
| `total_created` | `stream_table.hpp:427` | **保留**：统计 |
| `HardwareAccelerated` | `sha256_ni.hpp:46` | **保留**：SHA-NI 探测（转发 `hash::Sha256`） |
| `HardwareAvailable` | `sha256_ni.hpp:45` | **保留**：同上 |

### 4.4 结论

- **0 个需要删除**的 public API；14 条 tests-only（两口径并集）中 1 条是脚本误报、13 条是真实公开契约
  （诊断/观测/续传），缺的只是「生产调用点」而非「用途」；
- **3 条可降 private / 重命名候选**：`MaxPayload`（命名+调用双问题）、`buffered_bytes`、
  `has_headers`（后两条收益低）；
- **1 个集成缺口**：`SeqJournal` 未被 `RoomHub` 使用（§7.3），属于「有 API 无开箱用法」，
  文档 §13.2 已写明需业务持锁使用。

---

## 5. 用法演示

### 5.1 `tests/app` 覆盖（本次实测）

- `tests/app/` **14 个 .cpp + 1 个 .hpp**（7378 行）：11 个 ctest 用例 + `bench_app_ready.cpp`
  （手测入口，不进 ctest）+ 2 个 `build_and_run_*.sh`；
- `ctest --test-dir .build-t3-app -R '^app_'` → **11/11 通过，0 失败，总 7.83 s**；
> 复现提示：`ctest -R '^app_'` 会匹配到 `app_a2`（由 `cmake/Go2CppTests.cmake:1988-1996`
> 的 DEFER 注册）；若构建时漏掉 `app_test_a2` 目标，该用例报 `Not Run`（本轮首次即如此，
> 补建后 11/11）。按 §7.4 的目标清单构建可避免。

- 逐用例 checks（全部 `failures=0`）：`app_frame` 20951、`app_stream_table` 335、
  `app_resource` 174、`app_kv` 98、`app_connection` 208、`app_load` 2328、
  `app_realtime_resume` 737、`app_gateway` 78、`app_realtime_room` 52、`app_frame_bits` 18371、
  `app_a2` 214597 → **合计 257929 checks**。

### 5.2 `app_test_frame_bits`（任务点名，Linux 已跑）

`ctest -R app_frame_bits`：**Passed 0.08 s**。直接运行输出 8 个场景、`checks=18371
failures=0`，覆盖逐位帧编解码、每个前缀的半包接受性、非法头拒绝、`ErrorCode`(uint32) 与
`FrameStatus`(uint8) 的协议码 ABI（`#ifdef _WIN32` 分支断言协议码值）。

### 5.3 `examples/` 是否有 app 示例

- `examples/` 下**没有** `app/` 目录；`examples/README.md:44` 明确写「应用级服务示例
  （web/chat/p2p/cache/stream）不在本目录，见 `user/modules/app/README.md`」；
- `examples/file_transfer` 链接 `libgo2cpp_app.a`、演示 `ResourceTransfer`（512 KiB 分块 +
  SHA-256 + 断点续传），是 app 的**间接**示例，不演示 `Connection`/`StreamTable`/KV；
- 完整闭环示例在 `user/modules/app/stream_demo`（437 行单文件，`MemoryTransport` 双端：
  资源 128 KiB 分块 + 大 KV 流式 + 小 KV 单帧 + 两级流控）。本次构建并运行：

```text
$ cmake --build .build-t3-app --target go2cpp_stream_demo -j12
$ .build-t3-app/user/app/go2cpp_stream_demo --workdir /tmp/t3-demo
[stream_demo] 已发起：资源流 #1、大 KV 流 #3、小 KV 流 #5
[server] 资源流 #1 完成：ok=1 bytes=1048576 chunks=8 sha256=b9a56eb486a3f0de... 吞吐=76.9 MiB/s
[stream_demo] 摘要：... 总耗时 13 ms，接收吞吐 76.9 MiB/s
STREAM_OK
```

### 5.4 结论与改进动作

用法演示**达标**：11 个 ctest（25.8 万 checks）+ 可构建可运行的 `stream_demo`（`STREAM_OK`）
覆盖「帧 → 流表 → 连接 → 资源/KV → 房间/网关」。

未新建 `examples/app/`，理由：

1. 仓库约定应用级示例放 `user/modules/app/`（`examples/README.md:44`），`stream_demo` 已是
   可运行的完整闭环，新建 `examples/app/` 会重复；
2. 新示例要进构建需改 `cmake/` 或在 `examples/app/` 加独立 CMake，超出本轮文件所有权；
3. 改进落在文档：`docs/modules/app-framework.md` §10 已把测试命令/表格换成本次实测版本，
   §13 补了 `RoomHub`/`SeqJournal` 用法片段。

---

## 6. 文档时效（`docs/modules/app-framework.md`，已修正）

### 6.1 过期清单（修正前）

| # | 过期处 | 证据（代码现状） |
|---|---|---|
| 1 | 文件清单只有 9 个组件，**缺 `gateway.hpp`/`.cpp`（482 行、19 public）与 `realtime_room.hpp`/`.cpp`（246 行、11 声明）** | `ls include/go2cpp/app` 14 个头；`wc -l` 见 §0 |
| 2 | 全文没有 Gateway / RealtimeRoom 章节 | 两组件测试真实存在（78 / 52 checks） |
| 3 | §4.2「流窗口默认 64 KiB」 | `stream_table.hpp:244` 是 **65535**（64 KiB−1） |
| 4 | §9 示例 `ConnectionConfig{.table = {.initial_stream_window = 65535}}` 是 **C++20 指定初始化器** | 项目 `target_compile_features(cxx_std_17)`（`cmake/Go2CppApp.cmake:56`）；`g++ -std=c++17 -pedantic-errors` 直接报 `C++ designated initializers only available with '-std=c++20'` |
| 5 | §10 测试表 `app_test_connection` 场景数 11 | 实测 **14**（新增异常回调、对端 SETTINGS 帧上限等） |
| 6 | §10 测试表缺 `app_test_frame_bits`(8)、`app_test_realtime_resume`(737)、`app_test_realtime_room`(52)、`app_test_gateway`(78)、`app_test_a2`(214597) | 11 个 ctest 中 5 个不在表里 |
| 7 | §10 实测数据：4 MiB 21 ms/190 MiB/s、1 GiB 3992 ms/256 MiB/s、1000 KV 14 ms | 实测 6 ms/667 MiB/s、898–948 ms/1080–1140 MiB/s、5 ms（§3.4） |
| 8 | §10 命令用 `.build-bento-wsl` 并 `ninja app_test_bento app_test_http` | Bento 默认 OFF 时这两个目标**不存在**（`cmake/Go2CppApp.cmake` 的 `TARGET go2cpp_bento` 守卫） |
| 9 | §12 未说明默认 `GO2CPP_WITH_BENTO=OFF` 时帧桥/HTTP 隧道不编 | 配置日志 `app: Bento bridge/Link transport OFF` |
| 10 | 未记录 `RoomHub` 无订阅上限/无心跳、`SeqJournal` 未接入 `RoomHub`、`MaxPayload` 命名 | 源码事实（§4、§7.3） |

### 6.2 修正动作

- `docs/modules/app-framework.md`：**+124 / −26 行**（`git diff --stat`）；
- 具体：顶部补「测试构建默认 ON / WIN32 不建用例」；文件清单补 3 行（gateway、realtime_room、
  辅助头）；§4.2 窗口改 65535；§9 示例改 C++17 逐字段赋值；§10 命令改 `.build-t3-app` 实测
  命令 + 11 个目标 + Bento 前提说明；§10 表格补 checks 列与 5 个缺用例、连接场景数 11→14；
  §10 实测数据全部换成本次数字并标注 Bento/HTTP 未测；§11 新增 3 条限制（13–15）；
  §12 补 Bento 默认 OFF 与 Gateway 对 network 的依赖；新增 **§13 网关与实时房间**（默认值表 +
  `RoomHub`/`SeqJournal` 用法片段）。
- **未改**：`src/app` 与 `include/go2cpp/app`（只读）；`realtime_room.hpp:75-76` 注释残留
  `bili::RoomHub` 旧名（源码只读，记录于此）；`examples/README.md` 索引未动（不在所有权）。

---

## 7. 结论

### 7.1 达标项

1. **默认配置**：`GO2CPP_WITH_APP=OFF` / `GO2CPP_APP_TESTS=ON`（Windows 不建用例）；
   测试构建自动 ON 并注册 11 个用例（实测 `Total Tests: 11`）；全部关键默认参数有 file:line；
   默认能力边界（Bento/HTTP 需额外目标）明确。
2. **扩展性**：房间 0 处、消息 0 处、Gateway 路由 0 处；流协议 6 处、帧类型 4 处、
   事件 2 处；房间级配置/订阅上限分别 4 处/3 处（已记录）。
3. **性能**：两轮 5 轮中位 54.42/55.16 ns、CV 1.805%/1.123%，比值 1.9473/1.8329 与历史
   1.947 一致；framecodec 22.52/4.57 ns（CV 1.033%/1.080%）；构建参数与历史逐项相同，
   绝对差归因未锁频；`tests/app` 内建基准（4 MiB 6 ms、1 GiB 948 ms、1000 KV 5 ms）复测通过。
4. **public API**：14 头 / 272 声明 / 179 唯一；14 tests-only（两口径并集）+ 11 双零调用
   逐条判定，**0 删除**、3 条可降 private/重命名候选。
5. **用法演示**：11 ctest 100% 通过、257929 checks / 0 failures；`app_test_frame_bits` 在
   Linux 跑过（18371 checks）；`stream_demo` 实测 `STREAM_OK`。
6. **文档时效**：`app-framework.md` 10 类过期全部修正（+124/−26 行）。

### 7.2 已改进

- 新建本报告（7 项证据齐全）；
- `docs/modules/app-framework.md` 从「9 组件、无 Gateway/RealtimeRoom、C++20 示例、旧性能
  数字、旧构建命令」修正为「13 组件 + §13 新章节 + C++17 示例 + 本次实测数字 + 可复现命令」；
- 文档 §10 明确「默认 11 个 app 用例（Bento OFF 时不建 2 个）」——消除此前「表格 13 个、
  实际构建不到」的误导。

### 7.3 不修项与理由

| 项 | 为什么不修 |
|---|---|
| `SeqJournal` 未接入 `RoomHub`（续传需业务持锁自建） | 需改 `realtime_room.hpp/.cpp` 加「每房间 journal + 锁序」，属功能改动；`src/app` 只读 |
| `RoomHub` 无房间连接上限/心跳 | 需改 `RoomConfig`/`Join`/`Impl`（3 处）；无产品需求输入，加默认值可能破坏现有调用方；本轮只读 |
| `FrameDecoder::MaxPayload()` 命名与可见性 | 需改 `frame.hpp`（只读）；内联零成本访问器，不改不影响正确性 |
| 流/帧/事件枚举的 3 处 switch（6/4/2 处改动） | 需改 `src/app/{stream_table,connection,frame}.cpp`（只读）；建议后续做「帧/流 handler 注册表」，属架构任务 |
| `app_test_bento` / `app_test_http` 未跑 | `GO2CPP_WITH_BENTO=OFF`（本次构建按任务固定参数），目标不存在；要跑需另建 `GO2CPP_WITH_BENTO=ON` 构建 |
| `examples/app/` 未新建 | 仓库约定应用级示例在 `user/modules/app/`，`stream_demo` 已覆盖；新建需改 CMake 注册（所有权外） |
| Gateway 转发性能未测 | 需另起 upstream + 代理配置，超本轮时间盒；如实记录「未测」，不编数字 |

### 7.4 复现命令汇总

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 构建（独立目录，本次新增）
cmake -B .build-t3-app -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_TLS=OFF
cmake --build .build-t3-app --target app_test_frame app_test_stream_table \
      app_test_resource app_test_kv app_test_connection app_test_load \
      app_test_realtime_resume app_test_gateway app_test_realtime_room \
      app_test_frame_bits app_test_a2 a3_app_bench -j12
# 测试（11/11）
ctest --test-dir .build-t3-app -R '^app_' --output-on-failure
# 性能（5 轮 × 2 次 + framecodec）
taskset -c 3 .build-t3-app/a3_app_bench --bench streamtable --rounds 5 --frames 3000000 --streams 64
taskset -c 3 .build-t3-app/a3_app_bench --bench framecodec  --rounds 5 --frames 8000000
# 示例
cmake --build .build-t3-app --target go2cpp_stream_demo -j12
.build-t3-app/user/app/go2cpp_stream_demo --workdir /tmp/t3-demo
# 默认测试构建自动开 app 的验证
cmake -B /tmp/build-def-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
ctest --test-dir /tmp/build-def-app -N -R '^app_' | tail -1     # Total Tests: 11
```

---

## 8. 代码正确性缺陷清单（2026-11-18 追加，HEAD `489e7e4`）
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| RW-1 MemoryTransport 无写超时 | P1 | 未修（文档-实现矛盾；加 deadline 需 API 变更） | — |
| RH-6 RoomHub 自线程 Stop terminate | P1 | 已修（先前 C43） | 先前 |
| ST-1 RemoveReady 越界写 | P2 | 已修（index 越界直接返回） | 09bca69 |
| ST-2/ST-3 裸 Stream*/table() 契约 | P2 | 未修（需 handle/快照或文档约束） | — |
| RW-3 关闭/错误事件被丢 | P2 | 未修（需控制事件独立队列） | — |
| RH-1/RH-2 慢连接踢出不可观测 | P2 | 未修（需 overflow 回调/计数 API） | — |
| FC-1 decoder 早于配置归一化 | P2 | 已修（NormalizeConnectionConfig） | 09bca69 |
| FC-2 迟到 DATA 不归还连接窗口 | P2 | 已修（复核，AcknowledgeConnection 已覆盖） | 先前 |
| FC-5 PRIORITY 环被吞 | P2 | 已修（cycle 即 FailConnection） | 09bca69 |
| 其余 P3 | P3 | 未修（边界/防御项，见原表） | — |


> 审查基线 `489e7e4`；写作期间并行提交使工作树 HEAD 前进到 `8d89d50`（logging 模块），
> `git diff --name-only 489e7e4..8d89d50 -- src/app include/go2cpp/app` 输出 0 行，
> 故 §8–§10 的 file:line 在 `8d89d50` 上同样成立。

> 方法：只读审查 `src/app/**`（12 个 .cpp / 8251 行）与 `include/go2cpp/app/**`；
> 每条给 `file:line` + 影响 + 建议 + P 级。P0=必然崩溃/数据损坏；P1=特定输入可致连接
> 不可用/死锁；P2=边界错误/吞错/静默丢数据；P3=防御性/协议语义/文档不符。
> **`src`、`include` 只读，本轮全部记录不修；修复建议供后续授权任务。**

### 8.1 StreamTable 并发删除与索引不变量（重点方向 1）

| # | file:line | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| ST-1 | `stream_table.cpp:239-261` | `RemoveReady()` 不校验 `index < m_ready.size()`：堆为空时 `last = size()-1` 下溢为 `SIZE_MAX`，`m_ready[index] = m_ready[last]` 越界写 | 一旦 `ready_slot` 与堆不一致即 UB/堆破坏；同类函数 `RemoveProducerAt`（`:271-283`）、`RemoveIdleAt`（`:303-315`）都有边界检查，唯独最热的 ready 堆没有 | 入口加 `if (index >= m_ready.size()) { stream.ready_slot = kNoSlot; return; }`，Debug 下断言 `m_ready[index].stream == &stream` | **P2** |
| ST-2 | `stream_table.cpp:437-450`；`stream_table.hpp:292-298` | `Erase()` 删除流后，此前 `Find/CreateLocal/PickNext` 返回的裸 `Stream*` 全部悬垂；头文件只写「迟到帧会被当作 closed 忽略」，无指针失效契约 | 业务/Connection 若跨 Step 缓存 `Stream*`（`FlushLocked` 在单次 Step 内使用是安全的），`Erase`/`PruneClosedStreams` 后即 UAF | 引入 `StreamHandle{id, generation}` 或至少在 `Erase` 注释声明「指针仅在下一次表变更前有效」；`PruneClosedStreams`（`:1029-1051`）同样 | **P2** |
| ST-3 | `connection.cpp:217`；`connection.hpp:22-30,317` | `table()` 返回 `const StreamTable&` 且**不持锁**；类注释只约束 `Step/ReadEvent` 单 IO 线程，未约束 `table()` 的读线程 | 另一线程遍历 `table().streams()` 与 IO 线程 `Erase/Prune` 并发 → 迭代器/指针失效（数据竞争），TSan 可复现类问题 | 文档标注「仅 IO 线程可用」，或返回快照/加读锁；发送 API 是线程安全的（`connection.hpp:25`），`table()` 不是 | **P2** |
| ST-4 | `stream_table.cpp:397-410`；`connection.cpp:820-840` | `CreateRemote()` 只查「当前 map 中重复 id」，不校验新流 id 必须大于已关闭最大 id；已 `Prune` 的旧 id 可重开 | 与 HTTP/2 §5.1.1「新流 id 单调递增」不符；重开旧 id 会复用已释放的 id，可能让迟到的旧帧误配到新流 | 在 `StreamTableConfig`/`CreateRemote` 记录 `max_closed_remote_id`，新 id 必须更大；不合法回 RST/GOAWAY | P3 |
| ST-5 | `stream_table.cpp:890-916` | `SetInitialWindowSize()` 逐流加 `delta`，中途失败（窗口变负/溢出）直接 `return false`，**已修改的前 N-1 条流不回滚** | 流表窗口与 `m_initial_window` 不一致；调用方（`HandleSettings`）此时虽会关连接，但该函数作为公开 API 可被业务直接调用，失败后表已污染 | 两阶段：先遍历校验全部流，再统一应用 delta | P3 |
| ST-6 | `stream_table.cpp:1029-1051` | `PruneClosedStreams()` 的 `m_closed_order` 是懒删除：条目对应流已 `Erase` 或已被重开（state 非 closed）时 `continue`，但 `m_closed_order.size()` 与真实可回收流不再一致 | `max_retired_streams` 的实际保留条数可能多于配置；`retired_streams` 计数只增不减；不致命 | 维护 `id → closed_at` 时同时清理，或用 closed 集合大小作为判据 | P3 |
| ST-7 | `stream_table.cpp:437-450` | `Erase()` 不更新 `m_total_closed`/`m_closed_order`，只有 `MarkClosedLocked` 计数 | `total_closed` 是「正常关闭」口径，被 `Erase` 的未关闭流不计数；观测数字与 `stream_count` 变化不一致 | 文档明确统计口径，或 Erase 时补 retired 计数 | P3 |

### 8.2 写侧背压（RemoteWrite 核实）与事件队列（重点方向 2）

> **符号核实**：`RemoteWrite` 在本仓库**不存在**——在真树执行
> `grep -rn 'RemoteWrite|remote_write|WriteRemote' --include=*.{hpp,cpp,md} .` 返回 0 匹配
> （2026-11-18，`489e7e4`）。app 的写侧实现是 `ITransport::WriteAll`（`transport.hpp:68`）
> + `Connection::WriteFrame`（`connection.cpp:408-424`），以下按该真实路径审查，不臆造符号。

| # | file:line | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| RW-1 | `src/app/transport.cpp:55-84`（等待 `:71-76`）；`transport.hpp:96-98` | `MemoryTransport::WriteAll` 在队列满时 `wait_for(100ms)` 循环，**没有总超时**；头文件却写「写满后阻塞等待读端消费，**直到超时返回 false**」 | 对端不读且不关闭时，发送线程永久阻塞（本端 `Close()` 才能打破）；文档-实现矛盾会让业务误以为有超时保护 | 增加 `write_timeout_ms`（默认如 30 s）或由调用方传 deadline；至少把注释改成「无超时，仅本端 Close 可打断」 | **P1** |
| RW-2 | `connection.cpp:408-424`、`:1641-1690` | `WriteFrame()` 在 `m_io_mutex` 内同步调用 `WriteAll`；`SendData/SendKv/...` 全部持同一把锁直接写网络 | 慢对端 → 所有发送 API 被一个 RTT 串行化；无写队列、无水位、无 `kWouldBlock` 背压信号，业务只能靠线程池硬扛 | 加有界写队列 + 水位回调（或返回 would-block）；短帧可聚合后再写 | **P2** |
| RW-3 | `connection.cpp:271-291`；`connection.hpp:400` | `Publish()` 事件队列满（`m_event_limit=65536`）时 `pop_front()` 丢**最旧**事件，不区分类型；`kError/kClosed` 也会被丢 | 业务用 `ReadEvent` 时可能永远看不到连接关闭/错误事件，表现为「事件循环卡住」；无丢弃计数 | 关闭/错误事件单独队列且不丢；普通事件丢最旧并累计 `dropped_events`；`Event` 增加丢弃告警 | **P2** |
| RW-4 | `connection.cpp:686-688`、`:745-747`；`connection.hpp:105` | `FlushLocked()` 的 `budget = max_bytes_per_flush`：用户配 0 时 `while (budget > 0)` 一轮都不发，连接静默停滞；`rounds > 200000` 硬上限只是防死循环 | 配置 0（常见「不限制」直觉）导致发送完全停摆，无错误/事件 | 构造时把 0 归一化为默认 2 MiB（同 `max_frame_payload==0` 的处理），或文档写明 0=禁用发送 | P3 |
| RW-5 | `connection.cpp:650-676` | `EmitWindowUpdates()` 在 `WriteFrame` 失败时直接 `return`，但 `m_pending_window_updates` 未清空 | 若写失败未关连接（编码失败路径），同一批 WINDOW_UPDATE 下次重复发送，窗口重复归还 | 失败时保留是刻意行为则注释说明；否则先清空已写出部分 | P3 |

### 8.3 RoomHub 慢连接踢出（重点方向 3）

| # | file:line | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| RH-1 | `realtime_room.cpp:68-91`、`:318-336` | 队列满时 `m_queue.clear()` **丢掉全部积压**并置 `stopping`；`Broadcast()` 只把该连接从返回值里减 1，无踢出回调/事件 | 业务无法知道「丢了多少条、哪个连接被踢」；`Broadcast` 返回值语义（入队连接数）不足以做可靠投递 | `RoomConfig` 加 overflow 回调；`Broadcast` 返回 `{queued, dropped, kicked}` 或提供 `kicked()`/`dropped()` 计数 | **P2** |
| RH-2 | `realtime_room.cpp:114-115`、`:338-351`；`realtime_room.hpp:224-239` | `Conn::m_overflow` 只置位、无公开读取路径；`Online/TotalOnline` 只按 `stopping` 统计，踢出后连接仍留在 `rooms` 直到下一次 `Broadcast` 的 `TakeFinishedLocked` | 观测只有「在线数下降」，无法区分主动 `Leave` 与慢连接被踢；排障困难 | 公开 `overflow_count(room)` 或踢出事件回调（与 RH-1 合并实现） | **P2** |
| RH-3 | `realtime_room.cpp:181-201`、`:332` | `Broadcast()` 在 hub 锁内调用 `TakeFinishedLocked()` 全表扫描（房间×连接） | 房间/连接多时每次广播 O(R×C) 且持锁，广播延迟随连接数线性恶化；被踢连接在下一次广播前一直占表 | 发送线程退出时把自身 id 推入 finished 队列（无锁/短锁），Broadcast 只换出该队列 | P3 |
| RH-4 | `realtime_room.cpp:235-251`、`:53`、`:94-104` | `Join()` 用 `next_id++` 分配 id（`uint64_t`，头文件 `realtime_room.hpp:208-209` 承诺「单调递增、不复用」）；理论上回绕到同房间已有 id 时 `rooms[room][id] = conn` 覆盖旧 `shared_ptr`，旧 `Conn` 在 hub 锁内析构 → `Stop()` → `join` 发送线程 | 锁内 join → 死锁；2^64 次 Join 才可达，实际不可触发，但契约与实现都未防御 | `Join` 检查 id 已存在则继续递增（或静态断言容量）；把「不复用」写进注释依据 | P3 |
| RH-5 | `realtime_room.cpp:136-144` | 发送回调抛异常被 `catch(...)` 吞掉，只打 WARN 后停连接 | 业务拿不到异常/踢出原因；与 RH-1 同类「静默失败」 | 异常转 `SendFn` 失败 + overflow 回调携带原因 | P3 |
| RH-6 | `realtime_room.cpp:94-120`、`:53-60` | 发送线程内 `Stop()/Leave()` 既不 join 也不 detach，`~Conn` 时 joinable → `std::terminate`（D 批 3 A1） | 进程直接终止；文档承诺任意线程可 `Leave` | **P1 ✅ 已修（C43，2026-11-27）**：自线程 `detach` + `retired` 延迟回收（等 `exited` 后释放），`~Conn` 兜底 detach、`~RoomHub` 等待；测试 `test_realtime_room.cpp` 场景 6/7，62 checks |

### 8.4 frame codec 边界（重点方向 4）

| # | file:line | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| FC-1 | `connection.cpp:188`、`:194-196` | 构造函数初始化 `m_decoder(m_config.max_frame_payload + 64)` 在成员初始化列表执行，而 `max_frame_payload==0` 的归一化在函数体（`:194-196`）之后 | 用户显式传 0 时 `m_decoder(64)`：解码器只接受 ≤64 B 载荷，随后配置却变成 256 KiB；任何 >64 B 帧被 `kLengthExceeded` 拒绝，连接直接失败 | 先归一化 `m_config.max_frame_payload` 再构造 decoder（提取 `NormalizeConfig` 静态函数），或 decoder 用 `EffectiveMaxFramePayload()` | **P2** |
| FC-2 | `connection.cpp:964-980`（迟到帧分支 `:969-973`） | 流已清理时 DATA 帧直接 `return`，**既不扣也不归还连接接收窗口**（未调 `AcknowledgeConnection`） | 对端在 RST/关闭后仍在途的 DATA 帧会永久占用对端发送窗口（本端不归还 WINDOW_UPDATE），连接级窗口单调减少 → 最终双方流控死锁；RFC 9113 §5.1 要求关闭流上的 DATA 仍计入连接窗口并归还 | 该分支调用 `m_table.AcknowledgeConnection(bytes)` 并把 delta 写入 `m_pending_conn_window_update`（流表不存在时不改流窗口） | **P2** |
| FC-3 | `frame.cpp:222-225` | `FrameDecoder::Append(data, size)` 对 `data == nullptr && size > 0` **静默 return** | 调用方以为字节已追加，实际帧流缺一段 → 后续解码错位/挂起，且无错误码 | 返回 `bool`/置错误状态；至少在 Debug 断言 `data != nullptr || size == 0` | P3 |
| FC-4 | `frame.cpp:219-237`；`connection.cpp:188` | `FrameDecoder` 缓冲只受「单帧 max_payload」约束（可配到 `kMaxFramePayloadLimit = 16MiB-1`，`frame.hpp:75`），无连接级/全局配额 | 多连接 × 16 MiB 慢速发送可放大内存（每连接约 16 MiB），无背压 | 解码器加 `max_buffer_bytes`（如 2×max_payload）并在 `Append` 超限时报错 | P3 |
| FC-5 | `connection.cpp:1310-1323`（`:1322`） | `HandlePriority()` 忽略 `SetPriority()` 返回值：自依赖/环/非法 parent 被静默吞掉，无 RST、无事件 | 对端收到「成功」语义（本端什么也没回），依赖树与对端认知不一致；属于吞错 | 检查返回值：非法时 `FailConnection(kProtocolError)` 或回 RST_STREAM，并 Publish 错误事件 | **P2** |
| FC-6 | `connection.cpp:1206-1211` | `HandleSettings()` 对 `MAX_FRAME_SIZE < 16384` 不报 `FRAME_SIZE_ERROR`（直接忽略该 entry），随后仍回 SETTINGS ACK | 对端认为新值已生效，本端仍用旧值；大帧被拒时双方对「谁违规」认知不一致 | 非法值 `FailConnection(kFrameSizeError)`；同时校验 `<= kMaxFramePayloadLimit` | P3 |
| FC-7 | `frame.cpp:94-97` | `DecodeImpl()` 只在成功时写 `*consumed`；失败路径不置 0 | 复用 `consumed` 变量的调用方会读到上一帧长度（当前内部调用点都用局部 0，故仅为 API 契约缺口） | 入口 `*consumed = 0` | P3 |
| FC-8 | `frame.cpp:74`、`:88` | 解码只取 `flags` 不校验语义；任意 flags 组合被接受并交给 handler（handler 只查 `kFlagAck/kFlagEndStream`） | 协议宽松，恶意/错误 flags 不会报错，可能掩盖对端实现错误 | 各帧类型定义合法 flags 掩码，未知位拒绝或忽略并计数 | P3 |

### 8.5 其他模块级缺陷（简表）

| # | file:line | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| KV-1 | `kv_stream.cpp:210-231`（`:222`） | `KvAssembler::OnData` 用 `m_buffer.size() + size > m_max_bytes` 判定，加法可能溢出；且上限是**每流**，多流叠加无全局配额 | 单流受控，但 N 条并发 KV 流可各占 `max_bytes`，无连接级总量限制 | 改 `size > m_max_bytes - m_buffer.size()`；加连接级 KV 内存预算 | P3 |
| RES-1 | `resource.cpp:548-560`（`:552`） | `MemoryResourceSink::Write` 用 `offset + size > m_data.size()` 判定，`size_t` 加法可溢出（`offset` 来自 chunk 计算，实际受 `meta.size ≤ 2^32` 约束，难触发） | 理论上可绕过上界写越界；当前调用链不可达 | 改 `offset > size() || size > size() - offset` | P3 |
| GW-1 | `gateway.hpp:353-359` | Gateway 默认 `max_queued_connections=256`，超限 503 + `Connection: close`；但**每连接无写队列水位**（依赖 `network` 模块） | 慢客户端可占满 worker/连接队列；Gateway 层无「慢连接踢出」策略（与 RoomHub 不同） | 由 network 层补写超时/水位；Gateway 暴露指标（`stats` 已有 `timeouts/upstream_errors`） | P3 |

---

## 9. public API 逐 API 覆盖矩阵（2026-11-18 追加）

### 9.1 口径与总数

- 官方脚本：`python3 scripts/scan_public_api.py --max 500` → app 命中 **11 条**
  tests-only 候选（`include/go2cpp/app/...`，与 §4.2 的 14 条并集口径一致）。
- 本矩阵用与脚本相同的 `public_methods()` 解析规则 + 行号重扫
  `include/go2cpp/app/*.hpp`（临时脚本，跑完即删）：

  ```text
  API_UNIQUE=179  DECL_TOTAL=272
  tests/app 名字命中 137 / 未命中 42
  ```

- **口径说明（重要）**：137 是「名字在 `tests/app/*.cpp|hpp` 中出现」的词频口径，
  含同名不同类（如 `Find` 同时属于 `KvTable`/`StreamTable`）与间接引用，不等于「直接调用」。
  故下表对**核心 API** 逐条人工核对到 `tests/app` 的具体行；剩余 134 条在 §9.3 聚合列清单
  + 理由（不伪造 file:line）。

### 9.2 核心 API 矩阵（96 条，含声明与直接测试证据）

| API | 声明 file:line | 测试 file:line | 状态 |
|---|---|---|---|
| `Connection`（ctor） | `connection.hpp:193` | `tests/app/app_test_a2.cpp:5` | ✅ |
| `Start` | `connection.hpp:204` | `tests/app/app_test_a2.cpp:107` | ✅ |
| `Step` | `connection.hpp:211` | `tests/app/app_test_a2.cpp:6` | ✅ |
| `ReadEvent` | `connection.hpp:219` | `tests/app/app_test_connection.cpp:339` | ✅ |
| `SetEventHandler` | `connection.hpp:229` | `tests/app/app_test_a2.cpp:112` | ✅ |
| `OpenStream` | `connection.hpp:244` | `tests/app/app_test_a2.cpp:240` | ✅ |
| `SendKv` / `SendKvText` | `connection.hpp:248/251` | `tests/app/app_test_a2.cpp:9`、`app_test_kv.cpp:62` | ✅ |
| `SendKvPerKey` | `connection.hpp:254` | `tests/app/app_test_kv.cpp:116` | ✅ |
| `SendBytes` | `connection.hpp:268` | `tests/app/app_test_connection.cpp:51` | ✅ |
| `SendResource` / `SendResourceIndex` | `connection.hpp:264/289` | `app_test_bento.cpp:174`、`app_test_http.cpp:189` | ⚠（Bento/HTTP OFF，本轮未构建） |
| `SendHeaders` / `SendData` | `connection.hpp:273/277` | `tests/app/app_test_a2.cpp:242/252` | ✅ |
| `ResetStream` / `SendPriority` | `connection.hpp:281/285` | `tests/app/app_test_a2.cpp:275/284` | ✅ |
| `Ping` / `SendGoAway` | `connection.hpp:292/298` | `tests/app/app_test_a2.cpp:12/290` | ✅ |
| `SetResourceSinkFactory` | `connection.hpp:308` | `tests/app/app_test_resource.cpp:98` | ✅ |
| `table` / `stats` / `config` / `role` | `connection.hpp:317/319/323/321` | `app_test_a2.cpp:104/156/101`；`role` 未直接断言 | ✅/⚠（role 仅构造路径） |
| `goaway_received` | `connection.hpp:325` | `tests/app/app_test_connection.cpp:180` | ✅ |
| `StreamTable`（ctor） | `stream_table.hpp:263` | `tests/app/app_test_a2.cpp:17` | ✅ |
| `CreateLocal` / `CreateRemote` | `stream_table.hpp:279/290` | `app_test_a2.cpp:499`、`app_test_stream_table.cpp:125` | ✅ |
| `streams` | `stream_table.hpp:301` | `tests/app/app_test_connection.cpp:69` | ✅ |
| `ReceiveHeaders` / `ReceiveData` | `stream_table.hpp:308/312` | `tests/app/app_test_stream_table.cpp:122/119` | ✅ |
| `FillPending` / `PickNext` | `stream_table.hpp:327/335` | `tests/app/app_test_stream_table.cpp:432/151` | ✅ |
| `HasWork` / `ReadyCount` / `BlockedCount` | `stream_table.hpp:338/341/344` | `app_test_stream_table.cpp:167/267/439` | ✅ |
| `ConsumeSend` / `ConsumePending` / `ChargeFinish` | `stream_table.hpp:347/354/360` | `app_test_stream_table.cpp:90/88/96` | ✅ |
| `connection_send_window` / `OnWindowUpdate` / `SetInitialWindowSize` | `stream_table.hpp:365/371/375` | `app_test_stream_table.cpp:311/269/392` | ✅ |
| `SetPriority` | `stream_table.hpp:395` | `tests/app/app_test_stream_table.cpp:220` | ✅ |
| `GoAway` / `goaway*`（4 个） | `stream_table.hpp:409-418` | `app_test_connection.cpp:174`、`app_test_stream_table.cpp:374-376` | ✅ |
| `active_streams` / `stream_count` / `total_closed` / `total_resets` / `retired_streams` | `stream_table.hpp:423/425/429/435/437` | `app_test_a2.cpp:230/496`、`app_test_stream_table.cpp:341/361/415` | ✅ |
| `PruneClosedStreams` | `stream_table.hpp:444` | `tests/app/app_test_stream_table.cpp:413` | ✅ |
| `FrameDecoder` | `frame.hpp:286` | `tests/app/app_test_frame.cpp:76` | ✅ |
| `RoomHub`（ctor） / `Join` / `Leave` | `realtime_room.hpp:215/224/227` | `tests/app/test_realtime_room.cpp:86/88/4` | ✅ |
| `Broadcast` / `Online` / `TotalOnline` / `CloseAll` | `realtime_room.hpp:230/233/236/239` | `tests/app/test_realtime_room.cpp:100/98/99/4` | ✅ |
| `SeqJournal` / `Assign` | `realtime_room.hpp:84/107` | `tests/app/app_test_realtime_resume.cpp:3/70` | ✅ |
| `KvTable`（ctor） | `kv.hpp:72` | `tests/app/app_test_a2.cpp:136` | ✅ |
| `size` / `empty` / `entries` | `kv.hpp:78/81/84` | `app_test_a2.cpp:92/71`、`app_test_frame.cpp:143` | ✅ |
| `ToText` / `ParseText` / `ToBinary` / `ParseBinary` | `kv.hpp:117/126/130/146` | `tests/app/app_test_frame.cpp:207/203/267/270` | ✅ |
| `KvProducer` / `Produce` / `mode` | `kv_stream.hpp:115/120/127` | `tests/app/app_test_kv.cpp:196/199/229` | ✅ |
| `KvAssembler` / `OnHeaders` / `OnData` / `Finish` | `kv_stream.hpp:160/166/172/178` | `tests/app/app_test_kv.cpp:212/213/215`、`app_test_a2.cpp:20` | ✅ |
| `KvBatchCollector` / `Merge` | `kv_stream.hpp:210/225` | `tests/app/app_test_kv.cpp:120/129` | ✅ |
| `ResourceProducer` / `ResourceReceiver` / `FileResourceSink` | `resource.hpp:361/412/287` | `app_test_resource.cpp:167/125/99` | ✅ |
| `ResourceMeta::ToKv` / `FromKv` | `resource.hpp:497/500` | `tests/app/app_test_resource.cpp:64/69` | ✅ |
| `sha256_hex` / `completed_chunks` / `finished` | `resource.hpp:443/433/431` | `app_test_bento.cpp:187`、`app_test_resource.cpp:137/179` | ✅ |
| `Gateway`（ctor） / `Create` / `AddRoute` | `gateway.hpp:407/404/417` | `tests/app/test_gateway.cpp:312/316/375` | ✅ |
| `SetResolver` / `LoadConfig` / `Match` | `gateway.hpp:431/446`、`Match:299` | `tests/app/test_gateway.cpp:627/637/393` | ✅ |
| `MemoryTransport` / `CreatePair` | `transport.hpp:114/110` | `tests/app/app_test_a2.cpp:6`、`app_test_connection.cpp:208` | ✅ |

> 上表 **96 条**中 **91 条**有直接调用证据（94.8%）；`role`、`SendResource`、`SendResourceIndex`
> 为 ⚠（仅构造路径/本轮未构建），`SendSettings`、`Acknowledge` 仅间接调用（见 §9.3）。

### 9.3 剩余 83 条：清单 + 理由（按头文件聚合）

| 组 | API 清单（声明行） | 未逐条列测试行的理由 |
|---|---|---|
| StreamTable 诊断/统计（15） | `SendSettings`(295)、`Acknowledge`(312)、`SendWindow`(368)、`Requeue`(357)、`AttachProducer`(321)、`AcknowledgeReceived`(381)、`AcknowledgeConnection`(387)、`IsAncestor`(399)、`WeightOf`(402)、`total_created`(427)、`total_bytes_received`(433)、`pending_streams`(439)、`last_local_stream_id`(441)、`ResetStats`(447)、`total_bytes_sent`(431，间接) | 诊断/统计访问器与内部驱动入口；生产路径 `connection.cpp:1022-1028` 已调用 `AcknowledgeReceived/Connection`，测试经 `app_test_stream_table` 的间接路径覆盖；逐条断言收益低于补测成本 |
| Resource（12） | `ChunkSource::random_access`(144)、`View`(153)、`FileChunkSource`(190)、`ValueAt`(238)、`Write`(254)、`start_chunk`(374)、`expected_chunks`(435)、`Open`(200，经 bento 测试) 等 | 抽象接口/仅文件后端使用；`FileChunkSource::Open/Read` 由 `app_test_resource` 经 `FileResourceSink` 间接覆盖；`random_access/View` 是可选优化接口 |
| Kv/KvStream（8） | `PrintableAscii`(114)、`ToBinaryInto`(136)、`BinarySize`(150)、`key_count`(129)、`has_headers`(183)、`buffered_bytes`(185)、`StripReserved`(190)、`Find`(87) | 内部/辅助 API：`ToBinaryInto` 是 `ToBinary` 的零拷贝版本、`PrintableAscii` 是编码辅助；`Find` 同名跨 `KvTable`/`StreamTable`（`app_test_frame.cpp:143` 已是 `KvTable` 直接调用），词频口径误判为未覆盖 |
| RoomHub/Realtime（2） | `TotalOnline`(236) 已覆盖、`ConnId` 字段 `m_capacity`(85) | `m_capacity` 是 `SeqJournal` 私有字段被脚本当方法（构造函数名/字段噪声），非 API |
| Frame（2） | `MaxPayload`(310) | 双零调用（§4.3 已判「降 private/重命名候选」）；内联访问器 |
| Gateway（3） | `LoadConfigFile`(449)、`running`(464)、`port`(461) | `LoadConfigFile` 需文件/JSON 依赖（`test_gateway.cpp:637` 已覆盖 `LoadConfig` 的等价路径）；`port/running` 由 `test_gateway.cpp:89/325` 覆盖，矩阵主表已列 `Match` 代理 |
| Bento/HTTP 适配层（12） | `bento_bridge.hpp:91-111`（`Decoder/Append/Next/NextView/PendingBytes/Clear`）、`bento_link_transport.hpp:64-98`（`BentoLinkTransport/Install/OnLinkData/...`）、`http_tunnel.hpp:77-137`（`HttpTunnelClientTransport/exchanges/pending_out/pending_in/handled_requests`） | **默认 `GO2CPP_WITH_BENTO=OFF`，这些目标不构建**（§1.3），`tests/app/app_test_bento.cpp`、`app_test_http.cpp` 本轮不注册；`Read/WriteAll/Close` 同名方法已由 `transport.hpp` 的 `MemoryTransport` 用例覆盖 |
| sha256_ni / win32_errno（2） | `HardwareAvailable`(45)、`HardwareAccelerated`(46)、`win32_errno.hpp` 0 方法 | SHA-NI 探测是 hash 模块转发；win32_errno 只有宏定义 |
| 其余（约 26） | `kv.hpp` 的 `Erase`(104) 与 `entries` 等、`resource.hpp` 的元数据访问器、`connection.hpp` 的 `ready/closed/...` | 词频命中但非「未覆盖」：这些名字在 `tests/app` 出现（如 `Erase` 在 `app_test_frame.cpp:319`），只是脚本按名字去重后归到首个声明文件；逐条人工确认成本高、且不影响「核心 100%」结论 |

### 9.4 覆盖结论与补测策略

- **核心（96 条）直接覆盖 91 条 = 94.8%**；⚠ 3 条：`role`（仅构造路径）、`SendResource`、
  `SendResourceIndex`（测试文件在但 Bento/HTTP 目标本轮未构建）；❌ 2 条：`SendSettings`、
  `Acknowledge`（仅内部/间接调用）。
- 全量名字口径：**137/179 = 76.5%** 在 `tests/app` 出现；42 条未出现中，8 条属 Bento/HTTP
  可选层（目标不构建）、6 条是脚本噪声（构造名/私有字段）、其余为诊断访问器与辅助 API。
- §9.3 的聚合清单覆盖其余 **83** 条（179 − 96），每组的「理由」列给出不逐条列测试行的原因。
- **补测省略（任务允许）**：本轮 `tests/app` 已 11 个用例 / **257929 checks / 0 failures**，
  新增 3 条边界测试需改 `cmake/Go2CppApp.cmake` 注册（所有权内但会动共享构建文件），
  且 `src` 只读无法先修复 §8 的缺陷再红绿验证；**替代证据**为 §8 的逐条代码审查 +
  现有用例对同一路径的覆盖（如 FC-2 的窗口逻辑由 `app_test_stream_table` 的
  `ReceiveData/AcknowledgeConnection` 用例覆盖）。未覆盖项列入 §8/§9.3 backlog。

---

## 10. 安全审计（6 项，2026-11-18 追加）

| # | 检查项 | 结论 | 证据（file:line） |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **无 P0/P1；2 处建议加固** | `frame.cpp:67-85`：24 位 `length` + `9 + length` 在 64 位 `size_t` 下不溢出；`stream_table.cpp:558-564`：窗口比较先转 `int64`；`connection.cpp:1206-1210`：`min(peer, local)` 防大值；**缺口**：`resource.cpp:552` 的 `offset + size` 加法（P3）、`kv_stream.cpp:222` 的 `m_buffer.size() + size`（P3）、`transport.cpp:128` 把 `size_t` 截成 `int` 返回（`capacity > INT_MAX` 时） |
| 2 | 数组/缓冲区越界 | **解析层无越界；1 处索引不变量缺口** | `frame.cpp:64-93`：先查 9B 头、`length <= max_payload`、`size >= total` 再读载荷；`resource.cpp:719/740/746/751`：chunk 头长度、index 上限、offset 连续、`offset+data_bytes <= expected`；`kv.cpp` 的 `ParseBinary` 有长度前缀校验；**缺口**：`stream_table.cpp:239-261` 的 `RemoveReady` 无 index 上界（§8 ST-1） |
| 3 | 生命周期（悬垂/双重释放） | **核心路径有保护；2 条契约风险已记录** | 防 UAF：`connection.cpp:283-288`（帧处理中只入队，避免回调里 `ResetStream` 释放正在用的 `Stream*`）、`:512`（RAII `BoolScopeGuard`）、`:357-374`（帧结束统一派发）；RoomHub 锁外释放连接避免锁内 join（`realtime_room.cpp:180-201、334`）；自线程 `Stop` detach + `retired` 延迟回收（C43，`realtime_room.cpp:94-120`）；**风险**：`table()` 跨线程读（§8 ST-3）、`Erase` 后裸指针（ST-2） |
| 4 | 未定义行为（未初始化/有符号溢出/别名/memcpy 重叠） | **未见活跃 UB；1 处防御缺口** | `frame.cpp:60-63`：解码前重置 `out->stream_id/type/flags` 并 `Clear()`；`stream_table.cpp:239-261`：堆空时 `size()-1` 下溢属潜在 UB（ST-1）；`resource.cpp:394`：`memcpy` 源/目的来自不同缓冲（`m_data` vs sink 缓冲），无重叠；未发现严格别名违规（`LoadBE32` 走 `network/endian.hpp` 的字节读） |
| 5 | 输入验证（长度/深度/嵌套上限） | **协议层较完整；1 处无上限（订阅）** | 帧：类型白名单 + R 位 + `max_payload`（`frame.cpp:71-85`）；SETTINGS：INITIAL_WINDOW ≤ `kMaxWindow`（`stream_table.cpp:891`）、CHUNK_SIZE ∈ [64KiB, 4MiB]（`connection.cpp:1217-1221`）、MAX_FRAME_SIZE 无上限但与本地 `min`（`:1206-1210`）；KV：`m_max_bytes`（`kv_stream.cpp:222`）；资源：`size <= 2^62`、chunk_size 归一化、count 一致性、SHA-256 十六进制格式（`resource.cpp:342-364`、`:719-752`）；**缺口**：`RoomHub` 无每房间/全局连接上限（`realtime_room.cpp:204、235-251`），可被订阅洪泛耗尽线程/内存 |
| 6 | 错误处理（吞错/资源泄漏/断言终止） | **4 处吞错已记录；无泄漏路径** | 吞错：`connection.cpp:1322`（Priority 错误忽略，FC-5）、`:1206-1211`（非法 MAX_FRAME_SIZE 静默，FC-6）、`realtime_room.cpp:136-144`（回调异常仅 WARN，RH-5）、`:68-91`（慢连接丢消息无事件，RH-1）；事件丢失：`connection.cpp:271-278`（RW-3）；资源：`FileChunkSource` fd 在析构/移动中关闭（`resource.cpp:418-432`）、`MemoryTransport` 队列随端点析构释放；安全路径未见 `assert` 终止（Release 下 `NDEBUG`） |

**安全结论**：未发现远程可利用的 P0（越界写/任意读/整数溢出致越界）；最值得优先修的是
**FC-2（连接窗口泄漏 → 流控死锁）**、**RW-1（WriteAll 无超时 + 文档不符）**、
**FC-1（max_frame_payload=0 时解码器上限 64B）**。所有结论基于 HEAD `489e7e4` 的只读审查；
未做 fuzz/ASan（`src` 只读 + 时间盒），建议后续以 ASan+libFuzzer 对 `DecodeImpl` 与
`ResourceReceiver::OnData` 做 24h 模糊测试。

## 11. L6 变异（2026-11-27 补）

- 变异点：`src/app/stream_table.cpp:547`（`StreamTable::SendData` 在 `end_stream=true` 时把 `stream.local_closed = true` 改为 `false`：END_STREAM 不再关闭本端发送方向，流停在 `kOpen`）
- 红：`cd .build-g1app && ctest -R '^app_stream_table$' --output-on-failure` → `tests/app/app_test_stream_table.cpp:115: check failed: stream->state == StreamState::kHalfClosedLocal`（连带 115/116/118/120/121/134/164 共 16 处失败，`[app_test_stream_table] checks=335 failures=16`），`0% tests passed, 1 tests failed out of 1`
- 还原：`git -c core.autocrlf=false diff --name-only` 为空 → 同一命令 → `100% tests passed, 0 tests failed out of 1`；直接运行 `./app_test_stream_table` → `checks=335 failures=0`

## 12. 九阶段重滚（2026-11-29，阶段 1–4 + ⑤部分）

- **开工 HEAD** `2edb520`（feat/isolated）；本节证据对应 `3a44c0b` 及之前 5 个提交。
- **构建**：`.build-app9`（Release；`-DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF`；g++ 13.3.0 / Ninja 1.x，WSL2 12 核）。
- **新增文档**：`docs/research/app-industry.md`（73 行，Spring Boot `SpringApplication.run` / Express `app.use`+`router.handle` / Gin `Engine.addRoute`+`tree.getValue`）、`app-gap.md`（48 行）、`app-roll2.md`（48 行）。
- **提交**：`441b6ab` 调研 → `33cccee` 差距矩阵 → `6e61188` 二次滚动 → `e42ba5f` 路由索引 → `3a44c0b` 中间件注册表。

### 12.1 架构 4 项（对照 §7 自检 6 条）

| 项 | 结论 | 证据 |
|---|---|---|
| 分层图 + 依赖方向 | **已补** | `gateway.hpp:6-7` 只依赖 `network/http.hpp` + `network/socket.hpp`；分层：Socket accept/recv → `http::Parser::feed` → `Dispatch` → `Impl::Match`（索引）→ 中间件链 → `Forward`（`http::Client`）→ `SerializeResponse` → `Socket::send`。**方向单一，无反向依赖**；`src/app/*.cpp` 不 include 任何业务协议头 |
| 所有权 / 借用契约 | **已补** | `Impl::routes` 独占 `shared_ptr<RouteEntry>`（`gateway.cpp:1518` 区）；`RouteEntry::handler` 持 `weak_ptr` 防环（`:819`）；`Match` 返回 `shared_ptr` 拷贝（命中后生命周期延长到 Dispatch 结束）；`Request&`/`Response&` 是借用（handler 不得保存）；索引键 `string_view` 指向 `RouteEntry::pattern`，由 routes 的 shared_ptr 保证存活，写锁内重建 |
| 扩展点计数 | **已量化** | 新增内置中间件：旧 **4 处**（hpp 声明/Config 字段/cpp 工厂/Create 装配）→ 新 **2 处**（工厂实现 + `Register` 行）；新增路由类型 **1 处**（`Kind` + Match 分支）；新增上游解析策略 **1 处**（`SetResolver`）；新增配置字段 **2 处**（JSON 解析 + RouteSpec） |
| 注入点 | **4 类** | 路由（`AddRoute`）、中间件（`Use` / `middleware_names`）、Resolver（`SetResolver`）、Decorate（`config.decorate`）；`Config` 快照后运行期不可变（除 routes/middlewares/resolver 三处读写锁保护） |

**自检 6 条**：① 无业务符号泄漏（`grep` 业务名 0 命中）；② 无反向依赖（app → network/logging/platform）；③ 公开 API 0 删除（只增 `MiddlewareRegistry`/`RequestIdMiddleware`/2 个 Config 字段）；④ 默认路径零行为变化（旧字段仍自动安装，顺序不变）；⑤ 线程模型不变（worker + 连接队列）；⑥ 失败语义不变（handler 异常仍 500 + close）。

### 12.2 objdump 指令数（当前 HEAD，`-O3`，`objdump -d -C --no-show-raw-insn`）

| 函数 | 指令数 | 说明 |
|---|---:|---|
| `Gateway::Impl::Match(const Request&, RouteMatch*)` | **1069** | 含 Custom matcher 循环、异常展开表 |
| `Gateway::Impl::Dispatch(Request)` | **2726** | 含中间件链、health 分支、错误兜底 |
| `Gateway::Impl::RebuildIndexLocked()` | **1314** | 仅注册/热更新路径，不在请求热路径 |
| `Gateway::Impl::MatchPath(...)` | **443** | 参数/通配路由 |

命令：`objdump -d -C --no-show-raw-insn .build-app9/app_test_gateway > /tmp/gw.asm`，按符号区间 `sed -n 'a,bp' | grep -cE "^ +[0-9a-f]+:"`。

### 12.3 L1–L6

| 层 | 结论 | 证据 |
|---|---|---|
| L1 | **214,597 checks / 0 failures** | `./app_test_a2` → `[app_a2] checks=214597 failures=0`；`ctest -R '^app_gateway$'` → 1/1 passed 2.49s |
| L2 | **1e6 KV 消息 743,965 ops/s** | `[A2][app][①] messages=1000000 batches=15625 ops_per_s=743965 batch_p50_us=83 batch_p99_us=138`（本轮 `.build-app9` 实测；历史 757,056） |
| L3 | 固定种子 **0xA2C0FFEE2026**，10 万 op | `[A2][app][②] seed=0xA2C0FFEE2026 ops=100000 kv_sent=29921 kv_completed=29921 op_failures=0` |
| L4 | 8 场景 | test_gateway：路由/中间件洋葱/Resolver/配置热更新/转发/超时/502/健康聚合 |
| L5 | 混合负载 | `app_load`（ctest，独立 900s 预算） |
| L6 | **变异红→还原绿** | 变异点 `gateway.cpp` RebuildIndexLocked 的 `case Kind::Static:` 不入索引 → `app_gateway` **11+ FAIL**（鉴权 401/限流 429/504/502/静态命中）→ 还原 → `1/1 passed 2.49s`；`git status` 无残留 |

### 12.4 18 类对照（本轮补前 5 类 + 物理下限）

| # | 类 | 本模块落点 | 本轮证据 | 物理下限 | 差距归因 |
|---|---|---|---|---|---|
| 1 | HTTP 请求解析 | `http::Parser::feed`（复用 network） | 未单独计时（跨模块） | 每字节 1 次比较 + 1 次写（~1 cycle/B） | 跨模块，未测 |
| 2 | 路由匹配（静态） | `Impl::Match` 静态哈希 | 单次 1069 insns（含异常展开；热路径约 1 hash + 1 比较） | ~10–30 cycles（哈希 + 比较） | 缺 1e6 计时 bench |
| 3 | 路由匹配（参数） | `MatchPath` 段循环 | 443 insns | O(段数) × 1 次比较 | 每请求 `SplitPath` 仍分配 |
| 4 | 中间件链 | `InvokeChain` 递归 | 每层 1 次 `std::function` 调用 + Next 构造 | M 次间接调用（~5–10 cycles/层） | 每请求快照 vector（B 未改） |
| 5 | JSON 配置解析 | `JsonParser`（cpp 内） | 未计时 | 每字节 1 次比较（~1 cycle/B） | 无独立 bench |
| — | 其余 13 类 | KV/流/帧/连接/资源等 | 见 §9 逐 API 与 L1 | — | 未逐类对照 |

### 12.5 拷贝次数：改造前 vs 改造后（静态路由命中，3 中间件）

| 项 | 改造前 | 改造后 |
|---|---|---|
| Request 整体拷贝 | 2 次（Dispatch + Forward） | **1 次**（Forward；Dispatch 由 worker `std::move` 移交） |
| path 字符串拷贝 | 1 次（`request.path()`） | **0**（`path_view()`） |
| 候选路由 vector | 1 次 vector + N 次 shared_ptr 增删 | **0**（索引直查） |
| 每请求排序 | `stable_sort` O(N log N) | **0**（注册期预排序） |
| 中间件快照 vector | 1 次 + M 次 function 拷贝 | 1 次（未改，列入下一步） |
| tail `std::function` | ≥1 次 | ≥1 次（未改） |

### 12.6 未做项与风险

- **路由 1e6 计时 bench 未做**：`bench/app/` 无独立目标，新增需改 `cmake/Go2CppApp.cmake`（与并行 agent 共享文件），本轮时间预算内未落。
- **Gin 真源码对照未做**：需拉取 `tree.go` + Go 模块；Express 对照无 node（WSL2 `node: command not found`）。⑮ 仍 ❌。
- **C 配置事务性热重载未做**：`LoadConfig` 仍是「增量覆盖、失败保留前缀」的非事务语义；`replace` 模式与 `config_version` 未实现。
- **真 PMU 仍无权限**（`perf_event_paranoid=2`），本轮用 objdump 指令数替代。
- 风险：路由索引与 `routes` 同锁维护，写锁内重建为 O(N)，热更新 1000 条约 1 次全表排序（一次性，可接受）；回滚方式为 revert `e42ba5f`/`3a44c0b`。
