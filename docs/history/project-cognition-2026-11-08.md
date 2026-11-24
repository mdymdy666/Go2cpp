# 项目认知基线（2026-11-08 晚）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 用途：主 agent / 接手 agent 的**唯一事实入口**。带「实测」的数字都能用 §4 的命令复跑。
> 基线：HEAD `152b6c7`（分支 `feat/isolated`），真树 `/UserData/CodexWorkSpace/Go2cpp`。
> 本文只回答「是什么 / 多大 / 能干什么 / 缺什么」；各模块契约细节在 `docs/modules/*.md`，不在这里重复。

## 1. 一句话与规模

Go2Cpp = 「Go 运行时能力 → C++17」：GMP 调度 + 有栈 Fiber + Channel/sync/Context/Timer + epoll(ET) IO +
libc Hook + 网络协议栈（HTTP/1.1、HTTP/2、WS、SSE、QUIC 薄封装）+ 存储/缓存/RPC/分布式/媒体 +
公网传输（bento UDP 可靠层、p2p NAT 穿透、relay、tunnel）+ MCP 框架 + 两个业务 demo（抖音/B 站）。

| 项 | 数值（实测 2026-11-08） | 复跑 |
|---|---|---|
| 实现（src + include） | **25.8 万行 / 594 文件** | `find src include -name '*.cpp' -o -name '*.hpp' \| xargs wc -l \| tail -1` |
| 测试 | **27.3 万行 / 588 文件** | 同上换 `tests`（含 .py/.sh/.go） |
| CMake | 343 target（125 库 + 218 可执行）、50 个 `option()` | `grep -c 'add_library\\|add_executable' cmake/*.cmake CMakeLists.txt` |
| ctest（全量 profile） | **292 项** | `ctest --test-dir .build-bento-wsl -N \| tail -1` |
| 全量构建 | 244 步 exit 0、零告警（`-Wall -Wextra -Wpedantic -Werror`） | `cmake --build .build-bento-wsl -j8` |
| 最近 3 天提交 | 65 个（公网 P0 → 跨平台 → 可裁剪性） | `git log --since=2026-11-06 --oneline \| wc -l` |

## 2. 模块地图（30 个 `src/` 模块，按实现行数降序）

行数 = `src/<m>` + `include/go2cpp/<m>` 的 cpp+hpp 合计。

| 模块 | 行数 | 职责（一句） | target |
|---|---:|---|---|
| bento | 52,221 | UDP 上自建可靠层：Link(1:1)/PeerHub(1:N)、16B 帧、SACK、FEC、BBR+Pacer、0-RTT | `go2cpp_bento_*` |
| concurrency | 34,628 | GMP 调度器、有栈 Fiber（growable 栈）、Channel/Select、sync、Context、Timer、Future | `go2cpp_{scheduler,fiber,channel,sync,context,future}` |
| network | 26,053 | IOManager(epoll ET)、Socket、HTTP/1.1、HTTP/2、WS、SSE、TLS、LD_PRELOAD Hook | `go2cpp_{io,network,hook}` |
| os | 19,749 | File/Dir/Env、Process/Spawn、G2CF 通道、PTY、共享内存、Supervisor、os::monitor | `go2cpp_os`（monitor 独立） |
| debug | 16,064 | 事件环、DebugServer、Doctor 在线诊断（等待图/死锁判定） | `go2cpp_{debug,debug_event}` |
| media | 14,027 | X11 采集 → 编码 → Bento 传输 → 解码 → 渲染 | `go2cpp_media`（默认 OFF） |
| app | 11,497 | 应用层流框架（9B 帧头/两级窗口/WFQ/资源分块）+ gateway/realtime_room | `go2cpp_app`（默认 OFF） |
| storage | 11,344 | SQLite DB/ORM + KV 引擎 | `go2cpp_storage_*` |
| tools | 8,909 | error 链、defer/panic/recover、迁移、回放、持久化原型、CLI | `go2cpp_{error,control_flow,...}` |
| json | 8,836 | 自研 JSON：Parser/Document/Writer/JsonBuilder/Decimal（已删 nlohmann） | `go2cpp_json` |
| p2p | 8,205 | STUN/TURN/ICE/打洞；`P2PChannel` 热切换 + 本端 socket 重建 | `go2cpp_p2p` |
| tunnel | 7,074 | HTTP 反向代理穿透：12B `TUNL` 帧、mux、8MiB/流队列 | `go2cpp_tunnel` |
| distributed | 6,782 | NodeId / Trace / 选主 / 分布式锁 / 注册表 | `go2cpp_distributed` |
| config | 6,503 | `ConfigVar<T>`、INI、两阶段热加载事务、SO manifest | `go2cpp_config` |
| rpc | 5,150 | RPC 框架 | `go2cpp_rpc` |
| reflect | 5,036 | 反射与 JSON 编解码 | `go2cpp_reflect` |
| rd_net | 4,873 | JinShan 独立底座：EventLoop/Socket 四态/协议 | `go2cpp_rd_net` |
| logging | 3,677 | Filter→Formatter→Sink、BufferedSink、热加载 | `go2cpp_log` |
| metrics | 3,091 | Counter/Gauge/Histogram、Prometheus 文本导出 | `go2cpp_metrics` |
| hash | 2,941 | SHA-256/MD5/CRC 等 | `go2cpp_hash` |
| relay | 2,623 | 字节中继：RelayPipe(256KiB 有界队列)/Hub/Lease | `go2cpp_relay*` |
| bufio | 2,622 | 带缓冲读写（Reader/Writer） | `go2cpp_bufio` |
| encoding | 2,500 | base64/hex/CSV | `go2cpp_encoding` |
| compress | 2,189 | gzip/zlib | `go2cpp_compress` |
| path | 2,103 | 路径处理 | `go2cpp_path` |
| math | 1,400 | 数学函数 | `go2cpp_math` |
| container | 1,336 | 小容器（KInlineVector 等） | `go2cpp_container` |
| net | 1,092 | **G2 重排直方图 + G4 自适应 FEC**（纯计算，无 IO） | `go2cpp_{reorder_histogram,fec_controller}` |
| frame | 729 | 通用帧编解码 | `go2cpp_frame` |
| platform | **623** | `WakeEvent`/`LastError`/`SteadyClock`/`AtomicRename`/`SetReuseAddr`（**零依赖**） | `go2cpp_platform` |

### 2.1 成熟度分档（2026-11-08 服务层调研，按测试覆盖 + 契约稳定性判）

| 档 | 模块 | 判定依据 |
|---|---|---|
| **生产** | json / config / logging / metrics / os / tools | 有测试且契约稳定；`os` 仅 Linux（Windows 零实机） |
| **有条件** | mcp / rpc / storage / media | 功能齐但缺关键能力：mcp 无 TLS/持久化（默认 OFF）、storage SQLite 单写者且默认 OFF、media 无生产级编码器 |
| **原型** | app / distributed | app 是 demo 级（Gateway 一连接一请求、队列满静默 close）；distributed 重启即丢租约/epoch/fencing、无协议版本协商、单锁串行 |

## 3. 依赖分层（`docs/modules/low-dependency-architecture.md` 为契约）

```
L0 零依赖: platform / error / math / rand / control_flow
L1 只依赖 L0: json / log / config / sync / context
L2 依赖 L1: io / channel / scheduler / fiber
L3 依赖 L2: network / os        ← network 应拆出 net_addr 下沉到 L1（P0 待办）
L4 组合: runtime（INTERFACE，可选）
```

**现状**：`platform` / `error` / `json` 已可单独使用（有 `examples/minimal/{json,platform}` + `ldd` 零命中验证）；
`network` 仍把 `address.cpp`/`byte_array.cpp`（零依赖）捆在 `go2cpp_network`，拖 io+context+scheduler+sync；
`os_monitor` 疑似不需要 `scheduler`（未验证）。

## 4. 构建与测试（派活的命令口径）

### 4.1 主 build 目录与 profile

| profile | 配置 | ctest | 文档登记 |
|---|---|---:|---:|
| `bento+mcp+runtime` | `.build-bento-wsl`：Release + `BUILD_TESTS`/`WITH_BENTO`/`WITH_MCP`+`MCP_BUILD_TESTS`/`WITH_APP`/`WITH_P2P`/`WITH_SQLITE`=ON | **292**（实测） | 288（**缺 4**） |
| `bento+mcp` | `WITH_BENTO`+`WITH_MCP`，`BUILD_TESTS=OFF` | 83（推断） | 81 |
| `mcp+osmon` | `WITH_MCP`+`BUILD_OS_MONITOR_TESTS=ON`，`BUILD_TESTS=OFF` | 22（推断） | 21 |

### 4.2 常用命令

```bash
cmake -S . -B .build-<name> -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON
cmake --build .build-<name> -j8
bash scripts/check_build_freshness.sh --repo . --build-dir .build-<name>   # 必须先过
ctest --test-dir .build-<name> -j4
ctest --test-dir .build-<name> -R p2p --output-on-failure                    # 单模块
```

### 4.3 门禁（失败含义）

| 门禁 | 查什么 | 失败含义 |
|---|---|---|
| `scripts/ci.sh` | configure→build→freshness→ctest（`--full` 加 ASan + `verify_metrics --quick`） | 任一步 exit 1 |
| `scripts/check_build_freshness.sh` | R0 产物缺失 / R1 源码新于产物 / R2 exe 旧于其 NEEDED 的 `.so` | 「旧 exe + 新 so」→ 假 SEGFAULT/假复现 |
| `docs_consistency`（`mcp/tests/test_docs_consistency.py`） | ctest 总数、逐项名集合、README 工具数、`N/N passed` | 文档滞后于新增 ctest（**当前就红**） |
| `tools/verify_metrics.sh` | 16 条 ledger 台账复现（`--quick` 4 条） | 有 STALE → 性能声明不可信 |
| `scripts/check_infra_usage.sh` | `src/` 禁裸 `printf`/`std::cout`/`getenv` | 违规 exit 1 |

## 5. 验收口径（强制，来自 `docs/engineering-standards.md` + `docs/correctness-standards.md`）

- **对标工业库**：每个大模块要有 `docs/reports/vs-<module>.md` 对比矩阵；性能 ≥ 工业库 80%（并发 ≥ Go 90%）。
- **正确性**：逐字节一致（序列化/协议）、压测 **≥1e7 操作 0 错误**、ASan/UBSan 干净、随机 ≥1000 轮、真实场景 ≥5、边界 7 类全测。
- **简洁**：模块 ≤2000 行、公共接口 ≤15 方法；**优化顺序：架构 > 汇编**。
- **数字可复跑**：给 5 轮中位 + CV<5%，注明 profile/命令/commit；性能结论只走 `verify_metrics.sh` 口径。

## 6. 主线与状态

| 主线 | 状态 | 关键事实 |
|---|---|---|
| **公网 P0**（`docs/plans/public-network-p0.md`） | G1/G2/G3/G4 四个算法库 + socket 重建**都有 commit 和单测**，但 **G1/G2/G4 未接入任何传输路径**（见 §7） | 只有 G3 与本端 socket 重建真正生效 |
| **跨平台（Windows）** | 12 项代码适配完成（`platform/` 5 件、`CreateFiber`、`WSAPoll`、`CreateProcessW`、`int→intptr_t` …），**零实机验证** | 本机无 `cl.exe`/CMake(Windows)/MinGW，`cmake -B build-win` 无法起步 |
| **可裁剪性** L0–L4 | 契约 + 审计 + 2 个最小示例（json/platform）已交付 | P0 待办：`net_addr` 拆分、`os_monitor` 去 scheduler |
| **douyin**（`app/douyin`） | 10 服务（28080 + 29101–29109）、E2E 42 用例（文档记录 42 passed）、`\uXXXX` 已修 | 缺口：分布式 P1–P5 未开始、压测指标只有目标值、`/api/feed` 不返回 `liked` |

## 7. 文档债与真实缺口（已逐条核实）

| # | 问题 | 证据 | 严重度 |
|---|---|---|---|
| D1 | **G1/G2/G4 有库没接线**：`BweGcc`/`ReorderHistogram`/`FecController` 只出现在自身 .cpp/.hpp，无外部调用者 | `grep -rn` 全仓；`congestion.cpp` 只跑 BBR | **高**（公网能力名存实亡） |
| D2 | **G1 缺反馈通道**：`protocol.hpp` 只有 11 种帧，ACK 只带 `ack_seq`/`ack_bits`/SACK 位图，无逐包到达时间回显 | `include/go2cpp/bento/net/protocol.hpp:123-143` | **高**（GCC 无法闭环） |
| D3 | ~~p2p 中继静默断流~~ **已修 `b2725b8`**：Recv 线程按 lifetime/3 调 `Refresh()`，`P2PStats` 加 sent/failed；反证 12 FAIL | `p2p_channel.cpp`、`tests/p2p/test_relay_refresh.cpp` | 已闭环 |
| D4 | 公网验收未做：所有数据都是 loopback，无 `tc netem`（1–20% 丢包 × 20–300 ms）矩阵 | 无报告 | 高 |
| D5 | ~~文档行号漂移~~ **已修 `70e03f9`**：按符号重锚 30+ 处，无符号区间标注「以符号为准」 | `docs/modules/*.md`、`user/deep/*.md` | 已闭环 |
| D6 | ~~默认值文档写错~~ **已修 `70e03f9`**：`collect_metrics=false`、`fiber_stack_size=128 KiB` 均带源码行号 | `docs/modules/scheduler.md:82/91` | 已闭环 |
| D7 | ~~`deep/02-network.md` 机制写错~~ **已修 `70e03f9`**：`ET+ONESHOT` 计数清零，`__wrap_*` 改 LD_PRELOAD+dlsym | `user/deep/02-network.md` | 已闭环 |
| D8 | `docs_consistency` **部分修**：登记已同步到 294（6 个新用例入地图，28/30 断言过）；剩 2 条 `N/N passed` 因当前非全绿（287/294）无法诚实满足 → 需先修 `fiber_stack_limit_full`/`monitor_capacity` | `docs/testing.md`、`README.md`、`mcp/tests/test_docs_consistency.py` | 中（转绿依赖 T5） |
| D9 | 并发/IO 域**没有 checks 数记录**（HANDOFF 里的 27631/1,150,892 是 `tests/json` 的） | `docs/HANDOFF-2026-11-08.md` §2.1 | 低 |
| D10 | `fiber_stack_limit_full` 稳定失败、`monitor_capacity` 已知基线失败、`io_wait_many_demo` 并发 flaky | 本轮全量 ctest 292 项：288 passed / 4 failed | 中 |
| D11 | **`APP`/`MEDIA`/`MCP`/`SQLITE`/`LEVELDB` 默认全 OFF**——不加 `-D` 改完不生效，且不会有编译错误提示 | `Go2CppApp.cmake:20`、`Go2CppMedia.cmake:17`、`CMakeLists.txt:52`、`Go2CppStorage.cmake:16`、`Go2CppLevelDb.cmake:19` | **高**（派活第一个坑，仍未消除） |
| D12 | 测试盲区：`os` 的 Process/PTY/Pool 无 ctest；`tests/json` 18 测试未注册 ctest；`tools-{migration,cli,replay}` 是 SKIP **不是通过** | `user/deep/15-os.md:293`、`cmake/Go2CppTests.cmake` 无 json、ctest 4 项 SKIP | 中 |
| D13 | ~~`docs/modules.md` 附录与 `12-app.md` 的接入状态过时~~ **已修 `70e03f9`**：改为 grep 符号定位 | `docs/modules.md`、`user/deep/12-app.md` | 已闭环 |
| D14 | distributed 重启丢租约/epoch/fencing、无协议版本协商、单锁串行 | `user/deep/09-distributed.md` §2.9 | 中（原型级，暂不阻塞主线） |

## 8. 任务池（按价值/风险排序，供派活）

| # | 任务 | 价值 | 风险 | 验收 |
|---|---|---|---|---|
| **T1** | **公网接线**：G2 接 `ReliableChannel` 判丢、G4 接 FEC 冗余度、G1 接 `CongestionController`（需先定反馈通道） | 把四个「名义完成」变成真实能力 | 高（动 bento 核心 + 协议） | netem 矩阵下重传率/吞吐/p99 有前后对比 |
| **T2** | ~~p2p 中继续租~~（**已完成 `b2725b8`**）；相邻缺陷：`GatherCandidates→Connect` 超 lifetime 时 `allocated()` 仍 true、`TryRelay` 不重新 Allocate | 修真 bug | 低 | 中继会话 >60 s 不断；单测覆盖 |
| **T3** | 可裁剪性 P0：~~拆 `go2cpp_net_addr`~~（**已完成 `76dbd9d`**，`nm -u`/`ldd` 均 0）；剩 `os_monitor` 去 scheduler + 补其余 `examples/minimal/<module>` | 用户核心诉求 | 低 | `ldd` 零命中 scheduler/fiber |
| **T4** | **文档债**：D5/D6/D7 的行号与默认值、并发域补 checks 记录 | 防「按文档改代码」出错 | 低 | 逐条 `file:line` 复查 |
| **T5** | **门禁转绿**：先修 D10 三个失败，再按 §4 登记 292 并写 `292/292 passed` | 工程健康 | 中 | `ctest -R docs_consistency` 绿 |
| **T6** | **Windows 实机**：装 VS Build Tools + CMake 后 `cmake -B build-win` 小 profile | 唯一未验证的平台 | 阻塞（无工具链） | 记录编译器版本 + 完整命令行 |
| **T7** | douyin 分布式 P1–P5（服务发现/分片/压测） | 业务纵深 | 中（用户已暂停） | 需用户明确指令 |

## 9. 派活手册（硬约束）

1. **真树**：`/UserData/CodexWorkSpace/Go2cpp`；`E:\\CodexWorkspace\\Go2Cpp` 是旧副本（无 `src/`），改了不生效。
2. **独立 build 目录**（`.build-<agent>`），禁共用；构建后先过 `check_build_freshness.sh` 再跑 ctest。
3. **文件所有权**：派单写明「只能改这些路径」；共享头（`error.hpp`/`reflect.hpp`/`parser.hpp`）同一时刻只 1 个 agent。
4. **提交**：`git add <具体文件>` + `git commit -m "..." <具体文件>`；禁 `git add -A`、裸 commit。
5. **数字**：给 profile + 精确 `-D` 列表 + commit hash；测试给 checks 数；性能给 5 轮中位 + CV<5%。
6. **新增/删除 ctest 必须同步** `docs/testing.md`（表+标题+地图+构成）与 `README.md`，否则 `docs_consistency` 必红。
7. **汇报**：≤8 行，五段式（结论/完成内容/证据/下一步/待确认）；不贴大段日志。
8. **禁止**：PowerShell；WSL 内 `git push`（必失败，push 走 Windows 侧 Python 脚本）。
9. **默认 OFF 的模块**（`app`/`media`/`mcp`/`sqlite`/`leveldb`）必须在 configure 时显式 `-D` 打开——否则「改完不生效」且没有任何报错（见 D11）。
10. **动了 ctest 集合**（增删用例/新 target）必须同一次改动同步 `docs/testing.md` 与 `README.md`，否则 `docs_consistency` 必红（见 D8）。
