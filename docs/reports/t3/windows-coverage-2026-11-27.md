# Windows 库目标覆盖报告（批次 2a，2026-11-27）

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
