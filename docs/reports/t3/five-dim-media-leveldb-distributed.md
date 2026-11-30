# 条件关闭组五维验收：media / leveldb / distributed

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`）@ `a5ae206`
- 日期：2026-11-27；构建目录：`.build-media`、`.build-leveldb`（本次新建，均 gitignore）、`.build-p204`（只读运行）
- 方法：CMake 配置 + Ninja 构建 + ctest；distributed 按用户指令暂停新代码，仅存量只读，未改任何源码

## 1. 复跑命令与实测结果

| 模块 | 命令（真树根执行） | 实测结果 |
|---|---|---|
| media 配置 | `cmake -S . -B .build-media -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_MEDIA=ON` | exit 0；X11 `/usr/lib/x86_64-linux-gnu/libX11.so`、SDL2 ON；`tests ON (18 targets)`；Configuring/Generating done |
| media 计数 | `ctest --test-dir .build-media -N -R "^media_"` | 20 条：18 个 `media_*`（#231–248）+ `media_cross`(#314) + `media_a2_mixed`(#315) |
| media 抽样 | `cmake --build .build-media --target media_test_frame media_test_pacer -j8`；`ctest --test-dir .build-media -R "^media_(frame\|pacer)$" --timeout 300` | build 75/75；2/2 Passed，0.00s |
| leveldb 配置 | `cmake -S . -B .build-leveldb -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_LEVELDB=ON` | exit 0；lib=`~/.local/lib/libleveldb.a`；include=`~/.local/include` |
| leveldb 单测 | `cmake --build .build-leveldb --target go2cpp_leveldb_kv_test -j8`；`ctest --test-dir .build-leveldb -R "^go2cpp_leveldb_kv_test$" --timeout 900` | build 17/17；1/1 Passed，1.17s |
| distributed | `ctest --test-dir .build-p204 -R distributed --timeout 300` | 14/14 Passed，13.53s（cache：`GO2CPP_WITH_DISTRIBUTED=ON`） |

## 2. media（`GO2CPP_WITH_MEDIA=ON`）

| 维度 | 评级 | 证据 | 问题/备注 |
|---|---|---|---|
| 正确性 | B | configure exit 0，18 目标；抽样 `media_frame`/`media_pacer` 2/2 Passed（0.00s） | 仅抽样 2/18，其余未跑 |
| 性能 | B | `a3_media_bench` 位于 `cmake/Go2CppA3Bench.cmake:54-57`；`docs/modules/webrtc-media.md:207` 有本机回环延迟基线；本次未跑 bench | bench 未注册 ctest |
| 功能/易用性 | A | `docs/modules/webrtc-media.md` 347 行、`media-audio.md` 399 行、`sfu-signaling.md` 464 行；X11/SDL2 自动探测并降级（`cmake/Go2CppMedia.cmake:68-90`） | — |
| 易扩展性 | A | 独立 `cmake/Go2CppMedia.cmake`；Bento 只取 7 个 TU 子集（`:37-47`）；P2P 可选互操作（`:148-155`） | 复用 Bento 线格式 |
| 可用性 | B | X11/SDL2 实测找到；ALSA 无编译期依赖（`src/media/audio.cpp:8-11` 子进程 parec/pacat + dlopen Opus）；WSL2 限制见 `webrtc-media.md:229` | 无 X11 的 Linux 上 `media_test_capture` 硬失败（P2-3） |

## 3. leveldb（`GO2CPP_WITH_LEVELDB=ON`）

| 维度 | 评级 | 证据 | 问题/备注 |
|---|---|---|---|
| 正确性 | A | configure exit 0；build 17/17；`go2cpp_leveldb_kv_test` 1/1 Passed 1.17s | 该模块仅 1 条测试 |
| 性能 | B | `docs/modules/storage-leveldb.md:217-220` 给 1e7 Put/Get、1e8 RSS 压测指引；本次未跑压测 | 无自动性能门禁 |
| 功能/易用性 | A | `docs/modules/storage-leveldb.md` 343 行（目标/架构/API/构建/语义差异/测试） | — |
| 易扩展性 | A | 独立 `cmake/Go2CppLevelDb.cmake`；`option(GO2CPP_WITH_LEVELDB ... OFF)`（`:19`） | 与自研 KV 同构接口 |
| 可用性 | B | 缺依赖时 FATAL_ERROR 明确给出期望路径（`:54`）；默认 OFF 时整模块 `return()`（`:19-23`） | 依赖非标准 `~/.local` 预编译库 |

## 4. distributed（暂停，仅存量只读）

| 维度 | 评级 | 证据 | 问题/备注 |
|---|---|---|---|
| 正确性 | A | `.build-p204` 14/14 Passed，13.53s（标签 distributed/long） | 仅存量，未改代码 |
| 性能 | B | `bench_distributed.cpp` 只构建不注册 ctest（`cmake/Go2CppDistributed.cmake:210-211`）；`docs/modules/distributed.md:224` 第 7 节有性能基线；本次未跑 | 无性能回归门禁 |
| 功能/易用性 | A | `docs/modules/distributed.md` 335 行 10 节（定位/架构/语义/API/协议/性能/测试） | — |
| 易扩展性 | A | `option(GO2CPP_WITH_DISTRIBUTED ... ON)`（`cmake/Go2CppDistributed.cmake:25`）；trimming 映射 `cmake/Go2CppTrimming.cmake:84` | 开关为模块级 |
| 可用性 | B | `transport.hpp:53,60,106,107` 暴露 connect_timeout/io_timeout=2s、max_connections=1024 | 无集中配置入口；FencingGuard 已 revert（`d39f660`），源码无残留 |

## 5. Top 问题表

| 级别 | 问题 | 证据（file:line） |
|---|---|---|
| P1 | leveldb 默认 OFF 时测试随 `return()` 整体消失，默认 CI/全量构建零覆盖 | `cmake/Go2CppLevelDb.cmake:19-23` |
| P1 | leveldb 依赖 `~/.local` 预编译库，非系统包，CI/新机器不可复现 | `cmake/Go2CppLevelDb.cmake:54-57` |
| P2 | `media_test_capture` 在非 WIN32 无条件 `add_executable`，缺 X11 头时 Linux 构建硬失败（库层已按 MEDIA_HAVE_X11 降级） | `cmake/Go2CppMedia.cmake:255`、`tests/media/test_capture.cpp:12` |
| P2 | media 性能无 ctest 门禁（`a3_media_bench` 为独立目标） | `cmake/Go2CppA3Bench.cmake:54-57` |
| P2 | distributed bench 只构建不注册 ctest，无性能回归门禁 | `cmake/Go2CppDistributed.cmake:210-211` |
| P3 | distributed 超时/连接上限仅结构体默认值，无统一配置入口 | `include/go2cpp/distributed/transport.hpp:53,60,106,107` |

## 6. 结论

- **media**：依赖齐备（X11/SDL2 实测找到；ALSA 为运行时可选），配置 exit 0、18 目标、抽样 2/2 通过 → **可验收（抽样级）**；本环境不触发「条件关闭，无法验收」。
- **leveldb**：依赖齐备，配置/构建/单测全通过 → **可验收**。
- **distributed**：用户指令暂停新代码 → **暂停，仅存量审查**；14/14 通过，未新增/修复任何代码。
- 统一限制：media 仅跑 2/18；三模块性能 bench 均未跑（未注册 ctest 或需手动）。
