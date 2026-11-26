# ---------------------------------------------------------------------------
# 裁剪构建的核心测试集（由 cmake/Go2CppTests.cmake 在非全量模块配置下
# 提前 include，然后 return()，避免引用已被裁掉的上层目标）。
#
# 这里的每个目标都只依赖 core 依赖链（runtime/并发/io/log/config/math/
# path/container/compress/encoding/hash），全部自带 main，不依赖
# tests/test_main.cpp 的全量 run_* 入口，因此可以在 core-only 下独立构建。
# ---------------------------------------------------------------------------

enable_testing()

# 链接 go2cpp_runtime（core-only 时该 INTERFACE 目标只聚合仍存在的 core 模块）
function(go2cpp_core_add_test target source timeout)
    add_executable(${target} ${PROJECT_SOURCE_DIR}/${source})
    target_link_libraries(${target} PRIVATE go2cpp_runtime)
    target_include_directories(${target} PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/tests)
    target_compile_options(${target} PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES TIMEOUT ${timeout})
endfunction()

# 只链接单个 core 模块库（math/path/hash 等基础库测试不拖入整个 runtime）
function(go2cpp_core_add_unit_test target source lib timeout)
    add_executable(${target} ${PROJECT_SOURCE_DIR}/${source})
    target_link_libraries(${target} PRIVATE ${lib})
    target_include_directories(${target} PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/tests)
    target_compile_options(${target} PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES TIMEOUT ${timeout})
endfunction()

# ---- 并发 / 调度 / fiber / channel / context / sync / future ---------------
go2cpp_core_add_test(go2cpp_concurrency_api_test
    tests/concurrency/test_api_surface.cpp 120)
go2cpp_core_add_test(go2cpp_primitives_stress
    tests/concurrency/test_primitives_stress.cpp 300)
go2cpp_core_add_test(go2cpp_primitives_cancel
    tests/concurrency/test_primitives_cancel.cpp 300)
go2cpp_core_add_test(go2cpp_park_wake_pair
    tests/concurrency/test_park_wake_pair.cpp 300)
go2cpp_core_add_test(go2cpp_concurrency_combinations
    tests/concurrency/test_concurrency_combinations.cpp 120)
go2cpp_core_add_test(go2cpp_concurrency_fuzz
    tests/concurrency/test_concurrency_fuzz.cpp 180)
go2cpp_core_add_test(go2cpp_fiber_cross_platform
    tests/concurrency/test_fiber_cross_platform.cpp 180)
go2cpp_core_add_test(go2cpp_channel_concurrency
    tests/concurrency/test_channel_concurrency.cpp 300)
go2cpp_core_add_test(go2cpp_future_audit
    tests/concurrency/test_future_audit.cpp 300)
go2cpp_core_add_test(go2cpp_sync_cancel_stress
    tests/concurrency/test_sync_cancel_stress.cpp 300)
go2cpp_core_add_test(go2cpp_parking_condition_stress
    tests/concurrency/test_parking_condition_stress.cpp 300)
go2cpp_core_add_test(go2cpp_fiber_select_test
    tests/concurrency/test_fiber_select.cpp 120)
go2cpp_core_add_test(go2cpp_select_lockorder_test
    tests/concurrency/test_select_lockorder.cpp 300)

if (WIN32 AND GO2CPP_FIBER_BACKEND STREQUAL "asm")
    target_compile_definitions(go2cpp_fiber_cross_platform
        PRIVATE GO2CPP_FIBER_BACKEND_ASM=1)
endif()
if (WIN32)
    target_link_libraries(go2cpp_fiber_cross_platform PRIVATE psapi)
endif()

# channel 线程版高频压测：自带 main，参数固定为小规模（长跑仍可直接执行二进制）。
if (NOT WIN32)
    add_executable(go2cpp_channel_thread_stress
        ${PROJECT_SOURCE_DIR}/tests/concurrency/test_channel_thread_stress.cpp)
    target_link_libraries(go2cpp_channel_thread_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_channel_thread_stress PRIVATE
        ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_channel_thread_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_channel_thread_stress
             COMMAND go2cpp_channel_thread_stress
                 --rounds=2 --msgs=20000 --scenario=all --hang-sec=60 --no-gdb)
    set_tests_properties(go2cpp_channel_thread_stress PROPERTIES TIMEOUT 300)

    go2cpp_core_add_test(go2cpp_worker_lifecycle
        tests/concurrency/test_worker_lifecycle.cpp 300)
    go2cpp_core_add_test(go2cpp_io_audit tests/network/test_io_audit.cpp 300)
    go2cpp_core_add_test(go2cpp_deadlock_detection
        tests/concurrency/test_deadlock_detection.cpp 120)
endif()

# ---- 基础模块：math / rand / path / container ------------------------------
if (TARGET go2cpp_math)
go2cpp_core_add_unit_test(go2cpp_math_test tests/math/test_math.cpp
    go2cpp_math 300)
endif()
if (TARGET go2cpp_rand)
go2cpp_core_add_unit_test(go2cpp_rand_test tests/math/test_rand.cpp
    go2cpp_rand 300)
endif()

# 裁剪守卫：path 模块 OFF 时不生成其测试（否则链接 -lgo2cpp_path 失败）
if (TARGET go2cpp_path)
go2cpp_core_add_unit_test(go2cpp_path_test tests/path/test_path.cpp
    go2cpp_path 300)
target_compile_definitions(go2cpp_path_test PRIVATE
    GO2CPP_PATH_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/tests/path/testdata")
go2cpp_core_add_unit_test(go2cpp_path_filepath_test
    tests/path/test_path_filepath.cpp go2cpp_path 300)
go2cpp_core_add_unit_test(go2cpp_path_cross_test
    tests/path/test_path_cross.cpp go2cpp_path 300)
endif()


# 裁剪守卫：container 模块 OFF 时不生成其测试（实测改动前链接失败）
if (TARGET go2cpp_container)
add_executable(go2cpp_container_test
    ${PROJECT_SOURCE_DIR}/tests/container/container_test_main.cpp
    ${PROJECT_SOURCE_DIR}/tests/container/test_heap.cpp
    ${PROJECT_SOURCE_DIR}/tests/container/test_list.cpp
    ${PROJECT_SOURCE_DIR}/tests/container/test_ring.cpp
    ${PROJECT_SOURCE_DIR}/tests/container/test_random.cpp
    ${PROJECT_SOURCE_DIR}/tests/container/test_scenarios.cpp
    ${PROJECT_SOURCE_DIR}/tests/container/test_stress.cpp)
target_link_libraries(go2cpp_container_test PRIVATE go2cpp_container)
target_include_directories(go2cpp_container_test PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
target_compile_options(go2cpp_container_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
add_test(NAME go2cpp_container_test COMMAND go2cpp_container_test)
set_tests_properties(go2cpp_container_test PROPERTIES TIMEOUT 300)
endif()


# ---- config（含 reflect 文本编解码与 SO manifest）--------------------------
# 裁剪守卫：config 模块 OFF 时不生成其测试
if (TARGET go2cpp_config)
go2cpp_core_add_unit_test(go2cpp_config_registry_macro_test
    tests/config/test_config_registry_macro.cpp go2cpp_config 120)
go2cpp_core_add_unit_test(go2cpp_config_reflect_test
    tests/config/test_config_reflect.cpp go2cpp_config 180)
go2cpp_core_add_unit_test(go2cpp_so_manifest_test
    tests/config/test_so_manifest.cpp go2cpp_config 180)
endif()


# ---- log 缓冲区（自带 src/logging/log.cpp，不链 runtime，避免符号重复）----
add_executable(go2cpp_log_buffer_test
    ${PROJECT_SOURCE_DIR}/tests/logging/test_log_buffer.cpp
    ${PROJECT_SOURCE_DIR}/src/logging/log.cpp)
target_include_directories(go2cpp_log_buffer_test PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
target_compile_options(go2cpp_log_buffer_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
add_test(NAME go2cpp_log_buffer_test COMMAND go2cpp_log_buffer_test)
set_tests_properties(go2cpp_log_buffer_test PROPERTIES TIMEOUT 120)

# 裁剪守卫：compress 模块 OFF 时不生成其测试（内部 NOT WIN32 边界保留）
if (TARGET go2cpp_compress)
# ---- compress（POSIX-only 的两个目标保持原平台边界）-----------------------
if (NOT WIN32)
    add_executable(go2cpp_compress_sentinel_test
        ${PROJECT_SOURCE_DIR}/tests/compress/test_errors_sentinels.cpp)
    target_link_libraries(go2cpp_compress_sentinel_test PRIVATE
        go2cpp_compress go2cpp_runtime)
    target_include_directories(go2cpp_compress_sentinel_test PRIVATE
        ${PROJECT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_compress_sentinel_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_compress_sentinel_test
             COMMAND go2cpp_compress_sentinel_test)
    set_tests_properties(go2cpp_compress_sentinel_test PROPERTIES TIMEOUT 120)

    add_executable(go2cpp_compress_test
        ${PROJECT_SOURCE_DIR}/tests/compress/compress_test_main.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/compress_test_support.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_flate.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_zlib.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_gzip.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_random.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_interop.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_scenarios.cpp
        ${PROJECT_SOURCE_DIR}/tests/compress/test_stress.cpp)
    target_include_directories(go2cpp_compress_test PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/tests/compress)
    target_link_libraries(go2cpp_compress_test PRIVATE go2cpp_compress)
    target_compile_options(go2cpp_compress_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_compress_test COMMAND go2cpp_compress_test)
    set_tests_properties(go2cpp_compress_test PROPERTIES TIMEOUT 300)
endif()

add_executable(go2cpp_compress_cross_test
    ${PROJECT_SOURCE_DIR}/tests/compress/test_cross_platform.cpp)
target_include_directories(go2cpp_compress_cross_test PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(go2cpp_compress_cross_test PRIVATE go2cpp_compress)
target_compile_options(go2cpp_compress_cross_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
add_test(NAME go2cpp_compress_cross_test COMMAND go2cpp_compress_cross_test)
set_tests_properties(go2cpp_compress_cross_test PROPERTIES TIMEOUT 180)
endif()


# ---- encoding / hash --------------------------------------------------------
# 裁剪守卫：encoding 模块 OFF 时不生成其测试
if (TARGET go2cpp_encoding)
add_executable(go2cpp_encoding_test
    ${PROJECT_SOURCE_DIR}/tests/encoding/encoding_test_main.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_base64.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_hex.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_binary.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_csv.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_random.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_scenarios.cpp
    ${PROJECT_SOURCE_DIR}/tests/encoding/test_stress.cpp)
target_include_directories(go2cpp_encoding_test PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(go2cpp_encoding_test PRIVATE go2cpp_encoding)
target_compile_definitions(go2cpp_encoding_test PRIVATE
    GO2CPP_ENCODING_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/tests/encoding/testdata")
target_compile_options(go2cpp_encoding_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
add_test(NAME go2cpp_encoding_test COMMAND go2cpp_encoding_test)
set_tests_properties(go2cpp_encoding_test PROPERTIES TIMEOUT 300)
endif()


# 裁剪守卫：hash 模块 OFF 时不生成其测试
if (TARGET go2cpp_hash)
add_executable(go2cpp_hash_test
    ${PROJECT_SOURCE_DIR}/tests/hash/hash_test_main.cpp
    ${PROJECT_SOURCE_DIR}/tests/hash/test_hash_vectors.cpp
    ${PROJECT_SOURCE_DIR}/tests/hash/test_hash_random.cpp
    ${PROJECT_SOURCE_DIR}/tests/hash/test_hash_scenarios.cpp
    ${PROJECT_SOURCE_DIR}/tests/hash/test_hash_stress.cpp)
target_link_libraries(go2cpp_hash_test PRIVATE go2cpp_hash)
target_include_directories(go2cpp_hash_test PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(go2cpp_hash_test PRIVATE
    GO2CPP_HASH_ORACLE_FILE=${PROJECT_SOURCE_DIR}/tests/hash/testdata/oracle.tsv
    GO2CPP_HASH_ORACLE_RANDOM_FILE=${PROJECT_SOURCE_DIR}/tests/hash/testdata/oracle_random.tsv)
target_compile_options(go2cpp_hash_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
add_test(NAME go2cpp_hash_test COMMAND go2cpp_hash_test)
set_tests_properties(go2cpp_hash_test PROPERTIES TIMEOUT 300)
endif()

