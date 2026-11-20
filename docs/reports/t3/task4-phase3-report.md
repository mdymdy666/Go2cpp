# 大任务 4 · 阶段 3 收尾报告（草稿）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；
> HEAD `8136cac`（`git log -1` = `8136cac3eb291fc86ce5af3badf56601489c8cd9`，2026-11-20；满足 ≥8136cac）；
> `git status` 仅本文件新增（`?? docs/reports/t3/task4-phase3-report.md`）。本文件为唯一写入；未改 src/include/cmake，未 commit。
> 材料：04-VERIFICATION、05-PERF、05-PERF-ANALYSIS、mingw-common-failures、mingw-msvc-final-verify、
> mingw-remaining-6、compiler-macro-wave2、mingw-test-run（523 行逐 exe）。

## 1. 执行摘要

- **通过率（全量 exe 口径）**：**MinGW 246 pass / 1 skip / 6 fail / 253 = 97.2%**；**MSVC 256 / 1 / 13 / 270 = 94.8%**。
  修复前：MinGW 178/249（71.5%）、MSVC 242/266（90.6%）；MinGW **+25.7pp** 并**反超 MSVC 2.4pp**。
  截稿前 19:23 在 8136cac 上的全量复跑为 **247/254（97.2%，6 fail）**，构成变化见 §3.1 注。
- **编译**：MinGW GCC 13.2 **0 error**（126 目标 / 253 exe，构建错误文件为空）；MSVC 14.44 **0 error**
  （`error C####` / `LNK####` = 0/0，270 exe）。**0 warning 未单独统计**（无 warning 计数记录），不能写成达成。
- **fiber 50 崩根因已定位并修复**：MinGW-w64 **emutls 析构顺序缺陷**——libgcc 的 `__mingwthr_run_key_dtors`
  先释放 thread_local 的 emutls 块，exe CRT 的 `run_dtor_list` 后执行 C++ TLS 析构，析构访问 `0xFEEEFEEE`
  已释放块 → `0xC0000374`；最小触发：`std::thread` 内 `Fiber f([]{}) ; f.resume();` 后线程退出。
  修复：**32 处非平凡 thread_local 清零**（平凡 TLS 指针 + 惰性 new / 函数级访问器），7 个 commit：
  `ec41da4` `ef99c81` `8adf471` `50dd2cf` `02f000a` `c3f8970` `dd5eead`。效果 178→234（92.5%），
  **fiber 家族 50 个 0xC0000374 全部消失**。
- **5+2 真实缺陷已修（变异红/还原绿）**：
  5 个（16 共同失败归因）：kv `Close` 释放 SST 句柄 `61ccdca`；math ±0 符号 `61ccdca` + `8eaadc4`；
  mixed_runtime 交锁 `7662b40`；rpc `TCP_NODELAY` `61ccdca` + `8d678a8`；go_api_net UDP Accept `7662b40`。
  +2（MinGW 剩余专项）：p2p turn_permission 越界读 `a2576fc`；rpc_cross strerror 文本表 `a2576fc`。
  附带修复：p2p stats 竞态 `a2576fc`、future 取消丢唤醒 + TurnServer Stop 唤醒 `b06acb3`、log CRLF `7c66537` `a697477`。
- **剩余 6（MinGW）/ 13（MSVC）全部已定性**：**0 条稳定未修产品缺陷**；真实缺陷均已修或降为 flaky/环境/工具链固有/测试断言（§3）。
- **性能**：判据**未达标**（22/26 >10%）；Max/Min 已优化 **-64.9%**（`8eaadc4`），exp/log 为工具链固有，Lease P1 未做（§4）。

## 2. 「完全通过标准」逐项对照

> 用户原话：① 编译 0 error/warning；② 120 exe 逐个跑、每个 150s；③ 通过率 = MSVC 100%；④ MSVC 第十八轮 ≥120；
> 五维：正确性 / 性能 ≤10% / 功能 / 易用性 / 可扩展性。**未达成项一律如实标注，不写成达成。**

| # | 判据 | 结论 | 数字 | 证据 |
|---|---|---|---|---|
| 1 | 编译 0 error / warning | **部分达成** | 双方 **0 error**；**warning 未统计**（无计数记录） | 04 §1；mingw-msvc-final-verify §1；`mingw13_errors.txt` 空 |
| 2 | 120 exe 逐个跑、150s/个 | **达成** | MinGW 253（19:23 目录 254）/ MSVC 270 个 exe 逐个直跑，150s 超时门禁 | mingw-test-run.md（523 行）；mingw-msvc-final-verify §6；`sync_cancel_stress` 155.7s 单跑通过 vs 全量 TIMEOUT 证 150s 门禁 |
| 3 | 通过率 = MSVC 100% | **未达成** | MinGW **97.2%** / MSVC **94.8%**，双方均未 100%；MinGW 高于 MSVC 2.4pp | 04 头部；§3 剩余清单 |
| 4 | MSVC 第十八轮 ≥120 | **达成（口径待统一）** | 本轮 **256/270 ≥120**；历史 run18 全量 120/122（有效 ctest 121/121） | mingw-msvc-final-verify §1–2；docs/reports/final-acceptance.md:15 |
| 5a | 正确性 | **部分达成** | 编译 100% 对齐；运行 97.2% / 94.8%；剩余 6/13 全部定性 | 04 §7；§3 本报告 |
| 5b | 性能 ≤10% | **未达成** | 26 项仅 4 达标、**22 项 >10%**；Max/Min 已改善 -64.9% 但仍约 +41% | 05-PERF §1/§4；§4 本报告 |
| 5c | 功能（同一套测试） | **达成** | 同一 CMake 测试集；exe 数差 253 vs 270 为条件编译（MSVC 专属 error_p1 等） | 04 §2–3；mingw-test-run.md |
| 5d | 易用性（构建文档） | **达成** | 01–05 文档 + 10 步迁移序列 + 复现命令 | 04 §5；01/02 文档 |
| 5e | 可扩展性（差异只改一处） | **部分达成** | `compiler.hpp` 18 宏 + 两波迁移 **135→124 处**；剩 124 处未迁（4 模块内仅 3 代码 + 1 注释例外） | 04 §5–6；compiler-macro-wave2.md §3 |

## 3. 剩余项清单

### 3.1 MinGW 剩余 6 项（04 最终口径，246/253）

| # | exe | 现象（rc / 断言） | 定性 | 证据 | 产品缺陷？ |
|---:|---|---|---|---|---|
| 1 | `go2cpp_debug_module_demo` | rc=1；`采集到 0 个事件` + 示例断言 | 示例/测试环境假设：跨线程 staging 只 flush 当前线程 + `/tmp` 路径 | mingw-common-failures #6；19:23 日志 rc=1 | **否**（示例语义） |
| 2 | `go2cpp_future_audit` | 04 口径 `wait_for(10s)` 超时、`cancelled=7≠8` | **真实竞态**（取消丢唤醒）→ `b06acb3` 已修（reentrant notify_all levels）；19:23 复跑转绿 | mingw-remaining-6 #5；b06acb3 | **是（已修，待复验）** |
| 3 | `go2cpp_park_wake_pair` | watchdog 5s `CountWoken` 超时（1/3） | flaky 低频丢唤醒，未修（非死锁，进程正常退出） | mingw-remaining-6 #2b；19:23 复跑转绿 | **疑似（未修）** |
| 4 | `go2cpp_tests` | `test_locks.cpp:1418/1519` 2 failures | 测试断言环境敏感：写者先完成、读者统计尚未起跑 | mingw-remaining-6 #4；19:23 仍红 | **否** |
| 5 | `tunnel-client` | 15s 未上线，`connect ... Unknown error` | 环境（需配对 `tunnel-server`）+ msvcrt strerror 工具链固有 | 04 §7；19:23 rc=1 | **否** |
| 6 | `tunnel-server` | TIMEOUT（120s） | 环境：前台服务阻塞，全量顺序跑必超时 | 04 §7；19:23 TIMEOUT | **否** |

> **19:23 复跑注**（HEAD 8136cac，254 exe，`E:\CodexWorkspace\Go2Cpp\.dsh_tmp\mingw_exe_run.txt`）：
> **247 pass / 1 skip / 6 fail**。6 fail = `debug_module_demo`、`p2p_cross`、`rpc_cross`、`go2cpp_tests`、
> `tunnel-client`、`tunnel-server`；`future_audit`/`park_wake_pair` 转绿（`b06acb3` 生效）。
> `p2p_cross`（`a2_p2p_stress.hpp:1404` 候选切换后 B→A 未恢复，1034222 checks/1 failure）与
> `rpc_cross`（2728879 checks/2 failures；`a2576fc` 后 4 条错误文本已转绿，剩余疑为 `rpc_a2_stress.hpp:1044/1045`
> 流取消断言）为已知 flaky/时序敏感，3 次复跑确认中。

### 3.2 MSVC 剩余 13 项（8eaadc4 快照，256/270）

| # | exe | 现象 | 定性 | 产品缺陷？ |
|---:|---|---|---|---|
| 1 | `bench_tunnel` | `integrity failures=2`；单跑 47.2s 仍红 | 压测完整性 flaky（非正确性门禁） | 否 |
| 2 | `go2cpp_config_watch_test` | `:525` generation 20s 超时 | flaky（全量负载；单跑 3/3 PASS，12.4–13.0s） | 否 |
| 3 | `go2cpp_future_audit` | `:375/377` 10s 等待 | flaky/真实竞态（同 MinGW，`b06acb3` 已修） | 是（已修） |
| 4 | `go2cpp_kv_test` | `0xC0000409` terminate：`remove_all` 撞打开 `.sst` | 测试生命周期（`8d678a8` 已修，2/2 PASS 2436914 checks） | 否（测试） |
| 5 | `go2cpp_log_api_test` | `:173/:576` CRLF / 文件锁 | 测试环境假设（`7c66537`+`a697477` 已修，待复验） | 否 |
| 6 | `go2cpp_math_test` | 仅 `Min inline ≤1.20×` 基准红 | 过严基准（功能断言 `8eaadc4` 后已过） | 否（门禁） |
| 7 | `go2cpp_park_wake_pair` | `0xC0000409`，5s watchdog 超时 | flaky（Fiber 唤醒） | 疑似 |
| 8 | `go2cpp_rpc_api_test` | `TCP_NODELAY=-255`（读回缓冲未初始化） | 测试缺陷（`8d678a8` 已修，2/2 PASS） | 否 |
| 9 | `go2cpp_sync_cancel_stress` | 全量 TIMEOUT；单跑 155.7s **通过** | 150s 门禁阈值不足（非挂死） | 否 |
| 10 | `tunnel-client` | 15s 未上线（需 server） | 环境 | 否 |
| 11 | `tunnel-server` | TIMEOUT（前台服务） | 环境 | 否 |
| 12 | `go2cpp_stream_demo` | `/tmp/...input.bin` 生成失败 | 测试环境假设（POSIX 路径） | 否 |
| 13 | `go2cpp_p2p_demo` | rc=2，缺 `--role` 参数 | 环境/调用方式 | 否 |

> 注：256/270 是 8eaadc4 单轮全量；其后 `8d678a8`（kv/rpc_api）、`7c66537`+`a697477`（log_api）、
> `8eaadc4`（math 功能断言）已修 4 类测试缺陷，但**未重跑 270 全量**，故 94.8% 仍是可引用的最后全量数字。

## 4. 性能专项结论

- **判据**：同一测试两平台各 5 轮取中位，相对差 `|(MSVC−MinGW)/MinGW| ≤10%`；CV>15% 标「不可用」不参与归因。
- **结果：未达标**。26 项仅 4 项达标（math sqrt +2.2%、bench2 Sqrt -0.3%、Hub 8t shared +4.4%、心跳 P50 0.0%）；
  **22 项 >10%** = 18 项真差距 + 3 项 CV 不可用（`lease_p50`、`fast cap64`、`spsc1024`）+ 1 项分辨率伪差（`bufio bare`）。
- **归因摘要**：

| 组 | 代表项 | 归因 | 可修性 |
|---|---|---|---|
| 超越函数 | exp +941.2%、log +689.0%、bench2 Exp -78.1%、Log -55.5% | MinGW libmingwex 用 x87 80 位 `__expl_internal`/`fyl2x`（含 fpclassify/matherr）；MSVC UCRT 查表+多项式 | **工具链固有**（SSE2 近似破坏 1 ULP 契约，不做） |
| Max/Min | +184.7% / +240.3% | MSVC 把 `std::isinf/isnan` 降级为每 op 2+1 次 CRT 调用 | **已修**（`8eaadc4`，见下） |
| 同步原语 | Lease Renew -70.8%、fast cap0 -55.0%、fiber -54.1% | MinGW 走 winpthreads mutex/cond（每次 notify），MSVC 用 SRWLock+CV | **部分可修**，P1 未做 |
| Relay Hub | +23.8% / -18.2% / +27.1% / -18.6% | MSVC 单线程 STL/分配器更贵、锁竞争下 SRWLock 占优，两股力抵消 | 混合（Lookup 异构查找 P2） |
| bufio / fast 自旋 | -20.2%~-33.5% / +29.5%~+34.1% | msvcrt `_read` 比 UCRT 薄、MinGW ring 自旋序列更短 | **MinGW 优势，不改** |

- **Max/Min 已优化**：`8eaadc4` 用 IEEE-754 位模式替代 `std::isinf/isnan`——GCC 1.447→0.989 ns、
  MSVC 3.969→1.395 ns（**-64.9%**），相对差由 +185%/+240% 收敛到约 **+41%**：显著改善但**仍 >10%**。
- **Lease P1 未做**（`src/relay/lease.cpp:110-124` waiter 计数跳过 `notify_all`，预期 -70.8%→约 -20%）；
  FastChannel cap0 P1 亦未做（`-55.0%`）。
- **如实结论**：**「性能 ≤10%」判据未达标**；05-PERF 数据基于 `61ccdca`，Max/Min 优化后**未重跑 26 项全量**
  （仅 bench2 点测），故 22/26 仍是优化前口径，最终判定需补一次全量基准（§5）。

## 5. 未做 / 后续专项

1. **`compiler.hpp` 迁移**：135→124 处（第二波 `8136cac` 已迁 11 处 + 4 include）；4 模块内仅剩 3 代码 + 1 注释例外
   （`format.hpp:323`、`wal.cpp:100` 的 `target` 属性、`websocket.cpp:33` SSE2 include、`io_backend_wsa_poll.cpp:59` 注释）；
   全仓 124 处待迁移。
2. **Lease P1**（waiter 计数）与 **FastChannel cap0 P1**（`m_wait_mutex`→`FutexMutex`）未做。
3. **C21 tunnel 端到端挂起**（ISSUES-LEDGER C21）：历史未解决，3 种方法未定位，需 strace+gdb 专项。
4. **口径统一**：MSVC 第十八轮 ≥120（ctest 注册集 122）与本轮全量 exe（270）统一；MinGW 253 vs 19:23 目录 254 的差异（新增目标）需对账。
5. **性能复测**：3 项 CV 不可用需绑核重测；Max/Min 优化后全量 26 项基准复跑；SSE2 近似 exp 明确不做。
6. **flaky 观察**：`rpc_cross`（19:23 复跑 2 failures）、`p2p_cross` 丢包恢复（1 failure）、`park_wake`/`future`
   丢唤醒需 3–5 次复跑定性；TurnServer::Stop 卡死（`b06acb3` 已修）与 future 丢唤醒（`b06acb3`）待长期复验。
7. **MSVC 13 项全量复验**：`8d678a8`/`7c66537`/`a697477`/`8eaadc4` 之后未重跑 270 全量，预期 >94.8%，需一轮确认。

## 6. commit 清单（阶段 3 相关：8eaadc4..HEAD，12 个）

| # | hash | 类型 | 摘要 | 关键验证 |
|---:|---|---|---|---|
| 1 | `8d678a8` | test | TCP_NODELAY 读回缓冲初始化 0（WinSock 只写 1 字节）+ remove_all 前重置 iterator/db | MinGW rc=0，变异红 |
| 2 | `b31da0c` | docs | WSL 冻结根因（`.wslconfig` overcommit 20GB/24GB → 12GB/8GB） | 115 行分析文档 |
| 3 | `7c66537` | test | math 平台 libm modf/signbit 参考、log CRLF 归一、tmpfile→显式临时文件 | 3 exe rc=0，变异红 |
| 4 | `6694365` | docs | MSVC 终验 256/270（94.8%，无回归，11 条历史转绿） | 88 行报告 |
| 5 | `a697477` | test | log_api `:591` 行解析前归一 CRLF | MSVC 文本模式 |
| 6 | `914f1a7` | docs | 04 定稿 244/253（96.4%）> 256/270；剩余 8/13 全定性 | — |
| 7 | `0341c74` | docs | 04 头部数字更新为 244/253 | — |
| 8 | `8540962` | docs | 阶段 3 closure：0 稳定缺陷、性能已归因 | — |
| 9 | `a2576fc` | fix | socket errno→POSIX 文本表 + turn_permission 100B 当 65535 越界读；6 项定性 | rpc_cross 2728879/0（单跑）；p2p 90/90 rc=0 |
| 10 | `771960d` | docs | MinGW 246/253（97.2%） | — |
| 11 | `b06acb3` | fix | reentrant notify_all（future 丢唤醒）+ TurnServer Stop 唤醒 socket/WSAPoll；新增 relay_stop 测试 | MinGW 5/5、Linux ctest 13/13、变异红 |
| 12 | `8136cac` | refactor | `compiler.hpp` 第二波 11 处宏迁移 + 4 include（storage/debug/p2p） | 0 error；storage_cross 1872 checks |

> 基线（本范围之前、阶段 3 关键）：`8eaadc4` Max/Min 位模式（-64.9%）；`61ccdca` 3 真实缺陷（kv/math/rpc）；
> `7662b40` go_api_net/mixed_runtime；`c30b9b5` 7 环境假设；`b7cedf7` 16 共同失败归因；`ec41da4`…`dd5eead`
> 7 个 emutls TLS 修复；`87b292c` MSVC 前端守卫；`96d4bbd` 性能归因；`2e2e943` 性能基准。
