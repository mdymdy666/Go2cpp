# C++20 升级评估 + 协程 / modules 试点（C7·任务 B）

- 日期 2026-12-02；分支 `feat/isolated`；基线 `a543c373`；只评估 + 单点 PoC；未改 `src/ include/ user/ tools/`。

## 1. 现状
- g++ 13.3.0、CMake 3.28.3、Ninja 1.11.1；默认 `CMAKE_CXX_STANDARD 17`（`cmake/Go2CppOptions.cmake:183`）；多数 target `cxx_std_17`，bench 为 `cxx_std_20`。
- 新增 `GO2CPP_CXX_STD`（CACHE STRING，默认 17，仅 17/20），只改 cmake/。默认 configure 的 `compile_commands.json` 唯一 `-std=` 为 `-std=c++17`；`-DGO2CPP_CXX_STD=20` 为 `-std=c++20`；cache 值分别 17/20。

## 2. 已用 C++17 特性（src+include 764 文件）
| 特性 | 文件 / 命中 | 代表 |
|---|---:|---|
| `std::string_view` | 233 / 2447 | `src/logging/log.cpp:474` |
| `std::filesystem` | 23 / 145 | `src/logging/log.cpp:743` |
| `std::optional` | 76 / 293 | `src/distributed/registry.cpp:232` |
| `if constexpr` | 39 / 345 | `src/encoding/base64.cpp:110` |
| `std::any` | 6 / 77 | `src/concurrency/context.cpp:945` |
| `std::shared_mutex` | 9 / 52 | `src/network/socket_debug.cpp:84` |
| `std::byte` | 10 / 66 | `src/os/proc.cpp:2138` |
| `std::from_chars` | 14 / 32 | `src/network/address.cpp:162` |

C++20 均保留，不构成阻塞。唯一语义变化：`path::u8string()` 返回 `std::u8string`；`src/path/filepath.cpp:94` 已有 `__cpp_char8_t` 分支。

## 3. C++20 能力与替代点
| 方向 | 真实使用 | 替代点 | 风险 |
|---|---|---|---|
| `std::span` | 0（17 处全在注释） | `ByteSpan`、`rand::span<T>`、`hash::Span`、`SelectCaseView` | 改公开视图=改 API |
| concepts | 0 | SFINAE + `static_assert` | 存量模板逐改 |
| ranges / format | 0；format 自有 `tools/fmt.hpp` | 手写循环；`std::format` | 收益低 / GCC13 支持面 |

破坏性变更：`result_of`/`iterator`/`allocator<void>`/`is_pod`/`u8string` 在 src+include 均 0 或已有保护；语法冲突预计有限，真实数据见 §4。

## 4. 全量编译（.build-c20）
`cmake -S . -B .build-c20 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=OFF && cmake --build .build-c20 -j2`
结果：`BUILD_EXIT=0`；`error:` 行 **0**；`warning:` 行 33；`FAILED:` 目标 0；全量 100%（173 个目标 / 322 个 TU；`BUILD_TESTS=OFF`）。
warning 分类：`-Warray-bounds` 24、`-Wcomment` 6、`-Wunused-function` 3（未与 17 基线对比）。

## 5. 协程试点（tests/cpp20/coroutine_poc.cpp）
`Task<int>` + 1ms timer awaiter + `co_yield` 序列；timer 线程 sleep 后 resume，promise 持有 thread，`wait()` 在信号量后 join（避免 resume 未返回就销毁帧）。
`g++ -std=c++20 -fcoroutines -Iinclude tests/cpp20/coroutine_poc.cpp -pthread -o /tmp/coroutine_poc && /tmp/coroutine_poc`

实测（退出码 0）：`[timer] resumed after 1 ms`、`timer task returned 1`、`[yield] 10/20/30`、`sequence returned 99`。
**不能直接接替 go func/chan**：
- `co_await` 只能挂起在 awaiter 上；现有 `Chan::Recv` 是阻塞函数（mutex/condvar），协程调用它阻塞整线程，不是挂起；
- 要挂起在 channel 上，必须把 `Channel` 改成 awaiter 或引入调度器+有栈协程，等于重写 `concurrency` 的 channel/select 契约；
- `go func` 的独立栈/fire-and-forget 还需 executor；无栈协程无默认调度器；结论：可用于 timer/异步 I/O 试点，不能 drop-in 替代 go/chan。

## 6. modules 试点（评估，不落地）
`export module hello; export int answer(){return 42;}` + `import hello;`。
`g++ -std=c++20 -fmodules-ts -x c++ -c hello.cppm -o hello.o && g++ -std=c++20 -fmodules-ts -c main.cpp -o main.o && g++ hello.o main.o -o modules_poc && ./modules_poc`

直接 g++ 13 三步成功（`answer=42`，生成 `gcm.cache/hello.gcm`）。CMake 3.28.3 + Ninja 1.11.1 + `CMAKE_CXX_SCAN_FOR_MODULES=ON` 在 generate 失败：
`The target named "modules_poc" has C++ sources that may use modules, but the compiler does not provide a way to discover the import graph dependencies.`
原因：CMake 扫描需 GCC 14 的 `-fdeps-format=p1689r5`，GCC 13 实测报 `unrecognized command-line option`。语法可编译，CMake 集成不可用；未改 `include/go2cpp/*.hpp`。

## 7. 可行性 / 阻塞点 / 分阶段计划
可行性：**编译层可行**——该配置 C++20 全量 0 error（322 TU / 173 目标）；但**升级未完成**：`BUILD_TESTS=OFF` 未编测试、未跑 ctest、未验 Windows/MSVC 与 char8_t 运行时行为。
阻塞点：
1. 测试矩阵未验证：需 `BUILD_TESTS=ON` 重跑并跑 ctest。
2. 协程与阻塞式 Channel/select 不兼容，需 API 或调度器改造。
3. modules 需 GCC 14+；CMake 3.28 扫描不可用。
4. 默认必须保持 17，切换需双标准 CI 与 Windows 矩阵。

分阶段：
- P0（1–2 天）：`-DGO2CPP_BUILD_TESTS=ON -DGO2CPP_CXX_STD=20` 重跑 + ctest，统计失败；CI 增非阻塞 C++20 job。
- P1（约 1 周）：自定义 span/ByteSpan 加 `std::span` 别名分支，不改公开签名；新代码用 concepts，存量模板不动。
- P2（2–3 周）：为 `Channel` 加 awaiter 适配 + 简单 executor，仅 tests 试点，不替换现有 `go func`。
- P3：GCC 14 + CMake 3.30 重跑 modules；C++20 全量 0 error、测试全绿后才把默认标准从 17 切 20。

## 8. 验收
- 默认 17：`compile_commands.json` → `-std=c++17`；`go2cpp_platform` 编译通过。
- C++20：→ `-std=c++20`；`.build-c20` 0 error、322 TU / 173 目标、33 warning（见 §4）。
- 协程：上述命令退出码 0，输出见 §5；modules：g++ 三步成功、CMake configure 失败（原文见 §6）。
