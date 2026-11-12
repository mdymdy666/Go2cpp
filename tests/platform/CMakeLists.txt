# go2cpp::platform 基础件单元测试（独立最小工程）
#
# 为什么独立：本任务的改动边界只覆盖 src/platform、include/go2cpp/platform、
# tests/platform，不允许修改根 CMakeLists / cmake/Go2CppTests.cmake；而
# tests/platform/test_platform.cpp 在当前主工程里**没有任何注册点**（全仓
# grep 无引用），主构建的 ctest 里没有 platform 用例。沿用 tests/error 的
# 先例：自带最小工程，直接编译平台实现单元并注册 ctest。
#
# 覆盖范围（2026-11-10 起）：
#   - 基础件：SleepNanos 契约 / LastError 文本与判据 / WakeEvent；
#   - Loose API（TODO-1）：AtomicRename / DeleteFileIfExists / SetReuseAddr
#     的严格/宽松双形态（失败码、nullptr 无诊断、成功清空、旧 int* 兼容）。
#
# 用法：
#   tests/platform/run.sh
# 或：
#   cmake -S tests/platform -B .build-plat-tests -DCMAKE_BUILD_TYPE=Release
#   cmake --build .build-plat-tests -j
#   ctest --test-dir .build-plat-tests --output-on-failure

cmake_minimum_required(VERSION 3.16)

project(go2cpp_platform_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

set(GO2CPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

# 说明：本工程**直接编译** src/platform 的实现单元（不链接主库），因此新增
# Loose API 用例依赖的 atomic_file / socket_option 必须显式列进来，否则会
# 出现「测试用了新接口但目标没编」的孤岛。
add_executable(go2cpp_platform_test
    test_platform.cpp
    ${GO2CPP_ROOT}/src/platform/last_error.cpp
    ${GO2CPP_ROOT}/src/platform/steady_clock.cpp
    ${GO2CPP_ROOT}/src/platform/wake_event.cpp
    ${GO2CPP_ROOT}/src/platform/atomic_file.cpp
    ${GO2CPP_ROOT}/src/platform/socket_option.cpp)

target_include_directories(go2cpp_platform_test PRIVATE ${GO2CPP_ROOT}/include)

# 零警告是验收条件：与主库同级，并升级为 -Werror。
# /utf-8 不是警告选项，但必须对**所有** TU 生效：被测头文件是 UTF-8 中文注释，
# MSVC 默认按 936 代码页解析，将后续语句弄成语法错误。这是独立工程
# 在 Windows 上无法编译的历史原因。
if (MSVC)
    set(_GO2CPP_TEST_WARN /W4 /permissive- /utf-8)
else()
    set(_GO2CPP_TEST_WARN -Wall -Wextra -Wpedantic -Werror)
endif()

target_compile_options(go2cpp_platform_test PRIVATE ${_GO2CPP_TEST_WARN})

target_link_libraries(go2cpp_platform_test PRIVATE Threads::Threads)

# Windows：WSAGetLastError 在 ws2_32；MinGW 默认不隐式链接。
if (WIN32)
    target_link_libraries(go2cpp_platform_test PRIVATE ws2_32 winmm)
endif()

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(go2cpp_platform_test PRIVATE -O2)
endif()

enable_testing()

add_test(NAME go2cpp_platform_test COMMAND go2cpp_platform_test)
set_tests_properties(go2cpp_platform_test PROPERTIES TIMEOUT 300)

# 第二个目标：跨平台语义测试（与主工程的 go2cpp_platform_cross_test 同一份源）。
add_executable(go2cpp_platform_cross_test
    test_platform_cross.cpp
    ${GO2CPP_ROOT}/src/platform/last_error.cpp
    ${GO2CPP_ROOT}/src/platform/steady_clock.cpp
    ${GO2CPP_ROOT}/src/platform/wake_event.cpp
    ${GO2CPP_ROOT}/src/platform/atomic_file.cpp
    ${GO2CPP_ROOT}/src/platform/socket_option.cpp)

target_include_directories(go2cpp_platform_cross_test PRIVATE ${GO2CPP_ROOT}/include)
target_compile_options(go2cpp_platform_cross_test PRIVATE ${_GO2CPP_TEST_WARN})
target_link_libraries(go2cpp_platform_cross_test PRIVATE Threads::Threads)
if (WIN32)
    target_link_libraries(go2cpp_platform_cross_test PRIVATE ws2_32 winmm)
endif()

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(go2cpp_platform_cross_test PRIVATE -O2)
endif()

add_test(NAME go2cpp_platform_cross_test COMMAND go2cpp_platform_cross_test)
set_tests_properties(go2cpp_platform_cross_test PROPERTIES TIMEOUT 600)
