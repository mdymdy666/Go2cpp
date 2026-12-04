cmake_minimum_required(VERSION 3.20)

# 版本：v0.9.0-rc1 = API **冻结候选**（见 docs/reports/t3/api-surface-freeze.md）。
# **尚未正式冻结**：验收完全通过（用户确认）后才升 v1.0.0；在此之前公开 API 仍可调整，
# 但每次调整必须在 docs/API-CHANGELOG.md 记录旧→新映射。
project(go2cpp_runtime VERSION 0.9.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# 编译器选项兼容层（MSVC / GCC 分支）
#
# 历史原因：本仓库长期只在 GCC/Clang 下构建，-Wall/-Wextra/-Wpedantic 与
# -O2/-O3 是直接写进各 target_compile_options 的字面量。MSVC 收到 "-Wextra"
# 会把它当作 /W 的数值参数，编译期直接报
#   cl : error D8021: 无效的数值参数"/Wextra"
# 因此把「警告级别 / 局部优化档 / 零警告门禁」收敛为三个变量，各 target 只
# 引用变量，不再写死 GCC 选项：
#   GO2CPP_WARN_FLAGS   —— 警告级别（GCC: -Wall -Wextra -Wpedantic；MSVC: /W4 /permissive-）
#   GO2CPP_OPT_FLAGS    —— 局部优化档位（GCC: -O2；MSVC: /O2）
#   GO2CPP_WERROR_FLAGS —— 零警告门禁（GCC: -Werror；MSVC 暂不设 /WX：
#                          /W4 会暴露大量既有警告，先保证能编过，清完再加）
#
# 这里用 add_compile_options（追加语义），不会覆盖各 target 已有的
# target_compile_options。MSVC 的 /utf-8 必须对**所有** TU 生效：源文件是
# UTF-8 无 BOM 且含大量中文注释，缺它会被按 GBK 解析，报「语法错误: return」
# 并连锁崩到 corecrt.h。
# ---------------------------------------------------------------------------
if (MSVC)
    # /EHsc：启用 C++ 异常展开语义。缺它时 MSVC 对任何含 try/catch 或
    # 标准库异常路径的 TU 报 C4530（本次真机构建一次暴露 50 条）。
    add_compile_options(
        /EHsc
        /utf-8
        /DNOMINMAX
        /DWIN32_LEAN_AND_MEAN
        /D_CRT_SECURE_NO_WARNINGS
        # C4996：项目有意使用 POSIX 名（_open/_read/_write 等）做跨平台实现；
        # 关闭「POSIX 名已弃用」警告，保留其余 C4996（如 strcpy）不受影响。
        /D_CRT_NONSTDC_NO_WARNINGS)
    set(GO2CPP_WARN_FLAGS /W4 /permissive-)
    set(GO2CPP_OPT_FLAGS /O2)
    # MSVC 下 DLL 只导出带 __declspec(dllexport) 的符号；本仓库没有导出宏，
    # 于是 DLL 链接成功却不生成导入库（.lib），所有依赖它的可执行文件报
    # `LNK1181: 无法打开输入文件 "Release\go2cpp_error.lib"`。用 CMake 官方
    # 变量自动导出全部全局符号，等价 GCC 的默认「全部可见」行为。
    set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
    # 但 WINDOWS_EXPORT_ALL_SYMBOLS 只导出函数、不导出**数据符号**：
    # go2cpp::hash::IEEETable/CastagnoliTable/KoopmanTable 是 extern const
    # 全局表，compress 与 hash_test 链接它们时报 LNK2001。项目没有
    # __declspec(dllexport) 宏体系，因此 MSVC 下统一用静态库，绕开导入/
    # 导出边界（Windows 上也是更常见的分发形态）。显式 SHARED 的目标
    # （如 relay 的 LD_PRELOAD 垫片）不受该变量影响。
    set(BUILD_SHARED_LIBS OFF)
    # hook 是 Linux syscall interposer（要求所有模块共享同一份 TLS/FD 注册表，
    # 因此只支持 BUILD_SHARED_LIBS=ON）；MSVC 下既用不到它，也与上面的静态库
    # 冲突（Go2CppModules.cmake:23 会直接 FATAL_ERROR）。
    set(GO2CPP_BUILD_HOOK OFF)
    # Windows 系统库：htonl/htons/ntohl/ntohs/inet_pton/inet_ntop/WSAPoll
    # 在 ws2_32.lib；GetAdaptersAddresses（p2p 本地地址枚举）在 iphlpapi.lib；
    # timeBeginPeriod（把定时器粒度从 15.6ms 调到 1ms，见
    # platform/socket_compat.hpp:EnsureWinsockOnce）在 winmm.lib。
    # GCC/Linux 下这些符号由 libc 提供，无需显式链接；MSVC 不链就报
    # `LNK2019: 无法解析的外部符号 __imp_htonl`。
    # link_libraries 是目录级命令，对之后创建的全部 target 生效
    # （模块库、测试、示例），避免逐 target 重复声明。
    set(GO2CPP_WERROR_FLAGS)
endif()
# Windows 系统库（MSVC 与 MinGW 都需要；此前误放在 if (MSVC) 内，MinGW 完全
# 不链接 ws2_32/iphlpapi/winmm，导致 __imp_closesocket/WSAStartup/timeBeginPeriod
# 等全部 undefined。大任务 4 阶段 2 修复）。
if (WIN32)
    # MinGW 同样用静态库：默认 SHARED 会让 config 库把 reflect 源码重复编入，
    # 测试同时链两者时报 multiple definition（大任务 4 阶段 2 修复）。
    set(BUILD_SHARED_LIBS OFF)
    link_libraries(ws2_32 iphlpapi winmm)
    if (MINGW)
        # MinGW ld 顺序敏感：同一组库再追加到标准库变量（链接行末尾）。
        set(CMAKE_CXX_STANDARD_LIBRARIES
            "${CMAKE_CXX_STANDARD_LIBRARIES} -lws2_32 -liphlpapi -lwinmm")
        # 静态链接 C++ 运行时：Windows 上双击 exe 时，PATH 里可能先命中旧
        # MinGW（如 D:\MinGW_win64 8.1）的 libstdc++-6.dll，缺 GCC 13 的
        # std::filesystem 符号 → 「无法定位程序输入点」。静态链接后 exe 不依赖
        # libstdc++-6/libgcc_s_seh-1，可在任意 PATH 下直接运行（大任务 4 修复）。
        add_link_options(-static-libstdc++ -static-libgcc)
    endif()
endif()
if (NOT MSVC)
    set(GO2CPP_WARN_FLAGS -Wall -Wextra -Wpedantic)
    set(GO2CPP_OPT_FLAGS -O2)
    set(GO2CPP_WERROR_FLAGS -Werror)
endif()

# Windows 跨平台状态（2026-11-12）：**不再关闭任何模块**。
#   - rpc：Winsock 移植完成（platform 层 + SocketHandle + /Zc:preprocessor），
#     Windows 134/134 + 1457/1457 + 端到端 121/121。
#   - p2p：14 个 TU + 测试辅助头适配完成，Windows 八个测试全绿
#     （stun 2005/0、cross 289/0、relay_refresh 46/0、peer_validation、
#      tcp_punch skip、interprocess SKIP、p2p 94/0、ice 147/0）。
# 保留 MSVC 分支只是为了让这段状态有落点；当前不设任何 OFF。

# 立即绑定所有 PLT/GOT 重定位（等价 LD_BIND_NOW=1）。
#
# 共享库默认使用懒绑定：首次调用某个跨库符号时，ld.so 的
# _dl_runtime_resolve_xsavec 会把完整的 xsave 状态（AVX-512 机器上可达
# 数 KB）压到**当前栈**上。Bento 的 Fiber 栈初始只有 1 页（默认
# fiber_stack_size=2048 归一化到 4KB），在较深的调度/关停调用链里首次
# 解析符号时，这个 xsave 区域会越过栈边界写进 guard page，表现为
# `do_lookup_x`/`_dl_fixup` 处的 SIGSEGV（实测 scheduler 测试必现）。
# 启动期一次性绑定把这段运行期栈开销彻底消除，代价只是进程启动时多解析
# 几百个符号。
if (UNIX AND NOT APPLE)
    add_link_options(-Wl,-z,now)
endif()

if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
    NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|riscv|ppc|s390")
    enable_language(ASM)
endif()

include(cmake/Go2CppOptions.cmake)
# 模块裁剪开关（GO2CPP_MODULE_<NAME> / GO2CPP_CORE_ONLY），必须在 Options 之后、
# 各模块 include 之前生效（它会把被裁模块的 GO2CPP_WITH_* 强制 OFF）。
include(cmake/Go2CppTrimming.cmake)
# 链接时优化（LTO）：`-DGO2CPP_ENABLE_LTO=ON` 启用，默认 OFF。
# 默认共享库构建下 LTO 无法跨 DSO 内联，没有性能收益；静态链接时可消
# 除 math 的跨库调用开销（详见 cmake/Go2CppLto.cmake 与 /tmp/lto.md）。
include(cmake/Go2CppLto.cmake)
# Reflect 库定义必须在 Modules 之前：go2cpp_config 的配置编解码依赖
# go2cpp_reflect（字段反射 + JSON + ReflectCodec）。测试目标放在
# Go2CppReflectTests.cmake，于 Bento 之后 include。
include(cmake/Go2CppReflect.cmake)

# ---------------------------------------------------------------------------
# 配置模块的「项目根」：**编译期**常量（子线 A 决策 1）
#
# `DirectoryConfig::Open("")` 的默认根是 `<GO2CPP_PROJECT_ROOT>/config`。它必须
# 是编译期常量而不是运行期「向上找 CMakeLists.txt」：后者在安装/容器/只读
# 文件系统里会猜错，且每次启动都要 stat 一串祖先目录。默认值取
# `${CMAKE_SOURCE_DIR}`（源码树根），部署时用
# `-DGO2CPP_PROJECT_ROOT=/etc/go2cpp` 覆盖。
#
# 转义：宏值要成为 C++ **字符串字面量**，所以 target_compile_definitions 里
# 显式带 `\"`；Windows 路径先经 file(TO_CMAKE_PATH) 统一成正斜杠，残留的
# 反斜杠再逐级加倍，避免 `\t`/`\n` 被编译器当成转义序列。
# ---------------------------------------------------------------------------
set(GO2CPP_PROJECT_ROOT "${CMAKE_SOURCE_DIR}" CACHE PATH
    "Project root baked into go2cpp_config as GO2CPP_PROJECT_ROOT (default config/ lives here)")
file(TO_CMAKE_PATH "${GO2CPP_PROJECT_ROOT}" GO2CPP_PROJECT_ROOT_NORMALIZED)
if (GO2CPP_PROJECT_ROOT_NORMALIZED STREQUAL "")
    message(FATAL_ERROR "GO2CPP_PROJECT_ROOT 不能为空：它是目录模式 config/ 的默认根")
endif()
string(REPLACE "\\" "/" GO2CPP_PROJECT_ROOT_NORMALIZED "${GO2CPP_PROJECT_ROOT_NORMALIZED}")
message(STATUS "go2cpp config 默认根: ${GO2CPP_PROJECT_ROOT_NORMALIZED}/config")

include(cmake/Go2CppModules.cmake)
include(cmake/Go2CppRelay.cmake)
include(cmake/Go2CppRelayPipe.cmake)
# 内核监控模块（go2cpp::os::monitor，eBPF）：需要在 Modules 之后定义（依赖
# network/scheduler/channel 目标）；eBPF 不可用时自动降级为仅 /proc 采集。
include(cmake/Go2CppMonitor.cmake)
include(cmake/Go2CppTests.cmake)
include(cmake/Go2CppP2P.cmake)
include(cmake/Go2CppInstall.cmake)

# 统一命令行入口（tools/cli）。默认 OFF：
# 不改变库、测试、示例的默认构建，也不进入 install(EXPORT)。
option(GO2CPP_WITH_CLI "Build go2cpp-cli (tools/cli unified command line)" OFF)
if (GO2CPP_WITH_CLI)
    add_subdirectory(tools/cli)
endif()

# MCP 框架（内置）：默认 OFF，`-DGO2CPP_WITH_MCP=ON` 启用。
# 依赖本仓库的 go2cpp_runtime 目标（同仓构建，不再 vendored 副本）。
option(GO2CPP_WITH_MCP "Build MCP framework (mcp/)" OFF)
if (GO2CPP_WITH_MCP)
    add_subdirectory(mcp)
endif()

# Bento 传输协议（自研 UDP 可靠/不可靠混合协议）：默认 OFF。
# -DGO2CPP_WITH_BENTO=ON 构建 go2cpp_bento 与测试。
include(cmake/Go2CppBento.cmake)
include(cmake/Go2CppMedia.cmake)
include(cmake/Go2CppMetricsPrometheus.cmake)

# 应用级示例（user/modules/app）：web_server / chat_server 的 simple 与 full 两版。
# 它们依赖 Bento 的 HttpServer/LinkServer，必须放在 Go2CppBento.cmake 之后；
# app/CMakeLists.txt 内部按 TARGET 存在性判断，Bento 关闭时只打印跳过原因。
if (GO2CPP_BUILD_EXAMPLES)
    add_subdirectory(user/modules/app)
endif()

# user/modules/app 的 CMakeLists 自带一份 GCC 警告选项（第 13 行
# `set(GO2CPP_APP_WARNINGS -Wall -Wextra -Wpedantic)`）；MSVC 会把 "-Wextra"
# 当成 /W 的数值参数并报 `cl : error D8021: 无效的数值参数"/Wextra"`。
# 该文件不在本次改动的授权范围内，故在顶层把该目录已建目标 COMPILE_OPTIONS
# 中的 GCC 专用项过滤掉（语义等价于 MSVC 分支不传这些选项）。
if (MSVC AND GO2CPP_BUILD_EXAMPLES)
    get_property(GO2CPP_APP_TARGETS DIRECTORY
        "${CMAKE_CURRENT_SOURCE_DIR}/user/modules/app"
        PROPERTY BUILDSYSTEM_TARGETS)
    foreach(GO2CPP_APP_TGT IN LISTS GO2CPP_APP_TARGETS)
        get_target_property(GO2CPP_APP_TGT_OPTS ${GO2CPP_APP_TGT} COMPILE_OPTIONS)
        if (GO2CPP_APP_TGT_OPTS)
            list(FILTER GO2CPP_APP_TGT_OPTS EXCLUDE REGEX "^-W")
            list(FILTER GO2CPP_APP_TGT_OPTS EXCLUDE REGEX "^-O[0-3s]$")
            set_target_properties(${GO2CPP_APP_TGT} PROPERTIES
                COMPILE_OPTIONS "${GO2CPP_APP_TGT_OPTS}")
        endif()
    endforeach()
endif()

# Reflect 测试（帧对接测试优先复用 go2cpp_bento，因此必须在 Bento 之后）。
include(cmake/Go2CppReflectTests.cmake)

# 应用层框架（HTTP/2 风格流表 + 资源传输 + KV 流）：默认 OFF。
# -DGO2CPP_WITH_APP=ON 构建 go2cpp_app 与其测试；Bento 目标存在时自动接入
# 帧桥 / Link 传输，HttpServer 目标存在时接入 HTTP 隧道。
include(cmake/Go2CppApp.cmake)

# 缓存淘汰策略模块（header-only）：LRU / LRU-K / 2Q / W-TinyLFU / GDSF / ARC / CLOCK。
# 测试目标 go2cpp_cache_test、基准 go2cpp_cache_bench 由该文件定义。
include(cmake/Go2CppCache.cmake)

# Go 风格接口层（net/sync/chan/context/error/time/io）：默认 OFF。
# -DGO2CPP_WITH_GO_API=ON 构建封装头与 go_api_* 测试。
include(cmake/Go2CppGoApi.cmake)

# 通用帧编解码（include/go2cpp/frame/）：magic/version 定界 + 变长载荷 + 可插拔
# 校验和 + 半包重组，默认 ON（-DGO2CPP_WITH_FRAME=OFF 关闭）。测试目标
# go2cpp_frame_codec_test 由该文件定义；RDRL/RDCH 对接见 docs/modules/frame-codec.md。
include(cmake/Go2CppFrame.cmake)

# RPC 框架（Go 风格服务注册/调用/流式）：默认 ON，定义见 cmake/Go2CppRpc.cmake。
include(cmake/Go2CppRpc.cmake)

# RPC over picoquic（QUIC 传输，GO2CPP_WITH_PICOQUIC 默认 OFF）：见

# 嵌入式存储（SQLite，GO2CPP_WITH_SQLITE 默认 OFF）。
include(cmake/Go2CppStorage.cmake)
include(cmake/Go2CppKv.cmake)

# 官方 LevelDB 后端（GO2CPP_WITH_LEVELDB 默认 OFF）：包装层 + 对拍/压测。
include(cmake/Go2CppLevelDb.cmake)

# 运维能力：日志轮转（include/go2cpp/logging/rotate.hpp）+ 配置热更新
# （include/go2cpp/config/watch.hpp）。测试目标由该文件定义，默认 ON。
include(cmake/Go2CppOpsLogConfig.cmake)

# 分布式原语（服务发现/锁/选主）。
include(cmake/Go2CppDistributed.cmake)

# rd_net：JinShan REQ-006/007/008/009 跨平台网络层（Linux 复用
# go2cpp_network，Windows 走 Winsock 分支；Windows 的验证入口是 CI 的
# go2cpp_rd_net 构建，见 docs/reports/platform-diff.md）。
include(cmake/Go2CppRdNet.cmake)

# 公网穿透（include/go2cpp/tunnel/）：tunnel-server + tunnel-client，
# 一条命令把本地端口发布成公网 HTTP URL。默认 ON，POSIX only。
# 与 Go2CppFrame.cmake 同策略：库不进入 install(EXPORT)，头文件随
# install(DIRECTORY include/) 安装。
include(cmake/Go2CppTunnel.cmake)

# P2 安全加固（解析边界 TU 的栈保护 / FORTIFY / CET / CFG）：见
# cmake/Go2CppHardening.cmake。必须放在最后 include：它按源文件路径给
# json/encoding/http2/rpc 的解析 TU 加编译选项，并用 cmake_language(DEFER)
# 推迟到目录处理结束——那时 Tests/P2P/Rpc 等文件定义的目标才全部存在。
include(cmake/Go2CppHardening.cmake)


# 基座演示套件（demo/）中需要进入主构建的单 demo 目标：
# demo03_concurrency（并发压测，30303）与 demo04_storage（存储引擎，30304）。
# 每个 demo 目录自带 CMakeLists.txt，互不依赖；`demo/CMakeLists.txt` 是
# H66 的独立工程（cmake -S demo -B .build-demo-h66），与本块不冲突。
# 关闭：-DGO2CPP_BUILD_DEMOS=OFF。
option(GO2CPP_BUILD_DEMOS "Build demo03/demo04 into the main build" ON)
if (GO2CPP_BUILD_DEMOS)
    # 6 个演示套件（每个 >=3000 行 C++，端口 30301-30306）；
    # 目录未就绪时 EXISTS 守卫会跳过，不会破坏 configure。
    foreach(_go2cpp_demo_dir IN ITEMS
            01-gmp 02-mcp-monitor 03-media-webrtc 04-p2p 05-distributed 06-network-storage)
        if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/demo/${_go2cpp_demo_dir}/CMakeLists.txt")
            add_subdirectory("demo/${_go2cpp_demo_dir}"
                             "${CMAKE_BINARY_DIR}/demo-${_go2cpp_demo_dir}")
        endif()
    endforeach()
endif()
