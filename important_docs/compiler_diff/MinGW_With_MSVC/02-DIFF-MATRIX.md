# 02 · 差异点 × 本项目模块（DIFF-MATRIX，第 1 遍初版）

> 状态：**第 1 遍（宽而浅）**。来源：00-OVERVIEW 的 16 类差异 + 01 各库分析 + 本项目真实编译错误。
> 第 2 遍逐条回查库源码；第 3 遍用 MinGW 真实编译错误反查补齐。

## A. 本项目宏使用统计（阶段 1 第 1 遍实测，`grep src/ include/`）

| 模式 | 命中文件数 | 命中次数 | 说明 |
|---|---:|---:|---|
| `_MSC_VER` | 14 | 20 | |
| `__MINGW32__` | 2 | 6 | |
| `__declspec` | 2 | 3 | |
| `intrin.h` | 17 | 19 | |
| `pragma comment` | 1 | 1 | |
| `__forceinline` | 0 | 0 | |
| `_stricmp` | 0 | 0 | |
| `__attribute__` | 16 | 47 | |
| `WSAPoll` | 23 | 76 | |
| `pid_t` | 13 | 80 | |
| `NOMINMAX` | 11 | 23 | |


## B. 矩阵：差异点 → 本模块处置

| # | 差异点 | 本项目受影响位置（代表） | 处置手法 | 状态 |
|---|---|---|---|---|
| 1 | `_MSC_VER` 分支 | 见上表统计（需第 2 遍逐文件归类） | 统一编译器层 `detail/compiler.hpp`（Boost 式）或就地 `#if` | 待第 2 遍 |
| 2 | `__MINGW32__` 补丁 | `include/go2cpp/platform/net_types.hpp`（10 处，本轮已加） | **归一宏**（`GO2CPP_CC_MSVC`/`GO2CPP_CC_GCC`）+ 平台层收口（参照 fmt 的「能力优先」） | 部分（MinGW 暂停） |
| 3 | `__declspec(dllexport/import)` | 待 grep 归类 | 编译器层 `GO2CPP_EXPORT` 宏 | 待第 2 遍 |
| 4 | `<intrin.h>` | 待 grep 归类 | 统一 `<immintrin.h>` 或编译器层包装 | 待第 2 遍 |
| 5 | `#pragma comment(lib)` | 待 grep 归类（预期 0：本项目用 CMake） | 无（CMake 链接） | 待确认 |
| 6 | `__forceinline` | 待 grep 归类 | 编译器层 `GO2CPP_FORCE_INLINE` | 待第 2 遍 |
| 7 | `_stricmp` | 待 grep 归类 | 编译器层 `GO2CPP_STRCASECMP` | 待第 2 遍 |
| 8 | `__attribute__` | 待 grep 归类（MinGW/Linux 侧大量） | 编译器层 `GO2CPP_ALIGN/GO2CPP_PACKED/GO2CPP_DEPRECATED` | 待第 2 遍 |
| 9 | `WSAPoll` / `poll` | `net_types.hpp`（3 处，已修路径） | `go2cpp_pollfd` + select 回退（MinGW） | 部分（POLLIN 宏未完成） |
| 10 | `pid_t` / `ssize_t` | `net_types.hpp:896`（已加 `!defined(__MINGW32__)` 守卫） | 编译器层 typedef + 守卫统一 | 部分 |
| 11 | `NOMINMAX` / min-max 宏 | platform 层已有 | 保持 | ✅ |
| 12 | CPU 特性检测（`__builtin_cpu_supports`） | `src/hash/sha1.cpp:68`（已加标量回退） | 编译器层 `GO2CPP_CPU_SUPPORTS_SHA` | 部分 |

## C. 第 2 遍待办（deep pass）

1. 逐文件归类 `__MSC_VER`/`__declspec`/`<intrin.h>`/`__forceinline`/`_stricmp` 的命中点（上表空白列）；
2. 对每处给出「改哪行 + 用什么宏」；
3. 与 01 各库的「可借鉴手法」对齐（Boost 5 层 / fmt 能力优先 / SQLite 顶部集中 / libcurl 单头收口 / OpenSSL 配置层）。

## D. 第 3 遍输入（MinGW 真实编译错误）

待 `03-DECISION.md` 定稿后，用 MinGW 8.1.0 对 HEAD 编译一次，把每条错误映射到本矩阵行；未覆盖项补行。


## E. 第 2 遍逐文件归类（deep pass）

> 总计：需迁移 **145** 处 / 后端例外 **21** 处 / 注释 **86** 处（grep 上限 200 行/模式）。

### _MSC_VER（命中 20：需迁移 16 / 后端例外 3 / 注释 1）
| 位置 | 处置 ||---|---|| `src/tunnel/mux.cpp:36` | GO2CPP_CC_MSVC / 编译器层 || `src/compress/deflate_writer.hpp:645` | GO2CPP_CC_MSVC / 编译器层 || `src/encoding/base64.cpp:54` | GO2CPP_CC_MSVC / 编译器层 || `src/encoding/base64.cpp:83` | GO2CPP_CC_MSVC / 编译器层 || `src/concurrency/fiber.cpp:99` | GO2CPP_CC_MSVC / 编译器层 || `src/bento/net/crypto.cpp:622` | GO2CPP_CC_MSVC / 编译器层 || `src/json/core/conversion.cpp:99` | GO2CPP_CC_MSVC / 编译器层 || `src/storage/format.hpp:223` | GO2CPP_CC_MSVC / 编译器层 || `src/storage/format.hpp:233` | GO2CPP_CC_MSVC / 编译器层 || `src/media/pixel.cpp:32` | GO2CPP_CC_MSVC / 编译器层 || `src/p2p/p2p_channel.cpp:53` | GO2CPP_CC_MSVC / 编译器层 || `include/go2cpp/platform/net_types.hpp:196` | GO2CPP_CC_MSVC / 编译器层 || `include/go2cpp/platform/net_types.hpp:205` | GO2CPP_CC_MSVC / 编译器层 || `include/go2cpp/platform/cpu_features.hpp:38` | GO2CPP_CC_MSVC / 编译器层 || `include/go2cpp/platform/cpu_features.hpp:79` | GO2CPP_CC_MSVC / 编译器层 || `include/go2cpp/platform/cpu_features.hpp:140` | GO2CPP_CC_MSVC / 编译器层 || `src/rd_net/socket.cpp:1158` | 后端例外（保留 #if） || `src/hash/sha256.cpp:428` | 后端例外（保留 #if） || `src/hash/sha1.cpp:68` | 后端例外（保留 #if） |
### __MINGW32__（命中 6：需迁移 5 / 后端例外 1 / 注释 0）
| 位置 | 处置 ||---|---|| `include/go2cpp/platform/net_types.hpp:344` | GO2CPP_CC_GCC / 编译器层 || `include/go2cpp/platform/net_types.hpp:418` | GO2CPP_CC_GCC / 编译器层 || `include/go2cpp/platform/net_types.hpp:808` | GO2CPP_CC_GCC / 编译器层 || `include/go2cpp/platform/net_types.hpp:860` | GO2CPP_CC_GCC / 编译器层 || `include/go2cpp/platform/net_types.hpp:1056` | GO2CPP_CC_GCC / 编译器层 || `src/hash/sha1.cpp:71` | 后端例外（保留 #if） |
### __declspec（命中 3：需迁移 1 / 后端例外 1 / 注释 1）
| 位置 | 处置 ||---|---|| `src/tunnel/mux.cpp:39` | GO2CPP_EXPORT / GO2CPP_ALIGN || `src/concurrency/context_backend_win32_asm.cpp:235` | 后端例外（保留 #if） |
### intrin.h（命中 19：需迁移 12 / 后端例外 7 / 注释 0）
| 位置 | 处置 ||---|---|| `src/encoding/base64.cpp:55` | GO2CPP_INTRIN_HEADER || `src/concurrency/sync.cpp:64` | GO2CPP_INTRIN_HEADER || `src/bento/net/crypto.cpp:20` | GO2CPP_INTRIN_HEADER || `src/json/scan.cpp:9` | GO2CPP_INTRIN_HEADER || `src/storage/format.hpp:18` | GO2CPP_INTRIN_HEADER || `src/storage/wal.cpp:19` | GO2CPP_INTRIN_HEADER || `src/media/audio.cpp:216` | GO2CPP_INTRIN_HEADER || `src/media/srtp.cpp:38` | GO2CPP_INTRIN_HEADER || `src/media/pixel.cpp:31` | GO2CPP_INTRIN_HEADER || `src/media/capture_kernels.hpp:26` | GO2CPP_INTRIN_HEADER || `include/go2cpp/json/parser.hpp:56` | GO2CPP_INTRIN_HEADER || `include/go2cpp/platform/cpu_features.hpp:39` | GO2CPP_INTRIN_HEADER || `src/concurrency/context_backend_win32_asm.cpp:66` | 后端例外（保留 #if） || `src/network/websocket.cpp:33` | 后端例外（保留 #if） || `src/hash/sha256.cpp:24` | 后端例外（保留 #if） || `src/hash/sha1.cpp:34` | 后端例外（保留 #if） || `src/hash/crc32.cpp:36` | 后端例外（保留 #if） |
### pragma comment（命中 1：需迁移 0 / 后端例外 1 / 注释 0）
| 位置 | 处置 ||---|---|| `src/rd_net/socket.cpp:1159` | 后端例外（保留 #if） |
### __attribute__（命中 47：需迁移 36 / 后端例外 5 / 注释 6）
| 位置 | 处置 ||---|---|| `src/concurrency/fiber.cpp:180` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/fiber.cpp:181` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/fiber.cpp:186` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/fiber.cpp:203` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/scheduler.cpp:224` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/scheduler.cpp:3871` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/sync.cpp:125` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/sync.cpp:914` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/concurrency/channel.cpp:127` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/bento/net/crypto.cpp:630` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/bento/net/crypto.cpp:632` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/bento/net/crypto.cpp:634` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/storage/format.hpp:321` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/storage/wal.cpp:99` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/media/audio.cpp:385` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/media/audio.cpp:406` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/media/audio.cpp:861` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/media/srtp.cpp:202` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/media/pixel.cpp:38` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/media/pixel.cpp:39` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `include/go2cpp/json/parser.hpp:260` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `include/go2cpp/json/parser.hpp:476` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `include/go2cpp/json/parser.hpp:511` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `include/go2cpp/json/parser.hpp:728` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `include/go2cpp/json/parser.hpp:1118` | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || …（其余 11 处同类） | GO2CPP_ALIGN / PACKED / FORCE_INLINE（保留给 GCC 侧） || `src/hash/sha256.cpp:185` | 后端例外（保留 #if） || `src/hash/sha256.cpp:409` | 后端例外（保留 #if） || `src/hash/sha1.cpp:58` | 后端例外（保留 #if） || `src/hash/crc32.cpp:101` | 后端例外（保留 #if） || `src/hash/crc32.cpp:108` | 后端例外（保留 #if） |
### WSAPoll（命中 76：需迁移 6 / 后端例外 3 / 注释 67）
| 位置 | 处置 ||---|---|| `src/p2p/tcp_punch.cpp:12` | GO2CPP_HAS_POLL / select 回退 || `src/p2p/stun_server.cpp:12` | GO2CPP_HAS_POLL / select 回退 || `src/p2p/transport.cpp:12` | GO2CPP_HAS_POLL / select 回退 || `include/go2cpp/platform/net_types.hpp:509` | GO2CPP_HAS_POLL / select 回退 || `include/go2cpp/platform/net_types.hpp:821` | GO2CPP_HAS_POLL / select 回退 || `include/go2cpp/platform/net_types.hpp:866` | GO2CPP_HAS_POLL / select 回退 || `src/network/io_backend_wsa_poll.cpp:233` | 后端例外（保留 #if） || `src/network/io_backend_wsa_poll.cpp:260` | 后端例外（保留 #if） || `src/rd_net/socket.cpp:1141` | 后端例外（保留 #if） |
### pid_t（命中 80：需迁移 69 / 后端例外 0 / 注释 11）
| 位置 | 处置 ||---|---|| `src/media/audio.cpp:662` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/media/audio.cpp:708` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/media/audio.cpp:723` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:294` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:303` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:400` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:510` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:511` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:546` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:880` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:881` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:882` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:883` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:886` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1127` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1277` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1290` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1353` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1357` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1379` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1389` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1406` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1407` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1408` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || `src/os/proc.cpp:1677` | GO2CPP_PID_T_DEFINED / 编译器层 typedef || …（其余 44 处同类） | GO2CPP_PID_T_DEFINED / 编译器层 typedef |

## F. 阶段 2 第 1 遍最小改动序列（≤10 步）

1. 新建 `include/go2cpp/platform/compiler.hpp`（宏集 + typedef，无运行期代码）；
2. `tests/platform/test_compiler_layer.cpp`：宏在 4 组合下自洽（MSVC/MinGW 各 2 组模拟）；
3. `net_types.hpp` 迁移：`GO2CPP_CC_*` + `GO2CPP_PID_T_DEFINED` + `GO2CPP_HAS_POLL` + `GO2CPP_MINGW` 分支；
4. `src/hash/*.cpp`：`GO2CPP_CPU_SUPPORTS`（sha1 MinGW 回退）；
5. `src/network/socket.cpp` / `io_backend_wsa_poll.cpp`：`GO2CPP_HAS_POLL` 收口（后端例外）；
6. `NOMINMAX` 保持（platform 层）；
7. 回扫：`grep -rn '_MSC_VER\|__declspec\|<intrin.h>\|#pragma comment' src/ include/` 应只剩 compiler.hpp + 后端例外；
8. MinGW 编译 0 错（阶段 2 第 1 遍验收）；
9. MSVC 构建 0 回归（阶段 2 第 2 遍）；
10. 更新 00-OVERVIEW 的「已修复」表 + 04-VERIFICATION（阶段 3）。


## G. 第 3 遍：MinGW 真实编译错误反查（pass 3/3）

> 方法：rsync 真树 → `cmake -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=D:/mingw64-13/mingw64/bin/g++.exe`
> → 迭代构建，把每条错误归到 §B 矩阵行并修复。**工具链：winlibs GCC 13.2.0（x86_64-posix-seh）**。
> 过程：GCC 8.1.0 → 60 错误（标准库不全，弃用）；GCC 13.2 → 逐轮 9 → 6 → 3 → 1 → **0 error（rc=0）**。

| # | 真实错误 | 归类 | 修法 | commit |
|---|---|---|---|---|
| 1 | `__imp_ntohs/htons/inet_ntop` undefined（go2cpp_net_addr） | 链接库 | `target_link_libraries(go2cpp_net_addr PUBLIC ws2_32)` | 2c553a8 |
| 2 | `fake_clock_jump.cpp: dlfcn.h` 缺失 | POSIX 头（测试） | 守卫 `NOT MSVC` → `NOT WIN32`（target + add_test 两处） | 2c553a8 |
| 3 | `test_http2_boundary.cpp: sys/wait.h` 缺失 | POSIX 头（测试） | 同上（Go2CppTests.cmake 两处守卫） | 2c553a8 |
| 4 | `cannot convert pollfd* to go2cpp_pollfd*`（socket_compat/stun） | 类型 | MinGW 下 `using pollfd = WSAPOLLFD`（系统类型），删自定义结构 | 2c553a8 |
| 5 | `stun_message.cpp: memcpy bound 负数`（fortify） | 越界防御 | memcpy 前 `(std::min)(base.size(), output.size())` | 2c553a8 |
| 6 | `_S_IREAD/_S_IWRITE` 未声明 | MSVC 宏 | 改数字 `0x0100 \| 0x0080` | 2c553a8 |
| 7 | `RotateLeft32` 解析失败（winnt.h 宏冲突） | 宏冲突 | 改名 `RotateBits32`（11 处） | 2c553a8 |
| 8 | `__imp_*` 全部 undefined（多 target） | 链接顺序 | `CMAKE_CXX_STANDARD_LIBRARIES` 追加（链接行末尾） | 2c553a8 |
| 9 | 同上（根因） | **链接库位置** | **`link_libraries(ws2_32 iphlpapi winmm)` 从 `if (MSVC)` 移到 `if (WIN32)`** | 2c553a8 |
| 10 | `multiple definition`（config/reflect） | 共享/静态库 | `BUILD_SHARED_LIBS OFF` 对所有 WIN32（原仅 MSVC） | 2c553a8 |
| 11 | `go2cpp::net::EnsureWinsock()` undefined（io） | 分层依赖 | `go2cpp_io` 补 `PUBLIC go2cpp_platform`；io_backend 改 `platform::EnsureWinsockOnce()` + include socket_compat | 2c553a8 |
| 12 | `SyncDirectoryPath` unused（-Werror） | 警告 | `[[maybe_unused]]` | 2c553a8 |
| 13 | `socketpair` 未声明（test_api_coverage_t3） | POSIX API（测试） | 整函数 `#if defined(_WIN32) return; #else ... #endif` | 2c553a8 |

**结论**：MinGW GCC 13.2 全量构建（126 exe）**rc=0、0 error**；13 类错误全部归入矩阵（新增「链接库位置」
与「分层依赖」两行）。下一步：MSVC 0 回归（阶段 2 第 2 遍）+ MinGW 126 exe 运行（阶段 3）。
