# ---------------------------------------------------------------------------
# 运维能力：日志轮转（include/go2cpp/logging/rotate.hpp）+ 配置热更新
# （include/go2cpp/config/watch.hpp）。
#
# 两个模块都是 header-only，不新增库目标，也不改既有模块的编译/链接面：
#   - rotate.hpp 组合 log.hpp 的 LogSink 与 compress::Gzip；
#   - watch.hpp 只依赖 C++17 标准库 + POSIX inotify（Linux 外自动轮询）。
#
# 测试按「独立可执行 + 自带 main」注册，便于单独运行定位失败场景：
#   - go2cpp_log_rotate_test：1e6 条/轮转 10 次的压测 + 8 个场景；
#   - go2cpp_config_watch_test：1e4 次变更 + 无锁读并发 + 轮询回退。
#
# 默认 ON；`-DGO2CPP_WITH_OPS_LOG_CONFIG=OFF` 可整体关闭。
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_OPS_LOG_CONFIG
       "Build ops log-rotation / config-watch headers and tests" ON)

if (NOT GO2CPP_WITH_OPS_LOG_CONFIG)
    return()
endif()

if (NOT GO2CPP_BUILD_TESTS)
    return()
endif()

# 模块裁剪（-DGO2CPP_MODULE_COMPRESS=OFF 等）时目标不存在：跳过错失测试目标，
# 而不是让整棵配置 FATAL（与 cmake/Go2CppCoreTests.cmake 的 if (TARGET ...) 守卫一致）。
if (TARGET go2cpp_log AND TARGET go2cpp_compress AND TARGET go2cpp_hash)
    set(_go2cpp_ops_log_tests ON)
else()
    set(_go2cpp_ops_log_tests OFF)
    message(STATUS "ops log tests: skipped (go2cpp_log/compress/hash trimmed)")
endif()

if (_go2cpp_ops_log_tests)
# ---- 日志轮转：1e6 条 / 轮转 10 次 / 无丢失无乱序 ----
# 链接真实 log 与 compress 目标，确保 LogSink 适配器与自研 gzip 是生产路径，
# 而不是测试里另写的桩实现。
add_executable(go2cpp_log_rotate_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/logging/test_log_rotate.cpp)
target_link_libraries(go2cpp_log_rotate_test PRIVATE
    go2cpp_log go2cpp_compress)
target_compile_options(go2cpp_log_rotate_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
add_test(NAME go2cpp_log_rotate_test COMMAND go2cpp_log_rotate_test)
set_tests_properties(go2cpp_log_rotate_test PROPERTIES TIMEOUT 600)

# ---- public API coverage: call every public entry of log/rotate/redact ----
# Standalone main + standalone target, so the matrix rows can be rerun alone;
# no runtime dependency, only log + gzip + SHA-256 (redact key_id).
add_executable(go2cpp_log_api_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/logging/test_logging_api.cpp)
target_link_libraries(go2cpp_log_api_test PRIVATE
    go2cpp_log go2cpp_compress go2cpp_hash)
target_compile_options(go2cpp_log_api_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
add_test(NAME go2cpp_log_api_test COMMAND go2cpp_log_api_test)
set_tests_properties(go2cpp_log_api_test PROPERTIES TIMEOUT 120)
endif()

# ---- 配置热更新：1e4 次变更 / 无锁读 / 原子替换 / 轮询回退 ----
# header-only：不链接 runtime，避免把测试与调度器初始化绑定。
add_executable(go2cpp_config_watch_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_watch.cpp)
target_include_directories(go2cpp_config_watch_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(go2cpp_config_watch_test PRIVATE Threads::Threads)
target_compile_options(go2cpp_config_watch_test PRIVATE
    ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
add_test(NAME go2cpp_config_watch_test COMMAND go2cpp_config_watch_test)
set_tests_properties(go2cpp_config_watch_test PROPERTIES TIMEOUT 300)

# ---- public API coverage: call every matrix row of include/go2cpp/config ----
# Standalone main + standalone target, so a single row can be rerun with
# `ctest -R go2cpp_config_api_test`. Links the production go2cpp_config
# library (not header-only) because IniFile/Config/SoManifest/SoReloader are
# compiled into it; watch.hpp stays header-only via the same include dir.
if (TARGET go2cpp_config)
    add_executable(go2cpp_config_api_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_api.cpp)
    target_include_directories(go2cpp_config_api_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_config_api_test PRIVATE
        go2cpp_config Threads::Threads)
    target_compile_options(go2cpp_config_api_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME go2cpp_config_api_test COMMAND go2cpp_config_api_test)
    set_tests_properties(go2cpp_config_api_test PROPERTIES TIMEOUT 120)

    # ---- 目录化配置：强原子 / 零锁读 / 模式固定 / 崩溃残留清理 ----
    # 覆盖 tests/config/test_config_directory.cpp 的 6 组场景；强原子用例是
    # 8 读线程 x 10 万次 Get + 100 次整树更新（断言每个快照内部键值一致）。
    add_executable(go2cpp_config_directory_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_directory.cpp)
    target_include_directories(go2cpp_config_directory_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_config_directory_test PRIVATE
        go2cpp_config Threads::Threads)
    target_compile_options(go2cpp_config_directory_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME go2cpp_config_directory_test COMMAND go2cpp_config_directory_test)
    set_tests_properties(go2cpp_config_directory_test PROPERTIES TIMEOUT 900)

    # ---- 读路径基准：before=IniFile::Get（两次 unordered_map）vs
    #      after=DirectoryConfig::Get（三次 FlatTable）----
    # 单线程 1000 万次 + 8 线程并发；9 轮交替（奇偶换序）取中位；
    # --assert 要求
    # after 不慢于 before 的 110%（设计约束：读性能劣化 <= 10%）。
    add_executable(go2cpp_config_directory_perf
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_directory_perf.cpp)
    target_include_directories(go2cpp_config_directory_perf PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_config_directory_perf PRIVATE
        go2cpp_config Threads::Threads)
    target_compile_options(go2cpp_config_directory_perf PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME go2cpp_config_directory_perf
             COMMAND go2cpp_config_directory_perf --assert)
    set_tests_properties(go2cpp_config_directory_perf PROPERTIES TIMEOUT 1800)
endif()
