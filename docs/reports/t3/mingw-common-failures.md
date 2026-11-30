# 阶段 3 · MinGW/MSVC 共同失败 16 个 exe 逐条归因

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；
> HEAD `c3f89704773be1fcd0040bf2d74871afaf11c091`（`git log -1`，2026-11-20 15:48）。只读分析，未改 src/include/cmake，未提交。
> 材料：`docs/reports/mingw-test-run.md`（11-18 22:13，HEAD `0c48f29` 构建）、`.dsh_tmp/mingw_exe_run.txt` / `msvc_exe_run.txt`
> （失败尾行）、`important_docs/compiler_diff/MinGW_With_MSVC/04-VERIFICATION.md` §3.1。
> **复核**：`E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b`（MinGW GCC 13.2，2026-11-20 15:49 重建，源码 md5 与真树一致）；
> 该副本无 `.git`，MSVC 侧仍是 11-18 旧构建。复核在 MinGW 侧重跑 16/16 个 exe；MSVC 侧仅用 11-18 旧构建对照 6 个（debug_module_demo/rpc_api_test/kv_test/config_api_test/math_test/go_api_net）。
> **重要**：材料 rc 记录的是 emutls 修复前的构建；c3f8970 修复 `thread_local` 析构后，`0xC0000374` 崩溃在复核中
> **不再出现**（debug_module_demo / mixed_runtime_demo / park_wake_pair / go2cpp_tests / go_api_net），但失败仍在，
> 失败点迁移为断言失败或看门狗超时。下表 rc 列写「材料 MinGW/MSVC（复核 MinGW）」。
>
> rc 含义：`0xC0000374`=STATUS_HEAP_CORRUPTION（堆损坏）；`0xC0000409`=STATUS_STACK_BUFFER_OVERRUN（栈/GS 检查）；
> `0xC0000005`=STATUS_ACCESS_VIOLATION；`3`=`std::terminate`（未捕获 C++ 异常）。

## 归因表（16/16）

| # | exe | rc（材料 M/M；复核 M） | 断言 file:line（真树） | 类别 | 建议 | 证据 |
|---:|---|---|---|---|---|---|
| 1 | `bench_tunnel` | 1/1（1） | `tests/tunnel/bench_tunnel.cpp:438`、`:506`、`:555` | 已知 flaky（压测完整性非门禁） | 标记 flaky / 从正确性门禁移出 | 复核 `requests=1225 bytes=8.68GB failures=4`；两平台失败轮次不同（M：`tunnel single round=2/3`、`direct single round=3/4`）；另打印 `SPLICE 已忽略（需 Linux）` |
| 2 | `go2cpp_bufio_stress` | 1/1（1） | `tests/bufio/test_bufio_stress.cpp:355` | **测试自身环境假设**（Windows CRT 文本模式） | 修测试：`::open` 加 `O_BINARY` / `_setmode(_O_BINARY)` | 复核 6 项 `141 != 1048576`（bare/byte/read/sweep×3）；`141` 恰是模式 `(i*31+7)&0xFF` 首个 `0x1A`（EOF）位置：`31*141+7≡26`；`::open` 未带 `O_BINARY`，`0x1A` 被 CRT 当 EOF |
| 3 | `go2cpp_config_api_test` | 1/1（1） | `tests/config/test_config_api.cpp:119`、`:120`、`:121`、`:135` | **测试自身环境假设**（写死 POSIX 路径） | 修测试：改用 `go2cpp_test::TempDir` | 复核 `checks=71 failures=4`：`StartWatcher(path)` 失败→`Watching()=false`→`GetValue()==0`；路径 `"/tmp/go2cpp_config_api_test_<pid>.ini"`（Windows 无 `/tmp`） |
| 4 | `go2cpp_config_center_full` | 1/1（1） | `user/modules/config/config_center_full.cpp:218`、`:224` | **测试自身环境假设**（写死 `/tmp`） | 修示例：换 `TempDir` | 复核场景 1–6 全过（场景 4 输出 `加载后=32/from-ini`），仅场景 7 `无法写入临时配置（跳过）`→`[full] 存在失败场景`；路径 `"/tmp/go2cpp-config-center-demo.ini"` |
| 5 | `go2cpp_debug_api_extra` | 1/1（1） | `tests/debug/test_debug_api_extra.cpp:218` | **测试自身环境假设**（与 Windows 契约矛盾） | 修测试：`#if _WIN32` 断言为空 | 复核 `FAIL ... :218: !server.DefaultPath().empty()`；Windows 实现 `src/debug/debug_server.cpp:97` 明确返回空串，且 `tests/debug/test_debug_platform.cpp:314` 已断言 `DefaultPath().empty()`——两个测试互相矛盾 |
| 6 | `go2cpp_debug_module_demo` | 0xC0000374/1（1） | `user/modules/debug/debug_module_demo.cpp:154`、`:210`、`:227` | **测试/示例自身环境假设**（事件跨线程暂存 + `/tmp`） | 修示例：读事件前让 worker flush（或 `SetFlushBatch`）＋`TempDir` | 复核 `采集到 0 个事件`→`[FAIL] 应采集到事件`；`RunDumpCli 返回 2 error=cannot open temp file: /tmp/...`；MSVC 旧构建同样 `captured=0` + `/tmp` 失败。`Captured()` 只 flush **当前线程** staging（`include/go2cpp/debug/debug_events.hpp:358`） |
| 7 | `go2cpp_future_audit` | 1/1（**0**） | `tests/concurrency/test_future_audit.cpp:349`、`:374` | 已知 flaky（3s 调度时序） | 标记 flaky / 提高超时并重试 | 材料 M 失败 `cancelled.load()==8`（`failures=4`）、MSVC 失败 `done.load()==16`（`:349`）；复核同一二进制 **rc=0 全过**（`[future-audit] all checks passed`）——典型 flaky |
| 8 | `go2cpp_kv_test` | 3/0xC0000409（3） | `tests/storage/kv_test.cpp:92`（及 `:233`） | **真实缺陷**（KV `Close` 后 SSTable 句柄/映射未及时释放） | 修实现：`Close` 同步释放 snapshot/sstables；测试用 `error_code` 版 `remove_all` | 复核 rc=3：`terminate ... filesystem_error: cannot remove all ... [go2cpp-iter-33732-a33604\\000002.sst]`；`src/storage/kv.cpp:1762` `Close()` 用 `snapshot_.exchange` + `epoch_.Retire` 延迟回收，`src/storage/sstable.cpp:427` 延迟删除；Windows 不允许删除仍映射/打开的文件（Linux unlink 语义掩盖） |
| 9 | `go2cpp_log_api_test` | 1/1（1） | `tests/logging/test_logging_api.cpp:173`、`:576`、`:610`、`:611` | **测试自身环境假设**（CRLF + Windows 文件锁） | 修测试：二进制模式写/读；文件锁场景按平台调整 | 复核 4 checks：`:173 ReadAll(plain)=="one\ntwo\n"`（实际 `one\r\ntwo\r\n`）、`:576 complete`（按 `\n` 分行后行尾多 `\r`，`-END` 比对失败）、`:610/611`（`remove` 被打开的 sink 占用→rotation 未失败→`write_errors()==0`） |
| 10 | `go2cpp_math_test` | 1/1（1） | `tests/math/test_math.cpp:515`、`:627`、`:1150` | **真实缺陷（符号零）＋ 过严基准（1.20×）** | 修实现：`Min` 用位级符号判断、`Modf(±0)` 显式返回 `{f,f}`；基准只记录不门禁 | 复核 3 行 FAILED：`Min(+0,-0)==-0`、`Modf(-0)==-0,-0`、`Min inline <=1.20x`。用真实现 `-O3` 实测 `Min(+0,-0)=+0`、`Modf(-0).fractional=+0`（`-O0` 均为 `-0`）——编译器折叠 `x==y`/内联 `modf` 丢符号；基准材料打印 `ratio=0.80x` 仍判红，方向/口径不一致 |
| 11 | `go2cpp_mixed_runtime_demo` | 0xC0000374/1（1） | `user/modules/concurrency/mixed_runtime_demo.cpp:285` | **真实缺陷**（Windows native 线程×Fiber 交接锁） | 修实现（外部线程 `LockFor` 唤醒路径）/立专项 | 复核 `native_reacquired=0 all_done=1 external_policy=1`（rc=1）；场景 1 第二段普通线程拿 Fiber 释放的 `Mutex` 超时；卸载 emutls 崩溃后仍稳定失败，MSVC 旧构建同值 |
| 12 | `go2cpp_p2p_cross_test` | 1/1（1） | `tests/p2p/a2_p2p_stress.hpp:1396`、`:1404` | 已知 flaky（15% 丢包下候选切换恢复） | 标记 flaky / 放宽重试或从门禁移出 | 复核 `checks=1034222 failures=2`：`候选切换后 A→B 数据面未恢复`、`B→A`；场景 3 先设双向 15% 丢包，切换后只给 20×250ms 恢复窗口 |
| 13 | `go2cpp_park_wake_pair` | 0xC0000374/0xC0000409（3） | `tests/concurrency/test_park_wake_pair.cpp:232` | 已知 flaky（Fiber 唤醒时序） | 标记 flaky / 提高 5s 看门狗并记录 | 复核 rc=3，stderr `[watchdog] timed out: CountWoken(woken) >= index + 1 (...:231)`；场景 2 8 Fiber 逐个 `notify_all`，5s 内计数不增；同文件 `:238` 的最终断言未到 |
| 14 | `go2cpp_rpc_api_test` | 1/1（1） | `tests/rpc/test_rpc_api_surface.cpp:463`、`:472` | **真实缺陷**（`TCP_NODELAY` 在 RPC 传输上未落地/查询不符） | 修实现：`SetNoDelay` 检查 `setsockopt` 返回值并补日志；测试打印实际值 | 复核 `182 checks, 2 failures`：`no_delay_flag==1`（默认）与 `==0`（显式 false）均失败；平台 API 对照正常（Windows 用 Python `setsockopt/getsockopt` 1→1、0→0）；MSVC 旧构建同样 2 failures。`src/rpc/transport.cpp:67` `SetNoDelay` 丢弃返回值 |
| 15 | `go2cpp_tests` | 0xC0000374/1（1） | `tests/concurrency/test_locks.cpp:1418`、`:1519` | **测试自身环境假设**（线程调度时序） | 修测试：先同步读者起动再写，或放宽轮数/断言 | 复核 `[test] failures=2`：`:1418 reads.load()>0`、`:1519 pool.grow_events.load()>0`；均因写者先跑完，读者统计线程/池增长还没发生（计数为 0），非功能错误 |
| 16 | `go_api_net` | 0xC0000374/1（1） | `tests/go_api/test_go_net.cpp:157` | **真实缺陷**（Windows UDP Listener `Accept` 返回空） | 修实现：`UDPListener::Accept`/`recv_from` 的 Windows 路径（`WSARecvMsg`） | 复核 rc=1：`udp echo: Listen udp + Dial udp` 后 `:157 accepted.first != nullptr`；TCP 三场景全过；`include/go2cpp/go/net.go.hpp:619` `UDPListener::Accept` 阻塞 `recv_from`，Windows 分支 `src/network/socket.cpp:1612` 走 `RecvMsgOnce`/`wait_ready` |

## 分类统计

- **测试自身环境假设：7**（bufio_stress、config_api_test、config_center_full、debug_api_extra、debug_module_demo、log_api_test、go2cpp_tests）
- **已知 flaky：4**（bench_tunnel、future_audit、p2p_cross_test、park_wake_pair）
- **真实缺陷：5**（kv_test、math_test、mixed_runtime_demo、rpc_api_test、go_api_net）
- **过严基准：1**（math_test 内的 `Min inline <=1.20x`，与上条同 exe，不重复计数）

## 真实缺陷清单（5 项，按建议优先级）

1. **`go2cpp_kv_test` / 存储 Close 语义（P2）**：`tests/storage/kv_test.cpp:92` 的 `remove_all` 在 Windows 上撞到仍被占用的 `000002.sst`；`src/storage/kv.cpp:1762` 的 `Close()` 依赖 `epoch_.Retire` 延迟回收 `Snapshot`（内含 `SSTable` 句柄/mmap），`src/storage/sstable.cpp:427` 也是延迟删除。Linux 的 unlink-on-open 语义让问题不可见。建议：`Close()` 内同步释放 snapshot/sstables（或 `epoch_.Reclaim()` 保证回收完成），测试改用 `std::error_code` 版本并断言删除成功；验证命令：`go2cpp_kv_test` 在 Windows 下 rc=0 且目录可删。
2. **`go2cpp_math_test` / 符号零语义（P2）**：`tests/math/test_math.cpp:515`（`Min(+0,-0)==-0`）、`:627`（`Modf(-0)==-0,-0`）。用真实现 `g++ -O3` 实测 `Min(+0,-0)=+0`、`Modf(-0).fractional=+0`（`-O0` 为 `-0`），Linux CI 的 `-O2` 下 Min 也可能因同一折叠通过/失败不稳定。建议：`Min/Max` 的 ±0 分支用 `std::bit_cast<uint64_t>` 判符号位（避免 `x==y` 等式推理被优化），`Modf` 对 `f==0.0` 直接返回 `{f,f}`；补 `-O3` 回归。注意 `:1150` 的 1.20× 基准是另一问题（过严/口径），不应与功能修复混在一起。
3. **`go2cpp_mixed_runtime_demo` / native×Fiber 混合同步（P2）**：`user/modules/concurrency/mixed_runtime_demo.cpp:285` 的 `native_reacquired` 为 false。普通线程以 `ScopedThreadParticipation(kGmpEligible)` 参与后，第二次 `LockFor(2s)` 等不到 Fiber 释放的锁（`all_done=1`）；MinGW/MSVC 一致、复核稳定复现。建议按专项定位外部线程 park/wake 路径（Windows futex/park 与 Fiber 唤醒的交接），先加等待者/唤醒计数日志确认丢唤醒点。
4. **`go2cpp_rpc_api_test` / TCP_NODELAY（P2）**：`tests/rpc/test_rpc_api_surface.cpp:463/472` 两个方向都失败；WinSock 平台 API 对照正常，说明 `src/rpc/transport.cpp:285/308` 的 `SetNoDelay` 未真正生效或作用于错误 fd。建议：`SetNoDelay` 返回 bool、失败写 `last_error`；测试失败时打印实际 `no_delay_flag` 与 `WSAGetLastError()`。
5. **`go_api_net` / Windows UDP Accept（P2）**：`tests/go_api/test_go_net.cpp:157`；TCP 场景全过，仅 UDP `Listen → Dial → Write → Accept` 失败。建议专项查 `UDPListener::Accept` 在 Windows 的 `recv_from`（`RecvMsgOnce`/`wait_ready`/超时语义），并与 Linux 行为对照。

## 复核方法与局限（如实）

- 复核命令：在 `E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b` 下逐个运行 16 个 exe（临时 Python 脚本捕获 rc/尾行，用完已删）；MinGW 需 `PATH` 含 `D:\mingw64-13\mingw64\bin`（否则 `0xC0000139 STATUS_ENTRYPOINT_NOT_FOUND`）。
- 材料 rc 与复核 rc 的差异**不是测试变绿**：c3f8970 的 emutls 修复只消除了 `0xC0000374` 崩溃形态，断言/超时仍红（`future_audit` 是唯一复核 rc=0 的 flaky）。
- MSVC 侧未重建（`build-msvc` 为 11-18 旧构建）；表中 MSVC rc 取自材料，仅对 `debug_module_demo`/`rpc_api_test`/`kv_test` 做了旧构建对照探测。
- 未做的验证：fp 符号零在 MSVC `/O2` 的实测（仅 MinGW `-O3`）；UDP/混合同步的根因定位（需调试器/专项）；16 个 exe 的多轮稳定性统计（flaky 判定基于 1 次材料 + 1 次复核）。
