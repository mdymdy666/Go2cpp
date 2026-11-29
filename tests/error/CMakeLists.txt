# ---------------------------------------------------------------------------
# go2cpp::error 验收测试（独立工程）
#
# 为什么是独立工程：本任务的改动边界只允许把测试放在 tests/** 下，不允许
# 修改根 CMakeLists / cmake/Go2CppTests.cmake，因此这里自带一个最小工程，
# 直接编译 header-only 的错误体系与旧 error 的实现单元，注册 ctest 用例。
#
# 两个可执行文件：
#   error_enhanced_test —— 23 码词表/映射/类型链/注册表/互操作/随机/压测，
#                          不依赖 Fiber 运行时；
#   error_fiber_test    —— ErrorLocal 的 Fiber 迁移语义，仅 Linux x86_64
#                          （原生 context 后端）构建。
#
# 用法：
#   tests/error/run.sh
# 或：
#   cmake -S tests/error -B /tmp/go2cpp-error-enhanced-build -DCMAKE_BUILD_TYPE=Release
#   cmake --build /tmp/go2cpp-error-enhanced-build -j
#   ctest --test-dir /tmp/go2cpp-error-enhanced-build --output-on-failure
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.20)

project(go2cpp_error_enhanced_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

set(GO2CPP_ERROR_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../include)

# 新错误体系是 header-only（不改 cmake/ 也能被主库用户直接 include）；
# 旧 error 体系与 Bento error 各有实现单元，bridge.hpp 的适配器
# 需要它们的 vtable/typeinfo 与工厂/遍历实现，因此一并编译。
add_executable(error_enhanced_test
    test_error_enhanced.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/error/legacy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/bento/error/error.cpp)

target_include_directories(error_enhanced_test PRIVATE
    ${GO2CPP_ERROR_INCLUDE_DIR})

# 零警告是验收条件：与主库同级的 -Wall -Wextra -Wpedantic，并升级为 -Werror。
# MSVC 不认 -Wall/-Wextra/-Wpedantic/-Werror（会报 D8021）；用 /W4 /permissive- 等价。
if (MSVC)
    set(GO2CPP_TEST_WARN_FLAGS /W4 /permissive-)
else()
    set(GO2CPP_TEST_WARN_FLAGS -Wall -Wextra -Wpedantic -Werror)
endif()

if (MSVC)
    set(_GO2CPP_TEST_WARN /W4 /permissive-)
else()
    set(_GO2CPP_TEST_WARN -Wall -Wextra -Wpedantic -Werror)
endif()

target_compile_options(error_enhanced_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})

# 主库默认构建类型为空（-O0）；独立工程在未指定时用 -O2，让深链/压测
# 的耗时更接近真实发布配置，同时不改变调用方的显式选择。
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(error_enhanced_test PRIVATE -O2)
endif()

target_link_libraries(error_enhanced_test PRIVATE Threads::Threads)

enable_testing()
add_test(NAME error_enhanced COMMAND error_enhanced_test)

# ---------------------------------------------------------------------------
# public API 覆盖补测（2026-11-18）：ErrorString / 宏静态元数据 /
# Registry::RegisterRoot / RegisterBuiltins 幂等。纯 header-only。
# ---------------------------------------------------------------------------
add_executable(error_api_coverage_test test_error_api_coverage.cpp)
target_include_directories(error_api_coverage_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_api_coverage_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(error_api_coverage_test PRIVATE -O2)
endif()
target_link_libraries(error_api_coverage_test PRIVATE Threads::Threads)

add_test(NAME error_api_coverage COMMAND error_api_coverage_test)
set_tests_properties(error_api_coverage PROPERTIES TIMEOUT 60)

set_tests_properties(error_enhanced PROPERTIES TIMEOUT 300)


# ---------------------------------------------------------------------------
# 默认线程后端：不 include error_fiber.hpp、不链接 Fiber 运行时。
# ---------------------------------------------------------------------------
add_executable(error_local_thread_test test_error_local_thread.cpp)
target_include_directories(error_local_thread_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_local_thread_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
target_link_libraries(error_local_thread_test PRIVATE Threads::Threads)

add_test(NAME error_local_thread COMMAND error_local_thread_test)
set_tests_properties(error_local_thread PROPERTIES TIMEOUT 60)

# ---------------------------------------------------------------------------
# 「平台能力缺失」：错误码 23 / 工厂 / 分类 / 注册表 / 降级开关。
# 纯 header-only 目标，不链接旧 error 实现单元。
# ---------------------------------------------------------------------------
add_executable(error_platform_ability_test test_platform_ability.cpp)
target_include_directories(error_platform_ability_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_platform_ability_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(error_platform_ability_test PRIVATE -O2)
endif()
target_link_libraries(error_platform_ability_test PRIVATE Threads::Threads)

add_test(NAME error_platform_ability COMMAND error_platform_ability_test)
set_tests_properties(error_platform_ability PROPERTIES TIMEOUT 60)

# ---------------------------------------------------------------------------
# Fiber 迁移测试：需要原生 context 后端，只在 Linux x86_64 构建。
# ---------------------------------------------------------------------------
set(GO2CPP_ERROR_NATIVE_CONTEXT OFF)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
    NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|riscv|ppc|s390")
    set(GO2CPP_ERROR_NATIVE_CONTEXT ON)
endif()

if (GO2CPP_ERROR_NATIVE_CONTEXT)
    enable_language(ASM)
    add_executable(error_fiber_test
        test_error_fiber.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/fiber.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/fiber_local.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/context_backend.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/context_x64.S
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/debug/debug_event_ring.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/logging/log.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/error/legacy.cpp)

    target_include_directories(error_fiber_test PRIVATE
        ${GO2CPP_ERROR_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party)
    target_compile_definitions(error_fiber_test PRIVATE GO2CPP_USE_NATIVE_CONTEXT=1)

    # fiber/debug 是既有实现，可能带历史告警（-Wall 下存在未使用函数）；
    # 这里只对测试源码本身强制 -Werror，保证新增代码零警告。
    target_compile_options(error_fiber_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
    set_source_files_properties(test_error_fiber.cpp PROPERTIES COMPILE_OPTIONS "-Werror")
    if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        target_compile_options(error_fiber_test PRIVATE -O2)
    endif()

    target_link_libraries(error_fiber_test PRIVATE Threads::Threads)

    add_test(NAME error_fiber COMMAND error_fiber_test)
    set_tests_properties(error_fiber PROPERTIES TIMEOUT 300)

    # defer 状态迁移测试：control_flow.cpp 与 Fiber 运行时编进同一个可执行，
    # 保证 ErrorLocal 的 Fiber 后端安装方与使用方在同一个 DSO 内。
    add_executable(error_control_flow_fiber_test
        test_control_flow_fiber.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/tools/control_flow.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/fiber.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/fiber_local.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/context_backend.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/context_x64.S
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/debug/debug_event_ring.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/logging/log.cpp)

    target_include_directories(error_control_flow_fiber_test PRIVATE
        ${GO2CPP_ERROR_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party)
    target_compile_definitions(error_control_flow_fiber_test PRIVATE GO2CPP_USE_NATIVE_CONTEXT=1)
    target_compile_options(error_control_flow_fiber_test PRIVATE ${_GO2CPP_TEST_WARN})
    set_source_files_properties(test_control_flow_fiber.cpp PROPERTIES COMPILE_OPTIONS "-Werror")
    if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        target_compile_options(error_control_flow_fiber_test PRIVATE -O2)
    endif()
    target_link_libraries(error_control_flow_fiber_test PRIVATE Threads::Threads)

    add_test(NAME error_control_flow_fiber COMMAND error_control_flow_fiber_test)
    set_tests_properties(error_control_flow_fiber PROPERTIES TIMEOUT 300)

    # ErrorScope：Fiber 链级多重错误收集 + Fiber 退出自动抽干。抽干走
    # go2cpp::logging，因此把 log.cpp 一起编进可执行（tests/error 是独立
    # 工程，不链接主库目标）。
    add_executable(error_scope_test
        test_error_scope.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/logging/log.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/fiber.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/fiber_local.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/context_backend.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/concurrency/context_x64.S
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/debug/debug_event_ring.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/error/legacy.cpp)

    target_include_directories(error_scope_test PRIVATE
        ${GO2CPP_ERROR_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party)
    target_compile_definitions(error_scope_test PRIVATE GO2CPP_USE_NATIVE_CONTEXT=1)
    target_compile_options(error_scope_test PRIVATE ${_GO2CPP_TEST_WARN})
    set_source_files_properties(test_error_scope.cpp PROPERTIES COMPILE_OPTIONS "-Werror")
    if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        target_compile_options(error_scope_test PRIVATE -O2)
    endif()
    target_link_libraries(error_scope_test PRIVATE Threads::Threads)

    add_test(NAME error_scope COMMAND error_scope_test)
    set_tests_properties(error_scope PROPERTIES TIMEOUT 300)
else()
    message(STATUS "error_fiber_test: skipped (需要 Linux x86_64 原生 context)")
endif()


# ---------------------------------------------------------------------------
# P1/P2 修复回归（2026-11-18，docs/reports/t3/module/error.md C-01/C-04）：
#   1) 错误码转换边界（有符号溢出 / 负值 / 跨段误判）；
#   2) 静态析构期使用哨兵（atexit + 全局析构两种时序，5000 层深链释放）。
# 纯 header-only；dladdr 仅 Linux 用于识别「哨兵是否回退到静态存储」。
# ---------------------------------------------------------------------------
add_executable(error_p1_regression_test test_error_p1_regression.cpp)
target_include_directories(error_p1_regression_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_p1_regression_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(error_p1_regression_test PRIVATE -O2)
endif()
target_link_libraries(error_p1_regression_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})

add_test(NAME error_p1_regression COMMAND error_p1_regression_test)
set_tests_properties(error_p1_regression PROPERTIES TIMEOUT 120)

# 可选 sanitizer 构建（变异验证/CI）：只作用于本目标，避免拖慢既有压测。
option(GO2CPP_ERROR_P1_SANITIZE "为 error_p1_regression_test 启用 ASan+UBSan" OFF)
if (GO2CPP_ERROR_P1_SANITIZE AND NOT MSVC)
    target_compile_options(error_p1_regression_test PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_link_options(error_p1_regression_test PRIVATE -fsanitize=address,undefined)
endif()

add_executable(wrapped_add_error_test test_wrapped_add_error.cpp)
target_include_directories(wrapped_add_error_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(wrapped_add_error_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
add_test(NAME wrapped_add_error_test COMMAND wrapped_add_error_test)

# ---------------------------------------------------------------------------
# legacy 错误体系 AddError 功能测试（2026-11-18，大任务 4）。
# 覆盖 WrappedError 链尾追加（空链/已有链/普通链尾/nullptr/移动语义）、
# JoinError push_back 追加与基类默认实现；需要 src/error/legacy.cpp 的
# 实现单元（vtable/typeinfo/工厂/WalkErrors）。
# ---------------------------------------------------------------------------
add_executable(legacy_add_error_test
    test_legacy_add_error.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/error/legacy.cpp)
target_include_directories(legacy_add_error_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(legacy_add_error_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
add_test(NAME legacy_add_error COMMAND legacy_add_error_test)
set_tests_properties(legacy_add_error PROPERTIES TIMEOUT 60)

# ---------------------------------------------------------------------------
# C26 回归（2026-11-27）：深 Join 链展平不得递归爆栈。
#   - 10 万层：修复前 Message() 在 8 MiB 栈上段错误；修复后迭代展平不崩。
#   - 100 万层：进一步验证工作表实现与内存/时间预算。
# 纯 header-only，不链接旧 error 实现单元。
# ---------------------------------------------------------------------------
add_executable(error_deep_join_test test_error_deep_join.cpp)
target_include_directories(error_deep_join_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_deep_join_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    target_compile_options(error_deep_join_test PRIVATE -O2)
endif()
target_link_libraries(error_deep_join_test PRIVATE Threads::Threads)

add_test(NAME error_deep_join COMMAND error_deep_join_test)
set_tests_properties(error_deep_join PROPERTIES TIMEOUT 300)

# ---------------------------------------------------------------------------
# 2026-11-29 九阶段重滚（error）：context / As 快路径 / 深链展开 / 跨上下文合并。
# ---------------------------------------------------------------------------
add_executable(error_context_test test_error_context.cpp)
target_include_directories(error_context_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_context_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
target_link_libraries(error_context_test PRIVATE Threads::Threads)
add_test(NAME error_context COMMAND error_context_test)
set_tests_properties(error_context PROPERTIES TIMEOUT 120)

add_executable(error_as_fastpath_test test_error_as_fastpath.cpp)
target_include_directories(error_as_fastpath_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_as_fastpath_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
target_link_libraries(error_as_fastpath_test PRIVATE Threads::Threads)
add_test(NAME error_as_fastpath COMMAND error_as_fastpath_test)
set_tests_properties(error_as_fastpath PROPERTIES TIMEOUT 300)

add_executable(error_deep_expand_test test_error_deep_expand.cpp)
target_include_directories(error_deep_expand_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_deep_expand_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
target_link_libraries(error_deep_expand_test PRIVATE Threads::Threads)
add_test(NAME error_deep_expand COMMAND error_deep_expand_test)
set_tests_properties(error_deep_expand PROPERTIES TIMEOUT 300)

add_executable(error_scope_merge_test test_error_scope_merge.cpp)
target_include_directories(error_scope_merge_test PRIVATE ${GO2CPP_ERROR_INCLUDE_DIR})
target_compile_options(error_scope_merge_test PRIVATE ${GO2CPP_TEST_WARN_FLAGS})
target_link_libraries(error_scope_merge_test PRIVATE Threads::Threads)
add_test(NAME error_scope_merge COMMAND error_scope_merge_test)
set_tests_properties(error_scope_merge PROPERTIES TIMEOUT 120)
