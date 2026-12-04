# =============================================================================
# demo01_gmp —— Go2Cpp GMP 全家桶演示（端口 30301）
#
# ## 两种构建方式
#
# ### A. 独立构建（推荐，不依赖主仓配置）
#   cmake -S demo/01-gmp -B .build-h70 -G Ninja \
#         -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_DEMOS=OFF
#   cmake --build .build-h70 --target demo01_gmp -j8
#   ./.build-h70/demo01_gmp
#
# ### B. 主仓内构建（demo/CMakeLists.txt 已 add_subdirectory(01-gmp)）
#   cmake -S . -B .build-gmp -DGO2CPP_WITH_BENTO=ON
#   cmake --build .build-gmp --target demo01_gmp -j8
#
# 说明：
# - bento 必须 ON：GMP vs bento 对照实验使用 `go2cpp_bento_http`；
# - `go2cpp_hook` 必须由可执行文件**直接**链接：只有这样才能让 Fiber 里的
#   `nanosleep` 被拦截成 park（与 examples/gmp_demo 同一约束）；
# - 本文件作为子目录被 include 时（CMAKE_SOURCE_DIR != 本目录）不会再次
#   add_subdirectory 主仓，避免 target 重名与配置期循环。
# =============================================================================
cmake_minimum_required(VERSION 3.20)

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(demo01_gmp LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)

    get_filename_component(GO2CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    if (NOT EXISTS "${GO2CPP_ROOT}/CMakeLists.txt")
        message(FATAL_ERROR "找不到 go2cpp 真树根: ${GO2CPP_ROOT}")
    endif()
    # 主工程顶层用 CMAKE_SOURCE_DIR 推断仓库根；作为子目录加入时必须显式覆盖。
    set(GO2CPP_PROJECT_ROOT "${GO2CPP_ROOT}" CACHE PATH
        "go2cpp 真树根（demo 独立构建时显式传入）" FORCE)
    set(GO2CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GO2CPP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(GO2CPP_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(GO2CPP_WITH_BENTO ON CACHE BOOL "" FORCE)
    add_subdirectory(${GO2CPP_ROOT} ${CMAKE_BINARY_DIR}/go2cpp)
endif()

add_executable(demo01_gmp
    main.cpp
    src/common.cpp
    src/scheduler_probe.cpp
    src/fiber_lab.cpp
    src/primitives_lab.cpp
    src/lock_compare.cpp
    src/runtime_bench.cpp
    src/baseline_probe.cpp
    src/all_scenarios.cpp)

target_include_directories(demo01_gmp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(demo01_gmp PRIVATE cxx_std_17)
target_compile_options(demo01_gmp PRIVATE -Wall -Wextra)

target_link_libraries(demo01_gmp PRIVATE
    go2cpp_runtime
    go2cpp_network
    go2cpp_bento_http)

# Fiber 里的 sleep/网络调用要 park 而不是阻塞 M，必须直接链接 hook。
if (TARGET go2cpp_hook)
    target_link_libraries(demo01_gmp PRIVATE go2cpp_hook)
    target_link_options(demo01_gmp PRIVATE "LINKER:--no-as-needed")
endif()

set_target_properties(demo01_gmp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
