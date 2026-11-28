# ---------------------------------------------------------------------------
# P2P 公网穿透模块（STUN / ICE 简化 / UDP 打洞 / 简化 TURN / TCP 同时打开）
#
# 零外部依赖：只使用 libc、pthread 与 Linux socket API；不链接
# go2cpp_runtime，因此既能被主运行时使用，也能被独立工具/测试直接链接，
# 且不受 hook 的 syscall 拦截影响。
#
# 默认 ON：模块体量小、无外部依赖；关闭方式 -DGO2CPP_WITH_P2P=OFF。
# 测试由独立开关 GO2CPP_P2P_TESTS 控制（默认 ON），不依赖
# GO2CPP_BUILD_TESTS，因此可以只构建 P2P 与其测试：
#   cmake -S . -B build-p2p -DGO2CPP_WITH_P2P=ON -DGO2CPP_P2P_TESTS=ON
#
# 文档：docs/modules/p2p-nat-traversal.md
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_P2P "Build the P2P NAT traversal module" ON)
option(GO2CPP_P2P_TESTS "Build P2P tests (STUN/ICE/hole punching/relay)" ON)

if (GO2CPP_WITH_P2P)
    add_library(go2cpp_p2p
        # 基础类型与传输抽象
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/endpoint.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/random.cpp
        # STUN（RFC 5389 子集 + RFC 3489 NAT 类型检测 + 自写 echo 服务器）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/stun_message.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/stun_client.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/stun_server.cpp
        # ICE 候选与信令
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/candidate.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/signaling.cpp
        # 候选对（pair）状态与热切换（连接迁移）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/ice_pair.cpp
        # 简化 TURN（自定义中继协议 + Allocation/Send/Data 数据面）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/relay_protocol.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/turn_server.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/turn_client.cpp
        # 标准 TURN（RFC 5766 Allocate/Refresh + long-term credential + 最小数据面）
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/turn_rfc.cpp
        # 通道（打洞 + ICE 检查 + 中继降级 + 数据面）与 TCP 同时打开
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/p2p_channel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p/tcp_punch.cpp)

    target_include_directories(go2cpp_p2p
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        PRIVATE
            # relay_protocol.hpp 是内部头，不对外导出。
            ${CMAKE_CURRENT_SOURCE_DIR}/src/p2p)
    target_compile_features(go2cpp_p2p PUBLIC cxx_std_17)
    # 零警告是验收条件：本模块独立编译，-Werror 把回归挡在构建期。
    target_compile_options(go2cpp_p2p PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    # platform 提供 LastSocketErrorCode / LastErrorMessage（turn_server 的错误域）；
    # hash 提供 MD5（标准 TURN 的 long-term credential key 派生），仍是零外部依赖。
    # 用 if (TARGET ...) 兼容「只构建 P2P 子集、未 include hash 模块」的场景
    # （正常 CMakeLists 顺序里 Go2CppModules.cmake 先于 Go2CppP2P.cmake）。
    if (TARGET go2cpp_hash)
        target_link_libraries(go2cpp_p2p
            PUBLIC Threads::Threads go2cpp_platform
            PRIVATE go2cpp_hash)
    else()
        target_link_libraries(go2cpp_p2p PUBLIC Threads::Threads go2cpp_platform)
    endif()
    set_target_properties(go2cpp_p2p PROPERTIES
        EXPORT_NAME p2p
        POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::p2p ALIAS go2cpp_p2p)
    # 纳入统一的安装/导出集合（Go2CppInstall.cmake 只导出该列表）。
    list(APPEND GO2CPP_MODULE_TARGETS go2cpp_p2p)

    if (GO2CPP_P2P_TESTS)
        enable_testing()
        add_executable(p2p_test_stun
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_stun.cpp)
        add_executable(p2p_test_p2p
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_p2p.cpp)
        add_executable(p2p_test_tcp_punch
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_tcp_punch.cpp)
        add_executable(p2p_test_p2p_interprocess
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_p2p_interprocess.cpp)
        add_executable(p2p_test_peer_validation
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_p2p_peer_validation.cpp)
        add_executable(p2p_test_ice_switchover
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_ice_switchover.cpp)
        # 中继 allocation 续租：服务端 lifetime 压到 1s，验证跨过 2 个 lifetime
        # 后数据面仍然可用（不续租会静默断流，见 tests/p2p/test_relay_refresh.cpp）。
        add_executable(p2p_test_relay_refresh
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_relay_refresh.cpp)
        # 标准 TURN（RFC 5766）Allocate/Refresh 路径：401/437/442、续期与释放、
        # relay socket 真实收发。与 G2TR 的 p2p_test_relay_refresh 互不影响。
        add_executable(p2p_test_turn_allocate
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_turn_allocate.cpp)
        # 第二轮：CreatePermission 权限过滤、ChannelBind/ChannelData、438 nonce。
        add_executable(p2p_test_turn_permission
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_turn_permission.cpp)
        # T3 p2p supplement: direct-call coverage for public getters/accessors.
        add_executable(p2p_test_public_api_surface
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_public_api_surface.cpp)
        # RelayServer::Stop 响应回归：空闲/1/101 个 allocation 下 Stop <= 2s。
        # 101 个 allocation 覆盖 MinGW select 回退的 FD_SETSIZE(64) 越界写点。
        add_executable(p2p_test_relay_stop
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_relay_stop.cpp)
        # T3 B 阶段：1e6 编解码 / 1e5 随机畸形报文 / 多场景 / 混合+断连。
        add_executable(p2p_test_turn_rfc_stress
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_turn_rfc_stress.cpp)
        # T3 B 阶段：公网 coturn 互操作；未设置 GO2CPP_TURN_HOST/PORT 时返回 77 SKIP。
        add_executable(p2p_test_turn_public
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_turn_public.cpp)
        # T3 B 阶段 ICE/打洞四类：1e6 候选配对 + 1e5 随机 + 3 NAT 场景 + 混合。
        add_executable(p2p_test_ice_punch_four_class
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/test_ice_punch_four_class.cpp)
        foreach(p2p_test IN ITEMS
                p2p_test_stun p2p_test_p2p p2p_test_tcp_punch
                p2p_test_p2p_interprocess p2p_test_peer_validation
                p2p_test_ice_switchover p2p_test_relay_refresh
                p2p_test_turn_allocate p2p_test_turn_permission
                p2p_test_public_api_surface p2p_test_relay_stop
                p2p_test_turn_rfc_stress p2p_test_turn_public
                p2p_test_ice_punch_four_class)
            target_link_libraries(${p2p_test} PRIVATE go2cpp_p2p)
            target_include_directories(${p2p_test} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p)
            target_compile_options(${p2p_test} PRIVATE
                ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
            add_test(NAME ${p2p_test} COMMAND ${p2p_test})
            # 测试含 3~5s 的连接超时与压测；慢机器留足余量。
            # 77 = 显式 SKIP（test_p2p_interprocess 在 Windows 上是 fork 依赖）。
            set_tests_properties(${p2p_test} PROPERTIES TIMEOUT 300
                                 SKIP_RETURN_CODE 77)
        endforeach()

        # 基准只构建、不注册 ctest：数据随机器负载变化，且中继吞吐需要
        # 限速发送（避免打满 rmem_max 后被内核丢包），不适合当回归。
        add_executable(p2p_bench
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/bench_p2p.cpp)
        target_link_libraries(p2p_bench PRIVATE go2cpp_p2p)
        target_compile_options(p2p_bench PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

        # B4：中继 5000 包吞吐/RTT 基准（Loopback，256B/1KB 两档，n=3）。
        # 只构建、不注册 ctest：数字随机器负载变化，且中继需限速发送。
        add_executable(go2cpp_bench_p2p_relay
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/bench_p2p_relay.cpp)
        target_link_libraries(go2cpp_bench_p2p_relay PRIVATE go2cpp_p2p)
        target_compile_options(go2cpp_bench_p2p_relay PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

        # T3 C 阶段：TurnServer/TurnClient 中继吞吐 vs 直连 UDP（5 轮 CV）。
        add_executable(go2cpp_bench_turn_rfc
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/bench_turn_rfc.cpp)
        target_link_libraries(go2cpp_bench_turn_rfc PRIVATE go2cpp_p2p)
        target_compile_options(go2cpp_bench_turn_rfc PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

        # 每包固定税压测（1e7 包，真实 UDP 回环）：仅构建，不进 ctest。
        add_executable(p2p_bench_fixed_tax
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/bench_p2p_fixed_tax.cpp)
        target_link_libraries(p2p_bench_fixed_tax PRIVATE go2cpp_p2p)
        target_compile_options(p2p_bench_fixed_tax PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

        # 每包用户态开销微基准（内存 transport，无内核 syscall）。
        add_executable(p2p_bench_memory
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p/bench_p2p_memory.cpp)
        target_link_libraries(p2p_bench_memory PRIVATE go2cpp_p2p)
        target_compile_options(p2p_bench_memory PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()

    message(STATUS "P2P NAT traversal: ON (tests=${GO2CPP_P2P_TESTS})")
else()
    message(STATUS "P2P NAT traversal: OFF")
endif()
