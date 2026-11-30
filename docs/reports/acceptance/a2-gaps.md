# A2 证据核对：media / app / io / debug / logging

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 核对人：A2 证据核对 agent（只读任务）
> 核对时间：2026-11-13 16:30–16:55（Asia/Shanghai）
> 被核对树：`/UserData/CodexWorkSpace/Go2cpp`（WSL，真树；**不是** `E:\CodexWorkspace\Go2Cpp`）
> HEAD：`aba1257`（仅 docs；代码基线 `bd0e9ce`，`aba1257` 相对 `bd0e9ce` 只改 `docs/reports/acceptance/task1-acceptance.md`）
> 工作树：干净（`git status --porcelain` 仅 3 个未跟踪的 bench 生成物，与本核对无关）

## 0. 方法与口径

四类定义（沿用 `docs/longrun/95-task1-plan.md`）：

| # | 类别 | 判据 |
|---|---|---|
| ① | 大数据量压测 | ≥100 万条 / 1e6 迭代 |
| ② | 随机测试 | ≥10 万次，固定种子 |
| ③ | 真实场景 | ≥3 个 |
| ④ | 混合 + 变异 | 并发 + 慢 + 断连 + 部分失败，且有变异验证 |

核对动作：
1. `ls tests/<模块>/` + grep 规模常量（`1e6`/`1000000`/`100000`/`10000`/`iterations`/`ops=`）；
2. 找 `*a2*` / `stress*` / `scenario*` / `mixed*` 文件；
3. 在**新建的独立构建目录**（不改源码、不提交）里构建并运行代表性用例，记录实际 checks 数：
   - `.build-a2-gaps`（默认配置，`GO2CPP_DEBUG_DUMP=OFF`）
   - `.build-a2-gaps-on`（`-DGO2CPP_DEBUG_DUMP=ON`，仅用于 debug 的场景/混合段）
   - 配置命令见 §8；两个目录均未纳入 git，任务结束后可删。
4. 运行时间均 <60 s/用例（清单见 §8）。

**重要限定**：本报告只回答「测试里有没有这一类、规模够不够、跑出来什么数字」，**不**重新评估 A2 代码质量；提交信息里的历史数字（如 `cea944f`/`de20614`）只作辅助证据，并明确标注「来自 commit message，本次未复跑」。

## 1. 总表（5 模块 × 四类）

| 模块 | ① 压测（≥1e6） | ② 随机（≥10 万，固定种子） | ③ 真实场景（≥3） | ④ 混合 + 变异 | 判定 |
|---|---|---|---|---|---|
| **media** | **有**：1e6 帧分片 / 1e7 采样（`test_audio.cpp:1650,1734`；实测 **409,355 checks**） | **有**：10 万包乱序（`test_media_cross.cpp:83`，固定种子；实测 **282 checks**，`reordered=93,764`） | **有**：8 个端到端场景（`test_e2e.cpp:4-13`；实测 **359 checks**） | **缺**：无「并发+慢+断连+部分失败」组合，无变异验证 | **3/4**（缺 ④） |
| **app** | **缺**：最大 1000 并发流 / 1 GiB（`app_test_load.cpp:34`），<1e6 | **缺**：固定种子随机仅 300 轮（`app_test_realtime_resume.cpp:187-188`） | **有**：网关 / 房间 / 断线续传（实测 **78 / 52 / 737** checks） | **缺**：无混合四要素，无变异 | **1/4**（缺 ①②④） |
| **io** | **缺**：最大 1 万轮就绪/超时竞态（`test_io.cpp:378`） | **缺**：无 10 万级随机；`test_io_audit` 只有 200 轮×8 对（`test_io_audit.cpp:362-363`） | **缺**：只有 6 项并发审计，非业务场景 | **缺**：审计含并发/失败，但无「慢/断连/部分失败」组合，无变异 | **0/4** |
| **debug** | **有**：事件 10 万 + 快照 10 万 + timer 10 万 + dump 2.5 万（`test_debug_a2.cpp:336,370,438,457`；实测 325,000 次） | **有**：10 万次，固定种子 `0xDB6A2026A2`（`test_debug_a2.cpp:95,491`；实测） | **有**：3 场景（`:688,812,965`；**需 `DEBUG_DUMP=ON`**，ON 下实测全跑） | **有**：4 线程 + 慢消费 + 中途 Stop + 部分失败（`:1131`，ON 下实测 `records=527,364`）；变异有 commit 记录 `cea944f` | **4/4**（③④ 依赖 ON 构建） |
| **logging** | **有**：10 万条 / 4 Sink（`test_logging_a2.cpp` `RunThroughputTest`；实测 **1,646,569 条/s**） | **有**：10 万次，seed `0xa2c0ffee`（实测通过 74,026 / 拒绝 25,974） | **有**：3 场景（同步文件轮转 / Buffered 四策略 / 8 线程 16 万条） | **有**：4 线程×5,000 + 慢 Sink 100 µs + reopen 16 次 + 部分失败隔离；变异 2 处（commit `de20614` 记录） | **4/4** |

**汇总：完整四类 = debug、logging（2 个）；3/4 = media；1/4 = app；0/4 = io。**
与 `task1-acceptance.md` §2.3 的「media/app/io/debug/logging 无 A2 结果数字」相比：**debug、logging 实际已有完整四类且本次实测通过**（原报告漏了这两个），**media 有 3 类**，**app 只有场景类**，**io 确实全缺**。

## 2. media（3/4）

### ① ≥1e6 压测 —— 有

| 证据 | 规模 | 本次实测 |
|---|---|---|
| `tests/media/test_audio.cpp:1650` `constexpr std::size_t kSamples = 10000000;` | 1e7 采样（µ-law 编解码 + RTP 头编码） | `media_test_audio` → **OK (409,355 checks)**，`[PERF] ulaw_decode samples=10000000 ... M_per_s=680.0` |
| `tests/media/test_audio.cpp:1734` `constexpr std::size_t kFrames = 1000000;` | 1e6 帧整帧分片 | 同上 |
| `tests/media/test_jitter_buffer.cpp:608`（场景 12「压测 1e6 帧 + 内存有界 + 零分配」） | 1e6 帧 | 未单独运行（文件内注释声明） |
| `tests/media/test_sfu.cpp:629` `constexpr std::uint64_t kFrames = 1000000ULL;` | 1e6 帧转发 | 未单独运行（文件内注释声明） |

> 结论：**有**，且 `test_audio` 本次实跑拿到 409,355 checks。

### ② ≥10 万随机（固定种子）—— 有

| 证据 | 规模/种子 | 本次实测 |
|---|---|---|
| `tests/media/test_media_cross.cpp:83` `kTotal = 100000`；`:11`/`:22` 注释「100k packets ... fixed seed」「固定种子 mt19937」 | 10 万包乱序投递 | `media_test_cross` → **OK (282 checks)**，`delivered=100000 reordered=93764` |
| `tests/media/test_rtx.cpp:878` `kPackets = 100000` | 10 万包 NACK/RTX | 未单独运行 |
| `tests/media/test_srtp.cpp:929` `total = 100000` | 10 万包 SRTP | 未单独运行 |

### ③ ≥3 真实场景 —— 有

`tests/media/test_e2e.cpp:4-13` 明确列 8 个「真实场景」（静止桌面 / 窗口拖动 / 字幕滚动 / 全画面噪声 / raw-i420 / raw-bgra / 真实 X11 / 丢包恢复）。本次实测 `media_test_e2e` → **OK (359 checks)**，8 个 scene 均有逐帧校验输出（如 `scene=x11-320x240 p50=0.307ms`、`loss recovery: decoded=4 dropped=0 incomplete=1`）。

### ④ 混合 + 变异 —— **缺**

- **没有该类测试**（不是没搜到）：`grep -rn "并发|断连|部分失败" tests/media/*.cpp` 无命中；`test_transport.cpp`/`test_degradation.cpp` 的「断线」是单控制器状态机（`test_degradation.cpp:222` `disconnect_after_ms`），不含并发+慢消费组合。
- **无变异验证**：`test_dtls.cpp:367` 的 `mutations` 是密码学雪崩测试，`test_signaling.cpp:1044` 的 SDP mutation 是 fuzz，二者都**不是**「改坏实现后断言必须变红」的变异靶子。
- 因此 media 缺 ④ 的两个子项：混合场景、变异验证。

## 3. app（1/4）

### ① ≥1e6 压测 —— **缺**

- 最大负载是 `tests/app/app_test_load.cpp:34` `kStreams = 1000`（1000 并发 KV 流 + 1 GiB 资源传输），是**并发数**不是 1e6 迭代。
- `tests/app/test_gateway.cpp:682` `kRequests = 1000`（压测 1000 次转发），量级不足。
- `tests/app/bench_app_ready.cpp:216` 有 `100000000ULL` FlushFrames，但那是 **benchmark 目标**（`GO2CPP_BUILD_BENCHMARKS`），不是测试用例，不能算 A2 ①。
- 结论：**没有该类测试**；不是没搜到。

### ② ≥10 万随机（固定种子）—— **缺**

- `tests/app/app_test_realtime_resume.cpp:187-188` 有固定种子 `mt19937 rng(20261104U)`，但 `rounds = 300`。
- `tests/app/app_test_frame.cpp:252,353` 固定种子，规模为单帧/少量轮次。
- 无任何 ≥10 万次随机序列；**没有该类测试**。

### ③ ≥3 真实场景 —— 有

| 场景 | 证据 | 本次实测 |
|---|---|---|
| HTTP 网关（路由/中间件/超时/502/健康聚合/压测） | `tests/app/test_gateway.cpp` | **checks=78, failures=0** |
| 实时房间（多连接/广播/`CloseAll`） | `tests/app/test_realtime_room.cpp` | **checks=52, failures=0** |
| 断线续传（序号/环形淘汰/补发/gap/吞吐） | `tests/app/app_test_realtime_resume.cpp` | **737 项检查，0 失败**；`200000 条 Assign` 吞吐 2358 万条/s |
| 连接层（握手/多流/流控/取消/GOAWAY） | `tests/app/app_test_connection.cpp` | **checks=202, failures=0** |

### ④ 混合 + 变异 —— **缺**

- `app_test_connection.cpp` 有单项错误路径（回调抛异常 → 关闭、`ResetStream` 重入），但**没有**「并发 + 慢 + 断连 + 部分失败」四要素同场的用例。
- 无变异验证。**没有该类测试**。

## 4. io（0/4）

io 模块实现：`src/network/io.cpp`（`include/go2cpp/io.hpp`）+ `src/network/io_backend*.cpp`。`tests/` 下**没有 `tests/io/` 目录**，也没有 `*a2*` 文件；相关用例只有：

| 文件 | 内容 | 规模 |
|---|---|---|
| `tests/network/test_io.cpp` | IOManager 功能 + 就绪/超时竞态 | `:378` `kRounds = 10000`（1 万轮） |
| `tests/network/test_io_audit.cpp` | 并发审计（EPOLLHUP/停止唤醒/cancel_all/notify_close/代际/wait_any） | `:129` `kWaiters=16`；`:362-363` 200 轮 × 8 对 = 1,600 次 |
| `tests/replay/test_io_replay.cpp` | 录制/回放（属 replay 模块） | 小规模合成序列 |

| 类别 | 判定 | 说明 |
|---|---|---|
| ① 压测 | **缺** | 最大 1 万轮（`test_io.cpp:378`），差两个数量级；**没有该类测试** |
| ② 随机 ≥10 万 | **缺** | 无固定种子 10 万级随机；`test_io_audit` 的 200 轮是竞态压力不是随机；**没有该类测试** |
| ③ ≥3 真实场景 | **缺** | `test_io_audit` 的 6 项是审计项，不是业务场景；**没有该类测试** |
| ④ 混合 + 变异 | **缺** | 审计覆盖了并发与部分失败（`lost_wakeups=0`），但无「慢写端/对端断连」组合，无变异验证；**没有该类测试** |

本次实测 `go2cpp_io_audit` → `[io-audit] all checks passed`（`rounds=200 pairs=8 lost_wakeups=0 rounds_with_lost=0`）。注意：该可执行**不打印 checks 总数**，只有 "all checks passed"。

与 `task1-acceptance.md:78`「io 无独立 A2 数字」一致：**io 确实完全没有 A2 四类测试**。

## 5. debug（4/4，③④ 依赖 `DEBUG_DUMP=ON`）

核心文件：`tests/debug/test_debug_a2.cpp`（1386 行，`GO2CPP_TEST_FILTER=debug_a2` 接线）。

### ① 压测 —— 有

`test_debug_a2.cpp:336`（事件 10 万）、`:370`（快照 10 万）、`:438`（timer 快照 10 万）、`:457`（timer dump 2.5 万）。本次实测（ON 构建）：

```
[a2] events     n=100000 elapsed_ms=2.65
[a2] snapshots  n=100000 elapsed_ms=1038.17
[a2] timer_snap n=100000 elapsed_ms=18.98
[a2] timer_dumps n=25000 elapsed_ms=823.71
```
合计 **325,000 次**（OFF 构建为 485 ms，ON 构建为 1885 ms）。

### ② 随机 —— 有

`:491` `iterations = a2_scaled(100000)`；`:492` `std::mt19937_64 rng(kRandomSeed)`；`:95` `constexpr std::uint64_t kRandomSeed = 0xDB6A2026A2ULL`（**固定种子**）。实测 `random n=100000 seed=0xDB6A2026A2 records=50004 ...`。

### ③ 真实场景 —— 有（需 ON 构建）

`:688`（DebugServer 启停 + socket 客户端）、`:812`（dump 快照一致性 text/JSON 交叉）、`:965`（timer/scheduler 视图）。

- **默认 OFF 构建**：`[a2] SKIP socket 场景：GO2CPP_DEBUG_DUMP=OFF` → 只实测 2/3 场景。
- **ON 构建**（`.build-a2-gaps-on`）：三场景全跑，`[a2] timerview active=128 dumps=512+ cancels=64`，无 SKIP。

### ④ 混合 + 变异 —— 有（需 ON 构建；变异为 commit 记录）

`:1131` `a2_run_scenario_mixed()`。ON 构建实测：`[a2] mixed push_frames=5 dropped_total=1689 dropped_backpressure=0 records=527364`（并发上报 + 慢消费者 + 背压丢弃 + 中途 Stop/重启 + 部分失败）。
**变异**：commit `cea944f` 记录「`debug_dump.cpp:653` DumpTimer active+1 → 4930 failures（5 处断言），恢复后全绿；双配置 ON 全 PASS、OFF PASS」。**本次未复跑变异实验**，该条属「提交信息证据」，标注为辅助。

**限定**：`go2cpp_tests` 框架只统计 `g_failures`，**不打印 checks 总数**，因此 debug 的 checks 数无法给出——这是证据链的一个缺口（不是测试缺失）。

## 6. logging（4/4）

核心文件：`tests/logging/test_logging_a2.cpp` + 独立构建脚本 `tests/logging/build_and_run_a2.sh`（只编 2 个源文件，7.4 s 跑完）。

本次实测输出（默认规模）：

```
[logging-a2] scale=1.000 seed=0xa2c0ffee
[throughput] 条数=100000 耗时=0.061s 吞吐=1646569 条/s 有效字节=4.80 MiB 吞吐=79.12 MiB/s
[random] 迭代=100000 通过=74026 拒绝=25974 耗时=0.188s 种子=0xa2c0ffee
[buffered] kBySize/kByTime/kImmediate/bypass 四条路径断言完成
[concurrent] 8 线程 × 20000 条 = 160000 条，耗时=0.099s，吞吐 1621318 条/s
[mixed] 4 线程 × 5000 条 = 20000 条，慢 Sink 100 us/条，中途 reopen=16，耗时=0.908s
[logging-a2] all checks passed
```

| 类别 | 判定 | 证据 |
|---|---|---|
| ① 压测 | **有** | 10 万条 / 4 级别 / 4 Sink；实测 1,646,569 条/s、79.12 MiB/s |
| ② 随机 | **有** | 10 万次，固定种子 `0xa2c0ffee`；通过 74,026 / 拒绝 25,974 |
| ③ 场景 | **有** | 3 场景：同步文件轮转、Buffered 四策略、8 线程 16 万条并发 |
| ④ 混合 + 变异 | **有** | 4 线程×5,000 + 慢 Sink 100 µs + 中途 reopen 16 次 + 只读目录/`/dev/full` 失败隔离；变异 2 处（commit `de20614`：`log.cpp:544` `>=`→`>`、`log.cpp:1117` `>=`→`>`，共 18 条断言变红） |

**限定**：A2 脚本只打印 `[logging-a2] all checks passed`，**不打印 checks 总数**；`go2cpp_log_buffer_test` 也只打印 `[log-buffer] failures=0`。因此 logging 同样缺「checks 数」这一数字（测试本身齐全）。

## 7. 补测建议（共 10 条）

| # | 模块 | 缺的类 | 建议 |
|---|---|---|---|
| 1 | media | ④ | 新增 `tests/media/test_media_mixed.cpp`：4 peer 并发发布/订阅 + 慢渲染端（人为 200 ms/帧消费）+ DTLS 中途断开 + 10% 分片校验失败，跑 1e5 帧，断言「无死锁 / p99 延迟 / 丢帧率 / 无跨 peer 串流」；再加 2 个变异靶子（JitterBuffer 序号比较 `<=`→`<`、RTCP 报告块字段 +1），要求改坏后必须变红。 |
| 2 | app | ① | 新增 `tests/app/app_test_stress.cpp`：1e6 次 connection Step（1000 流 × 1000 帧）或 1e6 次 KV 往返，打印 ops/s 与 p50/p99。 |
| 3 | app | ② | 同上文件：固定种子 10 万次随机操作序列（握手/开流/流控/取消/GOAWAY/重连交错），失败打印种子+序号。 |
| 4 | app | ④ | 同上文件：并发流 + 慢消费 + 中途断连 + 部分流失败同场，加 1 个变异靶（`Close` 状态判断）。 |
| 5 | io | ① | 新增 `tests/network/test_io_a2.cpp`：1e6 次 `WaitFor`（就绪/超时各半，批量 64），打印 ops/s。 |
| 6 | io | ② | 同上：固定种子 10 万次随机 fd 事件序列（read/write/close/带外/超时交错），失败可复现。 |
| 7 | io | ③ | 同上：3 个真实场景——pipe 回环、跨进程 socket 回环、timer+io 混合唤醒。 |
| 8 | io | ④ | 同上：并发等待 + 慢写端 + 对端 `shutdown` 断连 + `EBADF` 部分失败；变异靶「notify_close 只唤醒队头」→ 必须红（`test_io_audit.cpp` 的 drain 窗口注释已指出该实现路径）。 |
| 9 | debug | ③④ | 把 `-DGO2CPP_DEBUG_DUMP=ON` 的 `debug_a2` 纳入 CI/验收记录（当前默认 OFF 构建会 SKIP socket 场景与混合 socket 段）；并补一份可复跑的变异脚本（记录 `debug_dump.cpp:653` 的改坏→红→恢复→绿）。 |
| 10 | logging/全模块 | 证据 | 给 A2 测试补 **checks 总数输出**（logging A2 脚本、`go2cpp_log_buffer_test`、debug A2、`go2cpp_io_audit` 当前都只有 "all passed/failures=0"）；否则「实测 checks 数」这一列在 debug/logging/io 上永远为空。 |

## 8. 实测命令与原始输出摘要

构建（不改源码、不提交；`.gitignore` 已覆盖 `.build-*`）：

```bash
cmake -S . -B .build-a2-gaps -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_APP=ON \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=OFF -DGO2CPP_BUILD_OS_MONITOR_TESTS=OFF
cmake --build .build-a2-gaps --target media_test_cross media_test_audio media_test_e2e \
      app_test_connection app_test_gateway app_test_realtime_room app_test_realtime_resume \
      go2cpp_log_buffer_test go2cpp_io_audit go2cpp_tests -j 8

cmake -S . -B .build-a2-gaps-on ... -DGO2CPP_DEBUG_DUMP=ON
cmake --build .build-a2-gaps-on --target go2cpp_tests -j 8
```

| 用例 | 命令 | 结果 |
|---|---|---|
| media cross | `.build-a2-gaps/media_test_cross` | `[test_media_cross] OK (282 checks)`，`delivered=100000 reordered=93764` |
| media audio | `.build-a2-gaps/media_test_audio` | `[audio] OK (409355 checks)`，`[PERF] ulaw_decode samples=10000000 M_per_s=680.0`，7.2 s |
| media e2e | `.build-a2-gaps/media_test_e2e` | `[test_e2e] OK (359 checks)`，8 场景，0.69 s |
| app connection | `.build-a2-gaps/app_test_connection` | `checks=202 failures=0` |
| app gateway | `.build-a2-gaps/app_test_gateway` | `[gateway] checks=78 failures=0` |
| app realtime room | `.build-a2-gaps/app_test_realtime_room` | `[realtime_room] checks=52 failures=0` |
| app realtime resume | `.build-a2-gaps/app_test_realtime_resume` | `737 项检查，0 失败`，`200000 条 Assign` 2358 万条/s |
| io audit | `.build-a2-gaps/go2cpp_io_audit` | `all checks passed`，`rounds=200 pairs=8 lost_wakeups=0` |
| log buffer | `.build-a2-gaps/go2cpp_log_buffer_test` | `[log-buffer] failures=0` |
| logging A2 | `bash tests/logging/build_and_run_a2.sh` | 5 段规模输出 + `all checks passed`，7.4 s |
| debug A2 (OFF) | `GO2CPP_TEST_FILTER=debug_a2 .build-a2-gaps/go2cpp_tests` | `all checks passed`，686 ms，**2 处 SKIP**（server / 混合 socket） |
| debug A2 (ON) | `GO2CPP_TEST_FILTER=debug_a2 .build-a2-gaps-on/go2cpp_tests` | `all checks passed`，8.45 s，无 SKIP，`records=527364` |

## 9. 结论

- **debug、logging**：四类齐全，本次实测通过；原 `task1-acceptance.md` 的「无结果数字」判断**低估**了（缺的是「checks 总数」这一输出，不是测试）。
- **media**：3/4，唯一实缺是 ④ 混合+变异。
- **app**：1/4，只有真实场景类，①②④ 全缺。
- **io**：0/4，确实没有任何 A2 四类测试（与 `task1-acceptance.md:78` 一致）。
- 补测建议 10 条（§7）。**未改动任何代码、未提交**；仅新增本文件与两个 `.build-a2-gaps*` 构建目录（未跟踪，可删）。


---

## 更新（2026-11-13 18:04，`66ff891`）：**io 已从 0/4 补齐到 4/4**

- ① 压测：1e6 次 `WaitFor` + 1e6 轮 ADD/MOD/DEL（3e6 `epoll_ctl`）→ **checks=5,000,012**；
- ② 随机：10 万步固定种子 `0x10A20FFEE` → **checks=133,637**；
- ③ 场景 4 个：TCP echo 6×25=150/150、UDP 40/40、pipe+HUP+普通文件必须 EPERM、timer+io → **checks=574**；
- ④ 混合：8 连接并发×20 轮=160/160、3 慢消费者、3 对端 RST、4 部分失败 → **checks=35**；
- **合计 5,134,258 checks / 0 failed**；`GO2CPP_TEST_FILTER=io` **5.5s**；全量 `go2cpp_tests` all passed；
- **变异验证**：`probe_immediate` 的 timeout 返回改成 Ready → stress failed=1,000,001、random failed=24,207
  （测试变红）；还原后全绿。

**-> A2 现在 15/15 模块四类齐全。** 仍存的「证据链缺口」是 io/debug/logging 的**其他**测试框架
不打印 checks 总数（io 的 A2 部分已打印）。
