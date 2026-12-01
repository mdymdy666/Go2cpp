# Windows/MSVC 构建与运行验证（C13 构建 + C14 运行，2026-12-02）

> 背景：C8/C9/C10 均标注「Windows/MSVC 未验证」。本文件补上这一块。
> 说明：C13 子 agent 在完成 build17/build20 的 configure 后崩溃（未产出文档）；协调者补跑 build20 构建，C14 补跑 7 个 exe 与 ctest。

## 环境

| 项 | 值 |
|---|---|
| OS | Windows 11 + VS2022 BuildTools |
| MSVC | 19.44.35222（`cl` 版本输出） |
| CMake | 4.1.0（`D:\Program Files\CMake\bin\cmake.exe`） |
| 生成器 | Ninja（`D:\mingw64-13\mingw64\bin\ninja.exe`） |
| 源码 | 复制到 `E:\CodexWorkspace\Go2Cpp\_msvc_work`（src/include/cmake/tests/CMakeLists.txt） |
| vcvars | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat` |

## 命令（Windows cmd）

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cmake -S E:\CodexWorkspace\Go2Cpp\_msvc_work -B E:\CodexWorkspace\Go2Cpp\_msvc_work\build17 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=17
cmake --build E:\CodexWorkspace\Go2Cpp\_msvc_work\build17 -j2
:: C++20 用 -B build20 -DGO2CPP_CXX_STD=20
```

## 结果

| 配置 | configure | build | 产物 | error | warning |
|---|---|---|---|---|---|
| C++17 | 成功 | 成功（`ninja: no work to do.`） | 40 个 `.lib` + 7 个 `.exe` | 0 | 未统计 |
| C++20 | 成功 | 成功（`[211/211]`） | 40 个 `.lib` + 7 个 `.exe` | **0** | **100** |

## 测试运行（C++20 产物，逐个串行，超时 300s/个）

| exe | rc | checks / 关键输出 | 耗时 |
|---|---|---|---|
| `go2cpp_bufio_api_cover_test.exe` | 0 | `checks=76 failures=0`，all checks passed | 0.03s |
| `go2cpp_bufio_stress.exe` | 0 | 无 checks 行；加速 `528.3x`，all checks passed | 2.87s |
| `go2cpp_bufio_test.exe` | 0 | `checks=252863 failures=0` | 1.64s |
| `go2cpp_p2p_cross_test.exe` | 0 | `checks=1034270 failures=0 skips=0` | 22.51s |
| `go2cpp_rpc_api_test.exe` | 0 | `184 checks, 0 failures` | 0.34s |
| `tunnel-client.exe` | 跳过 | `--help` rc=0；需 `--server/--local/--subdomain`，长跑 | 0.03s |
| `tunnel-server.exe` | 跳过 | `--help` rc=0；需 `--public-port/--control-port/--token`，长跑 | 0.03s |

- 5 个测试 exe 全部 rc=0，合计 `1,287,393 checks / 0 failures`（stress 无计数行，未计入）。
- p2p 日志中「黑洞失败…状态=failed」是**预期失败场景**，整体仍 `failures=0`。

## ctest 状态

- `ctest --test-dir E:\CodexWorkspace\Go2Cpp\_msvc_work\build20 -N` → `Total Tests: 0`（rc=0）。
- `ctest --test-dir … -j2 --output-on-failure` → stderr `No tests were found!!!`（rc=0）。
- 原因：build20 顶层与子目录均无 `CTestTestfile.cmake`，Ninja 构建未注册测试；是**未注册**，不是测试失败。

## 限制

- 只构建/只验证**默认测试集**（7 个 exe），不是 396 ctest 全量；
- tunnel 两个 exe 只验证 `--help`（rc=0）与参数解析，未做真实上线/转发（需服务端地址、端口、token，属长跑）；
- ctest 未注册任何测试（0 tests），无法用 ctest 统计通过率；
- 396 全量测试在 MSVC 下的通过率仍未验证。

## 结论

- **MSVC 可构建、可运行**：C++17/C++20 均 0 error（C++20 100 warnings）；5 个测试 exe 全部 rc=0，合计 `1,287,393 checks / 0 failures`。
- 此前「Windows/MSVC 未验证」已更新；CI 的 `windows-configure` 可升级为 `windows-build`（configure + build + 串行跑 5 个测试 exe，tunnel 仅 `--help`）。
- 剩余：396 全量测试的 MSVC 通过率（需 `GO2CPP_BUILD_TESTS=ON` 全量并注册 ctest）。
