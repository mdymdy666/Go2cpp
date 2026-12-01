# C++20 测试矩阵验证（C8）

> 状态（C9，2026-12-02）：两处卡点已源码修复，C++20 原生可构建；见 §3 与 §6。

- 日期 2026-12-02；分支 `feat/isolated`；源码基线 `ca3dfeb0`（验证期间 HEAD→`2db280bb`，`git diff --name-only ca3dfeb0..2db280bb` 仅 docs/user，无 src/include/tests/cmake 变更）。
- 环境 WSL2 / g++ 13.3.0 / CMake 3.28.3 / Unix Makefiles / `-j2`；构建目录 `.build-c20-tests`（独立新建，未复用 `.build-c20`；`.gitignore:36 /.build-*/` 已忽略）。
- 基线：C++17 `.build-p204` 396/396（`docs/plans/full-handoff-prompt-2026-12-01.md:100`）；本次 396 测试名与 `.build-p204` 逐一 `diff` 为空（同套 396）。

## 1. 构建
### 1.1 题面命令原样（Bento 默认 OFF；测试构建默认 `GO2CPP_WITH_MEDIA=ON` → 353 tests）
```
cmake -S . -B .build-c20-tests -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-c20-tests -j2
```
- configure 成功（353 tests）；build **失败**：`BUILD_EXIT=1`（gmake `Error 2`），47% 停止；`-- -k` 续跑到 99%：419 目标成功、1 目标失败。
- 失败目标 `media_test_rtcp`，4 条 error 均由 `tests/media/test_rtcp.cpp:197` 的 `packets.push_back(...)` 触发：
  - `/usr/include/c++/13/bits/stl_vector.h:107:33`：`_M_end_of_storage may be used uninitialized`（`-Werror=maybe-uninitialized`）
  - `/usr/include/c++/13/bits/basic_string.h:266:17`：`_M_string_length may be used uninitialized`（2 处）
  - `/usr/include/c++/13/bits/stl_vector.h:107:33`：`unsigned short` vector 同类告警
- 原因：GCC 13 在 `-std=c++20` 下对 `std::variant` 内联拷贝的已知误报，被 `-Werror` 提升为 error；该 TU 加 `-Wno-error=maybe-uninitialized` 后编译+链接均 0 error（代码本身无错）。

### 1.2 对齐 396 基线（`BENTO=ON`、`MEDIA=OFF`、`ENABLE_EBPF=ON`，与 `.build-p204` 一致）
```
cmake -S . -B .build-c20-tests -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MEDIA=OFF -DGO2CPP_ENABLE_EBPF=ON
cmake --build .build-c20-tests -j2
```
- configure 成功，**396 tests**；`all` 构建 `BUILD_EXIT=0`，0 error（482 个 Built target 行，含缓存目标）。
- `bento_bench_bc`（`EXCLUDE_FROM_ALL`，默认 build 不含）原生失败：`tests/bento/bench_bento_bc.cpp:259:1: error: multi-line comment [-Werror=comment]`；同文件同 flags 仅 `-std=c++17` → exit 0，属 C++20 模式告警差异（注释行尾 `\`）。
- （C8 当时）为量化矩阵，仅这 2 个 TU 加 `-Wno-error=maybe-uninitialized` / `-Wno-error=comment` 手工编译（未改源码/cmake），其余目标全部原生构建。**C9 已源码修复两处，现行构建无任何手工 flags（见 §6）。**

## 2. ctest（396 口径）
```
ctest --test-dir .build-c20-tests -j2 --output-on-failure
```
- 首跑（396 tests，但 EBPF OFF、bench 未构建）：**396 tests / 2 failed / 8 skipped**（99%）。失败：`go2cpp_os_monitor_ebpf_nonroot`（`GO2CPP_HAVE_EBPF=0`）、`bento_bench_bc`（Not Run：`Could not find executable .../bento_bench_bc`）。
- 补齐 `ENABLE_EBPF=ON` + 手工构建 bench 后复跑：**396 tests / 0 failed / 8 skipped**，原文 `100% tests passed, 0 tests failed out of 396`，总耗时 391.70s。
- 8 skipped（环境条件）：`go2cpp_os_monitor_ebpf_root`、`go2cpp_os_kernel_monitor_root`、`go2cpp_os_tcp_io_monitor_root`（需 root）、`tools-migration`/`tools-cli`/`tools-replay`、`p2p_test_turn_public`、`bento_netem`。
- 与 C++17 基线差异：**新增失败 0**；8 skipped 未与 p204 逐条对照（本轮未重跑 C++17，只做了测试名集合 diff）。

## 3. 结论
- **能否升级：能（原生可构建）**。C9 已源码修复两处卡点（见 §6），`-std=c++20` 下 `cmake --build` 0 error、无任何手工 `-Wno-error`；ctest **396/0/8**。
- C8 当时（修复前）结论记录：**不能**——功能层 396/396，但依赖 2 处告警放宽；原生 `cmake --build` 在 396 口径因 `bento_bench_bc` 失败，MEDIA ON 口径还多失败 `media_test_rtcp`。
- 阻塞点（均为 `-Werror` 下 C++20 告警差异，非语义不兼容）：① `tests/bento/bench_bento_bc.cpp:259` 注释行尾反斜杠（已修，`aaabcbe2`）；② `tests/media/test_rtcp.cpp:197` variant 移动误报（已修，`2c9e17e3`）。
- 升级前置（剩余）：补 Windows/MSVC、CI 双标准、C++17 同窗口复核。

## 4. 未做/不含
- C8 未改 `src/include/user/tools/cmake`（只读约束）；2 个告警点当时未修，C9 仅改 `tests/**` 源码修复（未改 cmake、未放宽告警）。
- 本矩阵不含 `BUILD_TESTS=OFF` 库本体（引用 C7：322 TU/0 error），不含 MEDIA 模块 20 个测试（`MEDIA=OFF`，与 396 基线口径一致）；未跑 `tests/cpp20/` PoC（未注册 ctest）。
- 未验证 Windows/MSVC/CI；未复跑 C++17 同窗口（基线数字取自 p204 历史记录）。

## 5. 复跑命令（C9 原生口径，无任何 `-Wno-error`）
```
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-c20-fix -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MEDIA=OFF -DGO2CPP_ENABLE_EBPF=ON
cmake --build .build-c20-fix -j2
cmake --build .build-c20-fix -j2 --target bento_bench_bc
ctest --test-dir .build-c20-fix -j2 --output-on-failure
```
MEDIA=ON（题面默认测试口径，验证 `media_test_rtcp`）：
```
cmake -S . -B .build-c20-fix-media -DCMAKE_BUILD_TYPE=Release -DGO2CPP_CXX_STD=20 -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON
cmake --build .build-c20-fix-media -j2 --target media_test_rtcp
```

## 6. C9 修复（2026-12-02，HEAD `2c9e17e3`）
- ① `tests/bento/bench_bento_bc.cpp:258` 起行尾反斜杠的 `//` 注释改为块注释（保留可复制的续行命令），commit `aaabcbe2`。变异：修前 `error: multi-line comment [-Werror=comment]`（1 条）；修后 c++20 与 c++17 均 0 告警；`--target bento_bench_bc` 原生构建 0 error。
- ② `tests/media/test_rtcp.cpp MakeFixture()` 在 5 次 `push_back` 前 `reserve(5)`，固定 fixture 容量、绕开 vector 扩容重分配路径上 GCC 13 对 `std::variant` 内联移动构造的 `-Wmaybe-uninitialized` 误报，commit `2c9e17e3`。变异：修前 4 条 error；修后 0 error。**未加任何 `-Wno-error`**。
- 验证：`cmake --build .build-c20-fix -j2` → `0 error`；`--target bento_bench_bc` → `0 error`；`ctest` → **396 tests / 0 failed / 8 skipped**（429.26s）；MEDIA=ON 的 `media_test_rtcp` → `OK (183557 checks)`；`cmake --build .build-p204 -j2` → `ninja: no work to do`（C++17 默认口径无改动）。
- 结论：C++20 原生可构建，无需放宽任何告警。
