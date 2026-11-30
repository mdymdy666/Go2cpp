# P2-09 debug 模块状态（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 来源：L56（2026-11-13）debug 第 2 次 A4 审查转 backlog 的 8 条 P2/P3；
> 本轮处理其中最有价值的两条（Windows rename / EventRing 竞态）。

## 1. `debug_cli.hpp` Windows rename 覆盖已存在文件必失败 → **已修**

**缺陷**：`WriteDumpFile` 的 step4 用 `std::rename(temp, path)`。POSIX rename
会覆盖目标，**Windows 的 rename 目标已存在时必失败** → `RunDump` 二次写同一文件
返回 false（真平台差异）。且 `test_debug_cli` 在 CMake 里被 `if (NOT WIN32)` 排除，
**Windows 上零覆盖**。

**修复**（3 个文件）：
1. `include/go2cpp/debug/debug_cli.hpp`：`#if defined(_WIN32)` 用
   `MoveFileExA(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`，
   其他平台保持 `std::rename`；
2. `tests/debug/test_debug_cli.cpp`：`<unistd.h>`/`getpid` 改为
   `#if defined(_WIN32) <process.h>/_getpid #else <unistd.h>/getpid`；
3. `cmake/Go2CppTests.cmake`：把 `test_debug_cli.cpp` 从 `if (NOT WIN32)` 列表
   移到公共 `target_sources`；
4. `tests/test_main.cpp`：`run_debug_cli_tests()` 的声明与调用解除
   `#if !defined(_WIN32)` 包裹（否则 Windows 上 `GO2CPP_TEST_FILTER=debug_cli`
   未匹配任何模块，rc=2）。

**验证**：
- Linux（`.build-p204`，`GO2CPP_TEST_FILTER=debug_cli`）：`[test] all checks passed`；
- Windows（`E:\CodexWorkspace\Go2Cpp-sync-build`，MSVC Release）：
  - fixed：build rc=0 / errors=0，`GO2CPP_TEST_FILTER=debug_cli` → rc=0
    `[test] all checks passed`；
  - **变异**：Windows 分支改回 `std::rename` → 同一命令 **rc=1**（红；测试输出
    未捕获到 `[FAIL]` 文本，以非零退出为准）；
  - 还原 + touch → rc=0 `all checks passed`（绿）。

## 2. EventRing `Snapshot/CurrentCursor` 与 `~Registration` 竞态 → **未做（如实）**

`debug_event_ring.cpp:1115/1141`：load ring 指针后无生命周期保护，可能读已退出
线程的 TLS（ASan 2 万线程 / 1.26e7 次未复现）。修复需要 shared ownership
（`shared_ptr`/epoch 保护）或 Registration 析构与 Snapshot 的锁序重排，属结构性
改动；本轮未做，记为下一轮 M 任务（需先写可复现的 ASan 用例，否则无法验证）。

## 3. 其余 6 条（未逐条处理）

L56 的 8 条中其余 6 条为 P2/P3（debug 模块的命令/断点/信号 dump 细节），本轮未动，
backlog 仍保留在 P2-09 名下，需要逐条复核。

## 4. 结论

- P2-09：**部分闭环**——最有价值的 Windows rename 已修并跨平台验证（含变异），
  `test_debug_cli` 从「Windows 零覆盖」变为「Windows 可编译可运行」；
- EventRing 竞态与其余 6 条未完成，如实标注。

## 5. EventRing 竞态已修（shared ownership，2026-11-16）

**缺陷**：`Snapshot()` / `CurrentCursor()` 从表里 `slot.load()` 拿裸
`ThreadRing*` 后直接读槽位；线程退出时 `~Registration` → `RemoveRing` 置空槽位
并析构 TLS 对象 → 读者可能 UAF（ASan 2 万线程/1.26e7 次未复现，但无生命周期保护）。

**修复**（`src/debug/debug_event_ring.cpp`）：
1. `Table::rings` 从 `std::atomic<ThreadRing*>` 改为 `std::shared_ptr<ThreadRing>`
   + `std::mutex rings_mutex`；
2. TLS 改为 `ThreadRing* t_ring`（热路径仍零开销）+ `std::shared_ptr<ThreadRing> t_ring_owner`
   （生命周期）；`Registration` 构造时 `make_shared`，析构时 `RemoveRing` + 释放；
3. `Snapshot`/`CurrentCursor`：锁内把非空 slot 拷贝成 `vector<shared_ptr>`，
   **锁外**遍历——线程退出后对象仍被 shared_ptr 保活，Reader 不会 UAF；
4. `AddRing`/`RemoveRing` 持 `rings_mutex`，语义不变（满槽仍计入 dropped_threads）。

**热路径开销**：`Record()` 仍走 `thread_local` 裸指针（`t_ring->...`），
无 shared_ptr 原子操作；只有注册/注销/快照（低频）加锁。

**测试**（`tests/debug/test_debug_events.cpp`）：40 轮「起线程 → 写 200 条 →
join」，期间另一线程持续 `Snapshot(0)` + `CurrentCursor()`；断言快照次数 > 0
且不崩溃。

**验证**：`GO2CPP_TEST_FILTER=debug_events` → `all checks passed`；
`debug_cli` 同步回归通过。

**未做（如实）**：ASan 变异验证——UAF 只能在 ASan/TSan 构建下观测，本轮用的是
普通 `.build-p204`；下一轮用 `.build-asan` 构建跑同一 churn 测试（并把
Snapshot 改回裸指针做变异对照）。

## 6. ASan 变异验证（2026-11-16，续）

普通 `.build-p204` 的 `GO2CPP_DEBUG_DUMP` 默认 **OFF**——EventRing 在该构建下是
空壳，churn 测试无法暴露 UAF。因此新建独立 ASan 构建并**打开事件环**：

```bash
cmake -B .build-asan-ev -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address -fno-omit-frame-pointer -g' \
  -DCMAKE_C_FLAGS='-fsanitize=address -fno-omit-frame-pointer -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address' \
  -DCMAKE_SHARED_LINKER_FLAGS='-fsanitize=address' \
  -DGO2CPP_DEBUG_DUMP=ON -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF
ninja -C .build-asan-ev go2cpp_tests -j8
GO2CPP_TEST_FILTER=debug_events ASAN_OPTIONS=detect_leaks=0 ./.build-asan-ev/go2cpp_tests
```

打开宏后还发现 `EventRing::Reset()`（同样遍历表）与两处 `t_ring.` 访问未适配，
一并改为 shared_ptr 保活 / 指针访问（否则 DEBUG_DUMP=ON 直接编译失败）。

**三态结果**（`.build-asan-ev`，DEBUG_DUMP=ON）：
- fixed：`all checks passed`（ASan 无 UAF/栈错误报告）；
- **变异**（Snapshot 锁内只收集裸 `ThreadRing*`、锁外遍历）：ASan 报
  use-after-free 并 `ABORTING`（红）；
- 还原 + touch：`all checks passed`（绿）。

这证明 churn 测试确实能抓到「线程退出后读者仍访问 ThreadRing」，修复有效。
