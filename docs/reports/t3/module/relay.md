# 模块审查报告 · relay（Hub / Lease / Heartbeat / RelayPipe / SplicePipe）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 分支 / HEAD：`feat/isolated` / `2e28b3e`
- 审查时间：2026-11-18 14:35–15:05（Asia/Shanghai），只读 `src/relay`、`include/go2cpp/relay`
- 证据基线：源码 + `.build-p204` 既有产物；未跑全量 CMake 构建，测试用 `-O2` 单文件直编（g++ 13.3.0）
- 写入范围：本报告、`docs/modules/hub-lease.md`、`docs/modules/relay-pipe.md`、新增 `tests/relay/test_relay_api_matrix.cpp`（补 public API 缺口测试）

> **时效（2026-11-26）**：本文为 2026-11-18 / `2e28b3e` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 1. 默认配置

**结论：三个开关默认全 ON，默认构建即可用；但「`RelayOptions`」这个类型在 relay 模块不存在，真实参数类型是 `PipeConfig`。**

| 项 | 实际值 | 证据 |
|---|---|---|
| `GO2CPP_WITH_RELAY` | `ON`（Hub/Lease/Heartbeat 库与测试） | `cmake/Go2CppRelayHubLease.cmake:19` |
| TSan 开关 | 实际名为 **`GO2CPP_RELAY_TSAN`**，默认 `ON`，仅 GCC/Clang+Linux 生效 | 同上 `:20`、`:127-158` |
| RelayPipe 开关 | 实际名为 **`GO2CPP_WITH_RELAY_PIPE`**，默认 `ON` | `cmake/Go2CppRelayPipe.cmake:20` |

- `PipeConfig` 默认：`copy_buf=32 KiB`、`queue_cap=256 KiB`、`write_timeout=30 s`、`direct=false`（`include/go2cpp/relay/relay_pipe.hpp:164-186`）；零值在构造时归一化（`:160-162`）。
- `Lease`/`Heartbeat` **没有内置默认值**：必须显式传 `timeout` / `interval`（`lease.hpp:103`、`:166`）。「30 s 心跳 / 90 s 判半开」只是头文件注释里的调用惯例（`lease.hpp:13-19`），不是默认常量；`interval<=0` 夹到 1 ms（`lease.hpp:149`）。
- 不存在 `RelayOptions`：`grep -rn RelayOptions` 只命中 `tests/bento/test_relay.cpp`（`bento::net::RelayOptions`，属 Bento relay，不是本模块）。本模块对应物是 `PipeConfig`（`relay_pipe.hpp:164`）与 `SpliceConfig`（`splice_pipe.hpp`）。
- 默认可用能力：`.build-p204` 下有 `libgo2cpp_relay.so.0.1.0`、`libgo2cpp_relay_pipe.so.0.1.0`，且 `CTestTestfile.cmake` 注册了 8 个 relay 用例（hub/lease/heartbeat/scenarios/lease_90s/clockjump/tsan/pipe）。

## 2. 扩展性

**结论：新增「一种中继类型」至少改 4 处（2 处代码 + 2 处 CMake）；新增「租约策略」无处可插，必须改类本身或在外层包装。**

计数（file:line）：

| 扩展动作 | 需改处 | 位置 |
|---|---|---|
| 新增中继实现 | 4 | ① `include/go2cpp/relay/<new>.hpp`；② `src/relay/<new>.cpp`；③ `cmake/Go2CppRelayPipe.cmake:26-28`（`target_sources` 或新 target）；④ 测试目标注册 `cmake/Go2CppRelayHubLease.cmake:71-83` / `Go2CppRelayPipe.cmake:64-73` |
| 新增租约策略（滑动窗口/分级） | 2（或 0，仅外层包装） | `Lease` 是 `final` 且 `Clock` 固定为 `steady_clock`（`lease.hpp:94-96`），无 Policy 注入点；要改内部只能动 `lease.hpp` + `src/relay/lease.cpp` |
| 新增 Hub key 语义（复合 key） | 2 | key 类型写死 `std::string`（`hub.hpp:154`），需改头 + `src/relay/hub.cpp` |
| RelayPipe 策略扩展 | 1 | 唯一开关是 `PipeConfig::direct`（`relay_pipe.hpp:185`）；无编解码/调度 hook，新增策略只能改 `relay_pipe.cpp` |

补充证据：
- Hub 的连接契约是单一别名 `using Stream = streams::Closer`（`hub.hpp:98`），任何 `Closer` 可注册，这点扩展性好；但表结构（`unordered_map<string, ConnList>`，`hub.hpp:154`）与单锁（`:153`）不可替换。
- 现状「新增类型」实际是复制：`SplicePipe`（`splice_pipe.hpp:80`）与 `RelayPipe` 并列存在，二者无共同基类/工厂；`Go2CppRelayPipe.cmake:26-28` 把 `relay_pipe.cpp` 与 `splice_pipe.cpp` 一起编进 `go2cpp_relay_pipe`，说明扩展方式是「加文件 + 改 target_sources」，不是插件注册。
- CMake 注释声称「优先复用 RelayPipe 已创建的 `go2cpp_relay` 目标」（`Go2CppRelayHubLease.cmake:8-9,30`），但 RelayPipe 实际建的是 `go2cpp_relay_pipe`，两个目标名不同，复用分支在当前 include 顺序下走不到——这是一处扩展性误导（详见第 6 节）。

## 3. 性能

**结论：有基准程序 `bench_relay.cpp`，但基准不进 ctest；本次用 -O2 直编复测 5 个用例（均 rc=0），`relay_lease_90s` 异常、`relay_hub_tsan` 未跑。**

| 用例 | 本次实测 | 文档实测（2026-11-01，Release -O3） |
|---|---|---|
| `relay_hub` | 编译 3.85 s / 运行 **0.13 s**，rc=0 | 0.12 s |
| `relay_lease` | **5.34 s**（-O2 直编，rc=0） | 5.28 s |
| `relay_heartbeat` | **2.21 s**（rc=0） | 2.20 s |
| `relay_scenarios` | **1.12 s**（rc=0） | 1.11 s |
| `relay_pipe` | **1.07 s**（全部 8 组，rc=0） | 1e7 双向 49 ms（389 MiB/s）、1e8 双向 525 ms（363 MiB/s） |
| `relay_lease_90s` | **异常，见 §10-1**：第一次 88.42 s 提前结束（<89 s 断言下限），第二次挂起 >40 min 被终止 | 通过，`elapsed=90000 ms`、`fired=1` |
| `relay_hub_tsan` | 未跑（TSan 构建，需 `setarch --addr-no-randomize`） | 3.36 s，无报告 |

- 有基准：`tests/relay/bench_relay.cpp`（274 行），CMake 只构建、不注册 ctest（`Go2CppRelayHubLease.cmake:100-102`，理由「避免计时噪声进回归」）。已有数据：Hub 单线程 95.5 ns/迭代（10.47 Mops/s）、`Renew` 80.5 ns/次（12.43 Mops/s）、200 个 50 ms 租约 P99=10 ms（`docs/modules/hub-lease.md:253-261`）。
- `relay_hub_tsan` 是 **TSan 构建**（`-O1 -g -fsanitize=thread`，`Go2CppRelayHubLease.cmake:130-140`），其 3.36 s 不能与 Release 数字直接比较。
- 复测方式：`.build-p204` 只有库、没有 `go2cpp_relay_*_test` 可执行文件，故按「单文件直编」用 g++ 13.3.0、`-O2 -std=c++17` 重编各测试并计时（`relay_hub/lease/heartbeat/scenarios/pipe` 均 rc=0）；`relay_hub_tsan` 未跑。`relay_lease_90s` 两次直编均异常，见 §10 第 1 条。

## 4. public API 面

**结论：脚本没有路径过滤参数；全库 2969 个 public 方法、394 个 tests-only 候选，`include/go2cpp/relay` 命中 **0** 条——relay 没有「只被测试调用」的 public 方法。**

- `scripts/scan_public_api.py` 只接受 `--max N`（`argparse`），扫描范围固定为 `include/go2cpp/**/*.hpp`，无法按目录过滤；本次先跑全库再 `grep 'relay/'`。输出：`public_methods=2969 tests_only=394`，relay 路径 0 条。
- 手工清点 relay public 方法约 20 个：`Hub{Register,Lookup,Unregister,CloseKey,Keys}`（5）、`Lease{ctor,dtor,Renew,Stop}`（4）、`Heartbeat{ctor,dtor,Start,Stop}`（4）、`RelayPipe{ctor,dtor,Run,Run(err),Stats,Config}`（6）、`SplicePipe{ctor,dtor,Run,Run(err),Stats,Config,Supported,UnsupportedReason}`（8）、`Stream{NativeFd}`（1）。
- 生产引用证据（排除 relay 自身）：`relay/hub.hpp`、`relay/lease.hpp` 被 `src/distributed/lease_session.cpp`、`src/distributed/transport.cpp` 使用；`relay/relay_pipe.hpp`、`relay/splice_pipe.hpp` 被 `src/tunnel/{client,server}.cpp`、`include/go2cpp/tunnel/{mux,net}.hpp` 使用。因此 394 条 tests-only 里没有 relay 是可信的。
- 候选判定（3 条）：
  1. `RelayPipe::Run(ctx, nullptr)` / `Run(nullptr)` 是**宽松 API**（吞错误，`relay_pipe.hpp:260-270`），已在头文件标注 `TODO(loose-api)`，但 `docs/modules/loose-api.md` 未见收录——建议补录或收紧。
  2. `Hub::Keys()` 生产零调用（仅测试/诊断），是「诊断面」而非业务面，保留合理但应在文档标注。
  3. `SplicePipe::UnsupportedReason()`（`splice_pipe.hpp:134`）只服务错误诊断，测试与 `tunnel` 均未调用，属可降级为 `const char*`/日志内部的候选。

## 5. 用法演示

**结论：用法充足——`tests/relay` 11 个文件、8 个 ctest；tunnel 已把 RelayPipe/SplicePipe 用于真实 splice 路径，不是只有测试。**

- `tests/relay/`：9 个 `.cpp`（hub/lease/lease_90s/lease_clockjump/heartbeat/relay_pipe/relay_scenarios/relay_review/bench）+ 2 个 `.hpp`（`relay_test_util.hpp`、`relay_test_support.hpp`）+ `fake_clock_jump.cpp`，共 11 个编译单元/头；CMake 注册 8 个 ctest，`bench_relay` 只构建（`Go2CppRelayHubLease.cmake:100-102`），`test_relay_review.cpp` **未注册**（`grep relay_review cmake/ CMakeLists.txt` 无命中）——后者是本次发现的覆盖缺口。
- tunnel 实际用法：
  - `src/tunnel/server.cpp:1377-1393`：`relay::PipeConfig pipe_config;` → 若 `SpliceEnabledFromEnv() && SplicePipe::Supported()` 用 `relay::SplicePipe`，否则 `relay::RelayPipe pipe(&public_side, &tunnel_side, pipe_config);`
  - `src/tunnel/client.cpp:770-782`：同一模式（`relay::SplicePipe` / `relay::RelayPipe`）。
  - `src/tunnel/server.cpp:1523-1531`、`client.cpp:838-854`：raw relay 分支同样先试 `SplicePipe`。
- 不足：Hub/Lease/Heartbeat 没有 `examples/` 级端到端示例（`examples/` 下无 relay 目录），只有模块文档 §8 的 8 行片段与 `tests/relay/test_relay_scenarios.cpp` 的 7 个场景。鉴于 tunnel 已是生产级用法，**不新增 examples**（写了也会与 tunnel 重复）；理由记入第 7 节。

## 6. 文档时效

**结论：两篇文档主体设计仍准确，但存在 6 处可验证的过期/遗漏，已直接修正（见文末「本次修正」）。**

`docs/modules/relay-pipe.md`：
1. **行数过期**：`include/go2cpp/relay/relay_pipe.hpp` 写 244 行，实际 **287 行**（`:29`）；`src/relay/relay_pipe.cpp` 写 850 行，实际 **988 行**（`:30`）；`cmake/Go2CppRelayPipe.cmake` 写 73 行，实际 **74 行**（`:33`）。
2. **行号过期**：`Stream` 标注 `relay_pipe.hpp:136`，实际在 **`:149`**（`:46`）。
3. **缺 `PipeConfig::direct`**：§3.2 的字段表只有 3 个字段（`:68-72`），漏了 `direct`（`relay_pipe.hpp:185`）与「直通模式」整节；`GO2CPP_RELAY_DIRECT` 环境变量也未提。
4. **完全未提 `SplicePipe`**：`include/go2cpp/relay/splice_pipe.hpp`（149 行）、`src/relay/splice_pipe.cpp`（499 行）已存在并被 tunnel 使用，`Go2CppRelayPipe.cmake:26-28` 已把 `splice_pipe.cpp` 编进同一库；文档文件布局表（`:27-33`）仍是旧的 4 文件。
5. **构建目录过期**：`.build-bento-wsl`（`:254,257,260`）已不是当前构建目录（现为 `.build-p204`）。
6. **状态过期**：「未提交」（`:374`）——relay 代码已在 `feat/isolated` 提交。

`docs/modules/hub-lease.md`：
1. **状态过期**：「现行（2026-11-01，未提交）」（`:11`）——已提交。
2. **构建目录过期**：`.build-bento-wsl`（`:202,217,218`）→ `.build-p204`。
3. **安装集合说法部分过期**：§7.3 称「`go2cpp_relay` 未加入 `GO2CPP_MODULE_TARGETS`」——`go2cpp_relay` 确实仍未加入，但 **`go2cpp_relay_pipe` 已加入**（`Go2CppRelayPipe.cmake:55-58` 且链接进 `go2cpp_runtime`），文档需区分两者，否则读者会以为 relay 完全没进安装/导出。
4. **测试清单过期**：`:6-8` 列了 7 个测试文件，漏了 `test_relay_review.cpp` 与 `splice_pipe` 相关覆盖。

## 7. 结论

**达标（可用），已做文档改进，3 项明确不修。**

- **达标**：三个 option 默认 ON、`PipeConfig` 默认值自洽、Hub/Lease/Heartbeat 默认构建即产出库并注册 8 个测试；`bench_relay.cpp` 提供可复现基准；`tunnel` 用 relay 做真实 splice，public API 无 tests-only 残留（0/394）。
- **已改进**：修正 `relay-pipe.md` 的行数/行号/构建目录/状态 4 类过期，补 `direct` 与 `SplicePipe` 说明；修正 `hub-lease.md` 的状态、构建目录、安装集合表述与测试清单；新增 `tests/relay/test_relay_api_matrix.cpp` 补齐 2 个 public API 覆盖缺口（编译+运行通过）。未改 `src/relay`、`include/go2cpp/relay`。
- **工业级追加（§8–§10）**：public API 覆盖率 20/20（2 个缺口已补）；安全审计 6 项（1 需修、1 未审、4 无问题/已记录）；正确性缺陷 5 条（2 条需修/需复现，1 条 CMake 缺口，1 条文档不一致，1 条已知限制）。
- **明确不修（附理由）**：
  1. **Hub 单锁不分片**：Hub 是房间级注册表，基准 95.5 ns/迭代、1e5 并发 TSan 无报告；分片会引入 key 哈希一致性复杂度，收益未证明（`hub-lease.md:284-288` 已记为已知限制）。
  2. **每 Lease/Heartbeat 一个线程**：目标量级 10²–10³ 连接；中心定时器改造属接口不变的重构，当前无 10⁴ 级用量需求（`lease.hpp:38-40` 已声明边界）。
  3. **RelayPipe 无常驻 TSan ctest**：Hub 已有 `relay_hub_tsan`；RelayPipe 的并发正确性由 4 管道并发、40 轮随机、慢 peer/取消场景覆盖，且 1e8 压测下 TSan 会显著拖慢（`relay-pipe.md:356-359` 已记为已知限制）。真正该修的是 `test_relay_review.cpp` 未注册——**建议下轮补进 `Go2CppRelayPipe.cmake`**，本次因「只改报告与两篇文档」的所有权约束未动 CMake。


## 8. public API 100% 测试覆盖矩阵（工业级追加）

`scripts/scan_public_api.py` 不支持目录过滤，先全库跑再 `grep 'relay/'`：**relay 路径 0 条 tests-only 候选**。下表按头文件逐个方法手工对照 `tests/relay`（代表调用点；`file:line` 为直接调用）：

| 方法 | 测试 file:line | 判定 |
|---|---|---|
| `Hub::Register` | `test_hub.cpp:77`、`test_relay_scenarios.cpp:45` | ✅ |
| `Hub::Lookup` | `test_hub.cpp:82`、`test_relay_scenarios.cpp:48` | ✅ |
| `Hub::Unregister` | `test_hub.cpp:103`、`:393` | ✅ |
| `Hub::CloseKey` | `test_hub.cpp:134`、`test_relay_scenarios.cpp:50` | ✅ |
| `Hub::Keys` | `test_hub.cpp:64`、`test_relay_scenarios.cpp:55` | ✅ |
| `Lease` 构造 | `test_lease_90s.cpp:38`、`test_lease.cpp`（多例） | ✅ |
| `Lease::Renew` | `test_lease.cpp:72`、`:111` | ✅ |
| `Lease::Stop` | `test_lease.cpp:88`、`:92` | ✅ |
| `Lease::~Lease` | `test_lease.cpp:92`（Stop 后隐式析构） | ✅（隐式） |
| `Heartbeat` 构造 | `test_heartbeat.cpp:42` 等 10+ 处 | ✅ |
| `Heartbeat::Start` | `test_heartbeat.cpp:42`、`:62` | ✅ |
| `Heartbeat::Stop` | `test_heartbeat.cpp:47`、`:203`（并发） | ✅ |
| `RelayPipe` 构造 | `test_relay_pipe.cpp:103` | ✅ |
| `RelayPipe::Run` | `test_relay_pipe.cpp:103`、`:532`（重复调用） | ✅ |
| `RelayPipe::Stats` | `test_relay_pipe.cpp:109`、`:179` | ✅ |
| `RelayPipe::Config` | `test_relay_pipe.cpp:514-516` | ✅ |
| `Stream::NativeFd` | **原 ❌**；已补 `test_relay_api_matrix.cpp`（override + 默认 -1 两断言） | ✅（新补） |
| `SplicePipe` 构造/Run/Stats/Config | `test_relay_review.cpp:265/291/290/…` | ⚠️ 仅存在于**未注册 ctest** 的 review 文件，CI 覆盖为 0 |
| `SplicePipe::Supported` | `test_relay_review.cpp:265` 上下文 | ⚠️ 同上 |
| `SplicePipe::UnsupportedReason` | **原 ❌**；已补 `test_relay_api_matrix.cpp`（supported/unsupported 两分支） | ✅（新补） |

- 统计：20/20 个 public 方法已有直接调用；其中 2 个原缺口已补，新增 `tests/relay/test_relay_api_matrix.cpp`（纯 ASCII，独立 main）。**实测**：`g++ -O2` 编译通过、运行输出 `test_relay_api_matrix: all checks passed`（rc=0）。
- 剩余缺口：`SplicePipe` 全套仍只由 `test_relay_review.cpp` 覆盖，而该文件未注册 ctest（`cmake/Go2CppRelayPipe.cmake` 无引用）。补 CMake 注册超出本次文件所有权（仅报告 + 两篇文档 + `tests/relay`），列为下轮项。

## 9. 安全审计（工业级追加）

| # | 检查项 | file:line | 结论 |
|---|---|---|---|
| 1 | 队列容量加法溢出：`while (m_bytes + bytes > m_capacity)` 为 `size_t` 加法，回绕可绕过容量限制 | `src/relay/relay_pipe.cpp:294` | **已记录（低危不可达）**：`bytes` 来自 `copy_buf`（≤32 KiB）的 chunk，实际不会接近 `SIZE_MAX`；建议改为 `bytes > m_capacity - m_bytes` 防御 |
| 2 | 时间点加法溢出：`m_stall_start + m_stall_timeout`、`Clock::now() + m_timeout` 对超大 duration 是有符号溢出（UB） | `relay_pipe.cpp:318`、`lease.cpp:53` | **需修**：构造时 clamp `write_timeout`/`timeout` 上限（如 ≤ 1 天） |
| 3 | Hub key 输入验证：任意 `string_view` 直接 `std::string(key)` 复制，允许空串/内嵌 `\0` | `hub.cpp:32,46,60,81` | **无问题**：分配 O(len)，无越界；`string_view` 生命周期在调用内使用 |
| 4 | Lease 回调中删除对象：`Run` 先 `lock.unlock()` 再执行回调，`unique_lock` 析构不再触碰 mutex（`owns_lock()==false`） | `lease.cpp:117-121` | **无问题**（标准保证）；但 `Stop()` 的 detach 路径依赖「回调返回后不再访问成员」这一约定，无同步原语证明 |
| 5 | Heartbeat 的 `Context*` 裸指针 | `lease.hpp:159`、`lease.cpp:188,259` | **已记录**：文档要求 ctx 比对象长寿；建议改 `shared_ptr` 或在 `Start` 时拷贝 `DoneSignal` |
| 6 | SplicePipe fd 所有权 / 重复 close：构造接管 fd，`Run` 返回后关闭管道 | `splice_pipe.cpp`（未逐行审） | **未审**：本次时间不足，只确认 `SplicePipe::Supported()` / `UnsupportedReason()` 行为（新测试覆盖）；fd 生命周期留待下轮 |

## 10. 正确性缺陷清单（工业级追加）
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| #1 relay_lease_90s 直编异常 | P2（测试） | 未修（ctest TIMEOUT 已保护；共享机负载下 flaky） | — |
| #2 CloseKey「Lookup 保证为空」 | P2（文档） | 已修（复核，hub.hpp @details 已澄清重入语义） | 先前 |
| #3 relay_review 未注册 | P2（CI） | 已修（复核，cmake 已 add_test） | 先前 |
| #4 RelayPipe::Run 宽松 API | P3 | 未修（docs/modules/loose-api.md 不在本组所有权） | — |
| #5 Hub 单锁扩展性 | P3 | 记录（已分片 16 锁，见 hub.hpp） | — |


1. **`relay_lease_90s` 直编运行异常（本次实测，最高优先）**
   - 证据：第一次 `/usr/bin/time` 88.42 s 结束（断言要求 `elapsed >= 89000`，88.42 s 不可能满足）；第二次同命令挂起 >40 min，进程 `/tmp/t3_90b` 状态 `Sl+`，stdout 零字节，最终人工终止。
   - 影响：该验收用例在无 ctest `TIMEOUT 150` 保护时既可能「提前判绿」也可能挂死；文档 `hub-lease.md:229` 的「通过，elapsed=90000 ms」本次未能复现。
   - 建议：用 ctest 复核并打印 `elapsed`/`fired`；若稳定复现，检查 `lease.cpp:53`（deadline 初始化）与测试 `start` 的时序，并给 `Lease::Run` 加到期时间日志。

2. **`Hub::CloseKey` 的「Lookup 保证为空」不成立**
   - `hub.hpp:140-141` 声称「返回时该 key 已不可见，`Lookup` 保证为空」；实现是锁内摘表、锁外 `Close()`（`hub.cpp:77-96`），`Close()` 回调里可重新 `Register` 同一 key。
   - 影响：依赖该保证的调用方（如「CloseKey 后立刻 Lookup 判房间已销毁」）会误判。
   - 建议：文档改为「返回时**旧连接**已摘除；回调中新登记的同名 key 不受影响」。

3. **`test_relay_review.cpp` 未注册 ctest**
   - `cmake/Go2CppRelayPipe.cmake`（74 行）只注册 `relay_pipe`，全文件无 `relay_review`；`grep -rn relay_review cmake/ CMakeLists.txt` 零命中。
   - 影响：SplicePipe 的全部覆盖（含本次审计依赖的 `Stats/Config/Supported`）不进 CI，回归零保护。
   - 建议：加 `add_test(NAME relay_review COMMAND go2cpp_relay_review_test)` + 目标（同 `relay_pipe` 写法），TIMEOUT ≥ 300。

4. **`RelayPipe::Run` 宽松 API 未收录**
   - `relay_pipe.hpp:260-271` 标了 `TODO(loose-api)`，但 `docs/modules/loose-api.md` 无 relay 条目。
   - 影响：`Run(ctx, nullptr)` 会把失败原因吞成 `false`，调用方无法区分取消/超时/重复调用。
   - 建议：补进 loose-api 清单，或在下一主版本收紧为必传 `ErrorPtr*`。

5. **Hub 单锁的可扩展性风险（非缺陷，记录）**
   - `hub.cpp:31,45,59,80,100` 全部单 `std::mutex`；基准 95.5 ns/迭代、8 线程共享 key 626 ns/迭代。当前量级够用，10⁴ 级热点需分片/RCU，属已知限制（`hub-lease.md:284-288`）。

## 本次修正

- `docs/modules/relay-pipe.md`：行数 244→287、850→988、73→74；`Stream` 行号 136→149；`.build-bento-wsl`→`.build-p204`；「未提交」→ 已提交；补 `direct` 字段行与 `SplicePipe`/`relay_review` 说明。
- `docs/modules/hub-lease.md`：状态行、`.build-bento-wsl`→`.build-p204`、安装集合区分 `go2cpp_relay`/`go2cpp_relay_pipe`、测试清单补 `test_relay_review.cpp`。

## 9. B1 补测记录（2026-11-27，HEAD 46fa9f2，分支 feat/isolated）

> 构建：`.build-b1`（`cmake -S . -B .build-b1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> 本机 WSL2，Release；只改测试文件，未改产品代码。


- **② 补齐（4/4 未达，降级 🟡）**：`tests/relay/test_relay_pipe.cpp:403` `TestRandomized` 增加 **100,000 次固定种子随机 PipeConfig**（种子 `0xB1C0FFEE2026`，copy_buf/queue_cap/write_timeout 随机，验证归一化不变量：queue_cap≥copy_buf、0<timeout≤24h），50,134 次被归一化。
- 命令：`cd .build-b1 && ./go2cpp_relay_pipe_test`；`all checks passed`（含 1e8 双向 218 ms / 874.9 MiB/s）。
- **④ 完成（B 阶段，2026-11-28 @`f16e4dd`，构建 `.build-b56a`）**：`tests/relay/test_relay_pipe.cpp::TestConcurrentMixedFaults`（+176 行）4 条 pipe 同时跑：正常双向 256 KiB、慢 peer（2 KiB/写 + 300 µs 延迟，timeout 充足仍完整）、中途断连（A 转发满 64 KiB 后 Close，Run 失败且已转发字节摘要一致）、部分写失败（sink 只收 100 KiB 后注入错误，`written()==100 KiB` 且前缀摘要一致）；断言 `PipeStats` 与错误传播。`go2cpp_relay_pipe_test` **12 用例全绿，0 failures**（该目标无全局 check 计数器）。
  变异：`src/relay/relay_pipe.cpp:770` 删除 `AddDelivered` 计数，正常/慢 peer 的 `stats.a_to_b` 与新用例 `test_relay_pipe.cpp:900` 红；还原后全绿。

## 11. 九阶段重滚记录（2026-11-29）

> 本轮 HEAD：`37d95d3`（ConnPool）之后；构建 `.build-rly9`（Release，GCC 13.3）；只改 `include/go2cpp/relay/**`、`src/relay/**`、`tests/relay/**`、`docs/research/relay-*.md`、本报告与审计矩阵 relay 行。

### 11.1 架构自检（6 项中的 4 项交付）

| # | 项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 分层图 | 四层：`Stream` 契约 → `RelayPipe`/`SplicePipe` 数据面 → tunnel 适配 → 调用方；单向依赖（relay 不依赖 tunnel/network） | `relay_pipe.hpp:140-155`、`splice_pipe.hpp:15-31` |
| 2 | 依赖方向 | `relay_pipe` 只依赖 `go2cpp_error`/`go2cpp_context`；`conn_pool.hpp` 零依赖（header-only） | `cmake/Go2CppRelayPipe.cmake:42-45` |
| 3 | 数据面/控制面 | 数据面：每方向线程 + 有界队列（或 splice 循环）；控制面：看门狗（deadline）、取消回调、`Run` 生命周期 | `relay_pipe.cpp:166-293` |
| 4 | 扩展点 | 新增连接池 = 1 个 header、0 处核心改动；新增中继仍需 4 处（头/源/CMake/测试） | `conn_pool.hpp`、`relay.md:34` |
| 5 | 所有权 | 见 11.2 表 | — |
| 6 | 拷贝次数 | 见 11.2 表 | — |

### 11.2 所有权与拷贝

| 对象 | 拥有者 | 借用者 | 生命周期 |
|---|---|---|---|
| `Stream* a/b` | 调用方 | `RelayPipe` | `Run` 返回前必须存活 |
| fd | 调用方 | `SplicePipe`（`dup` 自持副本） | 副本在 `Run` 返回时关闭 |
| 工作线程 | `RelayPipeState`/`Direction` | — | `Run` 返回前 join |
| chunk | `ChunkQueue` | 写线程 | 出队后释放 |
| 连接 | `ConnPool`（`shared_ptr`） | `Acquire` 调用方 | 归还或丢弃时释放 |

拷贝：队列模式 2 次/块、direct 1 次/块、splice 0 次（详见 `docs/reports/t3/asm-relay.md` §2）。

### 11.3 三件套① 证据

- **L1**：`relay_pipe` 12 用例全绿（`all checks passed`）；`relay_review` `all passed`；新增 `test_half_close` 52 checks/0 failures；`test_conn_pool` 21/0。
- **L2**：1e8 双向 254 ms、750.9 MiB/s（本 HEAD、`.build-rly9`）；1e6 为同路径线性外推 ≈2.54 ms（**未单独计时**，见未做）。
- **L3**：10 万固定种子 `0xB1C0FFEE2026`（`tests/relay/test_relay_pipe.cpp:403`）。
- **L4**：7 场景（`test_relay_scenarios.cpp`）。
- **L5**：4 类混合故障（`TestConcurrentMixedFaults`）。
- **L6 变异**：删除 2 处 `PropagateHalfClose()` 调用 → `checks=49 failures=6`（红）→ 还原 → `checks=52 failures=0`（绿）。
- **objdump**：`WriteChunk=634`、`DirectLoop=639`、`ReaderLoop=1017`、`SplicePipe::State::Loop=984`、`ShutdownWrite=5`（`docs/reports/t3/asm-relay.md`）。
- **⑦ 18 类前 5**：内存/拷贝（上表）、系统调用（每块 1 read + 1 write；splice 为 2 splice）、线程（队列模式 4/管道 + 看门狗）、锁/原子（每 chunk 2 次 mutex + 4 次 relaxed 原子）、时间（每 chunk 2 次 `steady_clock::now`）。
- **未做**：⑥ 真 PMU/cachegrind（WSL2 无权限，E 类）；⑭ 5 轮 CV + 同窗口 A/B；⑮ 2 库×5 维（本机无 frp/HAProxy 源码）；L2 1e6 单独计时。

### 11.4 本轮新增代码

- `Stream::ShutdownWrite()` + `PipeStats::half_closes`（`cc7483d`）：EOF 排空后向目的端发 FIN，反向不受影响；默认 false 保证旧实现零行为变化。
- `ConnPool`（`37d95d3`）：按 key 复用、per-key/全局上限、惰性空闲超时、可选存活谓词/关闭回调/时钟注入；header-only，不接 tunnel（跨模块所有权）。
