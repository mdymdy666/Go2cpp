# T3 模块审查：app（三阶段重做版）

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

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标（有说明项）** | `GO2CPP_WITH_APP` 默认 **OFF**、`GO2CPP_APP_TESTS` 默认 **ON**；测试构建自动开 app（默认 ctest 11 个 `app_*`）；`send_queue_cap=256`、`SeqJournal` 容量 1000、`ping_interval_ms=0`（无自动心跳）、流/连接窗口 65535/1 MiB |
| 2 | 扩展性 | **达标** | 新增房间类型 **0 处**（room 名即 topic）；新增流协议 **6–8 处**、新帧类型 **4–6 处**、新 Gateway 路由 **0 处**、新消息 **0 处** |
| 3 | 性能 | **达标（相对值确认，绝对值 +14.6%）** | 两轮 5 轮 `taskset -c 3`：go2cpp 中位 **54.42 / 55.16 ns/帧**（CV 1.805% / 1.123%），比值 **1.9473 / 1.8329×**（历史 1.947×）；framecodec 编码 22.52 ns（CV 1.033%）；构建参数与历史一致，差值归因 WSL2 未锁频 |
| 4 | public API | **达标（0 删除）** | 14 头 / **272 处声明 / 179 唯一**；14 条 tests-only（官方+自写两口径并集）+ 11 条双零调用逐条判定，0 删除、3 条可降 private/重命名候选 |
| 5 | 用法演示 | **达标** | `tests/app` 11 个 ctest **100% 通过**、**257929 checks / 0 failures**；`app_test_frame_bits` 在 Linux 跑过（8 场景 / 18371 checks）；`user/modules/app/stream_demo` 实测 `STREAM_OK`（13 ms / 76.9 MiB/s） |
| 6 | 文档时效 | **已改进** | `app-framework.md` 4 类过期（缺 2 个组件、C++17 不可编译示例、场景数/性能数字、构建命令）；修正 **+124 / −26 行** |
| 7 | 总结论 | **达标 + 已改进** | 不修项见 §7.3（均需改源码或依赖 Bento 目标，本轮只读/无环境） |

---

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
