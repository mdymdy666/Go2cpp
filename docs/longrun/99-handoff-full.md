# Go2Cpp 完整交接文档（99-handoff-full，v3 强化版）

> 生成：2026-11-26 18:35（Asia/Shanghai）｜真树 `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**唯一真树**；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 分支 `feat/isolated`｜HEAD 见 `git log -1`（本文件生成时 `1843e5f`）
> 前一份 `99-handoff-full-2026-11-15.md`（340 行，HEAD `20479f1`）已过时，保留作历史。
> 本文档是**唯一权威交接说明**：项目全览、目录作用、模块清单、验收状态、**四份巡检的 P0/P1/P2 逐项**、当前工作、进度、卡点、历史陷阱、验证命令、恢复入口。

> **⚠️ 2026-11-26 18:55 增补**：本文生成于 HEAD `1843e5f`；当日 v2 巡检与修复后状态见文末 **§13**（HEAD `863352f`、全量 ctest 376 全绿、API 基线 4007、剩余 3 个 P1）。以 §13 为准。

---

## §0 三分钟速览（给赶时间的接手者）

1. **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2），分支 `feat/isolated`，HEAD `1843e5f`；**工作树应干净**（仅未跟踪 `scripts/run_tunnel_pair.py`）；
2. **T3 验收：有条件通过**（`docs/reports/t3/acceptance-2026-11-24.md` §8/§9/§9.8）；**用户未点头前不宣称通过/冻结**；API **v0.9.0-rc1**；
3. **全量 ctest：373 = 370 通过 + 3 已知 Skipped（tools-*）+ 0 失败**；
4. **T3 四份巡检已做完**（高可用/核心/数据/网络），**P0 4 项 + P1 9 项 + P2 2 项已全部修复**（`0a88070`/`2816db6`/`ff1cf42`/`cce914a`/`d450429`）；
5. **用户最新指令**：**分布式新代码暂停**（FencingGuard 已 revert `d39f660`）；**优先保证存量模块四维（稳定/高性能/高扩展/高可用）**；
6. **下一步（等你决策）**：C1 Windows TLS 实机 E2E / API v1.0.0 冻结 / B4 拆 runtime（2–3 周）/ tunnel 吞吐归因；
7. **三条铁律**：真树路径写死、提交指名文件（禁 `git add -A`/裸 commit）、**不许把失败写成通过**。

---

## §1 项目总览

| 项 | 值 |
|---|---|
| **名称** | Go2Cpp —— 把 Go 的核心能力（并发/网络/IO/序列化/工具库）用 **C++17/20** 复刻，**Go 风格 API + C++ 性能** |
| **真树** | `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**唯一真树**） |
| **旧副本（陷阱）** | `E:\CodexWorkspace\Go2Cpp`（只有 `log/`、`.dsh_tmp/`，**改了不生效**） |
| **git** | 分支 `feat/isolated`；HEAD `1843e5f`；约 800+ commits |
| **规模** | `include/go2cpp/**` **421 个公共头**、**3,978 个公开符号**（API 冻结基线）；**67 个库目标**；`tests/` 40+ 子目录、1500+ 测试 exe |
| **标准** | **C++17**（`cmake/Go2CppOptions.cmake:183` `CMAKE_CXX_STANDARD 17`，`CXX_STANDARD_REQUIRED ON`）、CMake 3.20+、Ninja（WSL）/ VS 2022（Windows） |
| **平台** | Linux g++ 13.3（主开发/测试）、MinGW GCC 13.2、**MSVC 19.44（性能基线）** |
| **构建目录** | Linux `.build-p204`（Ninja/Release）；MinGW `E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b`；MSVC `build-msvc`；ASan `.build-asan`/`.build-p1core-asan`；TSan 由 `tests/concurrency/run_tsan.sh` 独立构建 |
| **CMake 开关** | `GO2CPP_CORE_ONLY`（裁剪预设）、`GO2CPP_MODULE_<X>`（模块开关，**数据组 8 模块已修复生效**）、`GO2CPP_BUILD_TESTS`、`GO2CPP_WITH_TLS` |

---

## §2 目录作用（接手必看）

| 目录 | 作用 |
|---|---|
| `include/go2cpp/` | **公共头**（API 冻结范围；421 个 `.hpp`）；子目录按模块 |
| `src/` | **实现**（31 个模块目录，与 `include/` 一一对应） |
| `tests/` | 测试（40+ 子目录；`go2cpp_tests` 主入口 + 各模块独立 test exe） |
| `tests/bench/` | 基准（`bench_fast_channel`/`bench_kinline`/`bench_tunnel` 等；n=5 取中位） |
| `cmake/` | 每个模块一个 `Go2Cpp<Module>.cmake`；`Go2CppOptions.cmake`（编译选项/标准）、`Go2CppModules.cmake`（模块依赖）、`Go2CppTests.cmake`（测试注册）、`Go2CppTrimming.cmake`（裁剪开关）、`Go2CppCoreTests.cmake`（裁剪测试集） |
| `docs/` | `modules/`（每模块文档）、`reports/t3/`（验收/巡检报告）、`plans/`（future-plan）、`longrun/`（10-progress/交接文档） |
| `important_docs/` | 跨平台验证（`compiler_diff/MinGW_With_MSVC/04-VERIFICATION.md`/`05-PERF.md`）、`distribution/`（12 场景调研） |
| `scripts/` | `run_platform_tests.py`（跨平台跑批）、`api_surface_scan.py`（API 冻结基线） |
| `user/`、`examples/` | 用户示例（编译但非测试主体） |
| `third_party/` | 第三方（**不改**） |

---

## §3 模块清单（67 个 `go2cpp_*` 库目标）

### 3.1 核心运行时（closure 32）
`runtime`、`concurrency`（scheduler/fiber/channel/context/sync/future/io + **select.hpp/channel_base.hpp/fiber_channel.hpp**）、`context`、`error`、`log`、
`config`、`reflect`、`os`、`math`、`rand`、`path`、`container`（**KInline 9 容器** + `k_inline_vector.hpp`）、`compress`、`encoding`、`hash`、
`json`、`platform`、`tools`。

### 3.2 网络（closure 16）
`network`（含 `tls_schannel.hpp` Windows TLS）、`tunnel`、`rpc`、`p2p`（TURN/ICE）、`relay`、`relay_pipe`、`storage`、`kv`、`leveldb`、
`cache`、`bufio`、`metrics`、`debug`。

### 3.3 分布式（closure 18）
`distributed`（**新代码暂停**，仅存量维护）、`bento`（app/net/media/frame）、`go_api`、`monitor`、`rd_net`。

### 3.4 模块依赖要点
- `net` 依赖 `scheduler`（**sched 无独立库**，在 `runtime` 里——**B4 拆 runtime 的前提**）；
- 依赖冲突在**配置期** `FATAL_ERROR`（`Go2CppTrimming.cmake` 校验）；
- `GO2CPP_CORE_ONLY=ON`：ON=22 个 core 模块、OFF=24 个上层模块（实测配置+构建通过）。

---

## §4 验收状态（T3，有条件通过）

- **判定：有条件通过**；**用户未点头前不宣称通过/冻结**；API **v0.9.0-rc1 候选**（未冻结；基线 `symbols_dedup=3978`，`scripts/api_surface_scan.py` 可复现）。
- **全量 ctest**：**373 = 370 通过 + 3 Skipped（`tools-migration`/`tools-cli`/`tools-replay`）+ 0 失败**。
- **三平台正确性**：Linux **370/371**（1 个 relay flaky）、MinGW **255/259（98.5%）**、MSVC **271/275（98.5%）**；fail 全为跑法/flaky，**0 稳定产品缺陷**。
- **性能**：MSVC 基线（05 §15：hub≤250ns、lease≤35ns、fast cap0≤150ns、fiber cap0≤300ns、spsc≤20ns）；MinGW 性能已关闭（04 §10）；Linux vs MSVC 16 项（§14）。
- **豁免**（有理由记录）：通过率 100%（跑法类已归零）、0 warning（MSVC C4324 106 条 alignas 性能设计）、MinGW ≤10%。

---

## §5 模块问题（T3 四份巡检 + 修复状态）

### 5.1 四份报告
| 报告 | commit | 结论 |
|---|---|---|
| **高可用**（横切） | `eb34527` | 80 项（10 维 × 8 组）：**PASS 54 / RISK 21 / FAIL 5** |
| **核心组** | `b122aef` | 稳定中偏强 / 性能强 / 扩展强 / **可用中**——**未达工业级冻结门槛** |
| **数据组** | `c06eba8` | 正确性 B+ / 性能 A- / 扩展 B / 安全 B / 文档 B- |
| **网络组** | `842bdce`+`5aed867` | 正确性 B / 扩展 A− / **性能疑回归（tunnel 1401 vs 1951 MiB/s，未归因）** |

### 5.2 P0（4 项，全部已修）—— `0a88070`
| # | 问题 | file:line | 修复 | 验证 |
|---|---|---|---|---|
| 1 | tunnel Stop/析构 **UAF** | `src/tunnel/server.cpp:2058/3448` | `WaitWorkers` 超时 ERROR（含 worker 数）+ 析构阻塞到 `active==0`（延长生命周期、不泄漏） | `TestStopTimeoutObjectLifetime`（`stop_ms>=14s`）；**ASan 修复版绿、变异体报 heap-use-after-free** → 红→绿 |
| 2 | rpc Stop **永久挂** | `src/rpc/server.cpp:936-941` | 连接 join **5s 总预算** + 超时 detach + 进程级保活 + `shared_ptr<ServiceRegistry>` 防 UAF | `TestStopJoinBudgetWithBlockedHandler` elapsed=**5001ms**；rpc 166 checks 0 failures |
| 3 | accept 失败**忙等**（EMFILE 100% CPU） | `src/tunnel/server.cpp:2095-2127`、`src/rpc/server.cpp:888-901` | 按平台错误码 **1–100ms 指数退避** + 1s 限频 ERROR + `go2cpp_tunnel_accept_errors_total` | 回归全绿；**无 EMFILE 注入单测（残余风险）** |
| 4 | distributed detach **terminate** | `src/distributed/transport.cpp:485` | `try/catch` 回滚 hub/计数/关闭连接 + `max_connections` 默认 **1024** | `TestMaxConnectionsRejectsExcess` 通过 |

### 5.3 P1（核心组 4 项，全部已修）—— `2816db6`
| # | 问题 | file:line | 修复 | 验证 |
|---|---|---|---|---|
| 5 | fiber 拷贝抛 → **接收者永久 park** | `include/go2cpp/concurrency/fiber_channel.hpp` | 临时 T + TrySelect 提交 + nothrow move；抛时摘节点、置 closed、Wake 后再抛 | `TestSelectSendCopyFailureWakesReceiver`（2s 超时 + 结构断言）；**变异 3 failures** → 红→绿 |
| 6 | Select disarm 可抛 → **UAF** | `src/concurrency/channel.cpp` | disarm 全 `noexcept`（锁集预分配复用，无 push_back/reserve 可抛点）；`DisarmSelect(_Locked)` noexcept | **编译期变异红→绿**；ASan+UBSan 0 报告；新线程压测 840 checks |
| 7 | TSan **无 CI 门禁** | `tests/concurrency/run_tsan.sh` | 新增 3 个 TSan 测试、只构建插桩库、默认 `TSAN_DEBUG_DUMP=OFF`、失败非零退出 | **7/7 exit=0、race warnings total 0、CLEAN** |
| 8 | 文档行号越界 | `docs/modules/context-channel.md` | 全部**符号化**（`SelectValue:111`/`SelectProbe:422`/`SelectResult:737`） | 复扫 0 越界 |

### 5.4 P1（数据组 1 项，已修）—— `ff1cf42` + `cce914a`
| # | 问题 | file:line | 修复 | 验证 |
|---|---|---|---|---|
| 9 | **KInline `erase(first,last)` 崩溃** | `include/go2cpp/container/k_inline_unordered_map.hpp:310-318`、`k_inline_unordered_set.hpp:284-292` | 内联段按固定下标删 count 次 + 哈希段按**稳定节点指针**逐个删；空区间直接返回 last | **前 ASan SEGV + UBSan null load**；后 376,940 checks / 0 报告；**变异复现 SEGV** → 红→绿；+10 组测试 242 行 |

### 5.5 P2（已修）—— `ff1cf42` + `d450429`
| # | 问题 | 修复 | 验证 |
|---|---|---|---|
| 10 | move-only V 契约不符 | `static_assert(is_copy_constructible<V>)` + 文档 | `unique_ptr` 探针给出清晰编译错误 |
| 11 | Migrate 栈数组 N | `::operator new` 裸块（异常安全） | N=65536 × 131,073 元素 ASan 通过 |
| 12 | `GO2CPP_MODULE_*` 对 8 数据模块不生效 | 全部 `if (...)` 包裹 + `if (TARGET go2cpp_metrics)` 守卫（2 文件，用户授权） | `-DGO2CPP_MODULE_METRICS=OFF` 配置成功、目标消失；CORE_ONLY 配置+构建 |
| 13 | 缺 `json/container/storage.md` | 新建 3 份 + `container.md` 聚合 KInline + `container.hpp` 入口 | 文档链接检查通过 |
| 14 | 单模块 OFF 的 Tests 守卫 | `FULL_MODULES` 改扫全清单 + `Go2CppCoreTests` 加 `if (TARGET ...)`；15:04 补 `Go2CppOpsLogConfig` 守卫（COMPRESS=OFF 曾 FATAL） | **红**：CONTAINER=OFF 报 `cannot find -lgo2cpp_container`；**绿**：目标数 0、hash_test 通过；COMPRESS=OFF 修复后 rc=0、log 测试跳过 |

### 5.6 仍记录在案的 P1/P2（未修/等决策）
| # | 问题 | 状态 |
|---|---|---|
| 15 | **Windows TLS E2E 未验证**（C1） | `tls_schannel.hpp` 1,322 行零自动化测试；**需 Windows 实机** |
| 16 | **明文 token**（C3） | `tunnel/client.cpp:575-583`；**依赖 C1** |
| 17 | **relay_stop flaky**（10 次 3 红） | 修了 5 轮未根除；`[srv] ok` 101 vs `size=100` 矛盾未解；**已按 B 接受**（04 §9.11） |
| 18 | **tunnel 吞吐/延迟疑回归**（p50 6.80 vs 1.47 ms） | **已归因**（延迟由 T-04 `621f116` 引入 +209%；吞吐 1951 不可复现、T-04 −17%、HEAD −4.5%；见 `module-audit-network.md` §4.1）；**修复未做** |
| 19 | **`TSAN_DEBUG_DUMP=ON` 的 sync 调试读 race** | **已修（core-v2）**：CV `:2704` + WaitGroup `:3240` 改原子镜像；ON 配置 TSan `CLEAN`（0 warnings） |
| 20 | **全项目无熔断器** | 仅拒绝式保护（503/ResourceExhausted/TURN Insufficient Capacity） |

### 5.7 强项（巡检确认）
`relay_pipe` 有界队列 + watchdog、`storage` WAL、`p2p` TURN `max_allocations`、`http` 读写预算、`tunnel` 准入/drain；
**KInline** 零 STL 容器依赖 + 三档性能（大档 deque 1.04 / string 1.11，ASan/UBSan 0）；
**FiberChannel** cap0 **119.2ns vs 基线 146.5（-18.6%）**；`Select` 全局唯一；C++17 CRTP 零虚函数。

---

## §6 当前工作（T3 四维加固）

用户 2026-11-26 指令：**优先保证存量模块：稳定/高性能/高扩展/高可用**；分布式新代码暂停。

| 维度 | 状态 | 待办 |
|---|---|---|
| **稳定** | 全量 ctest 373=370+3 Skipped；relay flaky 记录 | 长跑/压力（可选） |
| **高可用** | **4 个 P0 + 2 个 P1 已修**（§5.2/5.3） | `TSAN_DEBUG_DUMP=ON` 的 9 race（P2）、熔断器（P2，可选） |
| **高性能** | KInline/FiberChannel 达标；05-PERF 保持 | **tunnel 吞吐疑回归归因**（P2） |
| **高扩展** | 裁剪开关已修（数据组 8 模块 + 单模块 Tests 守卫） | **B4 拆 runtime**（2–3 周，等用户点头） |

---

## §7 进度（commit 时间线，2026-11-24 起）

| 日期 | 内容 | commit |
|---|---|---|
| 11-24 | 验收报告（有条件通过） | `0ecc57e` |
| 11-24 | API v0.9.0-rc1 冻结候选 | `e1d67e1` |
| 11-24/25 | Channel 族重命名三步（`Channel`→`ContextChannel`、`FastChannel`→`Channel`）+ 文档 | `3de03b7`/`803731d`/`6a17fac` |
| 11-25 | 重命名验证（10 PASS/1 FAIL→已修） | `df64686`/`913a15c`/`74d17fb` |
| 11-25 | Select 全局唯一（抽取 + Channel 复用） | `3940ed5`/`5a9b8f1` |
| 11-25 | C++17 CRTP 契约 | `b67fd76` |
| 11-25 | FiberChannel（-18.6% cap0） | `86b7d75`/`7441cb6`/`0aab5e6` |
| 11-25 | 分布式调研 12 场景 | `6ba007d` |
| 11-25 | KInline 三批 | `a9a223a`/`9cbb8d6`/`2089811` |
| 11-25 | 验收报告 §9 | `c37ac65` |
| 11-26 | 全量 ctest §9.8 | `10b6231` |
| 11-26 | 分布式 FencingGuard 回滚 | `d39f660` |
| 11-26 | T3 四份巡检报告 | `eb34527`/`b122aef`/`c06eba8`/`842bdce`/`5aed867` |
| 11-26 | 数据组 P1/P2 修复 | `ff1cf42` + `cce914a` |
| 11-26 | 高可用 P0-1..4 + P1-5 修复 | `0a88070` |
| 11-26 | 核心组 P1-1..4 修复 | `2816db6` |
| 11-26 | 单模块 OFF 的 Tests 守卫 | `d450429` |
| 11-26 | 自我循环交接文档 | `0d0b09a` |
| 11-26 | 完整交接（本文件） | `37a0747` + `1843e5f`（历史保留） |

---

## §8 卡点与风险

### 8.1 未完成（按优先级）
1. **C1 Windows TLS E2E**（需 Windows 实机；沙箱无法创建 CAPI 密钥容器）——`tls_schannel.hpp` 已实现、**零自动化测试、E2E 未验证**；
2. **C3 明文 token**（依赖 C1）；
3. **API v1.0.0 冻结**（等用户点头；当前 v0.9.0-rc1；基线 `symbols_dedup=3978`）；
4. **B4 模块复用中间层**（拆 runtime → sched/net/dist，2–3 周；等用户 go/no-go）；
5. **D 全部**（Go API 全量覆盖 28.37%——**常用集 818/818 已 100%**；子线 B 未开发）。

### 8.2 残余风险（记录在案）
- relay_stop flaky（10 次 3 红，根因未完全定位）；
- tunnel 延迟/吞吐疑回归（p50 6.80 vs 1.47 ms）：**已归因**——延迟由 T-04 `621f116` 引入 +209%，吞吐 1951 不可复现、T-04 −17%（见 `module-audit-network.md` §4.1）；修复未做；
- `TSAN_DEBUG_DUMP=ON` 的 9 个既有 race（`sync.cpp:2704`）；
- `P0-3` 无 EMFILE 注入单测（仅代码审查 + 回归）；
- `P0-1` 病态永卡回调会让析构阻塞（已注释，优于 UAF）；
- `P0-2` 保活泄漏是有意（handler 无 deadline 时）；
- 全项目无熔断器。

---

## §9 历史陷阱（踩过的坑，别再踩）

| # | 陷阱 | 后果 | 正确做法 |
|---|---|---|---|
| 1 | **旧副本路径** `E:\CodexWorkspace\Go2Cpp` | 改了不生效（只有 `log/`/`.dsh_tmp/`） | 真树 `/UserData/CodexWorkSpace/Go2cpp`，开工先 `ls src/` |
| 2 | `write` 工具写 `/UserData/...` | 落到 `E:\UserData\...` | **写 `.dsh_tmp/` 再 `wsl cp`** |
| 3 | **FORCE_INLINE 加在公开方法上**（`Hub::CloseKey` `d7d63ab`） | **ABI 破坏**，旧二进制 `undefined symbol` | 改公开方法前确认 ABI；改后重建所有依赖目标 |
| 4 | **提交多文件漏共享头**（`scheduler.hpp` 漏于 `86b7d75`） | 提交不完整，后续编译断裂 | `git add` 依赖同一改动的共享头；提交后 `git status` 复核 |
| 5 | **全局 sed/文本替换**（Channel 重命名） | 误伤 `os::ProcErrorCode::kChannelClosed`、bento 注释 | **逐处改**、用清单（`channel-rename-inventory-*.md`）、每批编译 |
| 6 | **`git add -A`/裸 commit** | 扫进别人的改动 | 指名文件；`git add <file>`；`git commit -m ... <file>` |
| 7 | **WSL 里跑 Windows cmake** | 缓存路径 `E:/...` vs `/mnt/e/...` 失败 | Windows 侧 `cmake`（Python 脚本 `E:\...`） |
| 8 | **并行 agent 共文件/共 build 目录** | 互相覆盖/半新半旧产物 | 文件所有权、独立 build 目录、端口隔离（AGENTS.md 多 agent 规则） |
| 9 | **把 flaky 当产品缺陷深挖** | 浪费轮次（relay_stop 修 5 轮未根除） | 先定性（flaky/跑法/真缺陷），记录后按 B 接受 |
| 10 | **`du -sh` 当产物大小** | 数字错误（曾错报 -78.4%） | 用具体文件大小/`.a`+`.so` 求和；数字带复现命令 |
| 11 | **测试假设与产品行为不一致**（token 强制/配对/参数） | 全量跑批 fail | 用 `scripts/run_platform_tests.py`（自动 token/跳过配对） |
| 12 | **`LocalEndpoint().port()` 在 Start 后仍为 0** | 误判端口复用 | 服务端 key 用 `recvfrom` 源地址（真实端口）；`LocalEndpoint` 是测试假象 |

---

## §10 验证命令与期望输出

```bash
# 1) 状态确认
git -C /UserData/CodexWorkSpace/Go2cpp log --oneline -3
git -C /UserData/CodexWorkSpace/Go2cpp status --porcelain | grep -v '^?? ' | wc -l   # 期望 0

# 2) 构建（增量）
ninja -C /UserData/CodexWorkSpace/Go2cpp/.build-p204 -j4          # 期望 0 error

# 3) 核心测试
ctest --test-dir /UserData/CodexWorkSpace/Go2cpp/.build-p204 -R 'select|fast_channel|fiber_channel|kinline'   # 期望全绿

# 4) 主测试集
/UserData/CodexWorkSpace/Go2cpp/.build-p204/go2cpp_tests           # 期望 [test] all checks passed

# 5) 全量（约 12 分钟）
ctest --test-dir /UserData/CodexWorkSpace/Go2cpp/.build-p204        # 期望 373 = 370 pass + 3 skipped + 0 fail

# 6) TSan 门禁
bash /UserData/CodexWorkSpace/Go2cpp/tests/concurrency/run_tsan.sh  # 期望 7/7 exit=0, race warnings 0, CLEAN

# 7) API 冻结基线
python3 /UserData/CodexWorkSpace/Go2cpp/scripts/api_surface_scan.py --root /UserData/CodexWorkSpace/Go2cpp --json /tmp/api.json
#   期望 symbols_dedup=3978

# 8) 跨平台跑批（Linux）
python3 /UserData/CodexWorkSpace/Go2cpp/scripts/run_platform_tests.py --build-dir .build-p204 --jobs 4
#   期望 pass=246 / skip=16 / fail=0
```

---

## §11 恢复入口

1. **先读**（按序）：本文件 → `docs/reports/t3/acceptance-2026-11-24.md`（§8/§9/§9.8）→ `docs/reports/t3/availability-audit.md` →
   `module-audit-{core,data,network}.md` → `docs/longrun/10-progress.md` → `docs/plans/future-plan.md`；
2. **先验证**：§10 的 1–4 条（状态/构建/核心测试/主测试集）；
3. **可跑脚本**：`scripts/run_platform_tests.py`、`tests/concurrency/run_tsan.sh`、`scripts/api_surface_scan.py`；
4. **git 确认**：工作树干净；HEAD `1843e5f`；`git log --oneline -20` 见 §7；
5. **隔离要求**：≤3 个 agent、文件不冲突、每轮 kill 进程（0 残留）、禁 `git add -A`/裸 commit、`write` 路径陷阱（§9 #2）。

---

## §12 交接 checklist（接手逐项打勾）

- [ ] 读过本文档 §0 三分钟速览
- [ ] 确认真树路径（`/UserData/...`，`ls src/` 有内容）
- [ ] `git log -1` + `git status`（工作树干净）
- [ ] §10 的 1–4 条验证通过（构建 0 error、核心测试全绿、go2cpp_tests all passed）
- [ ] 知道 **分布式新代码暂停**（不要重开）
- [ ] 知道 **relay flaky 已按 B 接受**（不要深挖）
- [ ] 知道 **C1/C3/API 冻结/B4 等用户决策**（不要擅自做）
- [ ] 知道 **定时任务 `schedule-9b4f5361` 已 paused**（需要时 `schedule_edit(active=true)` 恢复或重建）
- [ ] 知道 **三条铁律**（真树路径/指名提交/不把失败写成通过）
- [ ] 知道 **历史陷阱 §9**（尤其 `write` 路径、FORCE_INLINE ABI、全局 sed）

---

## §13 2026-11-26 v2 巡检增补（本文件生成后）

> 生成：2026-11-26 18:55｜HEAD `863352f`｜分支 `feat/isolated`｜工作树仅未跟踪 `scripts/run_tunnel_pair.py`。

### 13.1 当前基线

- **全量 ctest**：**378 = 375 passed + 3 Skipped（tools-migration/cli/replay）+ 0 failed**（2026-11-27 15:30 复核，`.build-p204`；`p2p_test_relay_stop` 本轮通过）。
- **API 冻结候选**：`symbols_dedup=4007`（v0.9.0-rc1 候选；扫描器已排除 `kinline_detail`/`kinline_test_hook`；**非 v1.0.0 冻结**，见 `api-surface-freeze.md` §9/§9.1）。
- **验收**：仍 **有条件通过**；用户未点头前不宣称通过/冻结。
- **快速回归**：`bash scripts/quick_regression.sh [--with-ctest]`（fast 400,361 / fiber 337,434 / kinline 377,444 三个 checks floor）。

### 13.2 四份 v2 巡检结论（详见 `module-audit-*-v2.md`）

| 组 | 评级 | 新增 P0/P1 | 关键证据 |
|---|---|---|---|
| 核心 | 稳定强 / 性能强（保留）/ 扩展强 / 可用中偏强 | 0 | 43/43；fast 400,361、fiber 337,434；**TSan ON CLEAN**；ASan 干净 |
| 网络 | 稳定 B+ / 性能 B / 扩展 A− / 可用 B | 0（既有 P1 3 项） | tunnel 5.5M checks；rpc 166+206+184；relay_pipe 725 MiB/s |
| 数据 | 正确性 A− / 性能 A− / 扩展 B+ / 安全 B / 文档 B | 0 | ctest 33/33；kv 2.44M；KInline 377,444；sanitizer 4/4 |
| 工具 | 正确性 B+ / 性能 B- / 扩展 B+ / 安全 B / 文档 B | 0 | debug 4 ctest；tools 过滤全绿；overhead 已复测 |

### 13.3 当日关闭项（17 项，附 commit）

| 项 | commit | 验证 |
|---|---|---|
| sync CV/WaitGroup DEBUG 读竞态（TSan ON 6 处） | `df366b4` | TSan ON **0 warnings / CLEAN** |
| tunnel 公网 TLS fail-closed（`--domain` 非回环） | `c58d1e2` | rc=2；变异红（rc=124）→ 绿 |
| `/__tunnel__/*` Host 白名单 | `614832b` | tunnel_test 5,501,146/0；变异 4 failures 红→绿 |
| http3 `verify_peer` 默认 true | `9558449` | 头探针 rc=0 |
| `Heartbeat(interval<=0)` 1 ms→100 ms | `9558449` | 变异 `1 checks failed` 红→绿 |
| KInline OOM 注入（测试专用宏） | `3891bde` | 377,214/0；ASan 0 |
| Rehash `nodes` 泄漏 | `b4f1b90` | 377,434/0；修复前 failures=2 红 |
| KInline `insert(first,last)`/`initializer_list` | `c5d561b` | +195 行；变异红→绿 |
| KInline `inline_capacity()` | `962bd98` | 377,444/0；变异编译期红 |
| `select.hpp` 锁集 `std::less` | `0c55625` | 20/20 重编、4/4 测试 |
| `ForceWakeWaiters` 用例 | `0c55625` | 变异删 `++woken` 红→绿 |
| 文档行号符号化（sync/scheduler + 17 篇 + 31 篇时效注） | `f375141`/`764dbd0`/`507b0ac`/`36d8b46` | 残留 0 |
| storage bench 5 轮 + 恢复测试核实 + 耐久性文档 | `8c77c87`/`683afc4`/`0412d52` | Put 494 ns/op；22 checks/ctest 1/1 |
| API 基线复核与修正（3978→4011→4007）+ 4 条 CHANGELOG | `c025f6d`/`383eb0c` | 重扫 4007 |
| `tls_alpn` 入 ctest | `0e58acd` | 1/1 passed；修 `-days 1` 证书 bug |
| `tools_k_inline` 注册 | `1d4e35f` | 130 checks |
| rpc TLS Transport 示例 | `bcddccb` | TLS1.3 + RPC 跑通（rc=0） |
| debug overhead 复测（全开 1.30–6.78×） | `a4d32aa` | 18/18 组合 3 轮有效 |

### 13.4 仍开放（以本节为准）

- **P1（2）**：① tunnel 控制连接明文 token（`client.cpp:577-583`，协议 v2 设计见 `tunnel-codec-v2-design.md`，5.5 人日，待决策）；② Windows TLS E2E（需实机）。**③ 原 `p2p relay_stop` flaky 已于 2026-11-27 真修**（`881a73b`：ephemeral UDP 端口 `SO_REUSEADDR` 复用，30 轮 0 红）。
- **P2**：tunnel 延迟（2 ms poll，待决策）；rpc 无内置 TLS/认证（示例/文档已补，产品面未改）；rpc `WebSocketTransport` 无 wss；storage `sync_writes=false`（文档已给档位建议）；storage bench 无可比基线（旧为事件流口径）；tools 三个脚本测试默认 SKIP；`debug.md` 少量保留行号（已抽查准确）。
- **未覆盖组**（未在 HEAD 复测，不得宣称达标）：media / app / bento / frame / go_api（28.37%）/ monitor / rd_net / leveldb / cache / bufio / distributed（暂停）。**Windows 整机**已于 2026-11-27 用 MinGW GCC 13.2 复跑：269 = 266 passed + 2 failed + 1 skipped（98.9%）；两失败均非源码回归（环境性 + 测试适配，后者已修）。
- **等决策**：C1 Windows TLS 实机 E2E、API v1.0.0 冻结、B4 拆 runtime、tunnel 延迟修复。

### 13.5 恢复入口（更新）

1. 先读：本节 → `module-status-2026-11-26.md` §8 → 四份 v2 报告 → `10-progress.md` 尾部；
2. 快速验证：`bash scripts/quick_regression.sh`（3 个 checks floor）→ `ctest --test-dir .build-p204`（约 13 分钟，376 口径）；
3. 定时任务：`schedule-da71965f-1678-4b86-a94c-fab40cdff3ea` —— **2026-11-27 13:10 已恢复 `active`**（15 分钟/轮；
   暂停用 `schedule_edit(active=false)`）。
4. **2026-11-27 最新**：HEAD `8b069d9`；**全模块五维验收完成**（`five-dim-acceptance-2026-11-27.md`）——
   除 app（用户指定单列**大任务 5**，`future-plan.md` §十）外，四组已审计模块 + 11 个未覆盖组模块全部有五维评级与证据；
   三份补审：`five-dim-app-bento-frame.md`、`five-dim-goapi-monitor-rdnet-cache-bufio.md`、`five-dim-media-leveldb-distributed.md`。
   结论：**无 P0**；跨模块短板是「文档入口（monitor/rd_net/bufio 无 `docs/modules/*.md`，go_api 无示例）」与
   「性能基线（go_api/rd_net/frame/bento 无独立 bench）」。
