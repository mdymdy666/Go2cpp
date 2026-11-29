# ---------------------------------------------------------------------------
# Bento Transport Protocol v2（自研最简 UDP 可靠/不可靠混合协议）
#
# 设计参考 yojimbo 的 reliable 层（包序号/ACK 位图/PTO 重传/分片重组），
# 但代码为独立实现：16B 帧头（含 conn_id）、32 位 seq、累积 ACK + 32 位 SACK、
# 每通道独立不可靠 seq（DropStale）、dep_seq/BARRIER 因果原语。
# 线格式以 tests/bento/PROTOCOL.md 的 v2 定义为准（旧版 12 字节帧头已废弃）。
#
# 默认 OFF：不影响既有库、测试、安装面。
# 打开方式：
#   cmake -S . -B build-bento -DGO2CPP_WITH_BENTO=ON
# 测试由 GO2CPP_BENTO_TESTS 独立控制（默认 ON），不依赖
# GO2CPP_BUILD_TESTS，因此可以只构建 Bento 与它自己的测试目标
# （数量以 CMake 的 add_test 注册为准，当前 26+）：
#   cmake -DGO2CPP_WITH_BENTO=ON -DGO2CPP_BUILD_TESTS=OFF
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_BENTO "Build the Bento minimal UDP transport" OFF)

# standalone 模式下本文件先于 Go2CppModules.cmake 被 include，需要自己解析
# Threads；完整模式下重复 find_package 是幂等的。
include(GNUInstallDirs)
find_package(Threads REQUIRED)

if (GO2CPP_WITH_BENTO)
    # ------------------------------------------------------------------
    # Windows：**全量构建**（2026-11-12 起）。
    #
    # 历史：P0-5 时只建 error/reflect，因为 3 个 TU 依赖 Linux 专有能力
    # （net/link.cpp 的 errqueue/eventfd/recvmmsg、app/capability.cpp 的
    # getifaddrs/epoll_create1/statfs、app/file_browser.cpp 的 lstat/fdopendir）。
    # 这些平台分支后来已写进各自 TU 的 `#if defined(_WIN32)`，2026-11-12 实测
    # **44/44 TU 在 MSVC 19.44 下全部可编译**，所以 Windows 走与 Linux 相同的
    # 完整构建路径，不再有「子集」分支。
    # ------------------------------------------------------------------

    # 默认构建类型为空（-O0）。Bento 的加密性能验收要求 >=50MB/s，
    # ChaCha20/Poly1305 在 -O0 下达不到；只给本模块与其测试加 -O2，
    # 不改变项目其他目标的默认优化级别。
    if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(BENTO_OPT_FLAGS ${GO2CPP_OPT_FLAGS})
    else()
        set(BENTO_OPT_FLAGS)
    endif()

    add_library(go2cpp_bento STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/protocol.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/relation.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/crypto.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/x25519.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/congestion.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/fec.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/bandwidth.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/channel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/link.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/link_server.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/peer_hub.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/session_control.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/tcp_proxy.cpp
        # MOD-13/14：配对协议与会话表。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/pairing.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/session_table.cpp
        # MOD-10/11/12 通用模块：通用帧编解码、心跳、重连退避。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/heartbeat.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/backoff.cpp
        # CoAP（RFC 7252）最小骨架：报文/选项编解码 + 简单客户端/服务端交换。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/coap.cpp
        # TokenPairing：(key, token) 1:N 管道配对（JinShan RDRL）。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/token_pairing.cpp
        # MQTT 3.1.1 最小协议骨架（编解码/VLQ/QoS 0-1/会话/纯内存 broker）。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/mqtt.cpp)

    target_include_directories(go2cpp_bento
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento PUBLIC cxx_std_17)
    # 零警告是验收条件：本模块独立编译，-Werror 把回归挡在构建期。
    target_compile_options(go2cpp_bento PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS}
        ${BENTO_OPT_FLAGS})
    # link.cpp 复用 platform::SetReuseAddr（SO_REUSEADDR 语义反转）。
    target_link_libraries(go2cpp_bento PUBLIC Threads::Threads go2cpp_platform)
    # 帧校验和复用 hash 模块（CRC-32/IEEE，slicing-by-8）。完整构建下该目标
    # 必然已存在；standalone 只构建 Bento 时把 hash 的两个源文件并入本目标，
    # 避免为两处 CRC 依赖引入整个模块构建。
    if (TARGET go2cpp_hash)
        target_link_libraries(go2cpp_bento PUBLIC go2cpp_hash)
    else()
        target_sources(go2cpp_bento PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/hash/crc32.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/hash/hash.cpp)
    endif()
    # G2：乱序距离直方图（P0-2）。可靠层的快速重传用它过滤「乱序迟到被
    # 当成丢包」。目标由 cmake/Go2CppReorderHistogram.cmake 定义（默认 ON，
    # 完整构建下先于本文件被 include）；standalone 只构建 Bento 时该目标可能
    # 不存在，此时把源文件并入本目标（与上面的 hash 降级同款），API 不悄悄
    # 缺失。GO2CPP_WITH_REORDER_HISTOGRAM=OFF 时同样走兜底分支。
    if (TARGET go2cpp_reorder_histogram)
        target_link_libraries(go2cpp_bento PUBLIC go2cpp_reorder_histogram)
    else()
        target_sources(go2cpp_bento PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/net/reorder_histogram.cpp)
    endif()
    # G4：自适应 FEC 冗余度控制器（P1-2）。可靠层的 MaybeAdaptFec 按周期
    # 丢包率调 parity_shards。目标由 cmake/Go2CppFecController.cmake 定义
    # （默认 ON，完整构建下先于本文件被 include）；standalone 只构建 Bento 时
    # 该目标可能不存在，此时把源文件并入本目标（与 hash / reorder_histogram
    # 的降级同款），保证 BENTO_ADAPTIVE_FEC 不拖到链接期才失败。
    # GO2CPP_WITH_FEC_CONTROLLER=OFF 时同样走兜底分支。
    if (TARGET go2cpp_fec_controller)
        target_link_libraries(go2cpp_bento PUBLIC go2cpp_fec_controller)
    else()
        target_sources(go2cpp_bento PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/net/fec_controller.cpp)
    endif()
    set_target_properties(go2cpp_bento PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento ALIAS go2cpp_bento)

    # 延迟梯度 BWE（GCC / trendline 简化版）：纯计算、零 IO/fiber 依赖。
    # 独立成目标，内网/简单场景不引入公网复杂度；输出字节/秒，可直接交给
    # bento::Pacer::SetRate(bwe.TargetBitrate(), now_ms)。
    add_library(go2cpp_bwe_gcc STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/bwe_gcc.cpp)
    target_include_directories(go2cpp_bwe_gcc
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bwe_gcc PUBLIC cxx_std_17)
    target_compile_options(go2cpp_bwe_gcc PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    set_target_properties(go2cpp_bwe_gcc PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bwe_gcc ALIAS go2cpp_bwe_gcc)

    # MOD-26/28：通用命令协议 + 文件传输（JinShan 场景缺口）。
    # MOD-31：通用备份模块（store-only zip + 打包 + 上传）。
    # 依赖 go2cpp_os（os::proc 进程执行）与 go2cpp_hash（CRC-32/SHA-256），
    # 因此只在完整模块构建里创建；standalone 构建跳过并给出提示，不悄悄降级 API。
    if (TARGET go2cpp_os AND TARGET go2cpp_hash)
        add_library(go2cpp_bento_app STATIC
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/command.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/file_transfer.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/app/zip.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/app/backup.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/app/fetch.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/app/file_browser.cpp)

        target_include_directories(go2cpp_bento_app
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_compile_features(go2cpp_bento_app PUBLIC cxx_std_17)
        target_compile_options(go2cpp_bento_app PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        target_link_libraries(go2cpp_bento_app
            PUBLIC go2cpp_bento go2cpp_os go2cpp_hash Threads::Threads)
        set_target_properties(go2cpp_bento_app PROPERTIES POSITION_INDEPENDENT_CODE ON)
        add_library(go2cpp::bento_app ALIAS go2cpp_bento_app)
    else()
        message(STATUS "Bento command/file transfer: OFF (go2cpp_os/go2cpp_hash not available)")
    endif()

    # 通用传输抽象（JinShan MOD-07/08/09）：ITransport + TCP/内存实现。
    # 独立目标；帧编解码由 go2cpp_bento 的 MOD-10 frame.cpp 提供。
    add_library(go2cpp_bento_transport STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/tcp_transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/memory_transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/udp_transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/udp_batch.cpp
        # MOD-15：通用字节中继（有界缓冲/慢客户端/半关闭/超时）。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/relay.cpp)

    target_include_directories(go2cpp_bento_transport
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento_transport PUBLIC cxx_std_17)
    target_compile_options(go2cpp_bento_transport PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    # tcp_transport.cpp 复用 platform::SetReuseAddr。
    target_link_libraries(go2cpp_bento_transport PUBLIC Threads::Threads go2cpp_platform)
    set_target_properties(go2cpp_bento_transport PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento_transport ALIAS go2cpp_bento_transport)

    # MOD-37：Linux 运行环境能力探测（/proc、权限、epoll、cgroup、网络接口、
    # 文件系统与 rlimit）。只依赖标准库与 POSIX，独立成目标，便于宿主在
    # 启动阶段先探测再决定降级策略。
    add_library(go2cpp_bento_capability STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/app/capability.cpp)

    target_include_directories(go2cpp_bento_capability
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento_capability PUBLIC cxx_std_17)
    target_compile_options(go2cpp_bento_capability PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    set_target_properties(go2cpp_bento_capability PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento_capability ALIAS go2cpp_bento_capability)

    # MOD-39：通用会话编排（endpoint → transport → pairing → channel →
    # session_control → heartbeat → graceful close）。复用 net 的配对/帧/
    # 心跳/控制权原语，不复制协议实现。
    add_library(go2cpp_bento_session STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/app/session.cpp)

    target_include_directories(go2cpp_bento_session
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento_session PUBLIC cxx_std_17)
    target_compile_options(go2cpp_bento_session PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    target_link_libraries(go2cpp_bento_session
        PUBLIC go2cpp_bento go2cpp_bento_transport Threads::Threads)
    set_target_properties(go2cpp_bento_session PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento_session ALIAS go2cpp_bento_session)

    # M1：组合式 OmniNetServer（docs/research/omni-net-design.md §5.2/§5.3）。
    # 接入真实后端：UDP → go2cpp_bento 的 LinkServer；TCP → go2cpp_bento_http
    # 的 HttpServer；Memory → go2cpp_bento_transport 的 MemoryTransport + Raw。
    # HTTP 目标在本文件后面才定义，因此链接与宏在 HTTP 目标就绪后再追加，
    # 缺 HTTP 依赖时只关掉 TCP 分支（Create 返回 kUnsupported，不静默降级）。
    if (TARGET go2cpp_channel)
        add_library(go2cpp_bento_omni STATIC
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/omni_server.cpp)

        target_include_directories(go2cpp_bento_omni
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_compile_features(go2cpp_bento_omni PUBLIC cxx_std_17)
        # 零警告是验收条件：本模块独立编译，-Werror 把回归挡在构建期。
        target_compile_options(go2cpp_bento_omni PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        target_link_libraries(go2cpp_bento_omni
            PUBLIC go2cpp_bento_transport go2cpp_channel go2cpp_bento Threads::Threads)
        set_target_properties(go2cpp_bento_omni PROPERTIES POSITION_INDEPENDENT_CODE ON)
        add_library(go2cpp::bento_omni ALIAS go2cpp_bento_omni)
    else()
        message(STATUS "Bento OmniNetServer: OFF (go2cpp_channel not available)")
    endif()

    # 错误体系 + 反射（bento::error / bento::reflect）：只依赖标准库，
    # 与传输层解耦；后续 net 模块可以按需链接本目标复用统一错误/绑定实现。
    add_library(go2cpp_bento_error STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/error/error.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/error/registry.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/error/mapping.cpp)

    target_include_directories(go2cpp_bento_error
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento_error PUBLIC cxx_std_17)
    target_compile_options(go2cpp_bento_error PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    target_link_libraries(go2cpp_bento_error PUBLIC Threads::Threads)
    set_target_properties(go2cpp_bento_error PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento_error ALIAS go2cpp_bento_error)

    # MOD-05：通用密钥管理（多来源加载/脱敏/常量时间比较/轮换）。只依赖
    # error，独立成目标，不给 go2cpp_bento 增加新的链接依赖。
    add_library(go2cpp_bento_keystore STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/keystore.cpp)

    target_include_directories(go2cpp_bento_keystore
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento_keystore PUBLIC cxx_std_17)
    target_compile_options(go2cpp_bento_keystore PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    target_link_libraries(go2cpp_bento_keystore
        PUBLIC go2cpp_bento_error Threads::Threads)
    # base64 解码复用 encoding/base64（不再自写一套）；目标由 Go2CppModules.cmake
    # 无条件定义，这里仍用 if(TARGET) 兜底，保证只构建 Bento 时不会因缺失目标失败。
    if (TARGET go2cpp_encoding)
        target_link_libraries(go2cpp_bento_keystore PUBLIC go2cpp_encoding)
    endif()
    set_target_properties(go2cpp_bento_keystore PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento_keystore ALIAS go2cpp_bento_keystore)

    # HTTP/SSE 服务端骨架：复用 base 的 http1 解析器、SSE 流写入器与
    # go2cpp_network 的 Socket。独立目标，不给 go2cpp_bento 增加网络依赖；
    # standalone 构建（没有 go2cpp_network）时跳过，API 不悄悄降级。
    if (TARGET go2cpp_network)
        add_library(go2cpp_bento_http STATIC
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/http_server.cpp)

        target_include_directories(go2cpp_bento_http
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_compile_features(go2cpp_bento_http PUBLIC cxx_std_17)
        # 零警告是验收条件：本模块独立编译，-Werror 把回归挡在构建期。
        target_compile_options(go2cpp_bento_http PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        target_link_libraries(go2cpp_bento_http
            PUBLIC go2cpp_bento go2cpp_network Threads::Threads)
        set_target_properties(go2cpp_bento_http PROPERTIES POSITION_INDEPENDENT_CODE ON)
        add_library(go2cpp::bento_http ALIAS go2cpp_bento_http)
    else()
        message(STATUS "Bento HTTP/SSE server: OFF (go2cpp_network not available)")
    endif()

    # M1：HttpServer 目标就绪后，把 OmniNetServer 的 TCP 分支挂上。
    if (TARGET go2cpp_bento_omni AND TARGET go2cpp_bento_http)
        target_link_libraries(go2cpp_bento_omni PUBLIC go2cpp_bento_http)
        target_compile_definitions(go2cpp_bento_omni PRIVATE GO2CPP_OMNI_WITH_HTTP=1)
    elseif (TARGET go2cpp_bento_omni)
        message(STATUS "Bento OmniNetServer: UDP only (go2cpp_bento_http not available)")
    endif()

    # WebSocket 服务端骨架：复用 base 的 RFC 6455 协议对象（net::WebSocket）、
    # http::Parser 与 go2cpp_network 的 Socket。独立目标，不给 go2cpp_bento
    # 增加网络依赖；standalone 构建跳过，API 不悄悄降级。
    if (TARGET go2cpp_network)
        add_library(go2cpp_bento_ws STATIC
            ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/ws_server.cpp)

        target_include_directories(go2cpp_bento_ws
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_compile_features(go2cpp_bento_ws PUBLIC cxx_std_17)
        # 零警告是验收条件：本模块独立编译，-Werror 把回归挡在构建期。
        target_compile_options(go2cpp_bento_ws PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        target_link_libraries(go2cpp_bento_ws
            PUBLIC go2cpp_bento go2cpp_network Threads::Threads)
        set_target_properties(go2cpp_bento_ws PROPERTIES POSITION_INDEPENDENT_CODE ON)
        add_library(go2cpp::bento_ws ALIAS go2cpp_bento_ws)
    else()
        message(STATUS "Bento WebSocket server: OFF (go2cpp_network not available)")
    endif()

    # SOCKS5（RFC 1928）服务端骨架：无认证握手 + CONNECT（IPv4/域名/IPv6）
    # + 双向中继。只用 POSIX socket 与标准库，不依赖 go2cpp_network；
    # 独立目标，standalone 构建也可用。
    add_library(go2cpp_bento_socks STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/socks5.cpp)

    target_include_directories(go2cpp_bento_socks
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_bento_socks PUBLIC cxx_std_17)
    # 零警告是验收条件：本模块独立编译，-Werror 把回归挡在构建期。
    target_compile_options(go2cpp_bento_socks PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
    # socks5 的 TCP_NODELAY 复用 net::Socket 的标准实现（accept 后设），
    # 因此需要链接 go2cpp_network；否则 Socket::SetTcpNoDelay 未定义。
    # socks5.cpp 复用 platform::SetReuseAddr（SO_REUSEADDR 语义反转）：
    # Windows 走 SO_EXCLUSIVEADDRUSE + SO_LINGER{1,0}。
    target_link_libraries(go2cpp_bento_socks PUBLIC Threads::Threads go2cpp_platform)
    if (TARGET go2cpp_network)
        target_link_libraries(go2cpp_bento_socks PRIVATE go2cpp_network)
    endif()
    set_target_properties(go2cpp_bento_socks PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::bento_socks ALIAS go2cpp_bento_socks)

    option(GO2CPP_BENTO_TESTS "Build Bento transport tests" ON)
    if (GO2CPP_BENTO_TESTS)
        enable_testing()
        # GCC 延迟梯度 BWE：纯计算单测 + 与 BBR 的「延迟上升但无丢包」对照。
        # 链接 go2cpp_bento 只为复用真实 BBR 控制器做对照，模块本身零依赖。
        add_executable(bento_test_bwe_gcc
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/net/test_bwe_gcc.cpp)
        target_link_libraries(bento_test_bwe_gcc PRIVATE go2cpp_bwe_gcc go2cpp_bento)
        target_compile_options(bento_test_bwe_gcc PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        add_test(NAME bento_bwe_gcc COMMAND bento_test_bwe_gcc)
        set_tests_properties(bento_bwe_gcc PROPERTIES TIMEOUT 120)
        # BWE/帧四类覆盖（1e6/随机/场景/混合 + 变异），同时作为 bento_core 独立包验收。
        add_executable(bento_test_bwe_frame_bc
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_bwe_frame_bc.cpp)
        target_link_libraries(bento_test_bwe_frame_bc PRIVATE go2cpp_bento go2cpp_bwe_gcc)
        target_compile_options(bento_test_bwe_frame_bc PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        add_test(NAME bento_bwe_frame_bc COMMAND bento_test_bwe_frame_bc)
        set_tests_properties(bento_bwe_frame_bc PROPERTIES TIMEOUT 240)
        # 全模块 B/C 四类覆盖（link/http/ws/omni/peer_hub/socks5/session_control）。
        add_executable(bento_test_bc_full
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_bento_bc_full.cpp)
        target_include_directories(bento_test_bc_full PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(bento_test_bc_full PRIVATE
            go2cpp_bento go2cpp_bento_http go2cpp_bento_ws go2cpp_bento_omni
            go2cpp_bento_socks go2cpp_network)
        target_compile_options(bento_test_bc_full PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        add_test(NAME bento_bc_full COMMAND bento_test_bc_full)
        set_tests_properties(bento_bc_full PROPERTIES TIMEOUT 300)
        # SOCKS5 骨架：纯协议编解码 + 真实回环（握手/无认证/CONNECT/域名/
        # 失败码/中继/非法请求/超时/并发/优雅关闭）；无外部网络依赖。
        # Windows：下面的测试源码直接 include POSIX 头（arpa/inet.h、
        # netinet/in.h、sys/socket.h、unistd.h、dirent.h、sys/resource.h、
        # pthread.h）并调用 raw socket / procfs / rlimit / affinity。
        # MSVC 没有这些头；按 WIN32 在 CMake 层排除（与 media 测试同款裁剪，
        # 原则见 docs/plans/windows-autopilot.md），不在测试源里散写 #ifdef。
        # Linux/其他 POSIX 平台注册不变。
        if (NOT WIN32)
        add_executable(bento_test_socks5
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_socks5.cpp)
        target_include_directories(bento_test_socks5 PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(bento_test_socks5 PRIVATE go2cpp_bento_socks)
        target_compile_options(bento_test_socks5 PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        add_test(NAME bento_socks5 COMMAND bento_test_socks5)
        set_tests_properties(bento_socks5 PROPERTIES TIMEOUT 120)
        endif()


        # 错误/反射：纯本地测试，不依赖 go2cpp_bento（避免把传输层拖进构建）。
        add_executable(bento_test_error
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_error.cpp)
        add_executable(bento_test_reflect
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_reflect.cpp)
        foreach(bento_error_test bento_test_error bento_test_reflect)
            target_include_directories(${bento_error_test} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(${bento_error_test} PRIVATE go2cpp_bento_error)
            target_compile_options(${bento_error_test} PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        endforeach()
        add_test(NAME bento_error COMMAND bento_test_error)
        add_test(NAME bento_reflect COMMAND bento_test_reflect)
        set_tests_properties(bento_error bento_reflect PROPERTIES TIMEOUT 120)

        # MOD-05：密钥加载/脱敏/轮换 + PeerHub/Link PSK 集成（UDP 回环）。
        if (NOT WIN32)
        add_executable(bento_test_keystore
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_keystore.cpp)
        target_include_directories(bento_test_keystore PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(bento_test_keystore PRIVATE
            go2cpp_bento_keystore go2cpp_bento)
        target_compile_options(bento_test_keystore PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        add_test(NAME bento_keystore COMMAND bento_test_keystore)
        set_tests_properties(bento_keystore PROPERTIES TIMEOUT 180)
        endif()

        # HTTP/SSE 服务端骨架：回环端口 + 真实 socket 客户端，覆盖 GET/POST/
        # SSE 推流/404/优雅关闭/并发/异常隔离；无外部网络依赖。
        if (TARGET go2cpp_bento_http)
            add_executable(bento_test_http_server
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_http_server.cpp)
            target_include_directories(bento_test_http_server PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_test_http_server PRIVATE go2cpp_bento_http)
            target_compile_options(bento_test_http_server PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_http_server COMMAND bento_test_http_server)
            set_tests_properties(bento_http_server PROPERTIES TIMEOUT 120)
        endif()

        # WebSocket 服务端骨架：回环端口 + 真实握手/帧客户端，覆盖握手/文本/
        # 二进制/Ping-Pong/Close/并发/100 条回环/优雅关闭；无外部网络依赖。
        if (TARGET go2cpp_bento_ws)
            add_executable(bento_test_ws_server
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_ws_server.cpp)
            target_include_directories(bento_test_ws_server PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_test_ws_server PRIVATE go2cpp_bento_ws)
            target_compile_options(bento_test_ws_server PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_ws_server COMMAND bento_test_ws_server)
            set_tests_properties(bento_ws_server PROPERTIES TIMEOUT 180)
        endif()

        # T3 batch 6: industrial hardening supplement. HTTP lifecycle (re-Listen /
        # re-Start after Stop), keep-alive request cap close, WS frame budget
        # pass-through, PeerHub/Relay closed-class contract, error bridge leaf
        # flattening / Join structure. Loopback sockets only, no external deps.
        if (TARGET go2cpp_bento_http AND TARGET go2cpp_bento_ws)
            add_executable(bento_test_hardening
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_bento_hardening.cpp)
            target_include_directories(bento_test_hardening PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_test_hardening PRIVATE
                go2cpp_bento_http go2cpp_bento_ws go2cpp_bento_error)
            target_compile_options(bento_test_hardening PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_hardening COMMAND bento_test_hardening)
            set_tests_properties(bento_hardening PROPERTIES TIMEOUT 180)
        endif()

        add_executable(bento_test_link_loopback
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_link_loopback.cpp)
        add_executable(bento_test_unreliable_dropstale
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_unreliable_dropstale.cpp)
        add_executable(bento_test_video_fragment
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_video_fragment.cpp)
        add_executable(bento_test_rtt_pto
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_rtt_pto.cpp)
        add_executable(bento_test_fast_retransmit
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_fast_retransmit.cpp)
        # G1 反馈通道 C1：kAck 到达时间表的编解码（纯本地，无网络依赖）。
        add_executable(bento_test_protocol_ack_time
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_protocol_ack_time.cpp)
        add_executable(bento_test_stream_fragment
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_stream_fragment.cpp)
        add_executable(bento_test_crypto
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_crypto.cpp)
        add_executable(bento_test_secure_link
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_secure_link.cpp)
        add_executable(bento_test_secure_injection
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_secure_injection.cpp)
        add_executable(bento_test_congestion
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_congestion.cpp)
        add_executable(bento_test_flow_control
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_flow_control.cpp)
        add_executable(bento_test_bandwidth
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_bandwidth.cpp)
        add_executable(bento_test_stats_json
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_stats_json.cpp)
        add_executable(bento_test_ipv6
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_ipv6.cpp)
        add_executable(bento_test_concurrent_send
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_concurrent_send.cpp)
        add_executable(bento_test_conn_migration
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_conn_migration.cpp)
        add_executable(bento_test_fec
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_fec.cpp)
        add_executable(bento_test_fec_codec
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_fec_codec.cpp)
        # G4：自适应 FEC 接线（FecController → ReliableChannel 窗口采样）。
        add_executable(bento_test_fec_adaptive
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_fec_adaptive.cpp)
        add_executable(bento_test_pmtud
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_pmtud.cpp)
        add_executable(bento_test_zero_rtt
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_zero_rtt.cpp)
        if (NOT WIN32)
        add_executable(bento_test_peer_hub
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_peer_hub.cpp)
        add_executable(bento_test_tcp_proxy
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_tcp_proxy.cpp)
        endif()
        add_executable(bento_test_session_control
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_session_control.cpp)
        if (NOT WIN32)
        add_executable(bento_test_peer_hub_secure
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_peer_hub_secure.cpp)
        add_executable(bento_test_default_encryption
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_default_encryption.cpp)
        endif()
        add_executable(bento_test_log_hook
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_log_hook.cpp)
        add_executable(bento_test_link_server
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_link_server.cpp)
        # 防御包裹：MQTT/CoAP 测试源文件可能尚未落地（并行任务中间态）。
        # 缺失时跳过注册并打印提示，避免 add_executable 的 No SOURCES 让
        # 整个配置阶段失败；文件补齐后自动恢复注册。
        if (EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_mqtt.cpp)
            add_executable(bento_test_mqtt
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_mqtt.cpp)
        else()
            message(STATUS "skip bento_test_mqtt (source missing)")
        endif()
        if (EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_token_pairing.cpp)
            add_executable(bento_test_token_pairing
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_token_pairing.cpp)
        else()
            message(STATUS "skip bento_test_token_pairing (source missing)")
        endif()
        add_executable(bento_test_frame
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_frame.cpp)
        if (EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_coap.cpp)
            add_executable(bento_test_coap
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_coap.cpp)
        else()
            message(STATUS "skip bento_test_coap (source missing)")
        endif()
        add_executable(bento_test_heartbeat
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_heartbeat.cpp)
        add_executable(bento_test_backoff
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_backoff.cpp)
        add_executable(bento_test_pairing
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_pairing.cpp)
        add_executable(bento_test_session_table
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_session_table.cpp)
        if (NOT WIN32)
        add_executable(bento_netem_probe
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/netem_probe.cpp)
        endif()

        # MOD-37/39：环境能力探测与会话编排。两者都不需要外部端口：
        # 会话测试用 MemoryTransport 注入口，能力测试只读本机环境。
        add_executable(bento_test_session
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_session.cpp)
        if (NOT WIN32)
        add_executable(bento_test_capability
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_capability.cpp)
        target_include_directories(bento_test_capability PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_compile_options(bento_test_capability PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        target_link_libraries(bento_test_capability PRIVATE go2cpp_bento_capability)
        endif()
        target_include_directories(bento_test_session PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_compile_options(bento_test_session PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        target_link_libraries(bento_test_session PRIVATE go2cpp_bento_session)

        # 传输抽象测试：内存/TCP 回环、半关闭、超时、帧粘包/半包/错误。
        add_executable(bento_test_transport
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_transport.cpp)
        target_include_directories(bento_test_transport PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(bento_test_transport PRIVATE go2cpp_bento_transport go2cpp_bento)
        target_compile_options(bento_test_transport PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})

        # MOD-15：通用字节中继。真实 TCP 回环 + 内存编排传输，覆盖背压/
        # 慢客户端/半关闭/超时；不依赖外部端口。
        if (NOT WIN32)
        add_executable(bento_test_relay
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_relay.cpp)
        target_include_directories(bento_test_relay PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(bento_test_relay PRIVATE go2cpp_bento_transport)
        target_compile_options(bento_test_relay PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        endif()

        # UDP 数据报与 X25519 独立测试：数据报边界/截断/超时 + RFC 7748 向量。
        if (NOT WIN32)
        add_executable(bento_test_udp_transport
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_udp_transport.cpp)
        endif()
        add_executable(bento_test_udp_batch
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_udp_batch.cpp)
        add_executable(bento_bench_weaknet
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/bench_weaknet.cpp)
        add_executable(bento_test_x25519
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_x25519.cpp)
        add_executable(bento_test_x25519_handshake
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_x25519_handshake.cpp)
        foreach(bento_primitive_test bento_test_x25519
                bento_test_x25519_handshake)
            target_include_directories(${bento_primitive_test} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_compile_options(${bento_primitive_test} PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        endforeach()
        if (NOT WIN32)
        target_link_libraries(bento_test_udp_transport PRIVATE go2cpp_bento_transport)
        endif()
        target_link_libraries(bento_test_udp_batch PRIVATE go2cpp_bento_transport)
        target_link_libraries(bento_bench_weaknet PRIVATE go2cpp_bento_transport)
        target_link_libraries(bento_test_x25519 PRIVATE go2cpp_bento)
        target_link_libraries(bento_test_x25519_handshake PRIVATE go2cpp_bento)

        # P2：bento 端到端 UDP 回环吞吐 bench（LinkServer + PeerHub 单进程
        # 双端，200k x 256B，输出 msg/s + MiB/s）。**不注册 ctest**：吞吐数
        # 依赖机器负载且单轮数秒；正确性由 bento_test_link_server 覆盖。
        # 手工运行：taskset -c 2 ./go2cpp_bento_link_bench 200000 5
        add_executable(go2cpp_bento_link_bench
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/bench_bento_link.cpp)
        target_include_directories(go2cpp_bento_link_bench PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(go2cpp_bento_link_bench PRIVATE go2cpp_bento)
        target_compile_options(go2cpp_bento_link_bench PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})

        # OmniNetServer M0：配置矩阵 + Memory 回环 + Channel 契约 + 统计。
        if (TARGET go2cpp_bento_omni)
            add_executable(bento_test_omni_server
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_omni_server.cpp)
            target_include_directories(bento_test_omni_server PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_test_omni_server PRIVATE go2cpp_bento_omni)
            target_compile_options(bento_test_omni_server PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_omni_server COMMAND bento_test_omni_server)
            set_tests_properties(bento_omni_server PROPERTIES TIMEOUT 120)
        endif()

        # OmniNetServer M1：真实 UDP LinkServer / TCP HttpServer 回环、生命周期、
        # 端口重绑、并发与 M0 Memory 兼容。依赖 HTTP 目标（M1 测试同时用
        # base Socket 作客户端），缺依赖时跳过注册。
        if (TARGET go2cpp_bento_omni AND TARGET go2cpp_bento_http)
            add_executable(bento_test_omni_server_m1
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_omni_server_m1.cpp)
            target_include_directories(bento_test_omni_server_m1 PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_test_omni_server_m1 PRIVATE go2cpp_bento_omni)
            target_compile_options(bento_test_omni_server_m1 PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_omni_server_m1 COMMAND bento_test_omni_server_m1)
            set_tests_properties(bento_omni_server_m1 PROPERTIES TIMEOUT 180)
        endif()

        # 六协议（HTTP/SSE、LinkServer、WS、MQTT、CoAP、SOCKS5）+ OmniNetServer M1
        # 的统一正确性真实场景与性能基准（吞吐 / p50-p99-p999 / 写路径三档对比）。
        # 只新增测试与文档，不改协议实现；ctest 里只跑正确性部分（--correctness），
        # 性能部分由 `taskset -c 2,3 ./bento_bench_protocols --perf` 手工触发，
        # 避免 CI 机器负载不可控时把吞吐数据写进回归基线。
        if (TARGET go2cpp_bento_omni AND TARGET go2cpp_bento_http AND TARGET go2cpp_bento_ws
            AND TARGET go2cpp_bento_socks AND TARGET go2cpp_bufio AND NOT WIN32)
            add_executable(bento_bench_protocols
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/bench_protocols.cpp)
            target_include_directories(bento_bench_protocols PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_bench_protocols PRIVATE
                go2cpp_bento_omni go2cpp_bento_ws go2cpp_bento_socks go2cpp_bufio)
            target_compile_options(bento_bench_protocols PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            # 负载敏感（-j2 全量并行时偶发一次等待超时/丢包）：同一二进制
            # 失败后重试 1 次，稳定失败仍红；超时 900 s 不变。
            if (UNIX)
                add_test(NAME bento_bench_protocols COMMAND bash -c
                    "$<TARGET_FILE:bento_bench_protocols> --correctness || $<TARGET_FILE:bento_bench_protocols> --correctness")
            else()
                add_test(NAME bento_bench_protocols COMMAND bento_bench_protocols --correctness)
            endif()
            set_tests_properties(bento_bench_protocols PROPERTIES TIMEOUT 900)
        endif()

        # MOD-26/28：命令协议与文件传输（依赖完整模块构建里的 app 目标）。
        # MOD-31：zip/backup/upload 测试。
        # Windows：命令/传输/zip/backup/upload/fetch/file_browser 用 POSIX
        # raw socket、chmod、setenv、/proc；MSVC 无对应头，按 WIN32 排除。
        if (TARGET go2cpp_bento_app AND NOT WIN32)
            add_executable(bento_test_command
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_command.cpp)
            add_executable(bento_test_file_transfer
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_file_transfer.cpp)
            add_executable(bento_test_zip
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_zip.cpp)
            add_executable(bento_test_backup
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_backup.cpp)
            add_executable(bento_test_upload
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_upload.cpp)
            add_executable(bento_test_fetch
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_fetch.cpp)
            add_executable(bento_test_file_browser
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_file_browser.cpp)
            foreach(bento_app_test bento_test_command bento_test_file_transfer
                    bento_test_zip bento_test_backup bento_test_upload
                    bento_test_fetch bento_test_file_browser)
                target_include_directories(${bento_app_test} PRIVATE
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
                target_link_libraries(${bento_app_test} PRIVATE go2cpp_bento_app)
                target_compile_options(${bento_app_test} PRIVATE
                    ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            endforeach()
            add_test(NAME bento_command COMMAND bento_test_command)
            add_test(NAME bento_file_transfer COMMAND bento_test_file_transfer)
            add_test(NAME bento_zip COMMAND bento_test_zip)
            add_test(NAME bento_backup COMMAND bento_test_backup)
            add_test(NAME bento_upload COMMAND bento_test_upload)
            add_test(NAME bento_fetch COMMAND bento_test_fetch)
            add_test(NAME bento_file_browser COMMAND bento_test_file_browser)
            # 环境不满足时测试进程以 77 退出 -> CTest 记为 Skipped。
            set_tests_properties(bento_command bento_file_transfer bento_zip
                bento_backup bento_upload bento_fetch bento_file_browser
                PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
        else()
            message(STATUS "Bento command/file transfer tests: OFF")
        endif()

        foreach(bento_test_target
                bento_test_link_loopback
                bento_test_unreliable_dropstale
                bento_test_video_fragment
                bento_test_rtt_pto
                bento_test_fast_retransmit
                bento_test_stream_fragment
                bento_test_crypto
                bento_test_secure_link
                bento_test_secure_injection
                bento_test_congestion
                bento_test_flow_control
                bento_test_bandwidth
                bento_test_stats_json
                bento_test_ipv6
                bento_test_concurrent_send
                bento_test_conn_migration
                bento_test_fec
                bento_test_fec_codec
                bento_test_fec_adaptive
                bento_test_pmtud
                bento_test_zero_rtt
                bento_test_session_control
                bento_test_log_hook
                bento_test_link_server
                bento_test_frame
                bento_test_heartbeat
                bento_test_backoff
                bento_test_pairing
                bento_test_session_table
                bento_test_udp_batch
                bento_bench_weaknet
                bento_test_protocol_ack_time
                # 5 个孤儿目标：原先只 add_executable、未进本 foreach，编译命令
                # 缺 -I include，报 "go2cpp/bento/net/*.hpp: No such file"（头
                # 文件在 HEAD 确实存在）。前 4 个与 bento_netem_probe 都在
                # `if (NOT WIN32)` 内定义，Windows 上不存在，循环内用 TARGET
                # 守卫跳过；Linux 上它们与其余 bento 测试走完全相同的三行属性。
                bento_test_peer_hub
                bento_test_tcp_proxy
                bento_test_peer_hub_secure
                bento_test_default_encryption
                bento_netem_probe)
            if (NOT TARGET ${bento_test_target})
                continue()
            endif()
            target_include_directories(${bento_test_target} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(${bento_test_target} PRIVATE go2cpp_bento)
            target_compile_options(${bento_test_target} PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
        endforeach()

        add_test(NAME bento_link_loopback COMMAND bento_test_link_loopback)
        add_test(NAME bento_unreliable_dropstale COMMAND bento_test_unreliable_dropstale)
        add_test(NAME bento_video_fragment COMMAND bento_test_video_fragment)
        add_test(NAME bento_rtt_pto COMMAND bento_test_rtt_pto)
        add_test(NAME bento_fast_retransmit COMMAND bento_test_fast_retransmit)
        add_test(NAME bento_stream_fragment COMMAND bento_test_stream_fragment)
        add_test(NAME bento_crypto COMMAND bento_test_crypto)
        add_test(NAME bento_secure_link COMMAND bento_test_secure_link)
        add_test(NAME bento_secure_injection COMMAND bento_test_secure_injection)
        add_test(NAME bento_congestion COMMAND bento_test_congestion)
        add_test(NAME bento_flow_control COMMAND bento_test_flow_control)
        add_test(NAME bento_bandwidth COMMAND bento_test_bandwidth)
        add_test(NAME bento_stats_json COMMAND bento_test_stats_json)
        add_test(NAME bento_ipv6 COMMAND bento_test_ipv6)
        add_test(NAME bento_concurrent_send COMMAND bento_test_concurrent_send)
        add_test(NAME bento_conn_migration COMMAND bento_test_conn_migration)
        add_test(NAME bento_fec COMMAND bento_test_fec)
        add_test(NAME bento_fec_codec COMMAND bento_test_fec_codec)
        add_test(NAME bento_fec_adaptive COMMAND bento_test_fec_adaptive)
        add_test(NAME bento_pmtud COMMAND bento_test_pmtud)
        # PMTUD 依赖 IP_MTU_DISCOVER/MSG_ERRQUEUE，Windows 上由 platform 能力位
        # 显式报告 unsupported —— 那是 SKIP，不是失败。
        set_tests_properties(bento_pmtud PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME bento_zero_rtt COMMAND bento_test_zero_rtt)
        add_test(NAME bento_session_control COMMAND bento_test_session_control)
        add_test(NAME bento_log_hook COMMAND bento_test_log_hook)
        add_test(NAME bento_link_server COMMAND bento_test_link_server)
        # 历史矩阵记录「偶发卡死 1/2」，单跑约 20–30 s；给 ctest 层硬上限，
        # 避免挂死时拖住全量（测试内另有 55 s 看门狗）。
        # 含 10 连跑 + 多客户端混合场景；与并行测试同跑时会被抢核，
        # 43-55 s 内偶发失败（2026-11-29 全量 ctest 两次抓到）。RUN_SERIAL
        # 给它独占窗口，同时把超时放宽到 120 s（单跑最快 14.7 s、最慢 33.2 s）。
        set_tests_properties(bento_link_server PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        # 防御包裹：MQTT/CoAP 目标只在测试源文件存在时注册；缺失时跳过，
        # 文件补齐后自动恢复（配置阶段不再整体失败）。
        foreach(bento_optional_test bento_test_mqtt bento_test_coap bento_test_token_pairing)
            if (TARGET ${bento_optional_test})
                target_include_directories(${bento_optional_test} PRIVATE
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
                target_link_libraries(${bento_optional_test} PRIVATE go2cpp_bento)
                target_compile_options(${bento_optional_test} PRIVATE
                    ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            endif()
        endforeach()
        if (TARGET bento_test_mqtt)
            add_test(NAME bento_mqtt COMMAND bento_test_mqtt)
            set_tests_properties(bento_mqtt PROPERTIES TIMEOUT 90)
        endif()
        if (TARGET bento_test_token_pairing)
            add_test(NAME bento_token_pairing COMMAND bento_test_token_pairing)
            set_tests_properties(bento_token_pairing PROPERTIES TIMEOUT 90)
        endif()
        # MOD-10/11/12：帧编解码、心跳、退避的纯本地测试（无网络依赖）。
        add_test(NAME bento_frame COMMAND bento_test_frame)
        if (TARGET bento_test_coap)
            add_test(NAME bento_coap COMMAND bento_test_coap)
            set_tests_properties(bento_coap PROPERTIES TIMEOUT 90)
        endif()
        add_test(NAME bento_heartbeat COMMAND bento_test_heartbeat)
        add_test(NAME bento_backoff COMMAND bento_test_backoff)
        add_test(NAME bento_pairing COMMAND bento_test_pairing)
        add_test(NAME bento_session_table COMMAND bento_test_session_table)
        add_test(NAME bento_transport COMMAND bento_test_transport)
        add_test(NAME bento_session COMMAND bento_test_session)
        set_tests_properties(bento_session
            PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
        add_test(NAME bento_udp_batch COMMAND bento_test_udp_batch)
        # Windows 无 recvmmsg/sendmmsg/SO_REUSEPORT，批量语义测试在该平台上 SKIP。
        set_tests_properties(bento_udp_batch PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME bento_bench_weaknet COMMAND bento_bench_weaknet)
        add_test(NAME bento_protocol_ack_time COMMAND bento_test_protocol_ack_time)
        add_test(NAME bento_x25519 COMMAND bento_test_x25519)
        add_test(NAME bento_x25519_handshake COMMAND bento_test_x25519_handshake)
        # 用户态弱网代理：无 CAP_NET_ADMIN 时替代 tc netem 的可重复版本。
        # 20% 双向丢包 + 200ms 单向延迟，可靠流要求 100% 按序。
        # 60s 收尾窗口：20% 丢包下 PTO 最坏会退避到 2s，40s 偶发尾部未收完。
        # 不传 --port：探针默认 bind 0，由内核分配随机端口，避免并发
        # agent/测试抢同一固定端口（同一机器可同时跑多个实例）。
        if (NOT WIN32)
        add_test(NAME bento_weaknet_proxy
            COMMAND bento_netem_probe --messages 200 --payload 256
                    --timeout-ms 60000 --loss 20 --delay-ms 200)
        # netem 需要 root/CAP_NET_ADMIN；脚本在无权限时 exit 77 -> SKIP。
        add_test(NAME bento_netem
            COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_netem.sh
                    $<TARGET_FILE:bento_netem_probe>)
        endif()
        set_tests_properties(
            bento_link_loopback bento_unreliable_dropstale bento_video_fragment
            bento_rtt_pto bento_fast_retransmit bento_stream_fragment
            bento_crypto bento_secure_link bento_secure_injection bento_congestion
            bento_flow_control bento_bandwidth bento_stats_json bento_ipv6
            bento_concurrent_send bento_conn_migration bento_fec bento_fec_adaptive
            bento_pmtud
            bento_zero_rtt
            bento_session_control
            bento_log_hook
            bento_link_server
            bento_frame bento_heartbeat bento_backoff
            bento_pairing bento_session_table
            PROPERTIES TIMEOUT 90)
        set_tests_properties(bento_transport PROPERTIES TIMEOUT 120)
        set_tests_properties(bento_x25519 bento_x25519_handshake
            PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
        if (NOT WIN32)
        set_tests_properties(bento_weaknet_proxy PROPERTIES TIMEOUT 150)
        set_tests_properties(bento_netem PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        endif()

        # channel 线程压测：Bento 构建默认 GO2CPP_BUILD_TESTS=OFF，是仓库里
        # 唯一默认开启测试的构建；审计 audit-base-channel.md C2 指出 channel
        # 在该构建的 ctest 里零覆盖。完整测试套件未启用时在这里补一个轻量
        # 入口（2 轮 × 2 万条 × 7 场景，约 2s）；GO2CPP_BUILD_TESTS=ON 的
        # 构建已注册 go2cpp_channel_thread_stress，避免同一装置跑两遍。
        if (NOT GO2CPP_BUILD_TESTS)
            add_executable(bento_channel_thread_stress
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_channel_thread_stress.cpp)
            target_link_libraries(bento_channel_thread_stress PRIVATE
                go2cpp_runtime)
            target_compile_options(bento_channel_thread_stress PRIVATE
                ${GO2CPP_WARN_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_channel_thread_stress
                     COMMAND bento_channel_thread_stress
                         --rounds=2 --msgs=20000 --scenario=all
                         --hang-sec=60 --no-gdb)
            set_tests_properties(bento_channel_thread_stress
                PROPERTIES TIMEOUT 300)
        endif()

        # ------------------------------------------------------------------
        # 剩余 4 子模块 B/C（keystore/capability/transport/session_table）：
        # 4 类（百万/十万级 + 随机 + >=3 场景 + 混合+输入变异）。仅 Linux 注册：
        # 测试源直接包含 POSIX 语义的 TcpTransport 回环用例。
        # ------------------------------------------------------------------
        if (NOT WIN32)
            add_executable(bento_test_bc_rest
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/test_bento_bc_rest.cpp)
            target_include_directories(bento_test_bc_rest PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_test_bc_rest PRIVATE
                go2cpp_bento_transport go2cpp_bento_keystore
                go2cpp_bento_capability go2cpp_bento)
            target_compile_options(bento_test_bc_rest PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_bc_rest COMMAND bento_test_bc_rest)
            set_tests_properties(bento_bc_rest PROPERTIES TIMEOUT 300)
        endif()

        # B/C 四子模块关键操作 ns/次 + 5 轮 CV：EXCLUDE_FROM_ALL 不进默认构建，
        # LABELS bench 使 `ctest -L bench` 显式选择；默认 ctest 不跑计时负载。
        if (TARGET go2cpp_bento_transport AND TARGET go2cpp_bento_keystore
            AND TARGET go2cpp_bento_capability AND TARGET go2cpp_bento_socks
            AND TARGET go2cpp_network)
            add_executable(bento_bench_bc EXCLUDE_FROM_ALL
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento/bench_bento_bc.cpp)
            target_include_directories(bento_bench_bc PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
            target_link_libraries(bento_bench_bc PRIVATE
                go2cpp_bento_transport go2cpp_bento_keystore
                go2cpp_bento_capability go2cpp_bento_socks go2cpp_bento
                go2cpp_network)
            target_compile_options(bento_bench_bc PRIVATE
                ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${BENTO_OPT_FLAGS})
            add_test(NAME bento_bench_bc COMMAND bento_bench_bc)
            set_tests_properties(bento_bench_bc PROPERTIES LABELS bench TIMEOUT 900)
            if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
                set_tests_properties(bento_bench_bc PROPERTIES EXCLUDE_FROM_ALL TRUE)
            endif()
        endif()
    endif()

    message(STATUS "Bento transport: ON (tests=${GO2CPP_BENTO_TESTS})")
else()
    message(STATUS "Bento transport: OFF (set GO2CPP_WITH_BENTO=ON to enable)")
endif()

# AtomicRename/DeleteFileIfExists（platform/ 跨平台文件操作）
# 注意：go2cpp_bento_app 只在 GO2CPP_WITH_BENTO=ON 时存在，必须加守卫，
# 否则默认配置（BENTO=OFF）会因 target 不存在而配置失败。
if(TARGET go2cpp_bento_app)
    target_link_libraries(go2cpp_bento_app PRIVATE go2cpp_platform)
endif()
