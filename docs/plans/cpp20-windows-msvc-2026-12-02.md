# Windows/MSVC 构建验证（C13，2026-12-02）

> 背景：C8/C9/C10 均标注「Windows/MSVC 未验证」。本文件补上这一块。
> 说明：C13 子 agent 在完成 build17/build20 的 configure 后崩溃（未产出文档）；本文由协调者补跑 build20 构建、复核产物并撰写。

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

测试运行（C++20 产物）：

```
go2cpp_bufio_test.exe
[bufio] B3-1 done: lines=1000000 checksum=...
[bufio] B3-2 done: 100000 splits, mismatches=0
[bufio] B3-4 done: slow+disconnect+partial-write+threads ok
[bufio] ===== checks=252863 failures=0 =====
[bufio] all checks passed
```

## 限制

- 只构建**默认测试集**（7 个 exe：bufio×3、p2p_cross、rpc_api、tunnel-client/server），不是 396 ctest 全量；
- 只运行 bufio 一个测试；其余 6 个 exe 未运行；
- 未跑 ctest（Ninja generator 下 ctest 需 CTestTestfile 注册，未验证）；
- 未验证 396 全量测试在 MSVC 下的通过率。

## 结论

- **MSVC 可构建、可运行**：C++17 与 C++20 均 0 error（C++20 100 warnings），bufio 测试 `252863 checks / 0 failures`。
- 此前「Windows/MSVC 未验证」的结论**已更新**；CI 的 `windows-configure` job 可升级为 `windows-build`（configure + build + 跑 7 个 exe）。
- 剩余：396 全量测试的 MSVC 通过率（需 `GO2CPP_BUILD_TESTS=ON` 全量 + ctest 适配，工作量中等）。
