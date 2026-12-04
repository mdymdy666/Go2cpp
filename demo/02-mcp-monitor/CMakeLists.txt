# =============================================================================
# demo02_mcp —— C++ MCP 监控台（端口 30302）
#
# 依赖项目自带的 C++ MCP 框架（mcp/，GO2CPP_WITH_MCP=ON 构建出的 mcp_core）。
# 演示链路里没有任何 Python：server、agent 客户端、Web UI 全是本二进制。
#
# 主构建（真树根目录，.build-gmp 已 GO2CPP_WITH_MCP=ON）：
#   cmake --build .build-gmp --target demo02_mcp -j4
#   MCP_API_KEY='demo-key-2026' ./.build-gmp/demo02_mcp
#
# 独立构建（不碰 .build-gmp 的选项；mcp_core 复用 .build-gmp 里已编好的静态库）：
#   cmake -S demo/02-mcp-monitor -B .build-demo-mcp -DCMAKE_BUILD_TYPE=Release \
#         -DGO2CPP_BUILD_DIR="$PWD/.build-gmp"
#   cmake --build .build-demo-mcp --target demo02_mcp -j4
#   MCP_API_KEY='demo-key-2026' ./.build-demo-mcp/demo02_mcp
# =============================================================================
cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(demo02_mcp LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()

get_filename_component(GO2CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(NOT DEFINED GO2CPP_BUILD_DIR)
    set(GO2CPP_BUILD_DIR "${GO2CPP_ROOT}/.build-gmp" CACHE PATH
        "已构建的 go2cpp 基座库目录（默认 <repo>/.build-gmp）")
endif()
set(MCP_CORE_ARCHIVE "${GO2CPP_BUILD_DIR}/mcp/libmcp_core.a")

set(DEMO02_SOURCES
    main.cpp
    common.cpp
    history.cpp
    tools.cpp
    stdio_transport.cpp
    mcp_session.cpp
    http_server.cpp
    client.cpp
)

add_executable(demo02_mcp ${DEMO02_SOURCES})
# 主构建里 add_subdirectory 默认会把二进制放进 demo-02-mcp-monitor/，但 README 与
# 验收命令都用 ./.build-gmp/demo02_mcp；这里显式固定到构建根目录。
set_target_properties(demo02_mcp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(demo02_mcp PRIVATE cxx_std_20)
target_compile_options(demo02_mcp PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(demo02_mcp PRIVATE
    DEMO02_REPO_ROOT="${GO2CPP_ROOT}"
    DEMO02_VERSION="1.0.0"
)

if(TARGET mcp_core AND TARGET go2cpp_runtime)
    # 主工程内构建（根 CMakeLists add_subdirectory 了本目录）：
    # 直接复用同一次构建的 target，避免 ABI / 编译选项漂移。
    target_link_libraries(demo02_mcp PRIVATE
        mcp_core
        go2cpp_runtime
        go2cpp_network
        go2cpp_os
        go2cpp_json)
    if(TARGET go2cpp_hook)
        target_link_libraries(demo02_mcp PRIVATE go2cpp_hook)
    endif()
else()
    # 独立构建：链接 .build-gmp 里已经编好的 mcp_core.a 与基座共享库。
    # 显式列全 runtime 的依赖闭包（与 cmake/Go2CppModules.cmake 的
    # go2cpp_runtime INTERFACE 一致），避免依赖动态库 DT_NEEDED 隐式传递。
    find_package(Threads REQUIRED)
    if(NOT EXISTS "${MCP_CORE_ARCHIVE}")
        message(FATAL_ERROR
            "找不到 ${MCP_CORE_ARCHIVE}；请先执行：\n"
            "  cmake -S ${GO2CPP_ROOT} -B ${GO2CPP_BUILD_DIR} -DGO2CPP_WITH_MCP=ON\n"
            "  cmake --build ${GO2CPP_BUILD_DIR} --target mcp_core -j4")
    endif()
    set(GO2CPP_DEMO_LIBS
        go2cpp_error go2cpp_control_flow go2cpp_context go2cpp_channel
        go2cpp_scheduler go2cpp_fiber go2cpp_sync go2cpp_future go2cpp_io
        go2cpp_network go2cpp_log go2cpp_config go2cpp_os go2cpp_rand
        go2cpp_path go2cpp_json go2cpp_math go2cpp_container go2cpp_compress
        go2cpp_encoding go2cpp_hash go2cpp_metrics go2cpp_debug go2cpp_hook
        go2cpp_debug_event go2cpp_platform go2cpp_net_addr)
    target_include_directories(demo02_mcp PRIVATE
        "${GO2CPP_ROOT}/include"
        "${GO2CPP_ROOT}/mcp/include"
        "${GO2CPP_ROOT}/mcp/third_party")
    target_link_directories(demo02_mcp PRIVATE "${GO2CPP_BUILD_DIR}")
    target_link_libraries(demo02_mcp PRIVATE
        "${MCP_CORE_ARCHIVE}" ${GO2CPP_DEMO_LIBS}
        Threads::Threads ${CMAKE_DL_LIBS})
    target_link_options(demo02_mcp PRIVATE "LINKER:--no-as-needed")
    set_target_properties(demo02_mcp PROPERTIES
        BUILD_RPATH "${GO2CPP_BUILD_DIR}"
        INSTALL_RPATH "${GO2CPP_BUILD_DIR}")
endif()
