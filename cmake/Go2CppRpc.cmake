# ---------------------------------------------------------------------------
# RPC 框架（include/go2cpp/rpc/，Go 风格 服务注册/调用/流式）
#
# 目标：
#   - 协议：frame::FrameCodec（magic/version/CRC + 半包重组）+ Reflect 序列化；
#   - 服务注册：ServiceRegistry（完整方法名 -> 类型擦除的方法绑定）；
#   - 调用：Client::Call（同步）/ AsyncCall（异步+取消）/ ClientStream（流式）；
#   - 传输：TCP（Linux/POSIX 与 Windows Winsock 共用一份实现，见
#     src/rpc/transport.cpp 的句柄/错误域约定），WebSocket 适配器见
#     websocket_transport.hpp。
#
# 默认 ON：只新增一个静态库与若干测试目标，不改变既有目标。需要关闭时：
#   -DGO2CPP_WITH_RPC=OFF
# 测试由 GO2CPP_BUILD_TESTS + GO2CPP_RPC_TESTS 双开关控制（后者默认 ON）。
#
# Windows：本模块的传输层已完整迁移到 platform 层（CreateSocket / CloseSocket /
# WaitSocket / WsaToErrno），**不再需要** 在根 CMakeLists.txt 里按 MSVC 关闭。
# 但 socket 符号来自 ws2_32，根 CMakeLists.txt 已用目录级 link_libraries 提供；
# 若将来本文件被单独 include，Windows 分支会显式补一次（幂等）。
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_RPC "Build the RPC framework (go2cpp::rpc)" ON)

if (NOT GO2CPP_WITH_RPC)
    return()
endif()

if (NOT TARGET go2cpp_frame OR NOT TARGET go2cpp_reflect OR NOT TARGET go2cpp_log
        OR NOT TARGET go2cpp_platform)
    message(FATAL_ERROR
        "GO2CPP_WITH_RPC 需要 go2cpp_frame、go2cpp_reflect、go2cpp_log 与 "
        "go2cpp_platform 目标（分别由 cmake/Go2CppFrame.cmake、"
        "cmake/Go2CppReflect.cmake 与 cmake/Go2CppModules.cmake 定义）。")
endif()

find_package(Threads REQUIRED)

add_library(go2cpp_rpc STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rpc/status.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rpc/registry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rpc/protocol.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rpc/transport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rpc/server.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/rpc/client.cpp)
add_library(go2cpp::rpc ALIAS go2cpp_rpc)
target_include_directories(go2cpp_rpc
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(go2cpp_rpc PUBLIC cxx_std_17)
# 新增目标按零警告维护：模块内全部代码都在本次变更范围内。
target_compile_options(go2cpp_rpc PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
# MSVC 的**传统**预处理器（/std:c++17 下的默认行为）把一个宏的 __VA_ARGS__ 传给
# 另一个可变参数宏时**不拆分参数**，GO2CPP_RPC_SERVICE(S, A, B, C) 会展开成
#   Method<&S::A, B, C>("A, B, C")   → C2065 / C2672（实测 cl 19.44 + cl /P）
# 而 GO2CPP_RPC_SERVICE 是**公开注册宏**，用户在自己的 TU 里展开它，所以
# /Zc:preprocessor 必须 PUBLIC 传播：只给库加会「lib 编得过、用户代码编不过」。
# 已验证：同一 probe 在 /Zc:preprocessor 下展开为 4 个独立的 Method<&S::X>("X")。
if (MSVC)
    target_compile_options(go2cpp_rpc PUBLIC /Zc:preprocessor)
endif()
set_target_properties(go2cpp_rpc PROPERTIES POSITION_INDEPENDENT_CODE ON)
# 编解码失败、handler 异常、连接断开走统一日志；log 不反向依赖 rpc，无环。
# go2cpp_platform：LastSocketErrorCode / WsaToErrno / IsWouldBlock 的实现所在
# （src/platform/last_error.cpp）——rpc 的错误域归一只在 platform 层做一次，
# 不重复实现一套 Winsock→errno 映射。platform 不反向依赖 frame/reflect/rpc，无环。
target_link_libraries(go2cpp_rpc PUBLIC go2cpp_frame go2cpp_reflect go2cpp_log
    go2cpp_platform Threads::Threads)
# Windows 的 WSAStartup / getaddrinfo / send / recv 在 ws2_32；根 CMakeLists.txt
# 已有目录级 link_libraries(ws2_32 iphlpapi)，这里再显式补一次保证本模块可单独
# 被 include（重复链接同一个导入库无副作用）。
if (WIN32)
    target_link_libraries(go2cpp_rpc PUBLIC ws2_32)
endif()

option(GO2CPP_RPC_TESTS "Build RPC framework tests" ON)

if (GO2CPP_BUILD_TESTS AND GO2CPP_RPC_TESTS)
    enable_testing()
    set(GO2CPP_RPC_TEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tests/rpc)

    # 测试目标 -> 源文件（全部共用 tests/rpc/rpc_test_support.hpp）。
    add_executable(go2cpp_rpc_protocol_test
        ${GO2CPP_RPC_TEST_DIR}/test_rpc_protocol.cpp)
    add_executable(go2cpp_rpc_test
        ${GO2CPP_RPC_TEST_DIR}/test_rpc.cpp)
    add_executable(go2cpp_rpc_stream_test
        ${GO2CPP_RPC_TEST_DIR}/test_rpc_stream.cpp)
    # 跨平台一致性测试：字节级编码 / 错误码映射 / 半包重组。
    # **Linux 与 Windows 都必须构建并通过**：它是 rpc 传输层跨平台唯一的门禁。
    add_executable(go2cpp_rpc_cross_test
        ${GO2CPP_RPC_TEST_DIR}/test_rpc_cross.cpp)
    foreach(rpc_test
            go2cpp_rpc_protocol_test
            go2cpp_rpc_test
            go2cpp_rpc_stream_test
            go2cpp_rpc_cross_test)
        target_include_directories(${rpc_test} PRIVATE ${GO2CPP_RPC_TEST_DIR})
        target_link_libraries(${rpc_test} PRIVATE go2cpp_rpc)
        target_compile_options(${rpc_test} PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    endforeach()

    add_test(NAME go2cpp_rpc_protocol_test COMMAND go2cpp_rpc_protocol_test)
    add_test(NAME go2cpp_rpc_test COMMAND go2cpp_rpc_test)
    add_test(NAME go2cpp_rpc_stream_test COMMAND go2cpp_rpc_stream_test)
    add_test(NAME go2cpp_rpc_cross_test COMMAND go2cpp_rpc_cross_test)
    set_tests_properties(go2cpp_rpc_protocol_test PROPERTIES TIMEOUT 600)
    # 端到端含 1e6 次同步调用 + 1e5 次并发调用：给足时间，不用缩小规模掩盖性能。
    set_tests_properties(go2cpp_rpc_test PROPERTIES TIMEOUT 1800)
    set_tests_properties(go2cpp_rpc_stream_test PROPERTIES TIMEOUT 900)
    # 跨平台测试含两次真实连接/超时用例（每次 ≤ 数秒），300 秒足够且能抓死锁。
    set_tests_properties(go2cpp_rpc_cross_test PROPERTIES TIMEOUT 300)

    # 性能基准（延迟分布/协议层 1e7/网络与序列化下限/前-后对比）。
    add_executable(go2cpp_rpc_bench ${GO2CPP_RPC_TEST_DIR}/bench_rpc.cpp)
    target_include_directories(go2cpp_rpc_bench PRIVATE ${GO2CPP_RPC_TEST_DIR})
    target_link_libraries(go2cpp_rpc_bench PRIVATE go2cpp_rpc)
    target_compile_options(go2cpp_rpc_bench PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})

    # WebSocket 适配器端到端（只在 network 目标存在时构建；不拉入额外默认依赖）。
    # 该测试用 AF_UNIX socketpair 造传输对，Windows 无 socketpair，故只在非 Windows
    # 构建；WebSocketTransport 本身仍参与 Windows 编译（头文件随 go2cpp_rpc 检查）。
    if (TARGET go2cpp_network AND NOT WIN32)
        add_executable(go2cpp_rpc_websocket_test
            ${GO2CPP_RPC_TEST_DIR}/test_rpc_websocket.cpp)
        target_include_directories(go2cpp_rpc_websocket_test PRIVATE ${GO2CPP_RPC_TEST_DIR})
        target_link_libraries(go2cpp_rpc_websocket_test PRIVATE
            go2cpp_rpc go2cpp_network)
        # wss E2E 测试在进程内起 TLS 服务端（自签证书 + SSL_accept），
        # 需要直接调用 OpenSSL；GO2CPP_WITH_TLS=OFF 时只编译占位用例。
        if (GO2CPP_WITH_TLS)
            target_link_libraries(go2cpp_rpc_websocket_test PRIVATE
                OpenSSL::SSL OpenSSL::Crypto)
            target_compile_definitions(go2cpp_rpc_websocket_test PRIVATE
                GO2CPP_WITH_TLS=1)
        else()
            target_compile_definitions(go2cpp_rpc_websocket_test PRIVATE
                GO2CPP_WITH_TLS=0)
        endif()
        target_compile_options(go2cpp_rpc_websocket_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
        add_test(NAME go2cpp_rpc_websocket_test COMMAND go2cpp_rpc_websocket_test)
        set_tests_properties(go2cpp_rpc_websocket_test PROPERTIES TIMEOUT 300)
    endif()
endif()
