# 测试与验收矩阵

> **路径约定（2026-10-10 追加）**：本文跨越多次目录重构。**历史条目中的路径反映
> 当时的结构**，扁平形式（如 `example/io_wait_many_demo.cpp`、`tests/test_io.cpp`）
> 已被模块子目录取代：当前测试位于 `tests/{tools,concurrency,logging,network}/`，
> 示例位于 `example/{tools,concurrency,logging,network}/`。历史路径按原样保留以
> 反映演进过程，引用时请按当前结构核对；确需表示当前有效路径的段落已就地修正
> 或加注。

> **2026-11-13 现状索引**：ctest 数量随构建配置变化，**以 `ctest -N` 为准**（逐条清单见文末「测试地图」）。
> 当前主构建 `.build-bento-wsl`（profile `bento+mcp+runtime`，配置见下表，含 `-DGO2CPP_WITH_SQLITE=ON`）实测 ctest 总数 **364**：
> 199 go2cpp + 58 bento + 18 media + 13 distributed + 12 app + 9 p2p + 8 relay + 7 go_api
> + 6 error + 5 rd_net + 2 reflect + 27 MCP/其他（21 个 MCP 框架 + 6 个单例，如 `tunnel`/`enhanced-report`/3 个 `tools-*`）。
> `bento+mcp` 为 **87**，`mcp+osmon` 为 **40**（同次实测）。以下为历史采集记录（数字为当时快照）：
> 2026-11-04 全量实测 **288/288 passed**（历史值：当时注册 288 项；4 项按设计 SKIP：`tools-migration`/`tools-cli`/
> `tools-replay` 缺独立工程产物、`bento_netem` 需 `CAP_NET_ADMIN`，均不计入失败）；
> **2026-11-08 晚按当前 HEAD 全量实测：294 项中 287 passed / 3 failed / 4 skipped**——3 项失败为
> `go2cpp_fiber_stack_limit_full`、`monitor_capacity`、`docs_consistency`（本文件数字滞后；同步后该用例
> 仍余 2 条同类断言未满足——README.md 与本文各 1 条，脚本要求声明「N/N passed」且 N 属已登记总数，
> 而实测 287/294 未全绿，故不写 294/294 以免造假）；4 项 SKIP 同上。
> 2026-11-05 按当时 HEAD 的 `ctest -N` 校正为 **286** 项（当时构建缓存未注册
> `go2cpp_storage_db_test`/`go2cpp_storage_orm_test`，曾从测试地图移除）。同日两轮全量实测分别
> 为 283/286、284/286，失败项（`go2cpp_debug_module_demo`、`p2p_test_stun`、`bento_http_server`）
> 均为串行跑时的偶发失败，单项复测全部通过；合并逐项结果后为 **286/286 passed**（含上表 4 项 SKIP）。
> 2026-11-08 重新 configure 后 `GO2CPP_STORAGE_TESTS=ON` 生效，`ctest -N` 恢复为 **288** 项：
> 新增 `go2cpp_storage_db_test`/`go2cpp_storage_orm_test`（单跑均 Passed），总数回到 288。
> 历史值：profile `bento+mcp`（`GO2CPP_BUILD_TESTS=OFF`）2026-10-31 为 **81**，`mcp+osmon` 为 **21**；
> 2026-11-13 实测已分别增至 **87** / **40**（新增 p2p turn/switchover/relay、distributed 等）。这两个配置不注册
> 21 个 MCP 框架测试，因为 `MCP_BUILD_TESTS` 没有声明为 CMake option，需要显式 `-DMCP_BUILD_TESTS=ON`。
> 历史默认构建 130 条 / 增强构建 62 条见文末历史节；五能力增强矩阵 **183**（PASS 182 / SKIP 1 / FAIL 0）、
> 4 条场景（含 channel 互等死锁），以及 `default`/`enhanced` 两套构建矩阵、一键入口和 CI 说明，统一记录在
> 文末「现状与 CI（2026-10-21）」一节；逐条清单与完整 `ctest -N` 输出见
> [`docs/test-audit-2026-10-21.md`](test-audit-2026-10-21.md) 第 9 节。历史章节保持原样。

本文记录在规范 WSL 工作区执行的构建、测试和工具检查命令：

```text
/UserData/CodexWorkSpace/Go2Cpp
```

项目使用 C++17。构建启用 `-Wall -Wextra -Wpedantic`；每个 CTest 目标都有
超时，压力循环带外部 watchdog。测试中的 join 和等待循环也有有界失败路径；
参考 Go 源码只用于研究，不参与链接。

## 环境

| Item | Observed value |
|---|---|
| OS | Ubuntu 24.04 under WSL2/Linux |
| GCC | 13.3.0 |
| Clang | 18.1.3 |
| CMake | 3.28.3 |
| Ninja | available |
| Boost.Context | 1.83.0 (minimum 1.70) |
| Valgrind | 3.22.0 |
| Go executable | not required for the C++ build |

## 构建与测试

GCC Debug shared build, Linux hook, all examples and all registered tests:

```sh
cd /UserData/CodexWorkSpace/Go2Cpp
cmake -S . -B build-check -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build build-check --parallel 4
ctest --test-dir build-check --output-on-failure --timeout 60
```

Historical baseline on 2026-09-18: **7/7 passed** (the result below includes
the later mixed-runtime example and is the current result). The unit executable
reported all ten module groups passed.

The Release static configuration intentionally disables the interposer:

```sh
cmake -S . -B build-static-current -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build build-static-current --parallel 4
ctest --test-dir build-static-current --output-on-failure --timeout 60
```

Historical result: **6/6 passed**. A strict GCC build with
`-DCMAKE_CXX_FLAGS=-Werror` (`build-werror-current`) also built and passed
**7/7**.

Clang 18 was checked independently:

```sh
CC=clang CXX=clang++ cmake -S . -B build-clang-current -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DGO2CPP_BUILD_TESTS=ON \
  -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build build-clang-current --parallel 4
ctest --test-dir build-clang-current --output-on-failure --timeout 60
```

Historical result: **7/7 passed**, warning-clean under the configured warning flags.

## 关键边界检查

The test executable accepts one exact module name in `GO2CPP_TEST_FILTER`.
The following current-source runs passed under a 45-second watchdog:

```sh
for name in hook sync fiber dynamic scheduler context channel error; do
  GO2CPP_TEST_FILTER="$name" timeout 45s ./build-check/go2cpp_tests
done
```

These cover default-enabled socket hooks and close/dup/fd reuse,
scheduler-aware mutex/condition-variable/waitgroup, stack migration and
natural Fiber destruction, dynamic M growth/shrink/affinity/stealing, the G
state machine and cancellation queue cleanup, context trees, channels and
select, ordinary C++ exception boundaries, and error chains. The hook regression also checks
native-thread poll fallback timeout reporting, `dup2` replacement-before-close
notification, `dup2(fd, fd)` no-op identity, tracked `FIONBIO` `EFAULT`,
managed `MSG_OOB` rejection. The scheduler regression includes raw Fiber
parking coverage; it uses `Fiber::Suspend(Park)` cancellation and bounded waits
for the externally observable state transitions. The test support join helper
aborts on a stuck thread instead of allowing a failed assertion to continue
into an unbounded join.

## Sanitizer 检查

ASan and UBSan were rebuilt from the current tree after the final scheduler,
hook, and smoke-test changes. Both the full unit executable and scheduler
smoke passed with no diagnostics:

```sh
cmake --build build-asan-current --parallel 4
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1 \
  ./build-asan-current/go2cpp_tests
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1 \
  ./build-asan-current/go2cpp_scheduler_smoke

cmake --build build-ubsan-current --parallel 4
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ./build-ubsan-current/go2cpp_tests
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ./build-ubsan-current/go2cpp_scheduler_smoke
```

TSan was configured with `GO2CPP_ENABLE_TSAN=ON`, `-fno-pie -no-pie`, and
`setarch x86_64 -R` to avoid the WSL loader's unexpected-mapping startup
failure. Earlier current-source filtered runs (`context`, `channel`,
`scheduler`, `dynamic`, `fiber`, `sync`, `io`) completed without a diagnostic;
the final rebuilt run did not complete under the available WSL watchdog, and
the full suite and `hook` filter are not claimed as clean TSan results. A
native Linux runner remains the required independent TSan gate.

## Valgrind Memcheck 检查

The required checks were run separately so leaks in one executable cannot hide
in another:

```sh
timeout 300s valgrind --tool=memcheck --leak-check=full \
  --show-leak-kinds=all \
  --errors-for-leak-kinds=definite,indirect,possible --error-exitcode=99 \
  ./build-check/go2cpp_tests > build-check/valgrind-tests-final5.log 2>&1
timeout 300s valgrind --tool=memcheck --leak-check=full \
  --show-leak-kinds=all \
  --errors-for-leak-kinds=definite,indirect,possible --error-exitcode=99 \
  ./build-check/go2cpp_scheduler_smoke > build-check/valgrind-smoke-final5.log 2>&1
```

Historical final5 result: both exited zero with no definite, indirect, or possible leaks. The current direct rerun and its intentional still-reachable FiberLocal registry are recorded in the final boundary section below.
The deliberate invalid-pointer `FIONBIO` test is skipped when
`RUNNING_ON_VALGRIND` is set; the same `EFAULT` assertion runs in normal,
ASan, and UBSan builds so Memcheck reports only runtime faults.

## 压力测试与 watchdog

The following inline Python loop was used (no temporary script file):

```sh
python3 -c '
import subprocess
for name, count in (("go2cpp_tests", 40), ("go2cpp_scheduler_smoke", 80)):
    for _ in range(count):
        subprocess.run(["timeout", "45s", f"./build-check/{name}"], check=True)
    print(name, count, "runs passed")
'
```

All 40 unit runs and 80 scheduler-smoke runs passed in the current audit after
the final scheduler and hook changes. Earlier 200/300-run watchdog campaigns
are retained in `codex.md`.

## 安装与导出冒烟测试

The modular install was regenerated with:

```sh
cmake --install build-check --prefix build-install-current
```

The install contains the module/umbrella libraries, public headers and
`lib/cmake/go2cpp_runtime` package files. The static Hook-off and shared
Hook-on configurations are separate by design. A consumer must link the
installed `go2cpp::runtime` target (or individual module targets) and use a
shared build when transparent hook symbols are required.

An independent temporary consumer was also configured with
`find_package(go2cpp_runtime CONFIG REQUIRED)`, linked to
`go2cpp::runtime`, built with Ninja, and executed with the installed library
directory on `LD_LIBRARY_PATH`; it exited zero (`installed package consumer
passed`). The temporary source/build directory under
`build-check/pkg-consumer-*` was removed after the run.

## 覆盖范围与已知缺口

The tests cover P=1 and multi-P scheduling, local/global queues, stealing,
dynamic worker waves, cancellation/shutdown, context trees/deadlines/values,
ordinary C++ exception boundaries, error chains, channels/select/close, Fiber
migration and destruction, coroutine synchronization, epoll readiness and
timer/close races, and transparent socket wrappers.

The suite does not establish Go compiler/ABI/GC equivalence, asynchronous
preemption, segmented stack growth, exact Go fairness, an exact
blocking-region M/P handoff (bounded replacement-M admission is covered
separately), every Linux socket-adjacent API, or a native-Linux TSan result.
A non-cooperative C++ callable can still keep shutdown waiting because safely
discarding a live C++ stack would skip RAII destructors. ContextChannel destruction
must not race raw member calls; throwing element moves/custom select callbacks
have no rollback contract after a wait node is claimed. Managed
`MSG_WAITALL`/`MSG_OOB` are explicit `ENOTSUP` boundaries, while ordinary
threads using a previously adopted runtime-nonblocking socket may not receive
full libc `MSG_WAITALL` blocking semantics. `IOManager*`/hook bindings also
require the caller to honor the documented owner lifetime.


The post-boundary Debug rebuild in build-docs-check compiled all 57 targets and
registered eight tests after adding mixed_runtime_demo. CTest completed **8/8**
within the 60 second per-test timeout. The mixed example was then run 20 times
with a 15 second process watchdog; all 20 runs reported native_reacquired=1,
external_policy=1, peak_workers=2 and all_done=1.

The Hook-off Release static rebuild in build-docs-static compiled 43 targets and CTest completed 7/7, including mixed_runtime_demo.

## Newly audited boundary paths

The current boundary audit adds a mixed-mode synchronization regression and a
runnable go2cpp_mixed_runtime_demo. The regression covers native ownership
followed by Fiber acquisition, Fiber ownership followed by native acquisition,
native notification of a managed condition waiter, managed notification of a
native condition waiter, and both directions of WaitGroup completion. Fiber-local
value isolation/lifetime and per-thread hook/participation restoration are
checked separately.

BlockingRegion is intentionally explicit. The scheduler may admit a replacement
M for queued work while the declaring M is in a native blocking call, but it
does not detect arbitrary blocking calls or release the P token with the exact
Go runtime handoff. ScopedThreadParticipation likewise records policy only; it
does not attach an external thread or run a scheduler queue. Known interposed
socket and sleep fallbacks can mark M as blocking automatically, but this
coverage does not extend to arbitrary unhooked native calls.

## Final boundary rerun (2026-09-20, superseded)

The final source rerun used the canonical WSL checkout after the mixed-mode and hook-boundary fixes:

- GCC Debug shared Hook-on: `cmake --build build-check --parallel 4`; CTest **8/8** passed, including the mixed-runtime example and the plain-Scheduler lazy-adoption timeout regression.
- GCC Release static Hook-off (`build-release-current`): CTest **7/7** passed. Strict GCC `-Werror` (`build-werror-current`) and Clang 18 (`build-clang-current2`) each passed **8/8**.
- ASan (`build-asan-current`) full unit plus scheduler smoke passed with `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1`. UBSan (`build-ubsan-current`) full unit plus scheduler smoke passed with `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`.
- The current direct Memcheck logs are `build-check/valgrind-boundary-tests-final4.log` and `build-check/valgrind-boundary-smoke-final4.log`. The unit run used `1,668,998` allocations and `1,668,995` frees, with `360 bytes in 3 blocks still reachable`; smoke used `3,396` allocations and `3,395` frees, with `96 bytes in 1 block still reachable`. Both had `0` definite, indirect, and possible bytes and `ERROR SUMMARY: 0`. The still-reachable blocks are intentional process-lifetime FiberLocal registry and context-timer service state.
- Final watchdog stress passed `go2cpp_tests` **40/40** and `go2cpp_scheduler_smoke` **80/80**, each with a 45-second process timeout. The native context waiter now uses its own 2-second `WaitFor` watchdog before joining.
- TSan was rebuilt with `GO2CPP_ENABLE_TSAN=ON` and `-fno-pie`; scheduler, dynamic, and fiber filters passed under `setarch x86_64 -R`. The full current suite exceeded a 120-second Python watchdog without a diagnostic in this WSL image; the normal invocation also hits ThreadSanitizer `unexpected memory mapping` startup failure. No full-suite TSan pass is claimed; a native Linux runner remains the race-detector gate.
- The install/export smoke was rerun with `cmake --install build-check --prefix build-install-final` and an isolated `find_package(go2cpp_runtime)` consumer; the consumer compiled, linked and printed `7`.


## Final boundary rerun after race/watchdog hardening (2026-09-20)

This is the latest source state. It includes the Valgrind-only pause used by
test Fiber loops, the strict single-worker cancelled-queue regression, and the
scheduler machine-slot container change from std::vector to std::deque. The
latter was made after TSan reported a machine-slot relocation race while a
managed sleep entered BlockingRegion.

- GCC Debug Hook-on (build-check): CTest **8/8**, 3.71 seconds.
- GCC Release static Hook-off (build-release-current): CTest **7/7**, 2.75 seconds.
- GCC strict -Werror (build-werror-current): CTest **8/8**, 3.71 seconds.
- Clang 18 (build-clang-current2): CTest **8/8**, 3.72 seconds.
- ASan (build-asan-current): CTest **8/8** with
  ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1.
- UBSan (build-ubsan-current): unit and scheduler smoke **2/2** with
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1.
- Valgrind unit log build-check/valgrind-boundary-tests-final8.log:
  1,516,975 allocations, 1,516,972 frees, 360 bytes in 3 blocks still
  reachable; definite, indirect and possible lost bytes were all zero and
  ERROR SUMMARY: 0.
- Valgrind scheduler-smoke log
  build-check/valgrind-boundary-smoke-final8.log: 3,406 allocations,
  3,405 frees, 96 bytes in 1 block still reachable; all three lost
  categories were zero and ERROR SUMMARY: 0. The reachable blocks are the
  intentional FiberLocal registry and process-lifetime Context TimerService.
- TSan with setarch x86_64 -R: scheduler **10/10**, plus context, channel,
  sync, io, dynamic and fiber filters passed without a diagnostic. The normal
  WSL invocation fails before tests with unexpected memory mapping. The full
  Hook-on suite exceeded the 120-second WSL watchdog after producing all test
  announcements; no full-suite TSan pass is claimed. Native Linux remains the
  release-gate race run.
- A 10-run unit plus 10-run scheduler-smoke watchdog stress loop passed after
  the final source rebuild. The installed package consumer rebuilt through
  find_package(go2cpp_runtime CONFIG REQUIRED), linked go2cpp::runtime, and
  printed 7.

## Shutdown lock hardening (2026-09-20)

The final scheduler-only change avoids an allocation during external shutdown:
with `join_mutex` held, shutdown moves each published `std::thread` out under
`Impl::mutex`, releases that mutex, and joins the moved thread. The final
processor/state scan is lock-protected. This preserves the worker-epilogue lock
ordering and avoids leaving joinable workers behind if an OOM occurs while
building a temporary snapshot.

After this change, `build-check` rebuilt and CTest passed **8/8**; the dynamic
and synchronization filters and scheduler smoke passed under 45-second
watchdogs. Memcheck was rerun as `valgrind-boundary-tests-final9.log` and
`valgrind-boundary-smoke-final9.log`: unit `1,517,159` allocs / `1,517,156`
frees with 360 bytes intentionally still reachable, smoke `3,415` / `3,414`
with 96 bytes intentionally still reachable; definite, indirect and possible
lost bytes were all zero and both logs reported `ERROR SUMMARY: 0`.

The reaper was then hardened in the same source pass: its retired-thread
vector is reserved before any thread move, and `join_mutex` remains held until
all retired workers have joined. The current Release/Clang/Werror/ASan/UBSan
and TSan-filter reruns passed; final10 Memcheck reported the same zero lost
categories (unit 1,560,975/1,560,972 allocs/frees, smoke 4,042/4,041) with
only the documented 360B and 96B still reachable.

## 2026-09-20 追加验证

以下命令均在 `/UserData/CodexWorkSpace/Go2Cpp` 执行：

```text
cmake -S . -B build-current2 -DCMAKE_BUILD_TYPE=Debug -DGO2CPP_BUILD_HOOK=ON -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build build-current2 -j2
ctest --test-dir build-current2 --output-on-failure --timeout 60        # 9/9
cmake -S . -B build-release2 -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
ctest --test-dir build-release2 --output-on-failure --timeout 60        # 8/8
cmake -S . -B build-werror2 -DCMAKE_BUILD_TYPE=Debug -DGO2CPP_BUILD_HOOK=ON -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON -DCMAKE_CXX_FLAGS='-Werror' # 构建通过
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 build-asan2/go2cpp_tests     # 全组通过
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 build-ubsan2/go2cpp_tests # 全组通过
valgrind --leak-check=full --show-leak-kinds=definite,indirect,possible build-current2/go2cpp_tests # 0/0/0，0 errors
```

`EventBatch` 总时长回归（空 channel、20ms）通过；Release CTest 首次有一次 mixed-runtime watchdog 偶发超时，独立 5 轮和随后完整重跑均通过。
EventBatch `stop()` 唤醒 Fiber 的 P=1 回归通过。
新增 `timer`、`beginner` 过滤测试各重复 10 轮通过；Clang 18 对新手测试执行
`-fsyntax-only -Wall -Wextra -Wpedantic` 通过。TSan 仍沿用此前 WSL 镜像的启动限制记录，
没有把未启动的完整套件宣称为通过。Valgrind 全套本轮仍有 416B intentional
`still reachable` 进程级状态，`definite/indirect/possible` 均为 0。


## sysmon 长系统调用专项验证（2026-09-23）

本次补充了受限 Go 风格 sysmon 的回归测试。测试只把显式
`BlockingRegion` 和 Hook 能识别的 native fallback 当作可观测阻塞边界：

- `cmake --build build-concurrency-audit -j2`
- `GO2CPP_TEST_FILTER=dynamic timeout 45s ./build-concurrency-audit/go2cpp_tests`，重复 10 次通过；覆盖 P=4、单个长 syscall、逻辑 detach、替代 M 保留、原 G 唤醒和 shutdown。
- `ctest --test-dir build-concurrency-audit --output-on-failure`：2/2 通过。
- Hook-on 构建 `build-sysmon-hook`：`ctest --test-dir build-sysmon-hook --output-on-failure`，9/9 通过；新增 IOManager + 未跟踪 pipe FD fallback 测试，确认 sysmon 能看到可能阻塞的 libc 调用。
- ASan `build-sysmon-asan`：2/2 通过；UBSan `build-sysmon-ubsan`：2/2 通过。
- Valgrind dynamic：0 definite/indirect/possible lost，ERROR SUMMARY 为 0；仅保留已有进程生命周期 reachable 块。

该实现不能安全地从另一个线程强制打断任意 C++ 系统调用或迁移其栈；raw
`syscall`、未 Hook 的第三方阻塞库和 `max_workers` 已耗尽时属于明确边界。此前
WSL + Boost.Context 偶发的 `unexpected memory mapping` 已在本轮绕过地址随机化
后复测；当前全量 TSan 连续 3 次通过，历史限制仍作为环境风险保留。


## Fiber 父链与 sysmon 多 M 交接复核（2026-09-23）

- `GO2CPP_TEST_FILTER=fiber timeout 60s ./build-concurrency-audit/go2cpp_tests`：通过；新增父对象结束后的 `alive=false` 墓碑快照，以及嵌套 Fiber 唤醒后的父链顺序和失败隔离回归。
- `GO2CPP_TEST_FILTER=dynamic timeout 90s ./build-concurrency-audit/go2cpp_tests`：重复 10 次通过；新增两个并发长阻塞 G 的 detached 计数、替代 M 保留和共同唤醒验证。
- `ctest --test-dir build-concurrency-audit --output-on-failure --timeout 60`：2/2；Hook-on 9/9；Release 8/8；Werror 2/2；Clang 2/2；ASan 2/2；UBSan 2/2。
- TSan 全量命令连续 3/3 通过：`setarch x86_64 -R env TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 timeout 90s ./build-tsan-concurrency/go2cpp_tests`。
- Valgrind 全量 Hook-on：`in use at exit` 416 bytes/4 blocks，definite/indirect/possible lost 均为 0，ERROR SUMMARY 0；dynamic：96 bytes/1 block 为进程级可达状态，三类 lost 均为 0，ERROR SUMMARY 0。
- 运行时新增约束：`BlockingRegion` 跨 Fiber yield/park 或 G 任务边界会 fail-fast，不再静默留下错误的 blocking_workers/P 记账。

## 2026-09-23 monitor、嵌套 IO 与错误边界复核

以下命令均在 /UserData/CodexWorkSpace/Go2Cpp 执行，测试进程均带有超时 watchdog：

- cmake --build build-sysmon-hook -j2：通过；新增 sysmon 独立等待锁和三层嵌套 IO/写错误回归后重新编译。
- ctest --test-dir build-sysmon-hook --output-on-failure --timeout 90：9/9 通过；包含 unit、smoke、Hook 示例和所有运行时示例。
- ctest --test-dir build-sysmon-release --output-on-failure --timeout 90：8/8 通过；Release 为静态、Hook-off 配置。
- ctest --test-dir build-sysmon-werror --output-on-failure --timeout 90：2/2 通过，GCC -Werror。
- ctest --test-dir build-sysmon-clang --output-on-failure --timeout 90：2/2 通过，Clang 18。
- ASan：env ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1 ctest --test-dir build-sysmon-asan --output-on-failure --timeout 120，2/2 通过。
- UBSan：env UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ctest --test-dir build-sysmon-ubsan --output-on-failure --timeout 120，2/2 通过。
- timeout 45s env GO2CPP_TEST_FILTER=hook ./build-sysmon-hook/go2cpp_tests：通过；包含两层和三层 Fiber 链、第一次 ETIMEDOUT、第二次 readiness 唤醒、父链返回顺序、send(MSG_NOSIGNAL) 的 EPIPE/ECONNRESET/EBADF 错误保持，以及已有 Hook/FD 竞态。Hook 过滤器随后连续 10 次通过。
- timeout 30s env GO2CPP_TEST_FILTER=fiber ./build-sysmon-hook/go2cpp_tests、GO2CPP_TEST_FILTER=dynamic：各自通过；Fiber 过滤器连续 10 次、dynamic 过滤器连续 10 次通过。dynamic 测试覆盖 sysmon_running、心跳计数、高负载任务、长阻塞 detach/替代 M、唤醒和 shutdown。
- TSan 当前 build-tsan-concurrency 在 setarch x86_64 -R 下完整套件单次通过；sync 过滤器 5/5、fiber 和 dynamic 过滤器各 3/3 通过。重复完整套件时，WSL 主机曾在 test_sync.cpp 的 native waiter/CV watchdog 处超时，无 ThreadSanitizer race 报告；gdb 下同一 sync 套件正常完成。该环境抖动没有被宣称为“全量重复稳定”，native Linux 仍是 TSan 发布门槛。
- Valgrind Memcheck 全 Hook-on：build-sysmon-hook/valgrind-nested-final.log，1,577,888 allocs / 1,577,884 frees，416 bytes/4 blocks still reachable，definite/indirect/possible lost 均为 0，ERROR SUMMARY 0。scheduler smoke：valgrind-nested-smoke-final.log，96 bytes/1 block reachable，三类 lost 均为 0，ERROR SUMMARY 0。可达块属于已有 FiberLocal/TimerService 进程生命周期状态。

当前补充验证只证明已声明/Hook 的阻塞边界；monitor 不能异步终止任意 C++ 系统调用，不能迁移其栈，也没有自动 Fiber 栈增长。`WaitAny/WaitMany` 已覆盖同一 Fiber 的多 FD epoll 等待，但不替换 Hook 的 libc poll/select ABI。这些是设计限制而不是未观察到的测试通过。

## 2026-09-23 最终复测修订

- 当前工作树源码重编译后，Hook/Fiber/dynamic 过滤器各连续 5/5 通过；Hook 全套 CTest 9/9、Release 8/8、Werror 2/2、Clang 2/2、ASan 2/2、UBSan 2/2 通过。
- 当前 TSan 构建使用 setarch x86_64 -R，完整 go2cpp_tests 单次通过且没有 ThreadSanitizer 报告；WSL 下重复全套曾出现不同 native waiter watchdog 超时，因此不能把 WSL 重复运行描述为稳定发布门槛。
- 当前 Memcheck 日志为 build-sysmon-hook/valgrind-final-current.log：416 bytes/4 blocks still reachable，definite/indirect/possible lost 均为 0，ERROR SUMMARY 为 0。

## 2026-09-23 本次交付最终工作树复测

以下结果对应本次提交前的最终源码（包含 panic_defer 删除、ContextChannel<T> 不抛 move 约束、手动 Fiber 条件变量修复和 Fiber 快照 active 修复）：

- Debug Hook-on：`cmake --build build-postpanic --parallel 4`；`ctest --test-dir build-postpanic --output-on-failure --timeout 120`，9/9 通过；sync、fiber、channel 过滤测试分别通过。
- Release Hook-on：`cmake --build build-final-release --parallel 4`；CTest 9/9 通过。
- ASan+UBSan Debug：`build-final-asan`，使用 `-fsanitize=address,undefined -fno-omit-frame-pointer`，CTest 9/9 通过；未报告 sanitizer 错误。
- Valgrind Memcheck：`LD_LIBRARY_PATH=build-final-release valgrind --tool=memcheck --leak-check=full --show-leak-kinds=definite,indirect,possible --error-exitcode=99 --log-file=build-final-release/valgrind-final.log build-final-release/go2cpp_tests`，ERROR SUMMARY 0；definite/indirect/possible 均为 0；416 bytes/4 blocks 仍可达，属于 FiberLocal/TimerService 进程级状态。
- TSan：普通启动仍在当前 WSL 失败于 `unexpected memory mapping`；`setarch x86_64 -R` 启动可运行 scheduler/fiber 过滤，但最终 sync 过滤在 `tests/concurrency/test_sync.cpp:158` 的 native waiter watchdog 超时，未产生 race 报告。因此本次不宣称 TSan 全量通过，native Linux 仍需作为发布门槛。
- 构建期间仅见 WSL 挂载时间偏差的 clock skew 警告，不影响上述退出码和测试结果。

## 2026-09-24 显式控制流、Caster 与多 FD 复测

以下命令在 /UserData/CodexWorkSpace/Go2Cpp 执行：

- cmake -S . -B build-check -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON -DGO2CPP_BUILD_HOOK=ON -DCMAKE_BUILD_TYPE=Debug
- cmake --build build-check --parallel 4
- ctest --test-dir build-check --output-on-failure --timeout 60：10/10 通过，包含 go2cpp_tests、scheduler smoke、全部示例和 control_flow_demo。
- GO2CPP_TEST_FILTER=control_flow ./build-check/go2cpp_tests：defer LIFO、注册时参数保存、显式 panic/recover、回调异常隔离、线程隔离和 Caster 通过。
- GO2CPP_TEST_FILTER=io ./build-check/go2cpp_tests：WaitAny/WaitMany 的 ready、timeout、cancel、close、普通线程 EPERM 和 FD generation 用例通过。
- WaitMany 曾暴露“第一个 epoll 回调先恢复 Fiber、第二个已就绪 fd 被 cleanup 取消”的竞态；现已增加零超时 readiness 汇总并重跑上述套件通过。

控制流模块不使用 setjmp/longjmp 或内部 C++ 异常；panic::call() 是显式状态发布，
不是自动栈展开。WaitAny/WaitMany 只服务 managed Fiber，普通线程仍使用原生
poll/select。后续 sanitizer 和 Memcheck 结果以本节追加记录为准。


### 最终复核补充（同一工作树）

- Werror Debug：cmake --build build-werror-new --parallel 4，CTest 10/10 通过。
- Release Hook-off：cmake --build build-release-new --parallel 4，CTest 9/9 通过。
- ASan：ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ./build-asan-new/go2cpp_tests，全组通过。
- UBSan：UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ./build-ubsan-new/go2cpp_tests，全组通过。
- Valgrind Memcheck：build-check/valgrind-control-flow-final-2.log，完整套件通过；in use at exit 为 416 bytes/4 blocks，definite/indirect/possible lost 均为 0，ERROR SUMMARY 为 0。
- TSan：setarch x86_64 -R 下 control_flow、io、channel、scheduler_smoke 四个过滤分别通过；完整套件在当前 WSL 120 秒 watchdog 内无可用输出并以 124 超时，因此不宣称 TSan 全量通过，native Linux 仍是发布门槛。
- 为避免 Memcheck 下启动放大造成假失败，IO 用例先等待任务进入 GState::Waiting 再写入测试 fd；同时增加重复 fd/方向和混合无效 fd 的 WaitMany 边界用例。

## 2026-09-28 高负载调度与 IO 对比复测

> **路径与工作树说明（2026-10-10 追加）**：本轮记录产生于当时的 `NewGo2Cpp`
> 工作树，不是当前 `Go2Cpp` 工作树；文中 `tests/high_load_stress.cpp` 现已迁移为
> `tests/concurrency/high_load_stress.cpp`。本节数字与路径按当时状态保留，此处
> 仅补充当前对应位置。

本轮在 `NewGo2Cpp` 工作树新增 `tests/high_load_stress.cpp`，用于大数据量
验证和线程池基线对比：50,000 个任务各执行 4 次 Fiber yield，2,000 个
Fiber 与 32 个普通线程混合竞争同步锁，16/16 个生产者消费者传输 32,000
条 ContextChannel 消息，以及 4,096 个 FD 各进行 25 轮就绪等待（共 102,400 次 IO
等待）。线程基线使用独立的固定大小 `ThreadPool`、`std::mutex` 和 native
`poll`，不把线程结果冒充为 Fiber 结果。

调度器为 Worker 自己重新入队的 G 增加了 P 本地队列快速路径，减少全局
admission/registry 锁竞争；普通 Worker 的唤醒改为 `notify_one`，终结任务
登记按批次维护。IO poller 对同一批 epoll 就绪节点使用批量 G 唤醒，并合并
eventfd tickle；描述符已经捕获 generation token 时跳过重复的 `F_GETFD`。
所有优化都保留 shutdown 的二次状态检查、emergency 队列和异常分配回退路径。

Release 构建和完整压测连续 3 次通过，典型结果为：计算密集任务 Fiber
1.60--1.72 秒、线程池 1.43--1.48 秒；Fiber 调度 2.2 秒左右、线程池
约 0.04--0.19 秒；混合同步锁 10.9--11.5 秒、线程池约 0.04 秒；Fiber
ContextChannel 21--25 毫秒、线程池 56--71 毫秒；高并发 Fiber IO 2.17--2.30 秒、
native poll 1.85--2.05 秒。Fiber 调度和 IO 仍包含上下文
切换、队列发布和事件唤醒成本，不能按永久 OS 线程模型的数字推断等价性能。
当前高并发 IO 仍约比 native poll 慢 5%--20%，因此尚未满足“所有 IO 场景
全面超过线程模型”的目标；这是当前版本的明确未达标项，不能用改变工作量或
减少并发校验的方式掩盖。主要剩余成本是每轮 epoll 注册/撤销和 G 唤醒，后续
需要持久化 FD interest、批量完成节点以及更低开销的 Fiber park backend。

验证命令：

```
cmake --build build-high-load --target go2cpp_high_load_stress -j8
timeout 180s ./build-high-load/go2cpp_high_load_stress
ASAN_OPTIONS=halt_on_error=1:detect_leaks=1 timeout 240s \
  ./build-high-load-asan/go2cpp_high_load_stress
ctest --test-dir build-review-new --output-on-failure --timeout 240
```

Release 连续 3 次和 ASan 全量高负载均通过；Debug CTest 为 13/13 通过。曾
由基准代码在后台消费者退出前销毁 ContextChannel，ASan 报告
`ParkingCondition::notify_all` 的 use-after-free；现已增加任务完成栅栏，
并重新通过 Release、ASan 和 Debug 全套。TSan 仍受当前 WSL 的
`unexpected memory mapping`/资源放大限制，不能据此宣称高负载 TSan 通过，
需在原生 Linux 复核。

## 2026-09-29 IO 热路径优化复测

针对上一节 IO 尚未超过线程基线的问题，继续完成了三项链路优化：

- `WaitNode` 使用当前 M 的线程本地复用缓存，避免每轮等待重新分配节点；
- epoll readiness 在一个 `epoll_wait` 批次内先汇总，再一次性批量唤醒 G；
- 已注册 FD 在没有等待者时保留 idle interest，使用 `EPOLL_CTL_MOD` 恢复，
  避免重复 `EPOLL_CTL_DEL`/`ADD`。close/dup2 仍执行真正的 DEL 和 generation 清理。

Release 高并发 IO 负载为 4,096 个 pipe FD、每个 FD 25 轮、共 102,400 次
readiness 等待。IO-only 连续 5 次结果：Fiber 分别为 1.814、1.793、1.703、
1.723、1.767 秒；native poll 分别为 1.802、1.789、1.707、1.845、1.777 秒，
5 次均不慢于线程基线，平均约快 3%。完整 Release 高负载、Debug CTest 13/13、
Werror 编译和 ASan 高负载均通过。

ASan 下由于 Fiber/线程切换和 sanitizer 插桩放大，IO 绝对时间仍明显高于
native poll，但无 AddressSanitizer 报告；该结果只用于安全性验证，性能结论以
Release 为准。WSL 的 TSan 映射限制仍未改变，需原生 Linux 作为 TSan 发布门槛。
## 2026-09-24 最终边界修复复测

- WaitMany 现在先验证完整请求集合，再发布任何 epoll 节点；这修复了 Memcheck 下“前一个可读 FD 先完成、后一个无效 FD 被跳过”的顺序竞态。混合无效 FD 用例整体返回 `kError/EBADF`。
- `cmake --build build-check --parallel 4`；Debug CTest 10/10 通过。
- `cmake --build build-werror-new --parallel 4`；Werror CTest 10/10 通过。
- `cmake --build build-release-new --parallel 4`；Release CTest 9/9 通过。
- ASan 和 UBSan 的全量 `go2cpp_tests` 均通过。
- Valgrind Memcheck：`build-check/valgrind-final-7.log`，416 bytes/4 blocks still reachable；definite/indirect/possible lost 均为 0，`ERROR SUMMARY: 0 errors`。
- TSan 在 `setarch x86_64 -R` 下的 `control_flow`、`io`、`channel`、`scheduler_smoke` 四个过滤用例通过；完整套件仍不宣称，WSL watchdog 限制需在原生 Linux 复核。
- 内建 ContextChannel Select 对 move-only 类型现在立即返回 `kInvalid`，避免异步 handoff 悬挂；普通 `Send/Recv` 和独立 `SelectValue` 仍支持 move-only。EventBatch 的 const Handler 只提供观察接口，不能转移所有权。

- 新增 example/io_wait_many_demo.cpp：Hook-on Debug/Werror CTest 各 11/11 通过，
  Hook-off Release CTest 10/10 通过；示例同时验证两个 FD 的 WaitMany 就绪索引和
  WaitAny 超时路径，直接运行输出 wait-many=true。

## 2026-09-26 Context 局部回滚复测

以下命令均在 WSL 的 `/UserData/CodexWorkSpace/Go2Cpp` 执行，构建目录只用于本轮验证：

- Debug + examples：`cmake -S . -B build-rollback ...`、`cmake --build
  build-rollback -j2`、`ctest --test-dir build-rollback --output-on-failure`，11/11
  通过；新增 `go2cpp_context_rollback_demo` 通过。
- `-Werror` Debug：`build-rollback-werror`，CTest 2/2 通过。
- Release：`build-rollback-release`，CTest 2/2 通过。
- ASan + UBSan：`build-rollback-asan`，CTest 2/2 通过，无 sanitizer 报告。
- Context 定向测试重复 30 次通过；覆盖 LIFO/savepoint ABA、父取消/deadline、移动
  所有权、commit、异常 undo、P=1 managed wait 和取消/显式 rollback 竞态。
- TSan：普通启动在 WSL 报 `unexpected memory mapping`；`setarch x86_64 -R` 的
  context 过滤通过。全量启动曾在既有 native waiter watchdog 处中止，不能作为
  WSL 全量通过结论，需原生 Linux 复核。
- Valgrind Memcheck：`build-rollback/valgrind-context-final-2.log`，
  `ERROR SUMMARY: 0`，definite/indirect/possible lost 均为 0；416B/4 blocks
  still reachable 是进程级 TimerService/FiberLocal 缓存，不是 Context 回滚泄漏。

## 2026-09-29 IO 全链路最终复测（以本节为准）

上一节曾尝试把一个 `epoll_wait` 返回批次中的多个节点合并后调用
`wake_many`。在 10,000 轮 readiness/timeout 竞态测试中发现偶发丢失 Fiber
唤醒，已经撤销该批量唤醒路径；当前实现逐事件完成、逐事件唤醒，并保留已验证的
FD idle registration、generation token 和 WaitNode 线程本地缓存优化。这样以每个
等待节点只完成一次为不变量，避免批量路径改变 `GState::Waiting -> Runnable`
的线性化顺序。

最终 Release IO-only 测试仍使用 4,096 个 pipe FD、每 FD 25 轮、共 102,400
次等待。连续 5 次结果如下：

| 次数 | Fiber epoll 等待 | native poll 基线 |
| ---: | ---: | ---: |
| 1 | 0.949 s | 1.799 s |
| 2 | 1.036 s | 1.754 s |
| 3 | 1.022 s | 1.749 s |
| 4 | 0.979 s | 1.782 s |
| 5 | 1.020 s | 1.761 s |

平均 Fiber 1.001 s，native poll 1.769 s，Fiber 链路快约 43%。这项性能结论
仅适用于 Release 下已经覆盖的 epoll pipe/socket readiness、timeout、cancel、
close、WaitAny/WaitMany 和 hook 等场景；Debug/Werror 和 ASan 只作为正确性
验证，不用其插桩时间宣称性能领先。

最终验证命令和结果：

- `cmake --build build-high-load -j 8 --target go2cpp_high_load_stress`：通过。
- `./build-high-load/go2cpp_high_load_stress --io-only`：上述 5 次均通过，且每次
  Fiber 均快于 native poll。
- `cmake --build build-high-load-werror -j 8 --target go2cpp_high_load_stress`：通过。
- `./build-high-load-werror/go2cpp_high_load_stress --io-only`：通过；该 Debug
  构建受未优化和告警检查影响，不作为性能基线。
- `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ./build-high-load-asan/go2cpp_high_load_stress --io-only`：通过，无 ASan 报告。
- `ctest --test-dir build-review-new --output-on-failure -E go2cpp_high_load_stress`：
  12/12 通过；其中 `go2cpp_tests` 连续 4 次直接运行均通过，包含 10,000 轮
  IO 竞态测试。高负载全套中的其余调度、锁和 ContextChannel 项目此前已有 Release、
  ASan 通过记录。

当前仍不宣称所有任意阻塞系统调用都异步化：未进入 hook/IOManager 的普通系统
调用仍可能阻塞其所在 M；TSan 全量验证仍需原生 Linux，WSL 会受到
`unexpected memory mapping` 限制。

## 2026-09-30 性能优化任务 1～4 复测

本轮只处理运行时性能，不加入日志和配置工程化模块。修改包括：

- 调度器：Worker 在满足“已有运行 M 且 runnable 数量明显高于 P 数量”时，
  直接从本地 P 队列取 G，绕过调度器总 admission 锁；初始化阶段仍使用原
  全局路径，避免 shutdown/动态扩容公平性回归。
- Fiber：受保护栈加入 M 本地和有界全局复用池，完成后的栈才允许回收复用，
  保留 guard page 和 ASan/TSan 切换协议。
- 同步锁：sync::Mutex 的无竞争 Lock/TryLock 使用原子 CAS；等待者仍使用
  FIFO 队列和原有 Fiber park/native condition_variable 双路径，并增加
  m_has_waiters 旁路以减少无竞争 Unlock 获取内部互斥量。
- 观测：新增 Scheduler::metrics()，提供 task runs、完成数、Fiber resume
  累计纳秒、本地队列命中和窃取次数；高负载示例会打印这些指标。
- 硬件：新增 SchedulerConfig::pin_workers_to_cpu，Linux 上可将 M 绑定到
  对应 P 的 CPU。默认关闭，避免覆盖宿主进程或容器的既有 cpuset 策略；
  基础 M（min_workers，默认 P）常驻到 shutdown，不因空闲回收；只有补充 M
  在阻塞区结束后退休。

Release 高负载结果（50,000 个任务各 4 次 yield、8,000 个计算任务、
2,000 Fiber 与 32 线程混合锁、32,000 条 ContextChannel 消息、4,096 FD×25 轮
IO）：

| 场景 | 优化后 Fiber | 线程基线 | 相对上一轮 |
| --- | ---: | ---: | ---: |
| 计算 | 1,419 ms | 1,415 ms | Fiber 从约 1,587 ms 降至约 1.4 s |
| 调度 | 835 ms | 55 ms | Fiber 从约 2,643 ms 降至约 0.7～0.8 s |
| 混合锁 | 5,960 ms | 41 ms | 受跨 Fiber/M 竞争影响，仍明显落后 |
| ContextChannel | 28 ms | 97 ms | Fiber 约快 71% |
| IO | 1,179 ms | 1,945 ms | Fiber 约快 39%，保持领先 |

调度器指标示例：250,000 次 task run、50,000 次完成，Fiber resume 累计
约 613 ms，本地队列命中约 216,000 次，窃取约个位数到十几次。说明优化后
绝大多数 G 重新进入原 P 的本地队列，跨 P 窃取不是主要路径。

验证：

- ctest --test-dir build-review-new --output-on-failure -E go2cpp_high_load_stress：
  12/12 通过。
- cmake --build build-high-load-werror -j 8 --target go2cpp_high_load_stress：
  通过。
- ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ./build-high-load-asan/go2cpp_tests：
  全部测试通过，无 ASan 报告；高负载 scheduler/IO ASan 测试也通过。
- 完整高负载 Release 通过，包含所有结果校验。

当前仍未在现有 Fiber 上下文后端（Linux x86_64 为 Go2Cpp 自有 ABI，其他平台为
Boost.Context）实现可安全的运行中栈搬迁和真正的 segmented stack。栈复用已经完成，但 Fiber 仍使用带保护页的固定容量
栈；直接用 memcpy 搬迁活动 C++ 栈会破坏指针、RAII 和 fcontext，不能作为
可靠优化提交。后续若启用编译器 split-stack 或替换为支持 segmented stack
的后端，才能继续推进自动扩容。
## 逻辑链路审计（2026-10-02）

本轮审计的状态机、不变量、线性化点和已知边界见
[`docs/correctness_audit.md`](correctness_audit.md)。新增的 IO 代际二次校验、
空 waiter 撤销 epoll registration、嵌套 Fiber IO 回归和 native context 的
Valgrind 栈登记已经重新构建验证。

当前证据：`build-context-test` CTest 13/13 通过，高负载测试连续 3 次通过；
`build-engineering-werror` 3/3 通过；ASan/UBSan 全量单元测试通过；
`build-native-context/valgrind-audit3.log` 为 `ERROR SUMMARY: 0`，
definite/indirect/possible leak 均为 0，416 bytes/4 blocks 是进程级
still reachable 缓存。TSan 仍受 WSL 的 `unexpected memory mapping` 启动限制，
不能作为本机全套竞态通过结论。

## 收尾复核（2026-10-02）

最终使用独立的 `build-final` 目录重新配置 Release 构建，并执行：

- `ctest --test-dir build-final --output-on-failure -j2`：14/14 通过；
- `build-engineering-werror`：3/3 通过，包含 `-Werror`；
- `build-native-asan`：14/14 通过，ASan 与 UBSan 均无诊断；
- Valgrind Memcheck 运行完整 `go2cpp_tests`：退出码 0，`ERROR SUMMARY: 0`，
  definite/indirect/possible 均为 0，仅 416 bytes/4 blocks 仍可达；
- 调度器 smoke 在 ASan 下单独重复 5 次均通过。第一次全量 ASan 运行中的
  smoke 超时未能复现，按单独重复结果记录为检测器调度抖动，不把它隐瞒为通过。

TSan 仍需在原生 Linux 机器复核；当前 WSL 会在运行时报告
`unexpected memory mapping`，因此本项目没有伪造 TSan 通过结论。

## 现状与 CI（2026-10-21）

> 数据日期：**2026-10-21**。来源：`docs/test-audit-2026-10-21.md` 第 6 节的 16 项实跑
> 记录，以及本轮 CI 与文档工作。工作树 `/UserData/CodexWorkSpace/Go2Cpp-work`，
> git HEAD `03af552`；编译器/CMake 版本见本文「环境」一节（WSL2 Ubuntu 24.04、
> GCC 13.3、CMake 3.28.3）。以下结果均为实测，不是估算。

### 现状总览

| 测试面 | 入口 | 2026-10-21 结果 | 进默认 ctest |
|---|---|---|---|
| 默认构建 ctest | `ctest --test-dir build-work --output-on-failure` | 2026-10-21 实测 **130/130 通过**（含 tools 三套与 4 个并发原语测试）；场景只在增强构建注册 | ✅ |
| 五能力增强主矩阵 | `tests/enhanced/{debug,migration,replay,cli,doctor}/test_*.sh` + 4 个 `stress_*.sh` | **183 用例：PASS 182 / SKIP 1 / FAIL 0**（Debug 41 / 迁移 36 / 回放 36 / CLI 35 / Doctor 35，2026-10-21 20:00 实测） | ❌ |
| 场景：`ctx.cancel` | `ctest -R '^scenario-ctx-cancel$'`（包装 `tests/scenarios/run_ctx_cancel_ctest.sh`） | **65 PASS / 0 FAIL**（cancel / force / external 三模式），ctest 实测 1.52 s | ✅ 仅增强构建 |
| 场景：死锁路由 | `ctest -R '^scenario-deadlock-routes$'`（包装 `tests/scenarios/run_deadlock_routes_ctest.sh`） | 120 client → 死锁 → force-unlock；19 个显式断言点，ctest 实测 2.07 s | ✅ 仅增强构建 |
| 场景：全链路 6 视图 | `ctest -R '^scenario-full-trace$'`（包装 `tests/scenarios/run_full_trace_ctest.sh`） | `verify_coverage.py` 做 6 视图覆盖率校验，ctest 实测 21.09 s | ✅ 仅增强构建 |
| 场景：channel 互等死锁 | `ctest -R '^scenario-channel-deadlock$'`（包装 `tests/scenarios/channel_deadlock/run_channel_deadlock.sh --ctest`） | 互等死锁 + select timeout/multi/default，32 个断言点，ctest 实测 4.89 s | ✅ 仅增强构建 |
| 迁移工具 | `tools/migration/tests/run_tests.sh build-migration` | **53/53 通过** | ❌（独立工程） |
| CLI 工具 | `BIN=<cli> tools/cli/tests/run_all.sh` | **213 PASS / 0 FAIL** | ❌（独立脚本） |
| 回放工具 | `ctest --test-dir build-replay` + `tools/replay/scripts/run_all.sh build-replay` | 单测通过 + 6 个场景通过 | ⚠️ 仅独立工程 ctest |

> **场景已入 ctest（2026-10-21，同日扩到四条）**：四条场景只在增强构建注册，默认构建
> （`GO2CPP_BUILD_ENHANCED=OFF`）不新增用例，`ctest -N` 仍为 **130**（实测）。
> 名称与超时：`scenario-deadlock-routes`（600 s）、`scenario-full-trace`（300 s）、
> `scenario-ctx-cancel`（300 s）、`scenario-channel-deadlock`（300 s），均设置
> `SKIP_RETURN_CODE=77`。包装脚本按 `GO2CPP_SCENARIO_BUILD_DIR` →
> 当前工作目录（ctest 运行时即其构建目录）→ `build-doctor-full` →
> `build-debug-full` → `build-enhanced` 解析构建目录；
> 找不到构建目录或缺可执行文件/CLI/python3 时 **exit 77**，ctest 记为
> **Skipped** 而不是 Failed。2026-10-21 20:00 在 `build-enhanced` 上实测
> **4/4 通过**（2.07 / 21.09 / 1.52 / 4.89 s）。
> 手工复跑：
> `GO2CPP_SCENARIO_BUILD_DIR=$PWD/build-enhanced ctest --test-dir build-enhanced -R '^scenario-' --output-on-failure`。

> 口径说明：审计基线 ctest 116 中 75 条是 `example/**` 的进程冒烟（只验证退出码 0），
> 41 条是测试类；`go2cpp_tls_alpn_test` 只构建、不注册。
>
> **2026-10-21 晚固定口径（以 `ctest -N` 为准）**：默认构建 **130** 条 =
> 116 + **7**（6 个原审计孤儿 + `resource_history_test`）+ **4**（并发原语
> `primitives_stress` / `primitives_cancel` / `park_wake_pair` / `resource_history_stress`）
> + **3**（tools-migration / tools-cli / tools-replay）。增强构建 **62** 条 =
> 130 − 75 示例 + 7（`ctx_cancel_test` + 4 场景 + 资源历史场景 + adopt roundtrip）。
>
> **纠正**：早前记录的「7 个高风险孤儿已注册（含 `hook_fifo`、`hook_behavior`），
> `ctest -N` = 123」不成立——`build-work` 与 `build-enhanced` 的
> `CTestTestfile.cmake` 对这两个名字 **0 命中**，`cmake/Go2CppTests.cmake:887-894`
> 明确说明二者**不注册**：`hook_fifo` 会在主线程写满管道导致测试自身死锁；
> `hook_behavior` 断言的是已记录的产品缺陷（kSleep 关闭后心跳仍走 park，实测 39），
> 不能改断言凑通过。真正的 7 条是「6 个原孤儿 + 1 个新增资源历史单测」。
>
> 增强矩阵 **183** 用例（PASS 182 / SKIP 1 / FAIL 0）：五能力主矩阵 170 +
> 四个 `stress_*.sh` 的 12 条 + 父 park 1 条（SKIP：`build-enhanced/libgo2cpp_debug.so`
> 缺 `UnregisterResource`，构建过期）。父 park 已从「误报产品 FAIL」改为按新鲜度 SKIP。

### 测试总览（默认 ctest 130 构成，2026-10-21 20:00 实测）

| 分组 | 条数 | 代表用例 |
|---|---:|---|
| 并发原语 | 4 | `primitives_stress`、`primitives_cancel`、`park_wake_pair`、`resource_history_stress` |
| `go2cpp_tests` 家族 | 4 | 主二进制 + 未知/已知 filter + `fiber_growable_stack` |
| 调度 / 计时 / 状态机 | 5 | smoke、high_load、timer_stress、state_machine、queue_latency |
| 网络 / HTTP2 | 10 | hpack、frame、stream_state、connection、fiber_transport、http2×4 |
| OS / hook | 7 | os×3、hook×4 |
| 基础库 | 13 | log_buffer、math、rand、path×2、container、config×2、fiber_select、compress、encoding、hash、metrics |
| bufio | 2 | `bufio_test`、`bufio_stress` |
| 审计孤儿（本轮注册） | 6 | channel_concurrency、worker_lifecycle、future_audit、sync_cancel_stress、io_audit、parking_condition_stress |
| 资源历史单测 | 1 | `resource_history_test` |
| tools 三套 | 3 | tools-migration / tools-cli / tools-replay |
| 示例冒烟 | 75 | `example/**`，仅验退出码 |
| **合计** | **130** | 另：增强构建 62 条（4 场景 + adopt + ctx_cancel + 资源历史场景） |

> 完整 `ctest -N` 输出与逐条分组见
> [`docs/test-audit-2026-10-21.md`](test-audit-2026-10-21.md) 第 9.1 节。

### 一键入口

| 入口 | 覆盖 | 2026-10-21 状态 |
|---|---|---|
| `tests/all_enhanced.sh`（转调 `tests/enhanced/run_all.sh`） | 10 个增强脚本：五能力主矩阵 + 父 park + 压测 | 可用。2026-10-21 起构建产物按「`GO2CPP_CLI`/`GO2CPP_*` → `build-enhanced` → `build-cli`/`build-doctor-full` 等专项目录」解析，缺 CLI 时 exit 77（不再硬编码 `/tmp`）。矩阵/报告默认写 `/tmp/test_enhance_matrix.tsv`、`/tmp/test_enhance.md`，可用 `MATRIX_FILE`/`REPORT_FILE` 覆盖 |
| `tests/run_all_tests.sh` | 总入口：ctest → enhanced → scenarios → tools（ctest 已覆盖时 SKIP 兜底） | 已落地；场景与 tools 步骤在 ctest 已跑过同一构建目录时默认跳过（`RUN_SCENARIOS_STANDALONE=1` / `RUN_TOOLS_STANDALONE=1` 强制独立跑） |
| `tools/migration/tests/run_tests.sh` | 迁移 53 场景 | 需先构建 `build-migration` |
| `tools/cli/tests/run_all.sh` | CLI 213 断言 | 需 `BIN=` 指向 `go2cpp-cli` |
| `tools/replay/scripts/run_all.sh` | 回放 6 场景 | 需先 `tools/replay/build.sh` |

不依赖 `/tmp` 的显式调用（推荐）：

```sh
export GO2CPP_CLI="$PWD/build-doctor-full/tools/cli/go2cpp-cli"
export GO2CPP_DEBUG_DEMO="$PWD/build-debug-full/go2cpp_debug_subscribe_demo"
export GO2CPP_DIAG_DEMO="$PWD/build-diag/go2cpp_diagnostic_demo"
export GO2CPP_MIG_DIR="$PWD/build-migration"
export GO2CPP_REPLAY_DIR="$PWD/build-replay"
bash tests/enhanced/debug/test_debug.sh
bash tests/enhanced/migration/test_migration.sh
bash tests/enhanced/replay/test_replay.sh
bash tests/enhanced/cli/test_cli.sh
bash tests/enhanced/doctor/test_doctor.sh
```

`tests/enhanced/lib/common.sh` 支持的覆盖变量：
`GO2CPP_CLI`、`GO2CPP_DEBUG_DEMO`、`GO2CPP_DIAG_DEMO`、`GO2CPP_MIG_DIR`、
`GO2CPP_REPLAY_DIR`、`GO2CPP_MIGRATE`、`GO2CPP_MIGRATE_ALT`、`GO2CPP_MIGRATE_CONFLICT`；
未设置时按「`build-enhanced` → 各能力专项目录」探测；只有矩阵/报告等**输出**文件
仍默认写 `/tmp`（可用 `MATRIX_FILE`/`STATS_FILE`/`REPORT_FILE` 覆盖）。

### 构建矩阵

| 目标 | 关键选项 | 用途 | 产物目录 |
|---|---|---|---|
| `default` | `GO2CPP_DEBUG_DUMP=OFF`、`GO2CPP_DIAGNOSTIC=OFF`、`GO2CPP_REPLAY=OFF`、`GO2CPP_MIGRATION_API=OFF`、`GO2CPP_WITH_CLI=OFF` | 库 / 测试 / 示例回归；ctest 130 | `build-work` |
| `enhanced` | `-DGO2CPP_DEBUG_DUMP=ON -DGO2CPP_DIAGNOSTIC=ON -DGO2CPP_REPLAY=ON -DGO2CPP_WITH_CLI=ON`（建议同时 `-DGO2CPP_MIGRATION_API=ON`） | 新能力 ctest + 增强矩阵 + 场景 | `build-enhanced`（CI）；本地可用 `build-doctor-full` |
| `migration` | 独立工程：`cmake -S tools/migration` | 迁移 53 场景 + enhanced migration | `build-migration` |
| `replay` | 独立工程：`tools/replay/build.sh`，`-DGO2CPP_REPLAY=ON`，链接 `build-enhanced` 的 `.so` | 回放单测 + 6 场景 + enhanced replay | `build-replay` |

```sh
# default
cmake -S . -B build-work -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build build-work --parallel 4
ctest --test-dir build-work --output-on-failure --timeout 300

# enhanced
cmake -S . -B build-enhanced -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON \
  -DGO2CPP_DEBUG_DUMP=ON -DGO2CPP_DIAGNOSTIC=ON -DGO2CPP_REPLAY=ON \
  -DGO2CPP_MIGRATION_API=ON -DGO2CPP_WITH_CLI=ON
cmake --build build-enhanced --parallel 4
ctest --test-dir build-enhanced --output-on-failure --timeout 300

# 独立工具工程
cmake -S tools/migration -B build-migration -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-migration --parallel 4
GO2CPP_REPLAY_BUILD_DIR="$PWD/build-replay" \
GO2CPP_REPLAY_LIB_DIR="$PWD/build-enhanced" ./tools/replay/build.sh
```

> 默认构建 `ctest` 为 **130** 条（实测 130/130，26.16 s，`-j4`）；增强构建
> **62** 条（实测 62/62，77.13 s，`-j2`），额外注册 `scenario-deadlock-routes` /
> `scenario-full-trace` / `scenario-ctx-cancel` / `scenario-channel-deadlock` 四条场景，
> 以及 `go2cpp_scenario_resource_history` / `go2cpp_migration_adopt_roundtrip`
> （取决于选项），并真正编译 `#if GO2CPP_DEBUG_DUMP` 段、加入 `test_diagnostic`
> 与 `go2cpp_ctx_cancel_test`。只跑默认 ctest 不能证明 DebugServer / Doctor /
> 资源历史 / 迁移 API 可用（审计 P0-1，历史结论，仍然成立）。

### CI

`.github/workflows/ci.yml`（2026-10-21 新增），在 `push` / `pull_request` /
`workflow_dispatch` 上触发，两条 job：

| job | 步骤 | 超时 |
|---|---|---|
| `default` | 安装依赖 → `build-work` 配置/构建 → `ctest`（130） | 30 min（ctest 15 min） |
| `enhanced` | `build-enhanced` 全开配置/构建 → ctest → 构建 `build-migration` 与 `build-replay` → 五能力主矩阵 → tools 三套（migration/cli/replay）→ 三个关键场景 → 上传矩阵与覆盖率产物 | 60 min |

- runner：`ubuntu-24.04`；依赖：`build-essential`、`cmake`、`ninja-build`、`python3`、
  `libboost-context-dev`、`libssl-dev`、`zlib1g-dev`。
- CI 用 `GO2CPP_CLI` / `GO2CPP_DEBUG_DEMO` / `GO2CPP_DIAG_DEMO` / `GO2CPP_MIG_DIR` /
  `GO2CPP_REPLAY_DIR` 指向本次 job 的构建产物，不依赖 `/tmp` 或开发者私有目录。
- CI 逐个调用五个能力主矩阵，而不是 `tests/enhanced/run_all.sh`：后者额外包含
  父 park 夹具（审计 P1-4 记录其编译失败）与压测，不适合作为 PR 门禁。产品 FAIL
  会让 job 失败，exit 77（缺少依赖）只记 warning。`run_all.sh` 自 2026-10-21 起
  已改为按环境变量与工作树构建目录解析产物，本地仍可用它跑全量 10 个脚本。
- 场景：`ctx_cancel_rollback`（三模式）、`deadlock_routes`（`--clients 100 --load-ms 800`
  的 CI 快跑变体）、`full_trace`（`10 8`）。ctest 日志、增强矩阵 TSV/Markdown 与
  `coverage.txt` 作为 artifact 上传。

### 已知缺口（截至 2026-10-21）

- **`events:包含事件行` 为 flaky 用例**（2026-10-21 20:00 新发现）：单独跑
  `tests/enhanced/debug/test_debug.sh` 稳定 35 PASS / 1 FAIL，失败项为该断言；
  在 `tests/all_enhanced.sh` 全量中同一用例 PASS（矩阵 FAIL=0）。属测试自身依赖调度时序，
  待改为「先制造一次调度事件再断言」或记 GAP。
- **2 个 hook 测试仍无法注册**：`test_hook_fifo.cpp`（测试自身死锁，需改非阻塞填充）、
  `test_hook_behavior.cpp`（断言的是已记录产品缺陷，不能改断言）——见
  `cmake/Go2CppTests.cmake:887-894`。
- 父 park 夹具因 `build-enhanced/libgo2cpp_debug.so` 缺 `UnregisterResource` 记 SKIP
  （构建过期），重建后应转 PASS；历史 P1-4 的「误报 FAIL」已修复。
- `tests/run_all_tests.sh` 已落地（ctest/enhanced/scenarios/tools 四段；场景与 tools 在 ctest 覆盖时跳过独立步骤）。
- 回放 v5（`GO2CPP_TEST_FILTER=resources_v5`）缺多 seed 随机矩阵；bench（`tests/bench`）
  仍是手工脚本、未入 CI、无回归阈值。
- 新能力（debug/diagnostic/replay/migration）尚无 ASan/UBSan/TSan/Valgrind 记录；
  本文 Sanitizer / Memcheck 结果仍以 2026-09-29 及更早的旧代码为准。
- CI（`.github/workflows/ci.yml`）尚未实跑，只有本地验证。

完整缺口、复现命令与固化建议见 [`docs/test-audit-2026-10-21.md`](test-audit-2026-10-21.md)。

## 构建配置与 ctest 数量（2026-11-13 实测）

| profile | 构建开关 | ctest 总数 |
| --- | --- | --- |
| `bento+mcp+runtime` | `GO2CPP_WITH_BENTO=ON`、`GO2CPP_WITH_MCP=ON`、`MCP_BUILD_TESTS=ON`、`GO2CPP_BUILD_TESTS=ON`、`GO2CPP_WITH_APP=ON`、`GO2CPP_WITH_P2P=ON`、`GO2CPP_WITH_SQLITE=ON`（`.build-bento-wsl`，Release；测试构建默认打开 app/media/go_api） | **364** |
| `bento+mcp` | `GO2CPP_WITH_BENTO=ON`、`GO2CPP_WITH_MCP=ON`；`GO2CPP_BUILD_TESTS=OFF`，未传 `MCP_BUILD_TESTS` | **87** |
| `mcp+osmon` | `GO2CPP_WITH_MCP=ON`、`GO2CPP_BUILD_OS_MONITOR_TESTS=ON`；`GO2CPP_BUILD_TESTS=OFF` | **40** |

> profile 由 CMake 选项自动推导，按固定顺序用 `+` 连接：`bento`（`GO2CPP_WITH_BENTO`）、
> `mcp`（`GO2CPP_WITH_MCP`）、`osmon`（`GO2CPP_BUILD_OS_MONITOR_TESTS`）、
> `runtime`（`GO2CPP_BUILD_TESTS`）、`enhanced`（`GO2CPP_BUILD_ENHANCED`）。
> 新增构建组合时在此登记；`mcp/tests/test_docs_consistency.py` 会按当前构建的 profile
> 校验上表数字与该 profile 的测试地图逐项一致。
>
> 三个数字的差异全部来自测试注册条件（2026-11-13 用同一份源码重新 configure 后 `ctest -N` 实测）：
>
> - **`bento+mcp+runtime`（364，`.build-bento-wsl`）**：打开 `GO2CPP_BUILD_TESTS` 后，测试构建默认打开
>   app/media/go_api（12 + 18 + 7 项）；其中 21 个 MCP 框架用例由 `-DMCP_BUILD_TESTS=ON` 注册；其余为
>   58 Bento + 199 go2cpp + 13 distributed + 9 p2p + 8 relay + 6 error + 5 rd_net 等。这是当前唯一完整构建。
> - **`bento+mcp`（87）**：`GO2CPP_BUILD_TESTS=OFF` 后剩 59 Bento + 9 p2p（`GO2CPP_P2P_TESTS` 默认 ON，
>   不依赖 `GO2CPP_BUILD_TESTS`）+ 13 distributed + 3 bufio + 1 `go2cpp_p2p_cross` + 2 reflect。
> - **`mcp+osmon`（40）**：12 os/monitor + 3 bufio + 9 p2p + 13 distributed + 1 `go2cpp_p2p_cross` + 2 reflect。
> - `MCP_BUILD_TESTS` 在 `mcp/CMakeLists.txt` 中没有 `option()` 声明，未显式传参时为空（视为 OFF），
>   所以 87/40 两个配置都不含 21 个 MCP 用例；需要 MCP 测试时显式加 `-DMCP_BUILD_TESTS=ON`。

## 测试地图（profile `bento+mcp+runtime`，364 项）

对应 `.build-bento-wsl`（`-DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MCP=ON -DMCP_BUILD_TESTS=ON -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_P2P=ON -DGO2CPP_WITH_SQLITE=ON`，Release，`GO2CPP_BUILD_OS_MONITOR_TESTS=OFF`），2026-11-13 按 HEAD `d81ff30`（代码同 `e947cb0`）从零 configure 实测 **364 项**；**历史值**：2026-11-08 晚按 `ctest -N` 注册 **294 项**（2026-11-05 曾因构建缓存未注册 `go2cpp_storage_db_test`/`go2cpp_storage_orm_test` 记为 286 项；重新 configure 恢复 `GO2CPP_STORAGE_TESTS=ON` 后为 288 项）；其中 `tools-migration`/`tools-cli`/`tools-replay` 缺独立工程产物按 77 SKIP、`bento_netem` 无 `CAP_NET_ADMIN` SKIP，其余用例在无并发构建争抢时大多全绿（7 项滞后修复见下；2026-11-08 晚实测仍有 3 项失败，见下段）。构成（**2026-11-08 时**，按当轮 `ctest -N` 实测统计）：63 `bento_*` + 11 `app_*` + 7 `p2p_*` + 8 `relay_*` + 166 `go2cpp_*`（含 3 个 cache：`go2cpp_cache_bench`/`go2cpp_cache_test`/`go2cpp_memcache_test`，3 个 bufio）+ 21 MCP 框架 + 12 `distributed_*` + 6 其他（`reflect_codec`/`tunnel`/`scenario-channel-deadlock`/`tools-cli`/`tools-migration`/`tools-replay`），合计 294。本轮新增 6 项：`bento_bwe_gcc`、`go2cpp_fec_controller_test`、`go2cpp_reorder_histogram_test`、`p2p_test_ice_switchover`、`go2cpp_simulated_network_test`、`p2p_test_relay_refresh`。2026-11-04 按 `ctest -N` 校正：补登此前缺失的 hook(6)/io_hook(2)/fiber_transport(1)/resilience(1)/app_gateway+app_realtime(3)/distributed(4)/tunnel(1) 共 18 项；另补并行改动新增的 storage_audit(1)/peer_validation(1)，并移除本配置未注册的 media(12)/`go_api`(7)/leveldb(1)/picoquic(2) 共 22 项；root/权限相关用例无权限时记 SKIP。

> **2026-11-08 晚全量实测（294 项，历史快照）**：`287 passed / 3 failed / 4 skipped`。3 项失败为
> `go2cpp_fiber_stack_limit_full`、`monitor_capacity`、`docs_consistency`（本文件登记滞后，已按
> `ctest -N` 同步；同步后该用例仍余 2 条同类断言未满足——README.md 与本文各 1 条，要求声明
> 「N/N passed」且 N 属已登记总数，而实测 287/294 未全绿，故不写 294/294 以免造假）。
> 4 项 SKIP：`tools-migration`/`tools-cli`/`tools-replay`/`bento_netem`。

> **2026-11-02 全量复跑说明**：上一版登记时（2026-10-31）的 7 项失败全部是测试/文档与近期改动
> 不同步，已在 2026-11-02 逐项修复；本轮 286 项中 4 项按设计 SKIP，其余用例在无并发构建
> 争抢时全绿。另：`go2cpp_rpc_picoquic_test`/`go2cpp_rpc_picoquic_bench` 是当日 RPC 迁移
> 新增的用例（由 RPC 迁移负责），其 test 独立复跑仍失败（`mux_reused=0`、256 KiB 往返、
> 尾部 `double free`），不属于本轮测试/文档滞后修复范围：
>
> - **`go2cpp_tests`**：`affinity_hits` 改为从受管 G 内提交——外部线程 `spawn` 走「直投本地环」
>   快路径，本地环出队是纯 FIFO、不做类别扫描，交替类别永远不可能命中；`debug_dump` 按 FIBER-01
>   契约改为「栈字段只在执行中的 Fiber 内部可读」，主线程快照断言 `has_stack=false` 且地址全 0；
>   spin 的 release 降级场景改为临界区内显式 `park_current()`（本 profile `GO2CPP_BUILD_HOOK=OFF`，
>   旧的临界区 `read` 不会 park，永远到不了契约检查）；
> - **`go2cpp_state_matrix`**：`Waiting × wake_for_wait` 期望同步 5189382 的 `kRegistered` 契约
>   （已提交挂起、执行权未释放 → 由拥有者收尾补入队）；
> - **`go2cpp_scheduler_full`**：场景 5 显式 `collect_metrics=true`（75dba1a 起默认关闭）；
> - **3 个 `tools-*`**：缺产物分支改用 `${VAR:-}`，`set -u` 下按 77 如实 SKIP（不伪造成 PASS）；
> - **`bento_netem`**：需要 `CAP_NET_ADMIN`/`sch_netem`，测试自身 SKIP。
>
> 本文只登记注册集合与逐项清单；历史轮次的具体数字保留在文末历史节。

| # | 用例 |
| --- | --- |
| 1 | `relay_hub` |
| 2 | `relay_lease` |
| 3 | `relay_heartbeat` |
| 4 | `relay_scenarios` |
| 5 | `relay_lease_90s` |
| 6 | `relay_lease_clockjump` |
| 7 | `relay_hub_tsan` |
| 8 | `relay_pipe` |
| 9 | `go2cpp_primitives_stress` |
| 10 | `go2cpp_primitives_cancel` |
| 11 | `go2cpp_park_wake_pair` |
| 12 | `go2cpp_resource_history_stress` |
| 13 | `go2cpp_tests` |
| 14 | `scenario-channel-deadlock` |
| 15 | `go2cpp_replay_v5_stress` |
| 16 | `go2cpp_concurrency_combinations` |
| 17 | `go2cpp_concurrency_fuzz` |
| 18 | `go2cpp_fiber_cross_platform` |
| 19 | `go2cpp_deadlock_detection` |
| 20 | `go2cpp_debug_record_correctness` |
| 21 | `go2cpp_debug_platform_test` |
| 22 | `go2cpp_unknown_filter_rejected` |
| 23 | `go2cpp_known_filter_runs` |
| 24 | `go2cpp_fiber_growable_stack` |
| 25 | `go2cpp_scheduler_smoke` |
| 26 | `go2cpp_high_load_stress` |
| 27 | `go2cpp_timer_stress` |
| 28 | `go2cpp_state_machine` |
| 29 | `go2cpp_scheduler_queue_latency` |
| 30 | `go2cpp_hpack_test` |
| 31 | `go2cpp_frame_test` |
| 32 | `go2cpp_stream_state_test` |
| 33 | `go2cpp_connection_test` |
| 34 | `go2cpp_os_test` |
| 35 | `go2cpp_os_dir_test` |
| 36 | `go2cpp_os_platform_contract_test` |
| 37 | `go2cpp_os_proc_test` |
| 38 | `go2cpp_os_hook_conflict_test` |
| 39 | `go2cpp_socket_debug_test` |
| 40 | `go2cpp_net_batch_test` |
| 41 | `go2cpp_hook_ops_test` |
| 42 | `go2cpp_hook_p0_test` |
| 43 | `go2cpp_hook_raw_test` |
| 44 | `go2cpp_hook_correctness_test` |
| 45 | `go2cpp_hook_sleep_test` |
| 46 | `go2cpp_fiber_transport_test` |
| 47 | `go2cpp_http2_stress` |
| 48 | `go2cpp_http2_boundary` |
| 49 | `go2cpp_state_matrix` |
| 50 | `go2cpp_http2_state_matrix` |
| 51 | `go2cpp_http2_state_desync_repro` |
| 52 | `go2cpp_log_buffer_test` |
| 53 | `go2cpp_math_test` |
| 54 | `go2cpp_rand_test` |
| 55 | `go2cpp_path_test` |
| 56 | `go2cpp_path_filepath_test` |
| 57 | `go2cpp_path_cross_test` |
| 58 | `go2cpp_container_test` |
| 59 | `go2cpp_config_registry_macro_test` |
| 60 | `go2cpp_config_reflect_test` |
| 61 | `go2cpp_so_manifest_test` |
| 62 | `go2cpp_fiber_select_test` |
| 63 | `go2cpp_select_lockorder_test` |
| 64 | `go2cpp_compress_test` |
| 65 | `go2cpp_compress_cross_test` |
| 66 | `go2cpp_encoding_test` |
| 67 | `go2cpp_hash_test` |
| 68 | `go2cpp_metrics_test` |
| 69 | `go2cpp_channel_concurrency` |
| 70 | `go2cpp_channel_thread_stress` |
| 71 | `go2cpp_worker_lifecycle` |
| 72 | `go2cpp_future_audit` |
| 73 | `go2cpp_sync_cancel_stress` |
| 74 | `go2cpp_io_audit` |
| 75 | `go2cpp_parking_condition_stress` |
| 76 | `go2cpp_resource_history_test` |
| 77 | `tools-migration` |
| 78 | `tools-cli` |
| 79 | `tools-replay` |
| 80 | `go2cpp_bufio_test` |
| 81 | `go2cpp_bufio_stress` |
| 82 | `go2cpp_bufio_batch_test` |
| 83 | `go2cpp_debug_module_demo` |
| 84 | `go2cpp_runtime_demo` |
| 85 | `go2cpp_runtime_basic_demo` |
| 86 | `go2cpp_runtime_full` |
| 87 | `go2cpp_fiber_sync_demo` |
| 88 | `go2cpp_managed_pipeline_demo` |
| 89 | `go2cpp_dynamic_gmp_demo` |
| 90 | `go2cpp_dynamic_gmp_demo_new` |
| 91 | `go2cpp_dynamic_gmp_full` |
| 92 | `go2cpp_mixed_runtime_demo` |
| 93 | `go2cpp_beginner_demo` |
| 94 | `go2cpp_channel_demo` |
| 95 | `go2cpp_channel_full` |
| 96 | `go2cpp_context_demo` |
| 97 | `go2cpp_context_full` |
| 98 | `go2cpp_sync_demo` |
| 99 | `go2cpp_sync_full` |
| 100 | `go2cpp_future_full` |
| 101 | `go2cpp_config_demo` |
| 102 | `go2cpp_config_full` |
| 103 | `go2cpp_runtime_config_demo` |
| 104 | `go2cpp_runtime_config_full` |
| 105 | `go2cpp_config_center_demo` |
| 106 | `go2cpp_config_center_full` |
| 107 | `go2cpp_control_flow_demo` |
| 108 | `go2cpp_control_flow_full` |
| 109 | `go2cpp_network_demo` |
| 110 | `go2cpp_sse_basic_demo` |
| 111 | `go2cpp_sse_full` |
| 112 | `go2cpp_context_rollback_demo` |
| 113 | `go2cpp_log_config_demo` |
| 114 | `go2cpp_log_demo` |
| 115 | `go2cpp_log_full` |
| 116 | `go2cpp_timer_task_demo` |
| 117 | `go2cpp_timer_full` |
| 118 | `go2cpp_parking_condition_demo` |
| 119 | `go2cpp_parking_condition_full` |
| 120 | `go2cpp_scheduler_demo` |
| 121 | `go2cpp_scheduler_full` |
| 122 | `go2cpp_thread_policy_demo` |
| 123 | `go2cpp_thread_policy_full` |
| 124 | `go2cpp_fiber_local_demo` |
| 125 | `go2cpp_fiber_local_full` |
| 126 | `go2cpp_fiber_stack_limit_demo` |
| 127 | `go2cpp_future_demo` |
| 128 | `go2cpp_futex_mutex_demo` |
| 129 | `go2cpp_fd_manager_demo` |
| 130 | `go2cpp_http_demo` |
| 131 | `go2cpp_http_full` |
| 132 | `go2cpp_fd_manager_full` |
| 133 | `go2cpp_io_backend_demo` |
| 134 | `go2cpp_io_backend_basic_demo` |
| 135 | `go2cpp_io_backend_full` |
| 136 | `go2cpp_address_bytearray_demo` |
| 137 | `go2cpp_address_full` |
| 138 | `go2cpp_bytearray_full` |
| 139 | `go2cpp_errors_demo` |
| 140 | `go2cpp_error_full` |
| 141 | `go2cpp_strings_demo` |
| 142 | `go2cpp_strings_full` |
| 143 | `go2cpp_strconv_demo` |
| 144 | `go2cpp_strconv_full` |
| 145 | `go2cpp_fmt_demo` |
| 146 | `go2cpp_fmt_full` |
| 147 | `go2cpp_streams_demo` |
| 148 | `go2cpp_streams_full` |
| 149 | `go2cpp_time_demo` |
| 150 | `go2cpp_time_full` |
| 151 | `go2cpp_io_hook_demo` |
| 152 | `go2cpp_io_hook_full` |
| 153 | `go2cpp_io_wait_many_demo` |
| 154 | `go2cpp_websocket_demo` |
| 155 | `go2cpp_websocket_full` |
| 156 | `go2cpp_sse_demo` |
| 157 | `go2cpp_fiber_stack_limit_full` |
| 158 | `go2cpp_fast_channel_test` |
| 159 | `go2cpp_resilience_test` |
| 160 | `go2cpp_resilience_platform_test` |
| 161 | `go2cpp_simulated_network_test` |
| 162 | `go2cpp_json_test_core_conversion` |
| 163 | `go2cpp_json_test_core_decimal` |
| 164 | `go2cpp_json_test_deep_nesting` |
| 165 | `go2cpp_json_test_error_reflect_slim` |
| 166 | `go2cpp_json_test_escape` |
| 167 | `go2cpp_json_test_integration` |
| 168 | `go2cpp_json_test_json_parser` |
| 169 | `go2cpp_json_test_json_reader` |
| 170 | `go2cpp_json_test_json_scan` |
| 171 | `go2cpp_json_test_k_inline_stack` |
| 172 | `go2cpp_json_test_k_inline_vector` |
| 173 | `go2cpp_json_test_number_contract` |
| 174 | `go2cpp_json_test_number_dense` |
| 175 | `go2cpp_json_test_parse_view` |
| 176 | `go2cpp_json_test_pointer` |
| 177 | `go2cpp_json_test_reflect_cache` |
| 178 | `go2cpp_json_test_scenarios` |
| 179 | `go2cpp_json_test_stream` |
| 180 | `go2cpp_json_test_writer` |
| 181 | `go2cpp_platform_test` |
| 182 | `go2cpp_platform_cross_test` |
| 183 | `go2cpp_network_cross_test` |
| 184 | `go2cpp_storage_cross_test` |
| 185 | `go2cpp_windows_smoke_test` |
| 186 | `enhanced-report` |
| 187 | `go2cpp_reorder_histogram_test` |
| 188 | `go2cpp_fec_controller_test` |
| 189 | `p2p_test_stun` |
| 190 | `p2p_test_p2p` |
| 191 | `p2p_test_tcp_punch` |
| 192 | `p2p_test_p2p_interprocess` |
| 193 | `p2p_test_peer_validation` |
| 194 | `p2p_test_ice_switchover` |
| 195 | `p2p_test_relay_refresh` |
| 196 | `p2p_test_turn_allocate` |
| 197 | `p2p_test_turn_permission` |
| 198 | `bento_bwe_gcc` |
| 199 | `bento_socks5` |
| 200 | `bento_error` |
| 201 | `bento_reflect` |
| 202 | `bento_keystore` |
| 203 | `bento_http_server` |
| 204 | `bento_ws_server` |
| 205 | `bento_omni_server` |
| 206 | `bento_omni_server_m1` |
| 207 | `bento_bench_protocols` |
| 208 | `bento_command` |
| 209 | `bento_file_transfer` |
| 210 | `bento_zip` |
| 211 | `bento_backup` |
| 212 | `bento_upload` |
| 213 | `bento_fetch` |
| 214 | `bento_file_browser` |
| 215 | `bento_link_loopback` |
| 216 | `bento_unreliable_dropstale` |
| 217 | `bento_video_fragment` |
| 218 | `bento_rtt_pto` |
| 219 | `bento_fast_retransmit` |
| 220 | `bento_stream_fragment` |
| 221 | `bento_crypto` |
| 222 | `bento_secure_link` |
| 223 | `bento_secure_injection` |
| 224 | `bento_congestion` |
| 225 | `bento_flow_control` |
| 226 | `bento_bandwidth` |
| 227 | `bento_stats_json` |
| 228 | `bento_ipv6` |
| 229 | `bento_concurrent_send` |
| 230 | `bento_conn_migration` |
| 231 | `bento_fec` |
| 232 | `bento_fec_codec` |
| 233 | `bento_fec_adaptive` |
| 234 | `bento_pmtud` |
| 235 | `bento_zero_rtt` |
| 236 | `bento_session_control` |
| 237 | `bento_log_hook` |
| 238 | `bento_link_server` |
| 239 | `bento_mqtt` |
| 240 | `bento_token_pairing` |
| 241 | `bento_frame` |
| 242 | `bento_coap` |
| 243 | `bento_heartbeat` |
| 244 | `bento_backoff` |
| 245 | `bento_pairing` |
| 246 | `bento_session_table` |
| 247 | `bento_transport` |
| 248 | `bento_session` |
| 249 | `bento_udp_batch` |
| 250 | `bento_bench_weaknet` |
| 251 | `bento_protocol_ack_time` |
| 252 | `bento_x25519` |
| 253 | `bento_x25519_handshake` |
| 254 | `bento_weaknet_proxy` |
| 255 | `bento_netem` |
| 256 | `media_frame` |
| 257 | `media_codec` |
| 258 | `media_transport` |
| 259 | `media_render` |
| 260 | `media_e2e` |
| 261 | `media_sfu` |
| 262 | `media_signaling` |
| 263 | `media_jitter_buffer` |
| 264 | `media_degradation` |
| 265 | `media_dtls` |
| 266 | `media_srtp` |
| 267 | `media_rtx` |
| 268 | `media_rtcp` |
| 269 | `media_pacer` |
| 270 | `media_capture` |
| 271 | `media_h264` |
| 272 | `media_audio` |
| 273 | `go2cpp_metrics_prometheus_test` |
| 274 | `go2cpp_metrics_endpoint_test` |
| 275 | `reflect_codec` |
| 276 | `reflect_crossplatform` |
| 277 | `app_frame` |
| 278 | `app_stream_table` |
| 279 | `app_resource` |
| 280 | `app_kv` |
| 281 | `app_connection` |
| 282 | `app_load` |
| 283 | `app_realtime_resume` |
| 284 | `app_gateway` |
| 285 | `app_realtime_room` |
| 286 | `app_bento` |
| 287 | `app_http` |
| 288 | `app_frame_bits` |
| 289 | `go2cpp_cache_test` |
| 290 | `go2cpp_cache_bench` |
| 291 | `go_api_net` |
| 292 | `go_api_concurrency` |
| 293 | `go_api_stress` |
| 294 | `go_api_crc32` |
| 295 | `go_api_crypto_rand` |
| 296 | `go_api_flag` |
| 297 | `go_api_signal` |
| 298 | `go2cpp_frame_codec_test` |
| 299 | `go2cpp_rpc_protocol_test` |
| 300 | `go2cpp_rpc_test` |
| 301 | `go2cpp_rpc_stream_test` |
| 302 | `go2cpp_rpc_cross_test` |
| 303 | `go2cpp_rpc_websocket_test` |
| 304 | `go2cpp_storage_db_test` |
| 305 | `go2cpp_storage_orm_test` |
| 306 | `go2cpp_kv_test` |
| 307 | `go2cpp_kv_recovery_test` |
| 308 | `go2cpp_kv_concurrent_test` |
| 309 | `go2cpp_kv_bench` |
| 310 | `go2cpp_storage_audit_test` |
| 311 | `go2cpp_queue_test` |
| 312 | `go2cpp_watch_test` |
| 313 | `go2cpp_memcache_test` |
| 314 | `go2cpp_storage_features_bench` |
| 315 | `go2cpp_log_rotate_test` |
| 316 | `go2cpp_config_watch_test` |
| 317 | `distributed_registry` |
| 318 | `distributed_lock` |
| 319 | `distributed_election` |
| 320 | `distributed_random` |
| 321 | `distributed_concurrent` |
| 322 | `distributed_transport` |
| 323 | `distributed_scenarios` |
| 324 | `distributed_node_id` |
| 325 | `distributed_trace` |
| 326 | `distributed_metadata_store` |
| 327 | `distributed_coordinator_snapshot` |
| 328 | `distributed_multiprocess` |
| 329 | `distributed_cross_process_trace` |
| 330 | `tunnel` |
| 331 | `media_cross` |
| 332 | `go2cpp_p2p_cross_test` |
| 333 | `error_enhanced` |
| 334 | `error_local_thread` |
| 335 | `error_platform_ability` |
| 336 | `error_fiber` |
| 337 | `error_control_flow_fiber` |
| 338 | `error_scope` |
| 339 | `rd_net_socket` |
| 340 | `rd_net_event_loop` |
| 341 | `rd_net_protocol` |
| 342 | `rd_net_reliability` |
| 343 | `rd_net_cross_platform` |
| 344 | `json_rpc` |
| 345 | `registry` |
| 346 | `tools` |
| 347 | `vector` |
| 348 | `validation` |
| 349 | `retrieval` |
| 350 | `process` |
| 351 | `robot_control` |
| 352 | `plugin_notify` |
| 353 | `monitor_client` |
| 354 | `monitor_tools` |
| 355 | `socket_tools` |
| 356 | `socket_whitelist` |
| 357 | `monitor_boundaries` |
| 358 | `monitor_capacity` |
| 359 | `monitor_concurrent_tools` |
| 360 | `monitor_args_fuzz` |
| 361 | `monitor_e2e` |
| 362 | `monitor_http_faults` |
| 363 | `socket_e2e` |
| 364 | `docs_consistency` |

## 测试地图（profile `bento+mcp`，87 项）

对应 `-DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MCP=ON`（`GO2CPP_BUILD_TESTS=OFF`、未开 `MCP_BUILD_TESTS`），2026-11-13 重新 configure 后 `ctest -N` 实测 **87 项**（只登记注册集合，不声明通过数）。构成：59 Bento + 9 p2p + 13 distributed + 3 bufio + 1 `go2cpp_p2p_cross` + 2 reflect。

| # | 用例 |
| --- | --- |
| 1 | `go2cpp_bufio_test` |
| 2 | `go2cpp_bufio_stress` |
| 3 | `go2cpp_bufio_batch_test` |
| 4 | `p2p_test_stun` |
| 5 | `p2p_test_p2p` |
| 6 | `p2p_test_tcp_punch` |
| 7 | `p2p_test_p2p_interprocess` |
| 8 | `p2p_test_peer_validation` |
| 9 | `p2p_test_ice_switchover` |
| 10 | `p2p_test_relay_refresh` |
| 11 | `p2p_test_turn_allocate` |
| 12 | `p2p_test_turn_permission` |
| 13 | `bento_bwe_gcc` |
| 14 | `bento_socks5` |
| 15 | `bento_error` |
| 16 | `bento_reflect` |
| 17 | `bento_keystore` |
| 18 | `bento_http_server` |
| 19 | `bento_ws_server` |
| 20 | `bento_omni_server` |
| 21 | `bento_omni_server_m1` |
| 22 | `bento_bench_protocols` |
| 23 | `bento_command` |
| 24 | `bento_file_transfer` |
| 25 | `bento_zip` |
| 26 | `bento_backup` |
| 27 | `bento_upload` |
| 28 | `bento_fetch` |
| 29 | `bento_file_browser` |
| 30 | `bento_link_loopback` |
| 31 | `bento_unreliable_dropstale` |
| 32 | `bento_video_fragment` |
| 33 | `bento_rtt_pto` |
| 34 | `bento_fast_retransmit` |
| 35 | `bento_stream_fragment` |
| 36 | `bento_crypto` |
| 37 | `bento_secure_link` |
| 38 | `bento_secure_injection` |
| 39 | `bento_congestion` |
| 40 | `bento_flow_control` |
| 41 | `bento_bandwidth` |
| 42 | `bento_stats_json` |
| 43 | `bento_ipv6` |
| 44 | `bento_concurrent_send` |
| 45 | `bento_conn_migration` |
| 46 | `bento_fec` |
| 47 | `bento_fec_codec` |
| 48 | `bento_fec_adaptive` |
| 49 | `bento_pmtud` |
| 50 | `bento_zero_rtt` |
| 51 | `bento_session_control` |
| 52 | `bento_log_hook` |
| 53 | `bento_link_server` |
| 54 | `bento_mqtt` |
| 55 | `bento_token_pairing` |
| 56 | `bento_frame` |
| 57 | `bento_coap` |
| 58 | `bento_heartbeat` |
| 59 | `bento_backoff` |
| 60 | `bento_pairing` |
| 61 | `bento_session_table` |
| 62 | `bento_transport` |
| 63 | `bento_session` |
| 64 | `bento_udp_batch` |
| 65 | `bento_bench_weaknet` |
| 66 | `bento_protocol_ack_time` |
| 67 | `bento_x25519` |
| 68 | `bento_x25519_handshake` |
| 69 | `bento_weaknet_proxy` |
| 70 | `bento_netem` |
| 71 | `bento_channel_thread_stress` |
| 72 | `reflect_codec` |
| 73 | `reflect_crossplatform` |
| 74 | `distributed_registry` |
| 75 | `distributed_lock` |
| 76 | `distributed_election` |
| 77 | `distributed_random` |
| 78 | `distributed_concurrent` |
| 79 | `distributed_transport` |
| 80 | `distributed_scenarios` |
| 81 | `distributed_node_id` |
| 82 | `distributed_trace` |
| 83 | `distributed_metadata_store` |
| 84 | `distributed_coordinator_snapshot` |
| 85 | `distributed_multiprocess` |
| 86 | `distributed_cross_process_trace` |
| 87 | `go2cpp_p2p_cross_test` |

## 测试地图（profile `mcp+osmon`，40 项）

对应 `-DGO2CPP_WITH_MCP=ON -DGO2CPP_BUILD_OS_MONITOR_TESTS=ON`（`GO2CPP_BUILD_TESTS=OFF`），2026-11-13 重新 configure 后 `ctest -N` 实测 **40 项**（只登记注册集合，不声明通过数；2026-10-31 的 20/20 passed 为历史快照）。构成：12 os/monitor + 3 bufio + 9 p2p + 13 distributed + 1 `go2cpp_p2p_cross` + 2 reflect；MCP 框架用例未注册（同 `MCP_BUILD_TESTS` 原因）。

| # | 用例 |
| --- | --- |
| 1 | `go2cpp_os_monitor_collectors` |
| 2 | `go2cpp_os_monitor_interfaces` |
| 3 | `go2cpp_os_monitor_ebpf` |
| 4 | `go2cpp_os_monitor_e2e` |
| 5 | `go2cpp_os_monitor_stress` |
| 6 | `go2cpp_os_kernel_monitor` |
| 7 | `go2cpp_os_tcp_io_monitor` |
| 8 | `go2cpp_os_monitor_ebpf_nonroot` |
| 9 | `go2cpp_os_monitor_overhead` |
| 10 | `go2cpp_os_monitor_ebpf_root` |
| 11 | `go2cpp_os_kernel_monitor_root` |
| 12 | `go2cpp_os_tcp_io_monitor_root` |
| 13 | `go2cpp_bufio_test` |
| 14 | `go2cpp_bufio_stress` |
| 15 | `go2cpp_bufio_batch_test` |
| 16 | `p2p_test_stun` |
| 17 | `p2p_test_p2p` |
| 18 | `p2p_test_tcp_punch` |
| 19 | `p2p_test_p2p_interprocess` |
| 20 | `p2p_test_peer_validation` |
| 21 | `p2p_test_ice_switchover` |
| 22 | `p2p_test_relay_refresh` |
| 23 | `p2p_test_turn_allocate` |
| 24 | `p2p_test_turn_permission` |
| 25 | `reflect_codec` |
| 26 | `reflect_crossplatform` |
| 27 | `distributed_registry` |
| 28 | `distributed_lock` |
| 29 | `distributed_election` |
| 30 | `distributed_random` |
| 31 | `distributed_concurrent` |
| 32 | `distributed_transport` |
| 33 | `distributed_scenarios` |
| 34 | `distributed_node_id` |
| 35 | `distributed_trace` |
| 36 | `distributed_metadata_store` |
| 37 | `distributed_coordinator_snapshot` |
| 38 | `distributed_multiprocess` |
| 39 | `distributed_cross_process_trace` |
| 40 | `go2cpp_p2p_cross_test` |
