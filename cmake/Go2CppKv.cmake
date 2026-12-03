# ---------------------------------------------------------------------------
# 自研 KV 存储引擎（include/go2cpp/storage/kv.hpp + src/storage/*.cpp）
#
# 与 cmake/Go2CppStorage.cmake（SQLite 嵌入式层）互不依赖：本文件只注册
# go2cpp_kv 一个目标与三个测试目标，默认 ON 但仅构建 5 个 .cpp（~10s）。
#
#   cmake -S . -B build -DGO2CPP_WITH_KV=ON
#   cmake --build build --target go2cpp_kv go2cpp_kv_test
#   ctest --test-dir build -R go2cpp_kv
#
# 跨平台：Linux 走 pread/mmap/fdatasync；Windows 走 CRT 适配层（_lseek/_commit/
# GetFileSizeEx，见各 .cpp 的 `#if defined(_WIN32)`）。2026-11-11 实测 9 个 TU
# 在 MSVC 19.44 下全部可编译，因此不再是「POSIX only」。
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_KV "Build the embedded KV storage engine" ON)

if (NOT GO2CPP_WITH_KV)
    message(STATUS "KV storage: OFF (set GO2CPP_WITH_KV=ON to enable)")
    return()
endif()

# Windows：不再整目标跳过。源码已有 `_WIN32` 适配，放行后 Windows 侧才有
# 真实可链接、可测试的 go2cpp_kv（此前该模块在 Windows 上「零目标」——
# ctest 通过率因此完全不覆盖它，这是本项目最贵的假绿来源）。
if (WIN32)
    message(STATUS "KV storage: Windows build enabled (MSVC CRT adapter path)")
endif()

include(GNUInstallDirs)
find_package(Threads REQUIRED)

add_library(go2cpp_kv
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/arena.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/memtable.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/wal.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/sstable.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/kv.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/seglog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/queue.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/watch.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/memcache.cpp)
add_library(go2cpp::kv ALIAS go2cpp_kv)

target_include_directories(go2cpp_kv
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage)
target_compile_features(go2cpp_kv PUBLIC cxx_std_17)
# 零警告是验收条件：新模块用 -Werror 把回归挡在构建期。
target_compile_options(go2cpp_kv PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})

# 热路径编译选项与其余模块保持一致：
#   -fno-semantic-interposition：库内调用不走 PLT/GOT；
#   -fno-stack-protector：避免给含取地址局部变量的热函数插 canary。
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
    CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(go2cpp_kv PRIVATE
        -fno-semantic-interposition -fno-stack-protector)
    if (BUILD_SHARED_LIBS)
        target_link_options(go2cpp_kv PRIVATE
            "LINKER:-Bsymbolic-functions")
    endif()
endif()

# 失败路径（WAL/SSTable 打开、fsync、校验）需要统一日志；go2cpp_log 只依赖
# C++17 标准库，不反向依赖 kv，因此 PUBLIC 链接不构成依赖环。standalone
# 构建（未注册 go2cpp_log 目标）时把日志实现并入本目标，保持可独立编译。
if (TARGET go2cpp_log)
    target_link_libraries(go2cpp_kv PUBLIC Threads::Threads go2cpp_log)
else()
    target_link_libraries(go2cpp_kv PUBLIC Threads::Threads)
    target_sources(go2cpp_kv PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/logging/log.cpp)
endif()
# queue.cpp 的写端日志锁用 go2cpp::sync::Mutex（受管 G 等待时 park）。
# standalone 构建可能没有 sync 目标：此时保持可编译，由最终链接方提供符号。
if (TARGET go2cpp_sync)
    target_link_libraries(go2cpp_kv PRIVATE go2cpp_sync)
endif()

if (GO2CPP_BUILD_TESTS)
    # ---- 正确性：功能/边界/持久化/迭代器/批 ----
    add_executable(go2cpp_kv_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/kv_test.cpp)
    target_link_libraries(go2cpp_kv_test PRIVATE go2cpp_kv)
    target_compile_options(go2cpp_kv_test PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_kv_test COMMAND go2cpp_kv_test)
    set_tests_properties(go2cpp_kv_test PROPERTIES TIMEOUT 600)

    # ---- 崩溃恢复：kill -9 / WAL 截断 / WAL 位翻转 ----
    add_executable(go2cpp_kv_recovery_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/kv_recovery_test.cpp)
    target_link_libraries(go2cpp_kv_recovery_test PRIVATE go2cpp_kv)
    target_compile_options(go2cpp_kv_recovery_test PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_kv_recovery_test COMMAND go2cpp_kv_recovery_test)
    set_tests_properties(go2cpp_kv_recovery_test PROPERTIES TIMEOUT 600)

    # ---- 并发：多线程写 / 读写混合 / 并发删除 / 边写边迭代 ----
    add_executable(go2cpp_kv_concurrent_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/kv_concurrent_test.cpp)
    target_link_libraries(go2cpp_kv_concurrent_test PRIVATE go2cpp_kv)
    target_compile_options(go2cpp_kv_concurrent_test PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_kv_concurrent_test COMMAND go2cpp_kv_concurrent_test)
    set_tests_properties(go2cpp_kv_concurrent_test PROPERTIES TIMEOUT 600)

    # ---- 基准：ctest 跑 1e6 冒烟；1e7 数据手动跑 ----
    add_executable(go2cpp_kv_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/kv_bench.cpp)
    target_link_libraries(go2cpp_kv_bench PRIVATE go2cpp_kv)
    target_include_directories(go2cpp_kv_bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage)
    target_compile_options(go2cpp_kv_bench PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_kv_bench COMMAND go2cpp_kv_bench --n=1000000)
    set_tests_properties(go2cpp_kv_bench PROPERTIES TIMEOUT 900)

    # ---- 审计：异常路径 / 生命周期 / 并发刷盘（2026-11-04） ----
    add_executable(go2cpp_storage_audit_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/storage_audit_test.cpp)
    target_link_libraries(go2cpp_storage_audit_test PRIVATE go2cpp_kv)
    target_compile_options(go2cpp_storage_audit_test PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_storage_audit_test COMMAND go2cpp_storage_audit_test)
    set_tests_properties(go2cpp_storage_audit_test PROPERTIES TIMEOUT 600)

    # ---- 功能层：Queue（MQ）/ Watch（订阅）/ MemCache（内存缓存） ----
    # 三者共用同一个 LSM：Queue/Watch 的游标是 KV 记录，MemCache 可写穿。
    foreach(feature queue watch memcache)
        add_executable(go2cpp_${feature}_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/${feature}_test.cpp)
        target_link_libraries(go2cpp_${feature}_test PRIVATE go2cpp_kv)
        target_include_directories(go2cpp_${feature}_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/storage)
        target_compile_options(go2cpp_${feature}_test PRIVATE ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_${feature}_test COMMAND go2cpp_${feature}_test)
        set_tests_properties(go2cpp_${feature}_test PROPERTIES TIMEOUT 900)
    endforeach()

    # ---- 功能层基准：Queue ops/s、Watch 回调开销、MemCache Get/Set ops/s ----
    add_executable(go2cpp_storage_features_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/features_bench.cpp)
    target_link_libraries(go2cpp_storage_features_bench PRIVATE go2cpp_kv)
    target_include_directories(go2cpp_storage_features_bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage)
    target_compile_options(go2cpp_storage_features_bench PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_storage_features_bench
             COMMAND go2cpp_storage_features_bench --n=1000000)
    set_tests_properties(go2cpp_storage_features_bench PROPERTIES TIMEOUT 900)
    # ---- public API gap coverage（T3 2026-11-18：Data/ApproximateSize/
    # alive_flag/Files/Capacity/options/Topics/ReadRaw/Offset 等直接调用） ----
    add_executable(go2cpp_public_api_gap_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/public_api_gap_test.cpp)
    target_link_libraries(go2cpp_public_api_gap_test PRIVATE go2cpp_kv)
    target_compile_options(go2cpp_public_api_gap_test PRIVATE ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_public_api_gap_test COMMAND go2cpp_public_api_gap_test)
    set_tests_properties(go2cpp_public_api_gap_test PROPERTIES TIMEOUT 300)

endif()
