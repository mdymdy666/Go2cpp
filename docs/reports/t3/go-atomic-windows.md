# T3 · `sync/atomic` 94 符号 Windows 实机验证（MinGW / MSVC × C++20 / C++17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E: 旧副本），分支 `feat/isolated`。验证基线 HEAD `0a57af9`（开工时 `git log -1`）；收尾复核 HEAD `7189092`（仅 `docs/longrun/10-progress.md` 变更，atomic 源零 diff）。`sync_atomic.hpp` sha256 `69c254f2…`、`test_sync_atomic.cpp` sha256 `f25d26df…`，均为 HEAD 版。未 commit。

## 1. 构建

- **同步**：rsync 真树 → `E:\CodexWorkspace\Go2Cpp-sync`（排除 `.git`/`.build*`）。工作区 `cmake/Go2CppModules.cmake` 是他人未完成的中间态，同步副本恢复为 HEAD 版；真树未改。
- **MinGW**：GCC 13.2.0（MinGW-W64 x86_64-msvcrt-posix-seh）+ CMake 4.1.0，`MinGW Makefiles`，Release，`-DGO2CPP_WITH_GO_API=ON`。C++20 → `build-atomic-mingw20`（flags `-std=c++20`）；C++17 → `build-atomic-mingw17`（flags `-std=c++17`）。
- **MSVC**：VS 2022 BuildTools（MSBuild 17.14.40），`Visual Studio 17 2022` x64，Release，`-DGO2CPP_WITH_GO_API=ON`。C++20 → `build-atomic-msvc20`（`LanguageStandard=stdcpp20`）；C++17 → `build-atomic-msvc17`（`stdcpp17`）。
- 四个 `go_api_atomic` 目标均 **0 error**；四份 exe 的 mtime 均晚于 hpp（产物新鲜）。MinGW 侧 23 条 warning 来自依赖模块（测试目标带 `-Werror`，自身 0 warning）；MSVC 侧 0 warning。
- 透明说明：`cmake/Go2CppGoApi.cmake:139` 对 `go_api_atomic` 固定 `cxx_std_20`；C++17 构建时仅在**同步副本**把该行临时覆盖为 `cxx_std_17` 并传 `-DCMAKE_CXX_STANDARD=17`，构建后已还原，真树未改。

## 2. 测试（`go_api_atomic.exe`，四份完整日志已核对）

| 工具链 | 标准 | 回退路径 | checks | failures |
|---|---|---|---:|---:|
| MinGW GCC 13.2 | C++20 | `std::atomic_ref` | 195 | 0 |
| MinGW GCC 13.2 | C++17 | `__atomic_*` | 195 | 0 |
| MSVC VS2022 | C++20 | `std::atomic_ref` | 195 | 0 |
| MSVC VS2022 | C++17 | `_Interlocked*` | 195 | 0 |

四份输出均含 `[scenario] 并发 Add：8 线程 × 125000 = 1000000`、`[scenario] 并发 CAS 抢锁：8 线程 × 1000 次唯一进入`、`[go_api] atomic checks=195 failures=0`、`[go_api] all scenarios passed`；C++20 与 C++17 各独立重建、各跑一次。

## 3. 语义抽查（独立探针，四路径分别编译运行，17 checks/0 failures）

- **Add 返回新值**：`AddInt32(10,+5)==15` 且变量变 15；`AddInt64(1,+41)==42`；`AddUint32(0xFFFFFFF0,+0x20)==0x10`（回绕）；`AddUint64`/`AddUintptr` 同类。
- **Swap 返回旧值**：`SwapInt32(→7)==15`；`SwapInt64(→-5)==42`；`SwapUint64(→3)==9`；`SwapPointer(→&b)==&a`。
- **CompareAndSwap 返回 bool**：`CompareAndSwapInt32(7→9)==true`、`(8→11)==false`；`CompareAndSwapInt64`/`Uint64`/`Pointer` 命中 true、未命中 false。
- 类型方法同语义：`Int64::Add(5)==5`、`Int64::Swap(9)==5`、`Int64::CompareAndSwap` true/false、`Pointer<T>::Swap/CAS` 返回值一致；探针打印 `path=C++20 atomic_ref` 或 `path=C++17 builtin fallback`，MSVC C++17 为 `_MSC_VER` 分支。

## 4. 结论

- Windows 实机 MinGW 13.2 与 MSVC（VS 2022）在 C++20 / C++17 下均 **195 checks / 0 failures**、构建 0 error；C++17 `_Interlocked*`（MSVC）与 `__atomic_*`（MinGW）回退行为与 `atomic_ref` 主路径一致。
- 与 Linux 侧（`.build-atomic`，C++20/C++17 各 195/0）结论一致；`sync/atomic` 94 符号跨平台验证通过。
