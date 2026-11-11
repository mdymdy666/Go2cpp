# ---------------------------------------------------------------------------
# App Framework（应用层流表框架）
#
# 设计参考 HTTP/2 RFC 7540 的流表 + 游戏资源分发：
#   - 9B 帧头（length/type/flags/R+stream_id），HEADERS/DATA/RST/GOAWAY/
#     PRIORITY/WINDOW_UPDATE/PING/SETTINGS；
#   - 流状态机、连接/流两级窗口、依赖树 + 权重 WFQ 调度；
#   - 资源分块 + SHA-256/CRC-32 校验 + 断点续传；
#   - KV 流（小表单帧 / 大表流式 / 每键一流）。
#
# 默认 OFF，打开方式：
#   cmake -S . -B build-app -DGO2CPP_WITH_APP=ON
# 测试由 GO2CPP_APP_TESTS 独立控制（默认 ON）：
#   cmake -DGO2CPP_WITH_APP=ON -DGO2CPP_APP_TESTS=OFF
# ---------------------------------------------------------------------------
# 本文件被重复 include 会重复 add_executable / add_test（CMake 报
# "already exists"）。GLOBAL 守卫让第二次 include 整体空操作，配置幂等。
include_guard(GLOBAL)

option(GO2CPP_WITH_APP "Build the application-layer stream framework (app/)" OFF)

include(GNUInstallDirs)
find_package(Threads REQUIRED)

if (GO2CPP_WITH_APP)
    if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(APP_OPT_FLAGS ${GO2CPP_OPT_FLAGS})
    else()
        set(APP_OPT_FLAGS)
    endif()

    set(GO2CPP_APP_CORE_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/kv.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/stream_table.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/resource.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/kv_stream.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/gateway.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/app/realtime_room.cpp)

    add_library(go2cpp_app STATIC ${GO2CPP_APP_CORE_SOURCES})

    target_include_directories(go2cpp_app
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_app PUBLIC cxx_std_17)
    target_compile_options(go2cpp_app PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
    # 连接/流异常与 gateway 转发失败需要统一日志；standalone 构建没有 log 目标时
    # 把日志实现并入本目标（与下方 go2cpp_hash 的 fallback 同一模式）。
    if (TARGET go2cpp_log)
        target_link_libraries(go2cpp_app PUBLIC Threads::Threads go2cpp_log)
    else()
        target_link_libraries(go2cpp_app PUBLIC Threads::Threads)
        target_sources(go2cpp_app PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/logging/log.cpp)
    endif()
    set_target_properties(go2cpp_app PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::app ALIAS go2cpp_app)

    # gateway / realtime_room 依赖 network 的 Socket/HttpServer。
    if (TARGET go2cpp_network)
        target_link_libraries(go2cpp_app PUBLIC go2cpp_network)
    endif()

    # 校验和复用仓库的 hash 模块；standalone 构建时把两个实现并入本目标。
    if (TARGET go2cpp_hash)
        target_link_libraries(go2cpp_app PUBLIC go2cpp_hash)
    else()
        target_sources(go2cpp_app PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/hash/crc32.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/hash/sha256.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/hash/hash.cpp)
    endif()

    # ---- 与 Bento 对接：20B 通用帧桥 + Link（UDP 可靠+不可靠）适配 ----
    # 只有 Bento 目标存在时才编译；核心库保持零 Bento 依赖。
    if (TARGET go2cpp_bento)
        target_sources(go2cpp_app PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/bento_bridge.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/bento_link_transport.cpp)
        target_link_libraries(go2cpp_app PUBLIC go2cpp_bento)
        target_compile_definitions(go2cpp_app PUBLIC GO2CPP_APP_HAS_BENTO=1)
    else()
        message(STATUS "app: Bento bridge/Link transport OFF (go2cpp_bento not built)")
    endif()

    # ---- 与 HttpServer（TCP）对接：帧批隧道 ----
    if (TARGET go2cpp_bento_http AND TARGET go2cpp_network)
        target_sources(go2cpp_app PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/app/http_tunnel.cpp)
        target_link_libraries(go2cpp_app PUBLIC go2cpp_bento_http)
        target_compile_definitions(go2cpp_app PUBLIC GO2CPP_APP_HAS_HTTP=1)
    else()
        message(STATUS "app: HTTP tunnel OFF (go2cpp_bento_http not built)")
    endif()
endif()

# ---------------------------------------------------------------------------
# 测试
# ---------------------------------------------------------------------------
option(GO2CPP_APP_TESTS "Build app framework tests" ON)

# Windows 上 app 测试源码直接 include <unistd.h>/<arpa/inet.h>/<sys/socket.h>，
# 整块跳过（app 库本身仍编，只是不建测试）。
if (GO2CPP_WITH_APP AND GO2CPP_APP_TESTS AND NOT WIN32)
    enable_testing()
    set(GO2CPP_APP_TEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tests/app)

    set(GO2CPP_APP_TESTS_CORE
        app_test_frame
        app_test_stream_table
        app_test_resource
        app_test_kv
        app_test_connection
        app_test_load
        app_test_realtime_resume)

    foreach(app_test ${GO2CPP_APP_TESTS_CORE})
        add_executable(${app_test} ${GO2CPP_APP_TEST_DIR}/${app_test}.cpp)
        target_include_directories(${app_test} PRIVATE ${GO2CPP_APP_TEST_DIR})
        target_link_libraries(${app_test} PRIVATE go2cpp_app)
        target_compile_options(${app_test} PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
    endforeach()

    add_test(NAME app_frame COMMAND app_test_frame)
    add_test(NAME app_stream_table COMMAND app_test_stream_table)
    add_test(NAME app_resource COMMAND app_test_resource)
    add_test(NAME app_kv COMMAND app_test_kv)
    add_test(NAME app_connection COMMAND app_test_connection)
    add_test(NAME app_load COMMAND app_test_load)
    add_test(NAME app_realtime_resume COMMAND app_test_realtime_resume)

    # gateway：独立编译单元（tests/app/test_gateway.cpp），不并入上面的
    # CORE 列表。此前手工注册时 CMake 报过 "already exists"，根因是同一
    # target / test 名被注册两次（CORE 循环 + 单独 add_executable，或重复
    # include 本文件）。这里先判 TARGET 再注册，二次配置保持幂等。
    if (NOT TARGET app_test_gateway)
add_executable(app_test_gateway
            ${GO2CPP_APP_TEST_DIR}/test_gateway.cpp)
        target_include_directories(app_test_gateway PRIVATE
            ${GO2CPP_APP_TEST_DIR})
        target_link_libraries(app_test_gateway PRIVATE go2cpp_app)
        target_compile_options(app_test_gateway PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
    endif()
    # `app_gateway` 是 test 名，不是 add_library/add_executable 的产物；
    # `if (NOT TARGET app_gateway)` 恒为真（TARGET 谓词只认 target），
    # 起不到去重作用。改用显式哨兵变量，保证 add_test 只注册一次。
    if (NOT GO2CPP_APP_GATEWAY_TEST_REGISTERED)
        add_test(NAME app_gateway COMMAND app_test_gateway)
        set_tests_properties(app_gateway PROPERTIES TIMEOUT 300)
        set(GO2CPP_APP_GATEWAY_TEST_REGISTERED TRUE)
    endif()

    set_tests_properties(app_frame app_stream_table app_resource app_kv
        app_connection app_realtime_resume PROPERTIES TIMEOUT 180)
    # 1 GiB 资源 + 1000 并发流的负载用例：给足时间，不掩盖真实性能。
    set_tests_properties(app_load PROPERTIES TIMEOUT 900)

    # realtime_room 测试此前只由 tests/app/build_and_run_realtime.sh
    # 独立编译：脚本不定义 go2cpp_app 的 GO2CPP_APP_HAS_* 宏，与 CMake
    # 产物可能行为不一致。纳入统一构建后脚本只作快速单文件入口。
    if (NOT TARGET app_test_realtime_room)
        add_executable(app_test_realtime_room
            ${GO2CPP_APP_TEST_DIR}/test_realtime_room.cpp)
        target_include_directories(app_test_realtime_room PRIVATE
            ${GO2CPP_APP_TEST_DIR})
        target_link_libraries(app_test_realtime_room PRIVATE go2cpp_app)
        target_compile_options(app_test_realtime_room PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
    endif()
    if (NOT GO2CPP_APP_REALTIME_ROOM_TEST_REGISTERED)
        add_test(NAME app_realtime_room COMMAND app_test_realtime_room)
        set_tests_properties(app_realtime_room PROPERTIES TIMEOUT 300)
        set(GO2CPP_APP_REALTIME_ROOM_TEST_REGISTERED TRUE)
    endif()

    # Bento 帧桥 + Link 真实 UDP 回环。
    if (TARGET go2cpp_bento)
        add_executable(app_test_bento
            ${GO2CPP_APP_TEST_DIR}/app_test_bento.cpp)
        target_include_directories(app_test_bento PRIVATE
            ${GO2CPP_APP_TEST_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests/bento)
        target_link_libraries(app_test_bento PRIVATE go2cpp_app go2cpp_bento)
        target_compile_options(app_test_bento PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
        add_test(NAME app_bento COMMAND app_test_bento)
        set_tests_properties(app_bento PROPERTIES TIMEOUT 300)
    endif()

    # HttpServer（真实 TCP）帧隧道。
    if (TARGET go2cpp_bento_http)
        add_executable(app_test_http
            ${GO2CPP_APP_TEST_DIR}/app_test_http.cpp)
        target_include_directories(app_test_http PRIVATE ${GO2CPP_APP_TEST_DIR})
        target_link_libraries(app_test_http PRIVATE
            go2cpp_app go2cpp_bento_http go2cpp_network)
        target_compile_options(app_test_http PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
        add_test(NAME app_http COMMAND app_test_http)
        set_tests_properties(app_http PROPERTIES TIMEOUT 300)
    endif()
endif()

# ---------------------------------------------------------------------------
# 示例：应用层流表（stream_demo，ResourceTransfer + KvStream）。
#
# 顶层 CMakeLists 在 include 本文件**之前**就 add_subdirectory(user/app)，
# 因此 user/app/CMakeLists.txt 里还看不到 go2cpp_app 目标。示例需要链接
# 静态库 go2cpp_app（及其 hash/Bento 依赖），只能在这里注册：
#   cmake --build .build-bento-wsl --target go2cpp_stream_demo
# ---------------------------------------------------------------------------
if (GO2CPP_WITH_APP AND GO2CPP_BUILD_EXAMPLES AND EXISTS
        ${CMAKE_CURRENT_SOURCE_DIR}/user/modules/app/stream_demo/main.cpp)
    add_executable(go2cpp_stream_demo
        ${CMAKE_CURRENT_SOURCE_DIR}/user/modules/app/stream_demo/main.cpp)
    target_link_libraries(go2cpp_stream_demo PRIVATE go2cpp_app)
    target_compile_options(go2cpp_stream_demo PRIVATE
        ${GO2CPP_WARN_FLAGS})
    # 与其他 user/app 示例保持同一输出位置，README 里的路径统一为
    # .build-bento-wsl/user/app/go2cpp_stream_demo。
    set_target_properties(go2cpp_stream_demo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/user/app)
elseif (GO2CPP_WITH_APP AND GO2CPP_BUILD_EXAMPLES)
    message(STATUS "user/app: stream_demo 跳过（源文件不存在）")
endif()

# ---------------------------------------------------------------------------
# Bit-level frame codec round trips + bento_bridge status mapping.
# Unlike the older app tests this file uses only standard C++ headers, so it is
# registered on Windows too; its `_WIN32` branch asserts the protocol-code ABI.
if (GO2CPP_WITH_APP AND GO2CPP_APP_TESTS AND NOT TARGET app_test_frame_bits)
    add_executable(app_test_frame_bits
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/app/app_test_frame_bits.cpp)
    target_include_directories(app_test_frame_bits PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/app)
    target_link_libraries(app_test_frame_bits PRIVATE go2cpp_app)
    target_compile_options(app_test_frame_bits PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
    add_test(NAME app_frame_bits COMMAND app_test_frame_bits)
    set_tests_properties(app_frame_bits PROPERTIES LABELS app TIMEOUT 120)
endif()
