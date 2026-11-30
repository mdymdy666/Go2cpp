# Windows 库目标覆盖报告（批次 2a，2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 1. 结论

- **口径**：`docs/longrun/99-handoff-full.md:32` 的 **67 个库目标** = `cmake/` 下 `add_library(go2cpp_*)` 去重 **69** 个，减去 `tools/` 自有库 2 个（`go2cpp_persistence`、`go2cpp_replay`）。本次用脚本扫描复核，名单一致。
- **实测覆盖率 52/67（77.6%）**：47 个 `libgo2cpp_*.a` + `go2cpp_hook.dll`（DLL，非 .a）+ 4 个 INTERFACE 目标（`cache`/`go_api`/`runtime`/`os_monitor`，本身不产二进制）。
- 修复 **8 个 `-Werror` 阻断** + **1 个 install(EXPORT) 缺陷**（`migration_format`）后可达 **61/67（91.0%）**。
- 剩余 **6** 个为显式能力位/依赖：`leveldb`、`relay_fake_clock`（平台不可用）、`storage`、`quic_picoquic`、`http3_picoquic`（依赖缺失）、`go_api_channel`（仅 bento standalone 构建产生）。

## 2. 环境与复跑命令

- 快照：`E:\CodexWorkspace\Go2Cpp`（rsync 自 WSL HEAD `8e304c8`，排除 `.git/.build-*/.dsh_tmp`）。
- 工具链：CMake `D:\Program Files\CMake\bin\cmake.EXE`、Ninja `D:\mingw64-13\mingw64\bin\ninja.EXE`、MinGW GCC 13.2.0。
- 配置（`.build-win-all` 为独立新目录）：
  `cmake -S . -B .build-win-all -G Ninja -DCMAKE_MAKE_PROGRAM=D:/mingw64-13/mingw64/bin/ninja.EXE -DCMAKE_C_COMPILER=D:/mingw64-13/mingw64/bin/gcc.exe -DCMAKE_CXX_COMPILER=D:/mingw64-13/mingw64/bin/g++.exe -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_BENTO_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_FRAME=ON -DGO2CPP_WITH_RD_NET=ON -DGO2CPP_WITH_DISTRIBUTED=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_LEVELDB=ON -DGO2CPP_WITH_P2P=ON -DGO2CPP_WITH_TUNNEL=ON -DGO2CPP_WITH_GO_API=ON -DGO2CPP_WITH_SQLITE=ON`
- 目标统计：`ninja -C .build-win-all -t targets all | grep -oE 'libgo2cpp_[a-z0-9_]+\.a' | sort -u | wc -l` → **56**。
- 构建：`ninja -C .build-win-all -k 0 -j8 <56 个 lib 目标>`（`-k 0` 收集全部失败；不构建测试 exe）。

## 3. 67 目标状态表

### ✅ 已构建/已存在（52）

| 组 | 目标 | 数 |
|---|---|---|
| 核心运行时 | error json platform control_flow context channel scheduler fiber sync future io log config reflect os math rand path container compress encoding hash metrics debug debug_event net_addr bufio kv frame | 29 |
| 网络/协议 | network rpc p2p tunnel relay relay_pipe rd_net fec_controller reorder_histogram replay_core | 10 |
| media | media media_bento_core | 2 |
| bento 部分 | bento_capability bento_error bento_keystore bento_socks bwe_gcc | 5 |
| 其他 | distributed | 1 |
| INTERFACE（无 .a） | cache go_api runtime os_monitor（Windows 空实现，能力位见 §5-②） | 4 |
| DLL | hook（`go2cpp_hook.dll`，Windows stub，恒建不受开关控制） | 1 |

### ⚠️ 可编未开 / 条件目标（2）

| 目标 | 理由与证据 |
|---|---|
| `migration_format` | 需 `-DGO2CPP_MIGRATION_API=ON`；本次实测该开关**配置失败**：`install(EXPORT "go2cpp_runtime_targets") includes target "go2cpp_fiber" which requires target "go2cpp_migration_format" that is not in any export set`（`CMakeLists.txt` install 段，`cmake/Go2CppModules.cmake:843` 引入）。属安装面缺陷，非平台问题。 |
| `go_api_channel` | 仅当 `TARGET go2cpp_socket_bufio_standalone`（bento standalone 构建）时创建（`cmake/Go2CppGoApi.cmake:23-40`）；主构建走 else 分支，设计上不产生。 |

### ❌ 编译失败：MinGW `-Werror` 触发（8）

| 目标 | 首条错误 | 根因 |
|---|---|---|
| bento | `src/bento/net/tcp_proxy.cpp:83:13: error: comparison of unsigned expression in '>= 0' is always true [-Werror=type-limits]` | Windows 分支源码警告 |
| bento_transport | `src/bento/net/udp_batch.cpp:115:10: error: unused variable 'host' [-Werror=unused-variable]`（另有 unused parameter/function 3 处） | Windows 分支未使用变量 |
| bento_http | `src/bento/net/http_server.cpp:97:10: error: unused variable 'corked' [-Werror=unused-variable]` | 同上 |
| app | 未编译（依赖链阻断） | 依赖 go2cpp_bento |
| bento_app | 未编译（依赖链阻断） | 依赖 go2cpp_bento |
| bento_session | 未编译（依赖链阻断） | 依赖 go2cpp_bento_transport |
| bento_ws | 未编译（依赖链阻断） | 依赖 go2cpp_bento_http |
| bento_omni | 未编译（依赖链阻断） | 依赖 go2cpp_bento* |

> `-Werror` 在 MinGW 上不可关闭：`CMakeLists.txt:86-90` 对 `NOT MSVC` 强制 `set(GO2CPP_WERROR_FLAGS -Werror)`，覆盖了 `WIN32` 分支（`:65`）置空的值。5 个直接失败 TU 都是 Windows `#ifdef` 分支里的真警告，修警告即可恢复。

### ❌ 平台/依赖不可用（5）

| 目标 | 类别 | 证据 | 处理建议 |
|---|---|---|---|
| `leveldb` | 平台不可用 | `cmake/Go2CppLevelDb.cmake:26-29` `if (NOT UNIX) message("skipped (POSIX only)") return()`；配置实测输出 `-- LevelDB storage: skipped (POSIX only)` | 能力位 + 文档；Windows 用 `kv` |
| `relay_fake_clock` | 平台不可用 | `cmake/Go2CppRelayHubLease.cmake:89` `if (NOT WIN32)`，依赖 `LD_PRELOAD`/`dlsym(RTLD_NEXT)`（`:84-88` 注释） | 能力位 + 文档（仅 Linux 测试垫片） |
| `storage` | 依赖缺失 | `cmake/Go2CppStorage.cmake:35-45` 依赖系统 sqlite3；实测 Windows 无 `sqlite3.h`/`libsqlite3.a`（`D:\mingw64-13\...\include` 不存在）。且本机 pkg-config 返回 **WSL 路径** `/usr/include`、`-L/usr/lib`（CMakeCache `GO2CPP_SQLITE3_INCLUDE_DIRS=/usr/include`），配置假成功、构建报 `fatal error: sqlite3.h: No such file or directory` | 修复 pkg-config 探测（排除非 Windows 前缀）或显式传 `-DGO2CPP_SQLITE3_INCLUDE_DIR`；短期记依赖缺失 |
| `quic_picoquic` | 依赖缺失 | 实测 `-DGO2CPP_WITH_PICOQUIC=ON` 配置失败：`cmake/Go2CppModules.cmake:780: GO2CPP_WITH_PICOQUIC=ON 需要同时设置 PICOQUIC_ROOT 与 PICOTLS_ROOT`；`third_party/` 无 picoquic/picotls | 能力位 + 文档（外部依赖） |
| `http3_picoquic` | 依赖缺失 | 同上（`cmake/Go2CppModules.cmake:807`，随 picoquic 关闭） | 同上 |

## 4. 构建失败汇总

- 构建 56 个静态库目标：**47 成功**、**4 个 TU 编译失败**（bento/tcp_proxy、bento_transport/udp_batch、bento_http/http_server、storage/db+orm）、**5 个因依赖阻断未编译**（app/bento_app/bento_session/bento_ws/bento_omni）。
- 失败行共 5 条 `FAILED:`；无链接期失败（`go2cpp_tunnel` 等全部 link 成功）。警告（非错误）集中在 tunnel Schannel 的 `-Wsign-compare` 等。
- `go2cpp_hook` 的 `libgo2cpp_hook.dll.a` 已产出（hook 目标不在 .a 清单，单独确认）。

## 5. 分类小结与结论

1. **①配置开关未开（可编）**：`migration_format`（另有 install 缺陷）、`go_api_channel`（条件目标）——2 个。
2. **②平台不可用（需能力位+文档）**：`leveldb`（POSIX only）、`relay_fake_clock`（`NOT WIN32`，LD_PRELOAD）——2 个。
3. **③依赖缺失**：`storage`（sqlite3 + pkg-config 假阳性）、`quic_picoquic`、`http3_picoquic`（PICOQUIC_ROOT/PICOTLS_ROOT）——3 个。
4. **④源码/门禁缺陷（可修）**：`-Werror` 阻断 8 个（bento 系 + app），修复警告即恢复。

- **Windows 覆盖率：52/67 = 77.6%**（现状）；修复 ④+① 后 **61/67 = 91.0%**；剩余 6 个（含 go_api_channel）均有显式能力位/文档依据。
- 下一步（按 ROI）：①修 5 个 Windows 分支警告（tcp_proxy/udp_batch/http_server）解 8 目标；②修 `migration_format` install 导出；③storage 的 pkg-config 跨平台探测加 `CMAKE_SYSTEM_NAME` 守卫；④在 `docs/longrun/30-module-matrix.md`（另 agent 负责）登记 leveldb/relay_fake_clock/quic 的能力位。

## 6. 修复结果（批次 2a 收尾，2026-11-27 晚）

### 6.1 `-Werror` 修复清单（WSL 真树改 → rsync → E: 重编）

| # | 位置 | 首条错误 | 修法 | 重编 |
|---|---|---|---|---|
| 1 | `src/bento/net/tcp_proxy.cpp:83` | `comparison of unsigned expression in '>= 0' is always true [-Werror=type-limits]` | `if (*fd >= 0)` → `if (IsValidSocket(*fd))`：Windows `SocketHandle` 为 `uintptr_t`，必须与 `kInvalidSocket` 比较；POSIX 下 `IsValidSocket` 即 `fd != -1`，与 `>= 0` 等价 | `go2cpp_bento` 0 error |
| 2 | `src/bento/net/udp_batch.cpp:115` | `unused variable 'host' [-Werror=unused-variable]` | `ToEndpoint` 的非 Linux `#else` 分支补 `(void)host;`（`host` 仅 Linux `inet_ntop` 路径使用） | `go2cpp_bento_transport` 0 error |
| 3 | `src/bento/net/udp_batch.cpp:159` | `unused parameter 'bind' [-Werror=unused-parameter]` | `Open` 的 `#if !defined(__linux__)` 分支补 `(void)bind;` | 同上 |
| 4 | `src/bento/net/udp_batch.cpp:356` | `unused parameter 'timeout_ms' [-Werror=unused-parameter]` | `RecvBatch` 的非 Linux 分支补 `(void)timeout_ms;` | 同上 |
| 5 | `src/bento/net/udp_batch.cpp:26/37` | `SetPort`/`GetPort` defined but not used [-Werror=unused-function] | 两个 helper 仅被 Linux 路径调用（`Open`/`Recv`），用 `#if defined(__linux__)` 包住 | 同上 |
| 6 | `src/bento/net/http_server.cpp:97` | `unused variable 'corked' [-Werror=unused-variable]` | `bool corked` 声明移入 `#if defined(TCP_CORK)` 内（Windows 无 `TCP_CORK`） | `go2cpp_bento_http` 0 error |

> 口径说明：§3 把 `udp_batch` 的多条 error 归为 1 个失败目标；实际是 **3 个 TU、7 条 `-Werror`**（另 2 条为 `storage/{db,orm}.cpp: sqlite3.h` 依赖缺失，非警告）。修复 diff：3 文件 +7/−2 行。

### 6.2 Windows 全量重编（`ninja -C .build-win-all -k 0`，56 个库目标）

- 结果：**55/56 成功**；唯一失败 `go2cpp_storage`（`src/storage/db.cpp:42` / `src/storage/orm.cpp:23` `fatal error: sqlite3.h: No such file or directory`，系统 sqlite3 依赖缺失，与本批无关）。
- 恢复的 8 个目标：`bento`、`bento_transport`、`bento_http` + 依赖链 `app`、`bento_app`、`bento_session`、`bento_ws`、`bento_omni`（`libgo2cpp_{app,bento_app,bento_session,bento_ws,bento_omni}.a` 全部产出）。
- 覆盖率口径：55 `.a` + `go2cpp_hook.dll` + 4 个 INTERFACE（`cache`/`go_api`/`runtime`/`os_monitor`）= **60/67（89.6%）**，52→60（+8）。
- **61/67 未达到**：§1/§5 的 61 还需要修 `migration_format` 的 `install(EXPORT)` 缺陷（根 `CMakeLists.txt` install 段 + `cmake/Go2CppMigration.cmake`），不在本次文件所有权内，未做。剩余 7 个缺口：storage（sqlite3）、leveldb（POSIX only）、relay_fake_clock（POSIX only）、quic_picoquic、http3_picoquic（外部依赖）、go_api_channel（条件目标）、migration_format（install 导出）。

### 6.3 Linux 回归（WSL 真树，`.build-p204`）

- 重编受影响目标：`ninja -C .build-p204 -j8 go2cpp_bento go2cpp_bento_transport go2cpp_bento_http` → 13 步全部成功，0 error。
- 子集测试：`ctest --test-dir .build-p204 -R 'bento|rpc|tunnel' -j8` → **69/69 通过，0 失败**（`bento_netem` 按设计跳过），总耗时 107.0s（含 `go2cpp_rpc_test` 89.2s、`tunnel` 107.0s）。
- 平台语义核对：`IsValidSocket(fd)` 在 POSIX 为 `fd != -1`（`int` 下与 `>= 0` 等价）；`udp_batch` 的 `(void)` 与非 Linux 分支、`#if defined(__linux__)` 包裹均不进入 Linux 编译；`http_server` 的 `corked` 仅 `TCP_CORK` 存在时声明，Linux 行为逐字不变。

### 6.4 变异验证（红 → 绿）

- 变异：删除 `udp_batch.cpp` 的 `(void)host;` → `go2cpp_bento_transport` 重编红：`src/bento/net/udp_batch.cpp:117:10: error: unused variable 'host' [-Werror=unused-variable]`，`FAILED=1`。
- 还原：同目标重编绿：`exit=0`、`FAILED=0`、`error_lines=0`；随后 `ninja -k 0` 全量仍为 55 个 `.a`。

### 6.5 复跑命令

- Windows：执行 ninja -C .build-win-all -k 0 -j8（目标集合为 56 个 libgo2cpp_*.a；本批实测 55 个 .a 产出、1 个失败）。
- Linux：`ninja -C .build-p204 -j8 go2cpp_bento go2cpp_bento_transport go2cpp_bento_http && ctest --test-dir .build-p204 -R 'bento|rpc|tunnel' -j8 --output-on-failure`。

## 7. migration_format install(EXPORT) 修复（批次 2a 最后 +1 项，2026-11-27 晚）

### 7.1 修复内容

- 根因：`go2cpp_fiber` 在 Windows（静态库）下以 PRIVATE 链接 `go2cpp_migration_format`，
  CMake 导出静态库接口时会写成 `$<LINK_ONLY:go2cpp_migration_format>`，因此该依赖必须与
  `go2cpp_fiber` 在同一个导出集；原实现只把它当「不安装的内部库」，导致
  `install(EXPORT go2cpp_runtime_targets)` 在生成阶段报
  `includes target "go2cpp_fiber" which requires target "go2cpp_migration_format" that is not in any export set`。
- 修法（`cmake/Go2CppMigration.cmake:21-28`，+8 行）：补
  `install(TARGETS go2cpp_migration_format EXPORT go2cpp_runtime_targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})`。
  不把它加入 `GO2CPP_MODULE_TARGETS`，模块/测试计数不变；安装面只是多一个 `libgo2cpp_migration_format.a`
  （静态链接 `go2cpp_fiber.a` 时本就需要它，语义正确）。
- 未采用「条件化 fiber 导出依赖」：`GO2CPP_MIGRATION_API=ON` 时条件恒真，消除不了导出要求；
  改成 `$<BUILD_INTERFACE:...>` 则安装后的 `fiber.a` 缺符号、下游链接必失败 —— 属破坏安装语义。

### 7.2 Linux 验证（WSL 真树，独立 `.build-migfix`）

- 配置/生成成功（修复前该阶段即报上面的 requires 错误）：
  `cmake -S . -B .build-migfix -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_MIGRATION_API=ON`
  → `Configuring done` / `Generating done`，rc=0。
- 导出文件已含被依赖目标：`.build-migfix/CMakeFiles/Export/*/go2cpp_runtime-targets.cmake`
  的 `foreach(_cmake_expected_target IN ITEMS go2cpp::go2cpp_migration_format ...)` 与
  `add_library(go2cpp::go2cpp_migration_format STATIC IMPORTED)`。
- `libgo2cpp_migration_format.a` 构建成功（5 步 0 error），`cmake --install .build-migfix --prefix /tmp/inst-mig`
  已安装该库（`/tmp/inst-mig/lib/libgo2cpp_migration_format.a`，305004 B）。
- 遗留（与本修复无关，`GO2CPP_MIGRATION_API=ON` 的既有源码缺陷）：`src/concurrency/fiber.cpp:4211`
  在 `Fiber::ImportMigrationImage` 内直接调用 `StateBits(...)`（应为 `Impl::StateBits`）→ Linux 编译红；
  另有测试目标（`error_fiber_test` 等）未继承 `tools/migration/include` → `fiber.cpp:146 fatal error: migration/format.hpp`。
  因此 `.build-migfix` 全量构建不完整，install 在 `libgo2cpp_context.so` 处因产物缺失中断；
  导出集本身已在生成阶段验证通过。

### 7.3 Windows 验证（E: 快照，`.build-win-all` 重配）

- 重配（§2 原参数 + `-DGO2CPP_MIGRATION_API=ON`）成功：`Configuring done` / `Generating done`，rc=0
  （原 cache 里该开关为 OFF，故 §2 命令需显式加 `-DGO2CPP_MIGRATION_API=ON`）。
- `go2cpp_migration_format` **编译失败**（2 条，均非警告）：
  `tools/migration/src/format.cpp:17: fatal error: elf.h: No such file or directory`；
  `tools/migration/src/symbol_table.cpp:13: fatal error: dlfcn.h: No such file or directory`。
  `go2cpp_fiber` 同因 `fiber.cpp:148 elf.h` 失败。
- 结论：`migration_format` 是 **POSIX-only 目标**（ELF 解析 + `dlfcn`），MinGW 无对应头，
  不是「配置开关未开」可解。**Windows 覆盖率仍为 60/67（89.6%）**，§1/§5 的 61/67 不成立；
  56 个 `libgo2cpp_*.a`（含 `libgo2cpp_hook.dll.a`）文件仍在，无新增失败目标。
- 复跑：`ninja -C .build-win-all -k 0 -j8`（57 个 .a 目标）→ 5 条 `FAILED`：
  `fiber`、`migration_format`（2 TU）、`storage`（2 TU，sqlite3.h 旧账）。

### 7.4 变异验证（红 → 绿）

- 红：删掉 7.1 的 `install(TARGETS ... EXPORT ...)` 块 → Windows 重配 `.build-win-all` 报
  `CMake Error in CMakeLists.txt: install(EXPORT "go2cpp_runtime_targets" ...) includes target
  "go2cpp_fiber" which requires target "go2cpp_migration_format" that is not in any export set.`
  → `CMake Generate step failed`，rc=1。
- 绿：还原该块 → 重配 rc=0、`Build files have been written`。
- 注：Linux 默认 `BUILD_SHARED_LIBS=ON`，fiber 为共享库，PRIVATE 静态依赖不进导出接口，
  故同一变异在 Linux 配置期不报错 —— 该缺陷只在静态库导出（Windows 口径）暴露。

### 7.5 修正后的缺口分类

- `migration_format`：**平台不可用（POSIX-only：elf.h/dlfcn.h）**，不再是「配置开关未开 / install 缺陷」。
- `fiber` 在 `GO2CPP_MIGRATION_API=ON` 下另有源码缺陷（`fiber.cpp:4211 StateBits`、测试目标缺 include），
  属迁移功能整体未 Windows 化的遗留，建议单独立 P1。
- 剩余缺口仍为 7 个：`migration_format`、`go_api_channel`、`leveldb`、`relay_fake_clock`、
  `storage`、`quic_picoquic`、`http3_picoquic` → **60/67**。
