# Windows/MSVC 构建与运行验证（C19 ctest + C20 编译修复，2026-12-02）

> 背景：C8/C9/C10 均标注「Windows/MSVC 未验证」；C13/C14 补构建与 7 个 exe 运行，
> 但 ctest 为 0 tests。C19 补 CTest 注册并跑 MSVC 测试集；C20 修 4 个 target 的编译失败。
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

## 命令（Windows cmd）

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cmake -S E:\CodexWorkspace\Go2Cpp\_msvc_work -B E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -G Ninja -DCMAKE_MAKE_PROGRAM=D:\mingw64-13\mingw64\bin\ninja.exe -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=OFF
cmake --build E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -j2 -- -k 0
ctest --test-dir E:\CodexWorkspace\Go2Cpp\_msvc_work\build20-ctest -j2 --output-on-failure --timeout 180
```

## 构建结果（C20 复验）

- `build20-ctest.bat`：**rc=0，`error C` = 0，`FAILED:` = 0**（C19 为 4 个 target 失败）。
- 原失败 target 中 `go2cpp_path_cross_test.exe`、`go2cpp_json_test_plugins.exe` 已产出并运行通过。

## ctest 结果

- 用例数 **213 → 211**：移除 `scenario-channel-deadlock` 与 `webrtc_e2e` 两个 POSIX-only 用例
  （配置 `GO2CPP_WITH_MEDIA=OFF`/Windows 无 OpenSSL 下后者本就无法执行）。
- 最新：**211 tests / 206 passed / 3 skipped / 2 failed / 0 编译失败，372.58s**
  （C19：213 / 206 passed / 7 failed，其中 4 个是编译失败导致的 Not Run）。
- 3 个 skipped：`p2p_test_p2p_interprocess`、`p2p_test_turn_public`、`media_video_codec`（脚本/后端主动 skip）。
- 剩余 2 个失败均为**运行期差异，不在 C20 的 4 类编译失败内**，未改：
  1. `go2cpp_debug_replay_lifetime_test` — Timeout 120s（C19 已存在）；
  2. `go2cpp_config_watch_test` — `test_config_watch.cpp:788 slow_loads >= 10`、
     `:790 wb.reloads() >= 10`（Windows 无 inotify，polling 回退的时序期望偏紧）。
- `rd_net_event_loop` 本轮通过（C19 记为偶发），`go2cpp_path_cross_test` 本轮通过。

## Linux 回归（同一批改动）

- `.build-p204`（C++17）：`go2cpp_path_cross_test` → `34 checks, 0 failures`；
  `go2cpp_json_test_plugins` → `all checks passed`；`ctest -R ^scenario-channel-deadlock$` → `1/1 Passed 4.85s`。
- `.build-webrtc2`（MEDIA/P2P=ON）：`webrtc_min_demo`、`webrtc_e2e_test` 仍正常构建；
  `webrtc_e2e_test` → `checks=68 failures=0`（`if (WIN32)` 在 Linux 为假，注册不变）。
- 两份改动文件另做 `g++ -std=c++20 -fsyntax-only`：`rc=0`、0 error。

## 变异（红/绿）

- 改坏：Windows 副本把 `PathUtf8(dir)` 改回 `dir.u8string()` →
  构建 `rc=1`，`error C2440`（`test_path_cross.cpp:479`，`char8_t` → `char`）。
- 还原：文件按 WSL 源字节恢复（sha256 一致）→ 构建 `rc=0`、`error C=0`。

## 限制与结论

- 213/211 是 Windows 配置的测试集（Bento/SQLite/LevelDB/app/CLI 未开）；Linux 全量为 396。
- 4 类编译失败已全部消除；Windows ctest 从 7 failed 降到 2 failed（均为既有运行期差异）。
- webrtc 采用「CMake 条件排除」而非 Winsock 移植：避免高风险的 POSIX→Winsock 改写，
  且无 OpenSSL 时 e2e 无法通过；若后续 Windows 要跑 WebRTC，需先补 OpenSSL DTLS + socket 抽象层。
- 本次仅改 `tests/**`、`cmake/**`（条件）与本文件；`src/include/user/tools` 未动。
