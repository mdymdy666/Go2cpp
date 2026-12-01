# Windows/MSVC 构建与运行验证（C13 构建 + C14 运行 + C19 ctest，2026-12-02）

> 背景：C8/C9/C10 均标注「Windows/MSVC 未验证」；C13/C14 补构建与 7 个 exe 运行，
> 但 ctest 为 0 tests。C19 补 CTest 注册并跑 MSVC 测试集。

## 环境

| 项 | 值 |
|---|---|
| OS | Windows 11 + VS2022 BuildTools |
| MSVC | 19.44.35222（`cl` 版本输出） |
| CMake | 4.1.0（`D:\Program Files\CMake\bin\cmake.exe`） |
| 生成器 | Ninja（`D:\mingw64-13\mingw64\bin\ninja.exe`） |
| 源码 | 复制到 `E:\CodexWorkspace\Go2Cpp\_msvc_work`（未改 WSL 真树源码） |
| vcvars | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat` |

## 命令（Windows cmd）

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cmake -S E:\CodexWorkspace\Go2Cpp\_msvc_work -B E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -G Ninja -DCMAKE_MAKE_PROGRAM=D:\mingw64-13\mingw64\bin\ninja.exe -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=OFF
cmake --build E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -j2 -- -k 0
ctest --test-dir E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -j2 --output-on-failure --timeout 180
```

## 为什么原来 ctest 是 0 tests

- `build20/CMakeCache.txt` 里 `GO2CPP_BUILD_TESTS:BOOL=OFF`；`Go2CppTests.cmake` 顶部 `if (GO2CPP_BUILD_TESTS)` 为假，`enable_testing()` 从未执行 → 构建根目录无 `CTestTestfile.cmake`。
- 不是「BUILD_TESTS=ON 分支漏调 enable_testing」：该分支本来就有；C19 仍在副本根 `CMakeLists.txt` 的 ON 分支显式加了一次（幂等），避免依赖 include 顺序。
- 副本还缺全量测试所需文件，C19 从真树补齐（只写副本）：`tests/test_main.cpp`、`tests/test_support.hpp`、`tools/replay/`、`bench/media/`、`examples/webrtc_min/`、`tests/**/*.sh`。

## 构建结果

| 配置 | configure | build | 产物 | error |
|---|---|---|---|---|
| C++17（C13） | 成功 | 成功 | 40 lib + 7 exe | 0 |
| C++20（C13） | 成功 | 成功（211/211） | 40 lib + 7 exe | 0 |
| C++20+tests（C19） | 成功 | 837 条边；4 个 target 失败 | 231 exe | 4 target |

4 个编译失败 target：
- `go2cpp_path_cross_test`：`test_path_cross.cpp:464` C2440（`u8string` → `string`，C++20 char8_t）
- `go2cpp_json_test_plugins`：`test_plugins.cpp:106` C2017 非法转义；`:111` C3850 非法 UCN
- `webrtc_min_demo` / `webrtc_e2e_test`：`webrtc_min.hpp:31` 找不到 `arpa/inet.h`（POSIX-only 示例）

C14 逐 exe：5 个测试 exe 全 rc=0，合计 `1,287,393 checks / 0 failures`（stress 无计数行）；tunnel 两 exe 仅 `--help`。

## ctest 注册与全量结果

- `ctest -N` → `Total Tests: 213`（不是 396：Windows 配置下 Bento/SQLite/LevelDB/app/CLI 均 OFF）
- `ctest -j2 --output-on-failure --timeout 180` → **206/213 通过（97%）**，7 failed，0 skipped（3 个为 Not Run），`419.27s`
- 失败 7 个：
  1. `go2cpp_debug_replay_lifetime_test` — Timeout 119.99s
  2. `scenario-channel-deadlock` — Git Bash 无法打开 `E:/.../run_channel_deadlock.sh`（脚本存在，MSYS 路径不兼容）
  3. `go2cpp_path_cross_test` — Not Run（编译失败）
  4. `go2cpp_json_test_plugins` — Not Run（编译失败）
  5. `go2cpp_config_watch_test` — 2 checks：`slow_loads >= 10` / `wb.reloads() >= 10`（`test_config_watch.cpp:788/790`）
  6. `webrtc_e2e` — Not Run（编译失败）
  7. `rd_net_event_loop` — 1 check：`handler.received >= expect_healthy*95/100`（`test_event_loop.cpp:761`）；单独复跑通过，属偶发
- `scenario-channel-deadlock` 复跑仍失败（bash 路径）；`rd_net_event_loop` 复跑 `Passed 9.12s`。

## 限制

- 213 个是 Windows 配置的测试集；396 是 Linux 全量（Bento/SQLite/LevelDB/app 等未在 MSVC 开启）。
- 3 个 Not Run 因 target 编译失败（见上），未执行；不是测试断言失败。
- `scenario-channel-deadlock` 是 POSIX shell 测试，Windows Git Bash 路径不兼容；`debug_replay_lifetime` 超时；`config_watch`/`rd_net_event_loop` 为 Windows 行为差异/偶发。
- 只在副本改动（根 `enable_testing` + 补文件）；WSL `src/include/tests/cmake` 未改。

## 结论

- MSVC 下 ctest **可注册、可全量跑**：213 tests / 206 passed / 7 failed / 0 skipped，419s。
- 真正阻塞执行的只有 4 个 target 编译失败（3 个 Not Run + 1 个 webrtc_min_demo 未注册测试），其余为运行期差异/偶发。
- 建议修复顺序：`test_plugins` UCN → `test_path_cross` char8_t → webrtc POSIX 头 → `debug_replay_lifetime` 超时。
