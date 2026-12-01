# Windows/MSVC 构建与运行验证（C19 ctest + C20 编译修复 + C21 运行期修复，2026-12-02）

> 背景：C8/C9/C10 均标注「Windows/MSVC 未验证」；C13/C14 补构建与 7 个 exe 运行，
> 但 ctest 为 0 tests。C19 补 CTest 注册并跑 MSVC 测试集；C20 修 4 个 target 的编译失败；
> C21 修剩余 2 个运行期失败（回放超时 / 配置热更新时序）。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`（WSL2），分支 `feat/isolated`；Windows 只用副本
> `E:\CodexWorkspace\Go2Cpp\_msvc_work` 构建（WSL 源码经 Python 复制同步）。

## 环境

| 项 | 值 |
|---|---|
| OS | Windows 11 + VS2022 BuildTools |
| MSVC | 19.44.35222（`cl` 版本输出） |
| CMake | 4.1.0（`D:\Program Files\CMake\bin\cmake.exe`） |
| 生成器 | Ninja（`D:\mingw64-13\mingw64\bin\ninja.exe`） |
| vcvars | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat` |

## C20 修复（4 类 / 5 commit）

| target | C19 报错 | 修法（commit） | 结果 |
|---|---|---|---|
| `go2cpp_path_cross_test` | `:464` C2440：C++20 `u8string()` 返回 `std::u8string` | `_WIN32` 内加 `PathUtf8()`，char8_t 字节 `reinterpret_cast` 成 `std::string`（13074c63） | 编译/运行通过 |
| `go2cpp_json_test_plugins` | `:106` C2017、`:111` C3850：`CHECK()` 的 `#condition` 在 MSVC 上把含 `\"`/`\u` 的 raw string 还原成非法转义/UCN | 4 处 raw string 改为等价普通转义字面量，断言字节不变（5b435343） | 编译通过；又暴露运行期 1 处（见下） |
| 同上（运行期） | `:179` `UsedBytes()==32` 失败 | `ArenaAllocator` 按 `alignof(max_align_t)` 对齐：Linux=16→32B，MSVC x64=8→24B；断言改为按同一常量推导（cf21ee60） | `all checks passed` |
| `webrtc_min_demo` / `webrtc_e2e_test` | `webrtc_min.hpp:31` C1083 找不到 `arpa/inet.h` | 不移植 Winsock：头文件是 POSIX socket 实现，且 Windows 无 OpenSSL（DTLS 走 null backend），e2e 无法跑通；按项目惯例在 CMake 层 `if (WIN32)` 跳过（6f2dfc07） | 两个 target 不再生成 |
| `scenario-channel-deadlock` | Git Bash 打不开 `E:/.../run_channel_deadlock.sh` | 脚本是 POSIX shell，demo 目标本就 `if (NOT WIN32)`；把 `add_test` 一并包进 `if (NOT WIN32)`（3bc608c2） | 不再注册 |

## C21 运行期修复（2 个失败 → 0）

| 用例 | 根因（性能 vs 时序） | 修法（commit） | Windows 结果 |
|---|---|---|---|
| `go2cpp_debug_replay_lifetime_test` | **性能/饥饿**：Windows 时钟中断 15.625ms，回调 `sleep_for(500us)` 实睡约 15.6ms；4 个 producer 立即重抢非公平锁，主线程每轮事件被插队数百 ms，60 轮远超 ctest 120s（实测 >90s 未完成） | producer 每轮由 `yield()` 改为 `sleep_for(1ms)`，真正让出 CPU 与锁；4 线程/60 轮/断言不变（a975329d） | 3.6s，failures=0，callbacks=773 |
| `go2cpp_config_watch_test` | **时序/观测合并**：轮询平台按 10ms（Windows 实际 tick 15.6ms）stat；写者 2ms 一代，一次轮询跨过多代，19 代合并成 3–4 次 reload，`slow_loads/reloads >= 10` 失败 | 写者间隔抽为 `kMixedWritePace`：inotify 平台 2ms，无 inotify 平台 25ms（f2ac311a） | slow_loads=20 / wb_reloads=20 / wb_changes=19 |

- 两个都是**测试时序假设**问题，不是 `src/config`/`src/debug` 实现 bug：`wb_changes=19` 说明 19 次变更
  全部到达 watcher；回放路径单次回调在 Windows 上语义正确（scenario1–3 均通过）。`src/**` 未改。
- 回放测试 stdout 改无缓冲：超时被杀时能看到停在哪个 scenario（诊断用，不影响断言）。

## 命令（Windows cmd）

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cmake -S E:\CodexWorkspace\Go2Cpp\_msvc_work -B E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -G Ninja -DCMAKE_MAKE_PROGRAM=D:\mingw64-13\mingw64\bin\ninja.exe -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=OFF
cmake --build E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -j2 -- -k 0
ctest --test-dir E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -j2 --output-on-failure --timeout 180
```

## 构建结果

- C20 `build20-ctest.bat`：rc=0，`error C` = 0，`FAILED:` = 0。
- C21 只重建两个 target（`cmake --build ... --target ...`）：rc=0，无编译错误。

## ctest 结果

- 用例数 **213 → 211**：移除 `scenario-channel-deadlock` 与 `webrtc_e2e` 两个 POSIX-only 用例
  （配置 `GO2CPP_WITH_MEDIA=OFF`/Windows 无 OpenSSL 下后者本就无法执行）。
- C21 最新：**211 tests / 208 passed / 3 skipped / 0 failed，332.10s**（C20：206 passed / 2 failed）。
- 3 个 skipped 不变：`p2p_test_p2p_interprocess`、`p2p_test_turn_public`、`media_video_codec`。
- 两个原失败：`go2cpp_debug_replay_lifetime_test` Passed 5.33s、
  `go2cpp_config_watch_test` Passed 8.14s。定向 `ctest -R` 为 **2/2 Passed，11.74s**。

## Linux 回归（同一批改动）

- `.build-p204`（C++17）`ninja` 两个 target：0 error。
- `ctest -R 'debug_replay_lifetime|config_watch'` → **2/2 Passed**（0.35s / 3.16s）。
- 详情：replay scenario4 由 2.4s 降到 0.28s（producer 让出后锁竞争下降），failures=0；
  config_watch `slow_loads=20 / wb_reloads=20 / wb_changes=19`，PASS 3.26s。

## 变异（红/绿）

- 改坏：Windows 副本把 replay producer 的 `sleep_for(1ms)` 改回 `yield()` →
  运行 60s 未完成（`TIMEOUT elapsed=60.0s`，停在 scenario4-churn-stress）。
- 还原：`git show HEAD:tests/debug/test_replay_sink_lifetime.cpp` 写回 → 重建后
  `rc=0 elapsed=2.7s failures=0`。

## 限制与结论

- 213/211 是 Windows 配置的测试集（Bento/SQLite/LevelDB/app/CLI 未开）；Linux 全量为 396。
- C21 后 Windows ctest 无失败（仅 3 个主动 skip）；剩余差异仅限平台能力（POSIX-only 用例已排除）。
- 本次仅改 `tests/debug`、`tests/config` 与本文件；`src/include/user/tools` 未动。
- webrtc 仍按 C20 的 CMake 条件排除；若后续要跑，需补 OpenSSL DTLS + socket 抽象层。
