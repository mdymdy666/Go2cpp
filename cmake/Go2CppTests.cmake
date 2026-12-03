if (GO2CPP_BUILD_TESTS)
    enable_testing()
    # 裁剪构建（GO2CPP_CORE_ONLY 或非全量模块）：上层模块目标不存在，
    # 全量测试集无法链接 —— 改用只依赖 core 的测试集并提前返回。
    if (NOT GO2CPP_FULL_MODULES)
        include(cmake/Go2CppCoreTests.cmake)
        return()
    endif()

    # ---- 可选模块（app / media / go_api）的测试接线 ----
    # 这三个模块在根 CMakeLists 里的开关默认 OFF（生产构建不需要它们），但各自
    # 的 cmake 内部已经写好 ctest 注册（Go2CppApp.cmake 的 GO2CPP_APP_TESTS、
    # Go2CppMedia.cmake 的 GO2CPP_MEDIA_TESTS、Go2CppGoApi.cmake 的
    # GO_API_TESTS）。此前这三个 cmake 在根 CMakeLists 第 128 / 164 / 172 行才被
    # include，而本文件在第 107 行 —— 于是默认配置下 tests/app、tests/media、
    # tests/go_api 的用例一个都没进根 ctest（改前 239 个用例里 0 个来自这三个
    # 目录；rpc / distributed / tunnel 三个目录早已在 239 内）。
    #
    # 这里在**测试构建**里把开关默认打开（普通变量 + CMP0077 NEW，根工程
    # cmake_minimum_required(3.20) 已启用该策略）：后续 option() 会尊重这个值；
    # 用户显式 -DGO2CPP_WITH_APP=OFF / -DGO2CPP_WITH_MEDIA=OFF /
    # -DGO2CPP_WITH_GO_API=OFF 仍然生效（DEFINED 为真时这里不覆盖），也不写
    # cache。GO2CPP_BUILD_TESTS=OFF 的生产构建完全不受影响。
    #
    # media 依赖 X11/SDL2：Go2CppMedia.cmake 自己按 find_path/find_library 结果
    # 裁剪源文件与宏（MEDIA_HAVE_X11 / MEDIA_HAVE_SDL2），缺依赖时只是降级
    # （Synthetic 采集 / Headless 渲染）并让相关用例按 SKIP 处理，不会让默认
    # 构建失败；Windows 上该 cmake 直接 return()，同样安全。
    if (NOT DEFINED GO2CPP_WITH_APP)
        set(GO2CPP_WITH_APP ON)
    endif()
    if (NOT DEFINED GO2CPP_WITH_MEDIA)
        set(GO2CPP_WITH_MEDIA ON)
    endif()
    if (NOT DEFINED GO2CPP_WITH_GO_API)
        set(GO2CPP_WITH_GO_API ON)
    endif()

    # ---- tools/replay 核心（录制/回放）作为测试用静态库 ----
    # 只在测试目标内部复用 tools/replay 的格式层与回放引擎，不新增
    # ctest 用例（保持 ctest 计数不变），也不改变顶层库的依赖图。
    add_library(go2cpp_replay_core STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/src/format.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/src/recorder.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/src/replay_engine.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/src/auto_entry.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/src/split.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/src/timer.cpp)
    target_include_directories(go2cpp_replay_core PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/replay/include)
    target_link_libraries(go2cpp_replay_core PUBLIC go2cpp_runtime)
    target_compile_options(go2cpp_replay_core PRIVATE
        ${GO2CPP_WARN_FLAGS})
    # 测试构建总是链接 go2cpp_runtime：打开资源事件桥，让 Recorder
    # 能录制 sync/channel 的资源事件（v4）。
    target_compile_definitions(go2cpp_replay_core PRIVATE
        GO2CPP_REPLAY_LINK_RUNTIME=1)


    # concurrency public API 覆盖补测（独立 main，2026-11-18）
    add_executable(go2cpp_concurrency_api_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_api_surface.cpp)
    target_link_libraries(go2cpp_concurrency_api_test PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_concurrency_api_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_concurrency_api_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_concurrency_api_test COMMAND go2cpp_concurrency_api_test)
    set_tests_properties(go2cpp_concurrency_api_test PROPERTIES TIMEOUT 120)

    # distributed public API 覆盖补测（独立 main，2026-11-18）。
    # 本文件在 Go2CppDistributed.cmake 之前 include，因此这里只做前向引用：
    # 目标由后续 include 创建，生成阶段解析 target 并传播 include/链接依赖。
    # 未定义 = 默认 ON；显式 -DGO2CPP_WITH_DISTRIBUTED=OFF 时跳过。
    if (NOT DEFINED GO2CPP_WITH_DISTRIBUTED OR GO2CPP_WITH_DISTRIBUTED)
        add_executable(go2cpp_distributed_api_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/distributed/test_api_surface.cpp)
        target_link_libraries(go2cpp_distributed_api_test PRIVATE go2cpp_distributed)
        target_include_directories(go2cpp_distributed_api_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_options(go2cpp_distributed_api_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME distributed_api_surface COMMAND go2cpp_distributed_api_test)
        set_tests_properties(distributed_api_surface PROPERTIES LABELS distributed TIMEOUT 120)
    endif()

    add_executable(go2cpp_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_main.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_error.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_control_flow.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_context.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_channel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_scheduler.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_scheduler_stress.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_terminal_reclaim.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_dynamic_scheduler.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_sync.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_locks.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_future.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_timer.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_beginner_api.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_transaction.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_errors_ns.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_strings.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_strconv.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_fmt.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_streams.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_time.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_tools_a2.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_event_go.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_futex_mutex.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_parking_condition.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_thread_policy.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_fiber_local.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_fd_manager.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_fiber.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_scheduler.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_sync.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_lock_selector.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_events.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_breakpoints.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_signal_dump.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_config.cpp
    )

    # ---- Windows 侧排除：这些测试直接使用 POSIX 头 / POSIX-only 系统调用 ----
    # 上面 add_executable(go2cpp_tests ...) 的列表里已删掉它们，这里在 Linux
    # （以及任何非 Windows 平台）补回去——**同一个 target、同一批源文件，语义等价**。
    # 排除是显式的：Windows 的 go2cpp_tests 里**不存在**这些用例，
    # 不是「跑了但 SKIP」，也不是「编译期静默丢弃」。
    # 明细见 important_docs/platform_diff/WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    # P2-09: test_debug_cli 跨平台（Windows rename 覆盖语义由 MoveFileExA 修复）。
    target_sources(go2cpp_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_cli.cpp)

    if (NOT WIN32)
        target_sources(go2cpp_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_fiber.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_concurrency_a2.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_fiber_growable_stack.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_spin_mutex.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_a2.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_dump.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_timer_debug.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/logging/test_log_config.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_io.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_io_a2.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_network.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_network_a2.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_sse.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_resource_replay.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_resources_v5.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_timer_replay.cpp)
    endif()
    target_link_libraries(go2cpp_tests PRIVATE go2cpp_runtime
        go2cpp_replay_core)
    target_include_directories(go2cpp_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        target_sources(go2cpp_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hook.cpp)
        target_compile_definitions(go2cpp_tests PRIVATE GO2CPP_TEST_HOOK=1)
    endif()
    target_compile_options(go2cpp_tests PRIVATE ${GO2CPP_WARN_FLAGS})
    # v5 资源事件录制/回放 demo：只在 GO2CPP_REPLAY=ON 的构建里编译
    # （OFF 构建没有运行时录制点，demo 只会记录 0 条事件）。
    # 不注册 ctest 用例，因此默认构建的用例数不变。
    if (GO2CPP_REPLAY)
        add_executable(go2cpp_resources_v5_demo
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/resource_v5_demo.cpp)
        target_link_libraries(go2cpp_resources_v5_demo PRIVATE
            go2cpp_runtime go2cpp_replay_core)
        target_compile_options(go2cpp_resources_v5_demo PRIVATE
            ${GO2CPP_WARN_FLAGS})
    endif()
    # Doctor 测试只在 GO2CPP_DIAGNOSTIC=ON 时编译。默认 OFF 构建既没有
    # DiagnosticAgent 符号，也没有这些测试（保证 ctest 用例数与默认构建
    # 零开销）。ON 时测试并入同一个 go2cpp_tests，**不新增 add_test**，
    # 因此 ctest 用例总数保持不变。
    if (GO2CPP_DIAGNOSTIC)
        target_sources(go2cpp_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_diagnostic.cpp)

        # ctx.cancel 单测：拒绝路径（bad-argument / not-registered）+
        # gid/name/address 三种成功定位 + 重复取消 + cancel_race。
        # test_diagnostic 的 11 个场景不含 ctx.cancel，这里单独成 ctest，
        # 失败时能直接定位到取消路径而不是整个 go2cpp_tests。
        add_executable(go2cpp_ctx_cancel_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_ctx_cancel.cpp)
        target_link_libraries(go2cpp_ctx_cancel_test PRIVATE go2cpp_runtime)
        target_include_directories(go2cpp_ctx_cancel_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_compile_options(go2cpp_ctx_cancel_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_ctx_cancel_test COMMAND go2cpp_ctx_cancel_test)
        set_tests_properties(go2cpp_ctx_cancel_test PROPERTIES TIMEOUT 120)

        # 独立 demo 进程：供 tests/debug/run_diagnostic_e2e.sh 从外部诊断。
        # P2#6：14 项真实进程/Unix socket 断言注册为可选 ctest——只在
        # GO2CPP_DIAGNOSTIC=ON 的构建里出现（默认 OFF 构建用例数不变）。
        # 脚本自起 demo 与 /tmp socket，无外部网络/证书依赖，末尾以 FAIL=0
        # 决定退出码；缺 python3/demo 时 exit 77，配合 SKIP_RETURN_CODE 记
        # SKIP 而非 FAIL。Windows 无 bash/Unix socket，显式排除。
        add_executable(go2cpp_diagnostic_demo
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/diagnostic_deadlock_demo.cpp)
        target_link_libraries(go2cpp_diagnostic_demo PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_diagnostic_demo PRIVATE
            ${GO2CPP_WARN_FLAGS})
        if (NOT WIN32)
            add_test(NAME go2cpp_debug_e2e
                COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/run_diagnostic_e2e.sh
                    ${CMAKE_CURRENT_BINARY_DIR})
            set_tests_properties(go2cpp_debug_e2e PROPERTIES
                TIMEOUT 180
                SKIP_RETURN_CODE 77
                WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        endif()
    endif()

    # 并发原语补强：10 类结构压测 / 取消超时 / park-wake 配对 / 资源历史压力。
    add_executable(go2cpp_primitives_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_primitives_stress.cpp)
    target_link_libraries(go2cpp_primitives_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_primitives_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_primitives_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_primitives_stress COMMAND go2cpp_primitives_stress)
    set_tests_properties(go2cpp_primitives_stress PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_primitives_cancel
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_primitives_cancel.cpp)
    target_link_libraries(go2cpp_primitives_cancel PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_primitives_cancel PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_primitives_cancel PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_primitives_cancel COMMAND go2cpp_primitives_cancel)
    set_tests_properties(go2cpp_primitives_cancel PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_park_wake_pair
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_park_wake_pair.cpp)
    target_link_libraries(go2cpp_park_wake_pair PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_park_wake_pair PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_park_wake_pair PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_park_wake_pair COMMAND go2cpp_park_wake_pair)
    set_tests_properties(go2cpp_park_wake_pair PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_resource_history_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_resource_history_stress.cpp)
    target_link_libraries(go2cpp_resource_history_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_resource_history_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_resource_history_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_resource_history_stress COMMAND go2cpp_resource_history_stress)
    set_tests_properties(go2cpp_resource_history_stress PROPERTIES TIMEOUT 120)

    # ---- 回放 sink 生命周期回归（P2-09 #2）----
    # tests/debug/run_replay_sink_lifetime.sh 的同源 CMake 注册：只依赖
    # debug_event_ring.cpp 与头文件，不链接 go2cpp_runtime；因此 target 级打开
    # GO2CPP_DEBUG_DUMP=1，默认（DEBUG_DUMP=OFF）构建也能编译并跑该用例。
    add_executable(go2cpp_debug_replay_lifetime_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_replay_sink_lifetime.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/debug/debug_event_ring.cpp)
    target_compile_definitions(go2cpp_debug_replay_lifetime_test PRIVATE
        GO2CPP_DEBUG_DUMP=1)
    target_include_directories(go2cpp_debug_replay_lifetime_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_debug_replay_lifetime_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    target_link_libraries(go2cpp_debug_replay_lifetime_test PRIVATE
        Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME go2cpp_debug_replay_lifetime_test
             COMMAND go2cpp_debug_replay_lifetime_test)
    set_tests_properties(go2cpp_debug_replay_lifetime_test
                         PROPERTIES TIMEOUT 120)

    # ---- SUBSCRIBE 实时推送 demo（仅 GO2CPP_DEBUG_DUMP=ON）----
    # 不注册 ctest（保持用例总数不变）：由 tests/debug/run_subscribe_demo.sh
    # 在测试脚本里做端到端演示与验收。
    if (GO2CPP_DEBUG_DUMP)
        add_executable(go2cpp_debug_subscribe_demo
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/debug_subscribe_demo.cpp)
        target_link_libraries(go2cpp_debug_subscribe_demo PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_debug_subscribe_demo PRIVATE
            ${GO2CPP_WARN_FLAGS})
    endif()
    # ---- 全链路追踪场景（仅 GO2CPP_DEBUG_DUMP=ON）----
    # ≥4 Fiber × channel/mutex/timer/select/PC，跑 10s 后抓取 6 个 JSON 视图。
    # 默认构建只编译 demo、不注册 ctest；增强构建下由 scenario-full-trace
    # 经 tests/scenarios/run_full_trace_ctest.sh 执行（见文件末尾注册段）。
    if (GO2CPP_DEBUG_DUMP)
        add_executable(go2cpp_full_trace_scenario
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/full_trace/full_trace_scenario.cpp)
        target_link_libraries(go2cpp_full_trace_scenario PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_full_trace_scenario PRIVATE
            ${GO2CPP_WARN_FLAGS})
    endif()
    # ---- 真实场景：100+ HTTP client 并发 → 锁顺序死锁 → Doctor 受控解锁 ----
    # 需要 DebugServer（dump/事件环）与 Doctor（等待图/force-unlock）同时在线。
    # 默认构建只编译 demo、不注册 ctest；增强构建下由 scenario-deadlock-routes
    # 经 tests/scenarios/run_deadlock_routes_ctest.sh 执行。
    if (GO2CPP_DEBUG_DUMP AND GO2CPP_DIAGNOSTIC)
        add_executable(go2cpp_deadlock_routes
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/deadlock_routes/deadlock_routes_server.cpp)
        target_link_libraries(go2cpp_deadlock_routes PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_deadlock_routes PRIVATE
            ${GO2CPP_WARN_FLAGS})
    endif()
    # ---- 场景：锁顺序死锁 → Doctor ctx.cancel → ContextRollback undo 解死锁 ----
    # 演示「取消等待 + 回滚释放已持锁」，与 mutex-unlock --force 的 stale 路径
    # 对照。默认构建不注册；增强构建下由 scenario-ctx-cancel 经
    # tests/scenarios/run_ctx_cancel_ctest.sh 执行。
    if (GO2CPP_DEBUG_DUMP AND GO2CPP_DIAGNOSTIC)
        add_executable(go2cpp_ctx_cancel_rollback
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/ctx_cancel_rollback/ctx_cancel_rollback_demo.cpp)
        target_link_libraries(go2cpp_ctx_cancel_rollback PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_ctx_cancel_rollback PRIVATE
            ${GO2CPP_WARN_FLAGS})
    endif()
    # ---- 场景：channel 互等死锁 → select 语义恢复（timeout / multi / default）----
    # 不依赖 Doctor；只用 channel + select。默认构建只编译 demo、不注册 ctest；
    # 增强构建下由 scenario-channel-deadlock 执行（见文件末尾注册段）。
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_channel_deadlock
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/channel_deadlock/channel_deadlock_demo.cpp)
    target_link_libraries(go2cpp_channel_deadlock PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_channel_deadlock PRIVATE
        ${GO2CPP_WARN_FLAGS})
    endif()
    add_test(NAME go2cpp_tests COMMAND go2cpp_tests)

    # ---- 场景：channel 互等死锁 → select 语义恢复（timeout / multi / default）----
    # 不依赖 Doctor / CLI / DEBUG_DUMP，只需要 go2cpp_channel_deadlock 与 bash。
    # 审计 audit-base-channel.md C5：原先只在 GO2CPP_BUILD_ENHANCED 注册，
    # 默认测试构建永不运行；且缺 demo 时脚本 exit 77 被当成 SKIP。现在默认
    # 测试构建也注册，--ctest 下缺 demo 由脚本按失败上报（见 C5 修复）。
    # 本用例使默认测试构建的 ctest 用例数 +1（审计记录原为 130）。
    # Windows：脚本依赖 POSIX shell，C19 实测 Git Bash 无法打开 E:/... 的
    # .sh 路径；且被测 demo 目标本身已在 WIN32 下不构建。按 WIN32 在 CMake
    # 层不注册（不是「注册了再 SKIP」），Linux/POSIX 注册不变。
    if (NOT WIN32)
    add_test(NAME scenario-channel-deadlock
             COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/channel_deadlock/run_channel_deadlock.sh --ctest)
    set_tests_properties(scenario-channel-deadlock PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 300)
    endif()

    # 回放 v5 压力/一致性测试（独立入口）：合成场景默认构建可跑；真实原语
    # 场景需要 GO2CPP_REPLAY=ON（否则测试内部自动 skip 并记为 PASS）。
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_replay_v5_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_rwmutex_replay.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_cv_replay.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_waitgroup_replay.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_io_replay.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/test_mixed_v5_replay.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay/replay_v5_stress_main.cpp)
    target_link_libraries(go2cpp_replay_v5_stress PRIVATE
        go2cpp_runtime go2cpp_replay_core)
    target_include_directories(go2cpp_replay_v5_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_replay_v5_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_replay_v5_stress COMMAND go2cpp_replay_v5_stress)
    endif()

    # 并发原语复杂场景 / 随机 fuzz / 死锁检测（正确性）。
    add_executable(go2cpp_concurrency_combinations
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_concurrency_combinations.cpp)
    target_link_libraries(go2cpp_concurrency_combinations PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_concurrency_combinations PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_concurrency_combinations PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_concurrency_combinations COMMAND go2cpp_concurrency_combinations)
    set_tests_properties(go2cpp_concurrency_combinations PROPERTIES TIMEOUT 120)

    add_executable(go2cpp_concurrency_fuzz
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_concurrency_fuzz.cpp)
    target_link_libraries(go2cpp_concurrency_fuzz PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_concurrency_fuzz PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_concurrency_fuzz PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_concurrency_fuzz COMMAND go2cpp_concurrency_fuzz)
    set_tests_properties(go2cpp_concurrency_fuzz PROPERTIES TIMEOUT 180)

    # Cross-platform fiber guard tests: the same source file is compiled and
    # executed on Windows and Linux (platform differences live in #if blocks).
    add_executable(go2cpp_fiber_cross_platform
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_fiber_cross_platform.cpp)
    target_link_libraries(go2cpp_fiber_cross_platform PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_fiber_cross_platform PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_fiber_cross_platform PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    # 测试要按后端分流断言（native 跨线程必须 Failed，asm 必须迁移成功）。
    # GO2CPP_FIBER_BACKEND_ASM 在 go2cpp_fiber 上是 PRIVATE（不污染使用方），
    # 所以只给这个测试目标单独补一份。
    if (WIN32 AND GO2CPP_FIBER_BACKEND STREQUAL "asm")
        target_compile_definitions(go2cpp_fiber_cross_platform
                                   PRIVATE GO2CPP_FIBER_BACKEND_ASM=1)
    endif()
    if (WIN32)
        target_link_libraries(go2cpp_fiber_cross_platform PRIVATE psapi)
    endif()
    add_test(NAME go2cpp_fiber_cross_platform
             COMMAND go2cpp_fiber_cross_platform)
    set_tests_properties(go2cpp_fiber_cross_platform PROPERTIES TIMEOUT 180)

    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_deadlock_detection
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_deadlock_detection.cpp)
    target_link_libraries(go2cpp_deadlock_detection PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_deadlock_detection PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_deadlock_detection PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_deadlock_detection COMMAND go2cpp_deadlock_detection)
    set_tests_properties(go2cpp_deadlock_detection PROPERTIES TIMEOUT 120)
    endif()

    # debug 记录正确性（ON 构建验证事件守恒/配对/采样语义；OFF 构建验证零记录契约）。
    add_executable(go2cpp_debug_record_correctness
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_record_correctness.cpp)
    target_link_libraries(go2cpp_debug_record_correctness PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_debug_record_correctness PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_debug_record_correctness PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_debug_record_correctness COMMAND go2cpp_debug_record_correctness)
    set_tests_properties(go2cpp_debug_record_correctness PROPERTIES TIMEOUT 120)

    # debug 端到端 6 场景基准（bench 惯例：只注册可执行目标，不注册 ctest）：
    # 事件写入 / events dump / runtime dump / 资源注册 / 资源快照 / 一致性探针。
    # 仅 GO2CPP_DEBUG_DUMP=ON 的构建有意义（OFF 构建事件环为空操作）；
    # Windows 无 POSIX 计时/脚本口径，显式排除。运行：
    #   taskset -c 2 <build>/go2cpp_bench_debug_overhead [N] [ROUNDS]
    if (GO2CPP_DEBUG_DUMP AND NOT WIN32)
        add_executable(go2cpp_bench_debug_overhead
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/bench_debug_overhead.cpp)
        target_link_libraries(go2cpp_bench_debug_overhead PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_bench_debug_overhead PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()

    # Cross-platform debug contract tests (uses no POSIX headers, so it is
    # built on Windows as well):
    # - Windows: RegisterTimer must fail explicitly (DebugServer has no
    #   implementation there); its declaration is checked at compile time.
    # - POSIX: DebugServer is callable; OFF builds report "debug-dump-disabled".
    # - EventRing overwrite semantics run in both GO2CPP_DEBUG_DUMP configs
    #   (disabled contract vs. enabled 256/64 ring overwrite).
    add_executable(go2cpp_debug_platform_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_platform.cpp)
    target_link_libraries(go2cpp_debug_platform_test PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_debug_platform_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_debug_platform_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_debug_platform_test COMMAND go2cpp_debug_platform_test)
    set_tests_properties(go2cpp_debug_platform_test PROPERTIES TIMEOUT 120)
    # 资源表 owner/泄漏/TLS 版本缓存：三个自带 main 的独立测试（九阶段重滚 2026-11-29）。
    # 资源表 owner/泄漏/TLS 版本缓存测试依赖 GO2CPP_DEBUG_DUMP 构建（owner 检查
    # 与 EventRing 链接在该选项下才启用）；关闭时不注册，避免「测试跑但检查恒 0」。
    if (GO2CPP_DEBUG_DUMP)
    foreach(_dbg_test owner leak cache)
        add_executable(go2cpp_debug_${_dbg_test}_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_${_dbg_test}.cpp)
        target_link_libraries(go2cpp_debug_${_dbg_test}_test PRIVATE go2cpp_runtime)
        target_include_directories(go2cpp_debug_${_dbg_test}_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_compile_options(go2cpp_debug_${_dbg_test}_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_debug_${_dbg_test}_test COMMAND go2cpp_debug_${_dbg_test}_test)
        set_tests_properties(go2cpp_debug_${_dbg_test}_test PROPERTIES TIMEOUT 120)
    endforeach()
    endif()
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    set_tests_properties(go2cpp_replay_v5_stress PROPERTIES TIMEOUT 300)
    endif()
    # 超时从 30 -> 60 -> 120：go2cpp_tests 是全部单元测试的集合。
    # 随调试模块陆续新增测试（debug_* 七个）后整体耗时约 18~30s，且**偶发**更高：
    # 实测撞过两次 Timeout（一次与 build-bench 并行、一次原因不明），
    # 而单独复跑每次都能在 30s 左右通过。为了不让偶发抖动把整条 CI 判成失败，
    # 余量从 120s 统一到 300s —— 注意这**不是**在掩盖真实性能退化：
    # 若真的持续变慢，300s 同样会被打爆，只是不再因一次抖动就误报。
    # P2 复核（2026-10-30）：审计台账记为「单体无 TIMEOUT」，实际此处
    # 一直有 120s；为慢机器/并行构建留余量，统一到 300s（与其它压测一致）。
    set_tests_properties(go2cpp_tests PROPERTIES TIMEOUT 300)
    # T-08 回归：未知的 GO2CPP_TEST_FILTER 必须被拒绝。此前它会静默跑 0 个模块
    # 却返回 0，把「空跑」伪装成「通过」。
    # 用 `sh -c` 把「退出码必须是 2」显式断言出来，而不是用 WILL_FAIL：
    # 后者与 PASS_REGULAR_EXPRESSION 会互相反转（正则匹配=通过，WILL_FAIL 再反转
    # 一次=失败），实测该组合无法表达「退出码非零且输出含指定信息」。
    add_test(NAME go2cpp_unknown_filter_rejected
             COMMAND sh -c "GO2CPP_TEST_FILTER=__no_such_module__ $<TARGET_FILE:go2cpp_tests>; test $? -eq 2")
    set_tests_properties(go2cpp_unknown_filter_rejected PROPERTIES
        PASS_REGULAR_EXPRESSION "未匹配任何测试模块"
        TIMEOUT 30)
    # 配对验证：已知的 filter 仍然只跑该模块并正常通过。
    add_test(NAME go2cpp_known_filter_runs COMMAND go2cpp_tests)
    set_tests_properties(go2cpp_known_filter_runs PROPERTIES
        ENVIRONMENT "GO2CPP_TEST_FILTER=error"
        PASS_REGULAR_EXPRESSION "error values and chains"
        TIMEOUT 30)
    # 可变长栈专项：go2cpp_tests 内的 fiber_growable 模块已经包含在 test #1
    # 的全量运行里；这里再单独注册一条 ctest，失败时能直接定位到栈增长，
    # 而不是看到整个 go2cpp_tests 超时/崩溃。复用同一二进制避免再链接一份
    # runtime；filter 入口与 go2cpp_known_filter_runs 的机制一致。
    #
    # 不要加 PASS_REGULAR_EXPRESSION（P1-2）：CTest 在输出匹配时会忽略
    # 进程退出码，而模块第一行 announce 在任何断言之前输出，于是任何
    # GO2CPP_CHECK 失败都会被吞成 Passed。这里只依赖退出码判定。
    # Windows 没有 growable stack（test_main.cpp:130 的 #if !defined(_WIN32) 排除该模块），
    # 无条件注册会让 filter 匹配不到任何测试模块 -> rc=2（既有 bug，17a43cc 起）。
    if (NOT WIN32)
        add_test(NAME go2cpp_fiber_growable_stack COMMAND go2cpp_tests)
        set_tests_properties(go2cpp_fiber_growable_stack PROPERTIES
            ENVIRONMENT "GO2CPP_TEST_FILTER=fiber_growable"
            TIMEOUT 120)
    endif()

    add_executable(go2cpp_scheduler_smoke
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/scheduler_smoke.cpp)
    target_compile_definitions(go2cpp_scheduler_smoke PRIVATE
        GO2CPP_SCHEDULER_SMOKE_MAIN=1)
    target_link_libraries(go2cpp_scheduler_smoke PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_scheduler_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_scheduler_smoke PRIVATE
        ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_scheduler_smoke COMMAND go2cpp_scheduler_smoke)
    set_tests_properties(go2cpp_scheduler_smoke PROPERTIES TIMEOUT 30)

    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_high_load_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/high_load_stress.cpp)
    target_link_libraries(go2cpp_high_load_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_high_load_stress PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_high_load_stress PRIVATE
        ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_high_load_stress COMMAND go2cpp_high_load_stress)
    endif()

    add_executable(go2cpp_timer_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_timer_stress.cpp)
    target_link_libraries(go2cpp_timer_stress PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_timer_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_timer_stress COMMAND go2cpp_timer_stress)
    set_tests_properties(go2cpp_timer_stress PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_state_machine
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_state_machine.cpp)
    target_link_libraries(go2cpp_state_machine PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_state_machine PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_state_machine COMMAND go2cpp_state_machine)
    set_tests_properties(go2cpp_state_machine PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_scheduler_queue_latency
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_scheduler_queue_latency.cpp)
    target_link_libraries(go2cpp_scheduler_queue_latency PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_scheduler_queue_latency PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_scheduler_queue_latency
             COMMAND go2cpp_scheduler_queue_latency)
    set_tests_properties(go2cpp_scheduler_queue_latency PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_hpack_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp)
    target_include_directories(go2cpp_hpack_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_hpack_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_hpack_test COMMAND go2cpp_hpack_test)
    set_tests_properties(go2cpp_hpack_test PROPERTIES TIMEOUT 180)

    add_executable(go2cpp_frame_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp)
    target_include_directories(go2cpp_frame_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_frame_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_frame_test COMMAND go2cpp_frame_test)
    set_tests_properties(go2cpp_frame_test PROPERTIES TIMEOUT 180)

    add_executable(go2cpp_stream_state_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_stream_state.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
    target_include_directories(go2cpp_stream_state_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_stream_state_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_stream_state_test COMMAND go2cpp_stream_state_test)
    set_tests_properties(go2cpp_stream_state_test PROPERTIES TIMEOUT 180)

    # TLS/ALPN 测试由 `openssl s_server` 提供对端，属非 hermetic 测试。
    # scripts/verify_tls_alpn.sh 自包含（自签证书、起停 s_server），故注册
    # 为 ctest；脚本缺 openssl 时 exit 0，为避免把「跳过」误报为通过，
    # 仅在 UNIX 且 configure 期找到 openssl 时注册。
    # 参数约定：位置参数 1 = 端口；BUILD_DIR 环境变量 = 构建目录。
    add_executable(go2cpp_tls_alpn_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_tls_alpn.cpp)
    target_link_libraries(go2cpp_tls_alpn_test PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_tls_alpn_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    find_program(GO2CPP_OPENSSL_EXECUTABLE openssl)
    if(UNIX AND GO2CPP_OPENSSL_EXECUTABLE)
        add_test(NAME go2cpp_tls_alpn
            COMMAND ${CMAKE_COMMAND} -E env
                BUILD_DIR=${CMAKE_BINARY_DIR}
                bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_tls_alpn.sh 18443)
        set_tests_properties(go2cpp_tls_alpn PROPERTIES
            TIMEOUT 120
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    endif()

    add_executable(go2cpp_connection_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
    target_include_directories(go2cpp_connection_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_connection_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_connection_test COMMAND go2cpp_connection_test)
    set_tests_properties(go2cpp_connection_test PROPERTIES TIMEOUT 180)

    # ---- os 模块（开荒版）：文件 + 环境变量 + 命令行参数 ----
    # 链接 go2cpp_os 库（含 proc/io_capability 等多进程依赖），不再直接编 os 源。
    add_executable(go2cpp_os_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/os/test_os_file.cpp)
    target_include_directories(go2cpp_os_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_os_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    target_link_libraries(go2cpp_os_test PRIVATE go2cpp_os go2cpp_config)
    add_test(NAME go2cpp_os_test COMMAND go2cpp_os_test)
    set_tests_properties(go2cpp_os_test PROPERTIES TIMEOUT 180)

    # 链接 go2cpp_os 库（含 proc/io_capability 等多进程依赖），不再直接编 os 源。
    add_executable(go2cpp_os_dir_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/os/test_os_dir.cpp)
    target_include_directories(go2cpp_os_dir_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_os_dir_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    target_link_libraries(go2cpp_os_dir_test PRIVATE go2cpp_os go2cpp_config)
    add_test(NAME go2cpp_os_dir_test COMMAND go2cpp_os_dir_test)
    set_tests_properties(go2cpp_os_dir_test PROPERTIES TIMEOUT 180)
    # ---- os 跨平台契约测试（两平台都跑，不跳过）----
    # Windows 侧占位实现必须返回明确错误（kUnsupported + ENOSYS），
    # 绝不允许空 TU / 静默成功；本目标在 Windows 上也注册并执行。
    add_executable(go2cpp_os_platform_contract_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/os/test_os_platform_contract.cpp)
    target_link_libraries(go2cpp_os_platform_contract_test PRIVATE go2cpp_os go2cpp_config)
    add_test(NAME go2cpp_os_platform_contract_test
             COMMAND go2cpp_os_platform_contract_test)
    set_tests_properties(go2cpp_os_platform_contract_test PROPERTIES TIMEOUT 120)

    # 进程后端：Linux 真跑 Spawn/Wait/Kill/Run；Windows 断言
    # DefaultProcessBackend() 非空且所有操作显式失败（绝不返回 nullptr）。
    add_executable(go2cpp_os_proc_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/os/test_os_proc.cpp)
    target_link_libraries(go2cpp_os_proc_test PRIVATE go2cpp_os go2cpp_config)
    add_test(NAME go2cpp_os_proc_test COMMAND go2cpp_os_proc_test)
    set_tests_properties(go2cpp_os_proc_test PROPERTIES TIMEOUT 120)


    # 链接 go2cpp_os 库（含 proc/io_capability 等多进程依赖），不再直接编 os 源。
    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        add_executable(go2cpp_os_hook_conflict_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/os/test_os_hook_conflict.cpp)
        target_link_libraries(go2cpp_os_hook_conflict_test PRIVATE
            go2cpp_os go2cpp_config go2cpp_hook)
    target_compile_options(go2cpp_os_hook_conflict_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_os_hook_conflict_test COMMAND go2cpp_os_hook_conflict_test)
    set_tests_properties(go2cpp_os_hook_conflict_test PROPERTIES TIMEOUT 120)
    else()
        message(STATUS "skip go2cpp_os_hook_conflict_test (GO2CPP_WITH_HOOK=OFF)")
    endif()


    # ---- SocketDebug 最小实现：per-fd 计数 / 256 条事件环 / 关闭归档 ----
    # 独立可执行文件而不并入 go2cpp_tests：避免改 tests/test_main.cpp，
    # 失败时也能单独定位。OFF 构建同样注册——测试会断言「编译期关闭」契约
    # （Enabled() 恒 false、Snapshot 为空、无 SocketDebug 符号），
    # 于是两种构建各有可执行的回归，而不是「OFF 就不测」。
    add_executable(go2cpp_socket_debug_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_socket_debug.cpp)
    target_link_libraries(go2cpp_socket_debug_test PRIVATE go2cpp_network)
    target_include_directories(go2cpp_socket_debug_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(go2cpp_socket_debug_test PRIVATE
        GO2CPP_DEBUG_SOCKET=$<BOOL:${GO2CPP_DEBUG_SOCKET}>)
    target_compile_options(go2cpp_socket_debug_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_socket_debug_test COMMAND go2cpp_socket_debug_test)
    set_tests_properties(go2cpp_socket_debug_test PROPERTIES TIMEOUT 180)

    # ---- T3 network public API 补测：独立 main，单独 target，不塞进 go2cpp_tests ----
    add_executable(go2cpp_network_api_coverage_t3_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_api_coverage_t3.cpp)
    target_link_libraries(go2cpp_network_api_coverage_t3_test PRIVATE go2cpp_network)
    target_compile_options(go2cpp_network_api_coverage_t3_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_network_api_coverage_t3_test
             COMMAND go2cpp_network_api_coverage_t3_test)
    set_tests_properties(go2cpp_network_api_coverage_t3_test PROPERTIES TIMEOUT 120)

    # ---- 批量 syscall（recvmmsg/sendmmsg）与零拷贝（sendfile）----
    # 独立可执行：自带 main，覆盖批量收发、超时/取消、Fiber 内使用、
    # 300 轮随机与 5 个真实场景；不并入 go2cpp_tests，失败时能单独定位。
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_net_batch_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_net_batch.cpp)
    target_link_libraries(go2cpp_net_batch_test PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_net_batch_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_net_batch_test COMMAND go2cpp_net_batch_test)
    set_tests_properties(go2cpp_net_batch_test PROPERTIES TIMEOUT 300)
    endif()

    # 批量/零拷贝基准：不注册 ctest（耗时、随机器负载变化），需要时手动
    # `ninja bench_net_batch && ./bench_net_batch`，结果写 /tmp/net_batch_bench.tsv。
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(bench_net_batch
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/bench_net_batch.cpp)
    target_link_libraries(bench_net_batch PRIVATE go2cpp_runtime)
    target_compile_options(bench_net_batch PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    # B1：ws/sse/http2 本地最小基准（socketpair + 内存编解码，无 TLS/外部服务）。
    # 不注册 ctest（耗时、随机器负载变化）；手动运行：
    #   ninja -C .build-netbench go2cpp_bench_net_protocols
    #   taskset -c 2 ./.build-netbench/go2cpp_bench_net_protocols 200000 3
    add_executable(go2cpp_bench_net_protocols
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/bench_net_protocols.cpp)
    target_link_libraries(go2cpp_bench_net_protocols PRIVATE go2cpp_network)
    target_compile_options(go2cpp_bench_net_protocols PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()

    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        add_executable(go2cpp_hook_ops_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hook_ops.cpp)
        target_link_libraries(go2cpp_hook_ops_test PRIVATE go2cpp_hook)
        target_compile_options(go2cpp_hook_ops_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_hook_ops_test COMMAND go2cpp_hook_ops_test)
        set_tests_properties(go2cpp_hook_ops_test PROPERTIES TIMEOUT 120)
    else()
        message(STATUS "skip go2cpp_hook_ops_test (GO2CPP_WITH_HOOK=OFF)")
    endif()

    # hook 三条 P0 回归（HOOK-01/02/03）：
    #   - SO_RCVTIMEO/SO_SNDTIMEO 超时必须返回 EAGAIN（非阻塞语义）；
    #   - 白名单外 ioctl 必须透传内核，不得伪造 ENOTSUP；
    #   - EINTR 重试预算有限（kEintrRetryLimit）。
    # 链接 go2cpp_hook 即可让测试进程的 recv/send/ioctl 解析到 interposer。
    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        add_executable(go2cpp_hook_p0_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hook_p0.cpp)
        target_link_libraries(go2cpp_hook_p0_test PRIVATE go2cpp_hook)
    target_compile_options(go2cpp_hook_p0_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_hook_p0_test COMMAND go2cpp_hook_p0_test)
        set_tests_properties(go2cpp_hook_p0_test PROPERTIES TIMEOUT 120)
    else()
        message(STATUS "skip go2cpp_hook_p0_test (GO2CPP_WITH_HOOK=OFF)")
    endif()

    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
    add_executable(go2cpp_hook_raw_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hook_raw.cpp)
    target_include_directories(go2cpp_hook_raw_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_hook_raw_test PRIVATE
        go2cpp_hook go2cpp_io go2cpp_scheduler go2cpp_fiber
        go2cpp_sync go2cpp_error)
    target_compile_options(go2cpp_hook_raw_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_hook_raw_test COMMAND go2cpp_hook_raw_test)
    set_tests_properties(go2cpp_hook_raw_test PROPERTIES TIMEOUT 120)
    else()
        message(STATUS "skip go2cpp_hook_raw_test (GO2CPP_WITH_HOOK=OFF)")
    endif()

    # hook 正确性验证：结合 os::File / hook / 网络 socket，用心跳 Fiber 判定
    # 「park 了 Fiber」还是「阻塞了 worker」。验证使用者的红线：
    # hook 绝不能影响正常的系统调用（非 socket fd 必须零影响）。
    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
    add_executable(go2cpp_hook_correctness_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hook_correctness.cpp)
    target_include_directories(go2cpp_hook_correctness_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_hook_correctness_test PRIVATE
        go2cpp_hook go2cpp_os go2cpp_io go2cpp_network go2cpp_config
        go2cpp_scheduler go2cpp_fiber go2cpp_sync go2cpp_error)
    target_compile_options(go2cpp_hook_correctness_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_hook_correctness_test COMMAND go2cpp_hook_correctness_test)
    set_tests_properties(go2cpp_hook_correctness_test PROPERTIES TIMEOUT 180)
    else()
        message(STATUS "skip go2cpp_hook_correctness_test (GO2CPP_WITH_HOOK=OFF)")
    endif()


    # nanosleep / usleep / clock_nanosleep 的 hook 行为：Fiber 里应 park，
    # 普通线程里真阻塞；clock_nanosleep 还要验证 TIMER_ABSTIME 的两种分支。
    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        add_executable(go2cpp_hook_sleep_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_hook_sleep.cpp)
        target_link_libraries(go2cpp_hook_sleep_test PRIVATE
            go2cpp::runtime go2cpp_hook pthread)
        target_include_directories(go2cpp_hook_sleep_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_test(NAME go2cpp_hook_sleep_test COMMAND go2cpp_hook_sleep_test)
        set_tests_properties(go2cpp_hook_sleep_test PROPERTIES TIMEOUT 180)
    else()
        message(STATUS "skip go2cpp_hook_sleep_test (GO2CPP_WITH_HOOK=OFF)")
    endif()


    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        add_executable(go2cpp_fiber_transport_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_fiber_transport.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/connection.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
        target_include_directories(go2cpp_fiber_transport_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(go2cpp_fiber_transport_test PRIVATE
            go2cpp_scheduler go2cpp_network go2cpp_io go2cpp_hook
            go2cpp_fiber go2cpp_sync)
        target_compile_options(go2cpp_fiber_transport_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_fiber_transport_test
                 COMMAND go2cpp_fiber_transport_test)
        set_tests_properties(go2cpp_fiber_transport_test PROPERTIES TIMEOUT 180)
    else()
        message(STATUS "skip go2cpp_fiber_transport_test (GO2CPP_WITH_HOOK=OFF)")
    endif()

    # ---- HTTP/2 压力与边界测试（子代理新增）----
    add_executable(go2cpp_http2_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_http2_stress.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
    target_include_directories(go2cpp_http2_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_http2_stress PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_http2_stress COMMAND go2cpp_http2_stress)
    set_tests_properties(go2cpp_http2_stress PROPERTIES TIMEOUT 300)

    # TODO(windows): test_http2_boundary.cpp 用 fork/waitpid/kill 在子进程里
    # 跑「必须不崩溃」的用例；MSVC 没有这些 API，需要改用 CreateProcess 或
    # Job Object 重写隔离逻辑。见 docs/plans/windows-autopilot.md 的 R5。
    if (NOT WIN32)
    add_executable(go2cpp_http2_boundary
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_http2_boundary.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
    target_include_directories(go2cpp_http2_boundary PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_http2_boundary PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_http2_boundary COMMAND go2cpp_http2_boundary)
    set_tests_properties(go2cpp_http2_boundary PROPERTIES TIMEOUT 180)
    endif()

    # ---- 状态机穷举矩阵（状态机正确性 + 并发风险审查新增）----
    # 说明：矩阵测试按「N 状态 x M 事件」逐格断言合法/非法转移；复现测试
    # 断言期望语义，缺陷修复前用 DISABLED 注册，避免把已知缺陷算成回归。
    add_executable(go2cpp_state_matrix
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_state_machine_matrix.cpp)
    target_link_libraries(go2cpp_state_matrix PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_state_matrix PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_state_matrix COMMAND go2cpp_state_matrix)
    set_tests_properties(go2cpp_state_matrix PROPERTIES TIMEOUT 300)

    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_http2_state_matrix
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_http2_state_matrix.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
    target_include_directories(go2cpp_http2_state_matrix PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_http2_state_matrix PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_http2_state_matrix PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_http2_state_matrix COMMAND go2cpp_http2_state_matrix)
    set_tests_properties(go2cpp_http2_state_matrix PROPERTIES TIMEOUT 300)
    endif()

    add_executable(go2cpp_http2_state_desync_repro
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_http2_state_desync_repro.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/connection.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/hpack.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/huffman.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/network/http2/stream_state.cpp)
    target_include_directories(go2cpp_http2_state_desync_repro PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_http2_state_desync_repro PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_http2_state_desync_repro PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_http2_state_desync_repro
             COMMAND go2cpp_http2_state_desync_repro)
    # R1/R2/R13 修复后已转正：本测试从"缺陷复现"变成"回归测试"，
    # 任何一条断言回退都会让 ctest 直接失败。
    set_tests_properties(go2cpp_http2_state_desync_repro PROPERTIES
        TIMEOUT 120)

    # ---- log 缓冲区与 Formatter（子代理新增）----
    add_executable(go2cpp_log_buffer_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/logging/test_log_buffer.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/logging/log.cpp)
    target_include_directories(go2cpp_log_buffer_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_log_buffer_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_log_buffer_test COMMAND go2cpp_log_buffer_test)
    set_tests_properties(go2cpp_log_buffer_test PROPERTIES TIMEOUT 120)



    # ---- math / math/rand 模块（math 委托 libm；rand 为 xoshiro256**）----
    # 两个目标只链接各自的模块库，不拖入整个 runtime：math/rand 是基础库，
    # 测试也应当能在最小依赖下独立编译运行。
    add_executable(go2cpp_math_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/math/test_math.cpp)
    target_link_libraries(go2cpp_math_test PRIVATE go2cpp_math)
    target_compile_options(go2cpp_math_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_math_test COMMAND go2cpp_math_test)
    # 内含 5 轮微基准（nanosecond 级 ns/op）；与并行测试同跑时会被抢占核，
    # 导致 bench2 段的稳定性断言偶发失败（2026-11-29 全量 ctest 抓到一次）。
    # RUN_SERIAL 让该测试独占运行窗口，其他测试等它结束。
    set_tests_properties(go2cpp_math_test PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)

    add_executable(go2cpp_rand_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/math/test_rand.cpp)
    target_link_libraries(go2cpp_rand_test PRIVATE go2cpp_rand)
    target_compile_options(go2cpp_rand_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_rand_test COMMAND go2cpp_rand_test)
    set_tests_properties(go2cpp_rand_test PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)

    # ---- path / path/filepath 模块 ----
    # path 是纯字符串模块，测试不拖入 runtime；filepath 测试走真实文件系统。
    # 对拍数据由 tests/path/scripts/cross_check.py 生成（Go path.Clean 为 oracle），
    # 平时 ctest 只读数据文件，不依赖本机安装 Go。
    add_executable(go2cpp_path_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/path/test_path.cpp)
    target_link_libraries(go2cpp_path_test PRIVATE go2cpp_path)
    target_compile_definitions(go2cpp_path_test PRIVATE
        GO2CPP_PATH_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/path/testdata")
    target_compile_options(go2cpp_path_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_path_test COMMAND go2cpp_path_test)
    set_tests_properties(go2cpp_path_test PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_path_filepath_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/path/test_path_filepath.cpp)
    target_link_libraries(go2cpp_path_filepath_test PRIVATE go2cpp_path)
    target_compile_options(go2cpp_path_filepath_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_path_filepath_test COMMAND go2cpp_path_filepath_test)
    set_tests_properties(go2cpp_path_filepath_test PROPERTIES TIMEOUT 300)

    # ---- path 跨平台测试（第三个目标）----
    # 补 test_path_filepath.cpp 未守住的平台语义：CleanWindows 的 `..` 回退
    # （曾产出 `a\\c`）、Match 的 escape_enabled（Windows 上 `\` 是分隔符不是
    # 转义符，曾让所有含 `\` 的 Glob 返回空）、SplitList 的 `;`/`:`、Abs 的
    # GetCurrentDirectoryW 两阶段 + UTF-8 转换、盘符/UNC 的 VolumeName/Dir/
    # Base/Ext。同一份源码两平台都编、都跑，平台差异在测试内部用
    # #if defined(_WIN32) 处理；6 处与 Go 1.4 的边界差异标为 known-diff C.28
    # （断言当前行为，注释里写明 Go 期望值，修实现后翻转即可）。
    # 前置条件：无。
    add_executable(go2cpp_path_cross_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/path/test_path_cross.cpp)
    target_link_libraries(go2cpp_path_cross_test PRIVATE go2cpp_path)
    target_compile_options(go2cpp_path_cross_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_path_cross_test COMMAND go2cpp_path_cross_test)
    set_tests_properties(go2cpp_path_cross_test PROPERTIES TIMEOUT 300)

    # ---- container 模块：Heap / List / Ring ----
    # 纯模板容器，测试直接编译头文件；含单元、随机、6 个真实场景与 1M 规模压测。
    add_executable(go2cpp_container_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/container_test_main.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_heap.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_list.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_ring.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_random.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_scenarios.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_stress.cpp)
    target_include_directories(go2cpp_container_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_container_test PRIVATE go2cpp_container)
    target_compile_options(go2cpp_container_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_container_test COMMAND go2cpp_container_test)
    set_tests_properties(go2cpp_container_test PROPERTIES TIMEOUT 300)

    # ---- KInline 内联容器（独立 main）：STL 对拍 / 零分配 / 算法与适配器 ----
    # 只新增目标与用例，不改动上面的 go2cpp_container_test。
    add_executable(go2cpp_kinline_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/container/test_kinline.cpp)
    target_include_directories(go2cpp_kinline_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_kinline_test PRIVATE go2cpp_container)
    target_compile_options(go2cpp_kinline_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    # P2：测试专用分配失败注入，仅本目标；生产目标不定义该宏。
    target_compile_definitions(go2cpp_kinline_test PRIVATE
        GO2CPP_KINLINE_TEST_ALLOC_INJECTION=1)
    add_test(NAME go2cpp_kinline_test COMMAND go2cpp_kinline_test)
    set_tests_properties(go2cpp_kinline_test PROPERTIES TIMEOUT 300)

    # KInline bench：只构建、不注册 ctest（避免把基准时间计入测试集）。
    add_executable(go2cpp_kinline_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/bench_kinline.cpp)
    target_include_directories(go2cpp_kinline_bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_kinline_bench PRIVATE go2cpp_container)
    target_compile_options(go2cpp_kinline_bench PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    # ---- go2cpp::KInlineVector / KInlineStack（tests/tools 迁移版，独立 main）----
    # tests/tools/test_k_inline.cpp 自带 main，不能并入 go2cpp_tests（会重复
    # main）；此前未注册任何 target/ctest（tests/json 下的
    # test_k_inline_{stack,vector} 是另外两份文件）。头文件只依赖标准库，
    # 故只需 include 目录，无需链接 go2cpp 库。
    add_executable(go2cpp_tools_k_inline_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_k_inline.cpp)
    target_include_directories(go2cpp_tools_k_inline_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_tools_k_inline_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    # 用例名带 tools_ 前缀：避免 ctest -R test_k_inline 误匹配 json 的两个用例。
    add_test(NAME go2cpp_tools_k_inline_test
             COMMAND go2cpp_tools_k_inline_test)
    set_tests_properties(go2cpp_tools_k_inline_test PROPERTIES TIMEOUT 120)

    add_executable(go2cpp_config_registry_macro_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_registry_macro.cpp)
    target_link_libraries(go2cpp_config_registry_macro_test PRIVATE go2cpp_config)
    target_compile_options(go2cpp_config_registry_macro_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_config_registry_macro_test
             COMMAND go2cpp_config_registry_macro_test)
    set_tests_properties(go2cpp_config_registry_macro_test PROPERTIES TIMEOUT 120)

    # ---- config 文本编解码改走 Reflect：标量/结构体/旧格式兼容/字段级 diff ----
    # 自带 main 的场景化测试（独立可执行，便于单独运行定位失败场景）。
    add_executable(go2cpp_config_reflect_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_config_reflect.cpp)
    target_link_libraries(go2cpp_config_reflect_test PRIVATE go2cpp_config)
    target_compile_options(go2cpp_config_reflect_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_config_reflect_test
             COMMAND go2cpp_config_reflect_test)
    set_tests_properties(go2cpp_config_reflect_test PROPERTIES TIMEOUT 180)

    # ---- config/SO 热重载 manifest：解析、静态校验与两阶段事务 ----
    # 假 loader 注入，不编译/不加载真实 .so；ctest -R so_manifest 命中。
    add_executable(go2cpp_so_manifest_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/config/test_so_manifest.cpp)
    target_link_libraries(go2cpp_so_manifest_test PRIVATE go2cpp_config)
    target_compile_options(go2cpp_so_manifest_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_so_manifest_test COMMAND go2cpp_so_manifest_test)
    set_tests_properties(go2cpp_so_manifest_test PROPERTIES TIMEOUT 180)

    # ---- Channel::Select 在 Fiber（受管 G）下的 DoneCase / AfterCase 专项 ----
    # 覆盖普通线程测不到的 park 路径：Select 在 Fiber 里 park，被另一个 Fiber 唤醒。
    add_executable(go2cpp_fiber_select_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_fiber_select.cpp)
    target_link_libraries(go2cpp_fiber_select_test PRIVATE
        go2cpp_channel go2cpp_context go2cpp_scheduler go2cpp_fiber go2cpp_error)
    target_compile_options(go2cpp_fiber_select_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_fiber_select_test COMMAND go2cpp_fiber_select_test)
    set_tests_properties(go2cpp_fiber_select_test PROPERTIES TIMEOUT 120)

    # ---- Select lockorder（对齐 Go selectgo 的 sellock）：锁序/死锁/随机压力 ----
    # 覆盖两个 select 以相反 case 顺序操作同一组 channel、同 channel 双 case
    # 去重、随机 case 组合、关闭拆除与线程/Fiber 混合。
    add_executable(go2cpp_select_lockorder_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_select_lockorder.cpp)
    target_link_libraries(go2cpp_select_lockorder_test PRIVATE
        go2cpp_channel go2cpp_context go2cpp_scheduler go2cpp_fiber go2cpp_error)
    target_compile_options(go2cpp_select_lockorder_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_select_lockorder_test COMMAND go2cpp_select_lockorder_test)
    set_tests_properties(go2cpp_select_lockorder_test PROPERTIES TIMEOUT 300)

    # ---- compress 模块：flate / zlib / gzip（薄封装系统 zlib）----
    # 一个可执行文件包含全部测试段：单元、随机、系统 gzip 互操作、8 个真实场景
    # 与低熵/高熵压测。拆成多个 target 只会重复编译模板实例，没有收益。
    # 依赖：ZLIB 由 go2cpp_compress 的 PUBLIC 依赖传递（ZLIB::ZLIB）。
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_compress_sentinel_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_errors_sentinels.cpp)
    target_link_libraries(go2cpp_compress_sentinel_test PRIVATE go2cpp_compress go2cpp_runtime)
    target_include_directories(go2cpp_compress_sentinel_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_compress_sentinel_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_compress_sentinel_test COMMAND go2cpp_compress_sentinel_test)
    set_tests_properties(go2cpp_compress_sentinel_test PROPERTIES TIMEOUT 120)

    add_executable(go2cpp_compress_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/compress_test_main.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/compress_test_support.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_flate.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_zlib.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_gzip.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_random.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_interop.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_scenarios.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_stress.cpp)
    target_include_directories(go2cpp_compress_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress)
    target_link_libraries(go2cpp_compress_test PRIVATE go2cpp_compress)
    target_compile_options(go2cpp_compress_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_compress_test COMMAND go2cpp_compress_test)
    # 300s：压测 + 随机测试在 -O2 下约 10s，留足慢机器/Sanitizer 余量。
    set_tests_properties(go2cpp_compress_test PROPERTIES TIMEOUT 300)
    endif()

    # ---- compress: cross-platform bit-level consistency test ----
    # Separate target: the source is self-contained and has no POSIX calls, so
    # Linux and Windows compile the same file and compare golden FNV-1a64
    # digests. It therefore stays outside the NOT WIN32 block above.
    add_executable(go2cpp_compress_cross_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/compress/test_cross_platform.cpp)
    target_include_directories(go2cpp_compress_cross_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_compress_cross_test PRIVATE go2cpp_compress)
    target_compile_options(go2cpp_compress_cross_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_compress_cross_test
             COMMAND go2cpp_compress_cross_test)
    # 128 KiB x 4 modes x 3 formats x 2 levels + chunk/corruption sweeps: ~1s.
    set_tests_properties(go2cpp_compress_cross_test PROPERTIES TIMEOUT 180)

    # ---- encoding 模块：base64 / hex / binary / csv ----
    # 四个子模块只依赖 error；测试是单个可执行文件，内含单元 / 随机 /
    # 6 个真实场景 / 1 MiB 压测。Python 对拍数据由
    # tests/encoding/scripts/gen_python_vectors.py 生成，ctest 只读文件。
    add_executable(go2cpp_encoding_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/encoding_test_main.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_base64.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_hex.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_binary.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_csv.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_random.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_scenarios.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/test_stress.cpp)
    target_include_directories(go2cpp_encoding_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(go2cpp_encoding_test PRIVATE go2cpp_encoding)
    target_compile_definitions(go2cpp_encoding_test PRIVATE
        GO2CPP_ENCODING_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/encoding/testdata")
    target_compile_options(go2cpp_encoding_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_encoding_test COMMAND go2cpp_encoding_test)
    set_tests_properties(go2cpp_encoding_test PROPERTIES TIMEOUT 300)

    # ---- hash 模块：CRC32 / Adler32 / MD5 / SHA-1 / SHA-256 ----
    # oracle 由 tests/hash/scripts/gen_oracle.py 预生成（Python zlib/hashlib +
    # 逐位 CRC32C/K 参考实现），ctest 运行时不依赖本机 Python。
    add_executable(go2cpp_hash_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/hash_test_main.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/test_hash_vectors.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/test_hash_random.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/test_hash_scenarios.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/test_hash_stress.cpp)
    target_link_libraries(go2cpp_hash_test PRIVATE go2cpp_hash)
    target_include_directories(go2cpp_hash_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_definitions(go2cpp_hash_test PRIVATE
        GO2CPP_HASH_ORACLE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/testdata/oracle.tsv
        GO2CPP_HASH_ORACLE_RANDOM_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/hash/testdata/oracle_random.tsv)
    target_compile_options(go2cpp_hash_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_hash_test COMMAND go2cpp_hash_test)
    set_tests_properties(go2cpp_hash_test PROPERTIES TIMEOUT 300)

    if (TARGET go2cpp_metrics)
    # ---- metrics 模块：Counter / Gauge / Histogram + Prometheus 导出 ----
    add_executable(go2cpp_metrics_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/metrics/test_metrics.cpp)
    target_link_libraries(go2cpp_metrics_test PRIVATE
        go2cpp_metrics go2cpp_runtime)
    target_include_directories(go2cpp_metrics_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_metrics_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_metrics_test COMMAND go2cpp_metrics_test)
    set_tests_properties(go2cpp_metrics_test PROPERTIES TIMEOUT 300)

    # public API 覆盖补测（100% public 接口参与测试，2026-11-18）
    add_executable(go2cpp_metrics_api_coverage_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/metrics/test_metrics_api_coverage.cpp)
    target_link_libraries(go2cpp_metrics_api_coverage_test PRIVATE
        go2cpp_metrics go2cpp_runtime)
    target_include_directories(go2cpp_metrics_api_coverage_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_metrics_api_coverage_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_metrics_api_coverage_test COMMAND go2cpp_metrics_api_coverage_test)
    set_tests_properties(go2cpp_metrics_api_coverage_test PROPERTIES TIMEOUT 120)
    endif()

    # 超时设置跟着目标走：target 被 `if (NOT WIN32)` 排除时，这条也必须排除
    # —— set_tests_properties 引用不存在的测试会让 configure 直接失败。
    if (NOT WIN32)
    set_tests_properties(go2cpp_high_load_stress PROPERTIES TIMEOUT 180)
    endif()

    # ---- 孤儿并发/IO 审计测试（2026-10-21 测试固化）----
    # 这 7 个文件长期存在于 tests/ 但没有任何 target 引用（见
    # docs/test-audit-2026-10-21.md §2.5，合计约 2900 行）。注册前逐个
    # 用 build-work 的 Release 库手工编译并实跑通过，再落到 CMake；
    # 每个都是自带 main 的独立可执行文件，超时按实测耗时留 3~10 倍余量。
    #
    # sync_cancel_stress 是 Fiber cancel+cleanup 丢唤醒的独立复现器：
    # docs/AGENT-HANDOFF.md 与 codex.md 都记录「尚未注册 ctest」，本轮补上。
    add_executable(go2cpp_channel_concurrency
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_channel_concurrency.cpp)
    target_link_libraries(go2cpp_channel_concurrency PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_channel_concurrency PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_channel_concurrency PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_channel_concurrency
             COMMAND go2cpp_channel_concurrency)
    set_tests_properties(go2cpp_channel_concurrency PROPERTIES TIMEOUT 300)

    # 817 行线程版 channel 高频混合压测（mpmc64 / mpmc8_64 / mpmc8_0 /
    # mpmc1 / mpmc0 / rtt0 / mixed，纯 std::thread，不启动 Scheduler）。
    # 审计 docs/audit/audit-base-channel.md C2 记录：本文件
    # 长期只靠手工编译运行，817 行压力在 ctest 中完全不存在。这里按审计
    # 建议以**小规模**注册（2 轮 × 2 万条 × 7 场景，实测约 2s），长跑仍用
    # 二进制直接加参数：--rounds=100 --msgs=100000 --no-gdb。
    # 自带 main，自行汇总 g_errors 并返回非零；挂起由 watchdog（--hang-sec）
    # 判定后 _exit(3)，不会被 TIMEOUT 静默吞掉。
    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_channel_thread_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_channel_thread_stress.cpp)
    target_link_libraries(go2cpp_channel_thread_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_channel_thread_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_channel_thread_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_channel_thread_stress
             COMMAND go2cpp_channel_thread_stress
                 --rounds=2 --msgs=20000 --scenario=all
                 --hang-sec=60 --no-gdb)
    set_tests_properties(go2cpp_channel_thread_stress PROPERTIES TIMEOUT 300)
    endif()

    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_worker_lifecycle
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_worker_lifecycle.cpp)
    target_link_libraries(go2cpp_worker_lifecycle PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_worker_lifecycle PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_worker_lifecycle PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_worker_lifecycle COMMAND go2cpp_worker_lifecycle)
    set_tests_properties(go2cpp_worker_lifecycle PROPERTIES TIMEOUT 300)
    endif()

    add_executable(go2cpp_future_audit
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_future_audit.cpp)
    target_link_libraries(go2cpp_future_audit PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_future_audit PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_future_audit PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_future_audit COMMAND go2cpp_future_audit)
    set_tests_properties(go2cpp_future_audit PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_sync_cancel_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_sync_cancel_stress.cpp)
    target_link_libraries(go2cpp_sync_cancel_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_sync_cancel_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_sync_cancel_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_sync_cancel_stress COMMAND go2cpp_sync_cancel_stress)
    # 复现器默认 5000 轮；慢机器 + TSan 下余量到 300s。
    set_tests_properties(go2cpp_sync_cancel_stress PROPERTIES TIMEOUT 300)

    # POSIX-only：源码直接用 POSIX 头 / POSIX 系统调用，Windows 无等价实现，
    # 不做 Winsock/POSIX 仿真移植。Windows 上该目标**不存在**（ctest 也没有），
    # 不是「跑了但 SKIP」。见 WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
    add_executable(go2cpp_io_audit
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_io_audit.cpp)
    target_link_libraries(go2cpp_io_audit PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_io_audit PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_io_audit PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_io_audit COMMAND go2cpp_io_audit)
    set_tests_properties(go2cpp_io_audit PROPERTIES TIMEOUT 300)
    endif()

    # ParkingCondition 并发压测（futex 代际字丢唤醒护栏）。
    # 源文件原先只有 run_* 函数没有 main、也没有 target 引用；本轮补 main
    # （断言逻辑未改）后注册。放最后一条：它只依赖 core::ParkingCondition，
    # 不经过 hook，任何构建组合都能跑。
    add_executable(go2cpp_parking_condition_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_parking_condition_stress.cpp)
    target_link_libraries(go2cpp_parking_condition_stress PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_parking_condition_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_parking_condition_stress PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_parking_condition_stress
             COMMAND go2cpp_parking_condition_stress)
    set_tests_properties(go2cpp_parking_condition_stress PROPERTIES TIMEOUT 300)

    # ---- 资源历史单测（默认构建也跑：OFF 时断言空语义）----
    # 直接调用 debug_resources 的注册表/事件/栈样本与 debug_dump 的四个视图
    # （resources/locks/channels/history），不启 DebugServer socket；
    # 比 run_resource_history_demo.sh 更早暴露字段/计数回归。
    add_executable(go2cpp_resource_history_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_resource_history.cpp)
    target_link_libraries(go2cpp_resource_history_test PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_resource_history_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_resource_history_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_resource_history_test
             COMMAND go2cpp_resource_history_test)
    set_tests_properties(go2cpp_resource_history_test PROPERTIES TIMEOUT 120)

    # ---- Direct-call coverage for debug public APIs (report t3/debug section 9) ----
    add_executable(go2cpp_debug_api_extra
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/test_debug_api_extra.cpp)
    target_link_libraries(go2cpp_debug_api_extra PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_debug_api_extra PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_debug_api_extra PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_debug_api_extra COMMAND go2cpp_debug_api_extra)
    set_tests_properties(go2cpp_debug_api_extra PROPERTIES TIMEOUT 120)

    # ---- 场景测试入 ctest（仅增强构建）----
    # 三个场景脚本以前只能手工执行；现在统一经 tests/scenarios/run_*_ctest.sh
    # 包装后注册。包装脚本负责：
    #   - 解析构建目录（GO2CPP_SCENARIO_BUILD_DIR > build-doctor-full >
    #     build-debug-full > build-enhanced），显式指定无效目录时直接报错；
    #   - 缺构建目录 / 可执行 / CLI / python3 时 exit 77，配合
    #     SKIP_RETURN_CODE=77 记为 Skipped 而不是 Failed。
    # 只在对应能力开关全开时注册；默认构建（GO2CPP_BUILD_ENHANCED=OFF）
    # 不注册这里的任何一条增强场景。channel 互等死锁场景不依赖增强能力，
    # 已移到文件前部的默认测试构建注册（audit C5，用例数 +1）。
    if (GO2CPP_BUILD_ENHANCED)
        # 死锁路由：需要 DebugServer + Doctor + CLI。
        if (GO2CPP_DEBUG_DUMP AND GO2CPP_DIAGNOSTIC AND GO2CPP_WITH_CLI)
            add_test(NAME scenario-deadlock-routes
                     COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/run_deadlock_routes_ctest.sh)
            set_tests_properties(scenario-deadlock-routes PROPERTIES
                SKIP_RETURN_CODE 77
                TIMEOUT 600)
        endif()

        # 全链路 6 视图：需要 DebugServer（dump）+ CLI。
        if (GO2CPP_DEBUG_DUMP AND GO2CPP_WITH_CLI)
            add_test(NAME scenario-full-trace
                     COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/run_full_trace_ctest.sh)
            set_tests_properties(scenario-full-trace PROPERTIES
                SKIP_RETURN_CODE 77
                TIMEOUT 300)
        endif()

        # ctx.cancel + ContextRollback：需要 Doctor（DIAGNOSTIC）+ dump 事件。
        if (GO2CPP_DEBUG_DUMP AND GO2CPP_DIAGNOSTIC)
            add_test(NAME scenario-ctx-cancel
                     COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios/run_ctx_cancel_ctest.sh)
            set_tests_properties(scenario-ctx-cancel PROPERTIES
                SKIP_RETURN_CODE 77
                TIMEOUT 300)
        endif()

        # channel 互等死锁场景已上移到默认测试构建（见文件前部
        # scenario-channel-deadlock 注册，audit C5），此处不再重复注册。

        # 既有增强场景保持注册不变（不属于本次三条；仍走原脚本）。
        if (GO2CPP_DEBUG_DUMP AND GO2CPP_WITH_CLI)
            add_test(NAME go2cpp_scenario_resource_history
                     COMMAND ${CMAKE_COMMAND} -E env
                         CLI=${CMAKE_CURRENT_BINARY_DIR}/tools/cli/go2cpp-cli
                         bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/run_resource_history_demo.sh
                              ${CMAKE_CURRENT_BINARY_DIR} 10)
            set_tests_properties(go2cpp_scenario_resource_history PROPERTIES
                PASS_REGULAR_EXPRESSION "ALL PASS"
                TIMEOUT 180)
        endif()
        if (GO2CPP_MIGRATION_API AND TARGET go2cpp_fiber_adopt_demo)
            add_test(NAME go2cpp_migration_adopt_roundtrip
                     COMMAND bash
                         ${CMAKE_CURRENT_SOURCE_DIR}/tools/migration/tests/adopt_roundtrip.sh
                         ${CMAKE_CURRENT_BINARY_DIR})
            set_tests_properties(go2cpp_migration_adopt_roundtrip PROPERTIES
                TIMEOUT 300)
        endif()
    endif()

    # ---- tools 测试（migration / cli / replay 三个独立工程）----
    # 这三个脚本此前只能手工执行（tests/run_all_tests.sh 第 4 步），本轮
    # 挂进 ctest。脚本需要各自的独立构建目录，但 ctest 不应在跑测试时偷偷
    # 触发一次完整构建，因此统一由 tests/tools/run_*.sh 探测已有构建目录：
    #   - 找到 → 直接执行对应脚本；
    #   - 找不到 → 打印构建命令并以 77 退出（SKIP_RETURN_CODE=77 记 SKIP）。
    # 这样默认 build-work 即使没有 build-cli/build-migration/build-replay，
    # ctest 也不会 FAIL，但也不会把缺失伪造成 PASS。
    # Windows 上排除：这三个用例是 **bash 脚本**测试（`COMMAND bash ...`）。
    # 没有原生 bash 时 CMake 会解析到 WSL 的 bash，于是拉起一个 WSL 实例、
    # 往管道里吐 UTF-16 乱码，**把 ctest.exe 自己带崩**（实测 ctest 以
    # 0xC0000409 退出、日志里出现 `/ 0 x 8 0 0 7 2 7 4 6` 这类碎片）。
    # 它们验的是 POSIX shell 工具链（build-cli / build-migration / build-replay），
    # Windows 无等价物，也不做 WSL 依赖——显式排除，不是「跑了但 SKIP」。
    if (NOT WIN32)
        add_test(NAME tools-migration
                 COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/run_migration.sh)
        set_tests_properties(tools-migration PROPERTIES
            SKIP_RETURN_CODE 77
            TIMEOUT 900)
        add_test(NAME tools-cli
                 COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/run_cli.sh)
        set_tests_properties(tools-cli PROPERTIES
            SKIP_RETURN_CODE 77
            TIMEOUT 900)
        add_test(NAME tools-replay
                 COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/run_replay.sh)
        set_tests_properties(tools-replay PROPERTIES
            SKIP_RETURN_CODE 77
            TIMEOUT 900)
    endif()

    # 未注册（实跑不通过，原因如实记录；见 /tmp/test_fix.md）：
    # - tests/network/test_hook_fifo.cpp：场景 3 用 raw write 在**主线程**把
    #   F_SETPIPE_SZ=4096 的管道写满，随后没有读者，write_f 永久阻塞，
    #   测试自身死锁（实测 timeout 300s）；不是产品缺陷，需改成非阻塞填充。
    # - tests/network/test_hook_behavior.cpp：场景 2 断言「kSleep 关闭后
    #   心跳 < 5」（期望真阻塞 worker），实测心跳 39——与文件头注释记录的
    #   已知行为一致（SetOpEnabled 只改标志位，实际 sleep 仍走 park 路径）。
    #   这是被测试记录的产品缺陷，不能改断言来「通过」，故不注册。
endif()

    # ---- bufio 模块：带缓冲的 IO（语义对齐 Go bufio）----
    add_executable(go2cpp_bufio_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bufio/test_bufio.cpp)
    target_link_libraries(go2cpp_bufio_test PRIVATE go2cpp_bufio)
    target_include_directories(go2cpp_bufio_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_bufio_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_bufio_test COMMAND go2cpp_bufio_test)

    # bufio public API 覆盖补测（100% 覆盖，2026-11-18）
    add_executable(go2cpp_bufio_api_cover_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bufio/test_bufio_api_cover.cpp)
    target_link_libraries(go2cpp_bufio_api_cover_test PRIVATE go2cpp_bufio)
    target_include_directories(go2cpp_bufio_api_cover_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_bufio_api_cover_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_bufio_api_cover_test COMMAND go2cpp_bufio_api_cover_test)
    set_tests_properties(go2cpp_bufio_api_cover_test PROPERTIES TIMEOUT 120)
    set_tests_properties(go2cpp_bufio_test PROPERTIES TIMEOUT 180)

    add_executable(go2cpp_bufio_stress
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bufio/test_bufio_stress.cpp)
    target_link_libraries(go2cpp_bufio_stress PRIVATE go2cpp_bufio)
    target_include_directories(go2cpp_bufio_stress PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_bufio_stress PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_bufio_stress COMMAND go2cpp_bufio_stress)
    set_tests_properties(go2cpp_bufio_stress PROPERTIES TIMEOUT 300)

    # TODO(windows): 这两个测试走真实 TCP（MSG_NOSIGNAL / SHUT_WR / SHUT_RDWR /
    # setsockopt 的 const void* 参数）并需要 WSAStartup，MSVC 下语义不对齐，
    # 跳过；见 docs/plans/windows-autopilot.md 的 R5。文件 I/O 版的
    # go2cpp_bufio_test / go2cpp_bufio_stress 仍构建。
    if (NOT WIN32)
    # ---- bufio 批量 flush：策略/段/部分写/并发/TCP 真实写入 ----
    add_executable(go2cpp_bufio_batch_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bufio/test_bufio_batch.cpp)
    target_link_libraries(go2cpp_bufio_batch_test PRIVATE go2cpp_bufio)
    target_include_directories(go2cpp_bufio_batch_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_bufio_batch_test PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_bufio_batch_test COMMAND go2cpp_bufio_batch_test)
    set_tests_properties(go2cpp_bufio_batch_test PROPERTIES TIMEOUT 180)

    # 基准不是正确性用例（耗时长、数据受机器负载影响），只构建不注册 ctest；
    # 手动运行：./go2cpp_bufio_batch_bench，结果写 /tmp/bufio_batch_bench.md。
    add_executable(go2cpp_bufio_batch_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bufio/bench_bufio_batch.cpp)
    target_link_libraries(go2cpp_bufio_batch_bench PRIVATE go2cpp_bufio)
    target_compile_options(go2cpp_bufio_batch_bench PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()

if (GO2CPP_BUILD_EXAMPLES)
    # 示例按模块目录维护；目标名取文件名以保持旧版构建接口稳定.
    set(GO2CPP_EXAMPLES
        debug/debug_module_demo
        concurrency/runtime_demo
        concurrency/runtime_basic_demo
        concurrency/runtime_full
        concurrency/fiber_sync_demo
        concurrency/managed_pipeline_demo
        concurrency/dynamic_gmp_demo
        concurrency/dynamic_gmp_demo_new
        concurrency/dynamic_gmp_full
        concurrency/mixed_runtime_demo
        concurrency/beginner_demo
        concurrency/channel_demo
        concurrency/channel_full
        concurrency/context_demo
        concurrency/context_full
        concurrency/sync_demo
        concurrency/sync_full
        concurrency/future_full
        config/config_demo
        config/config_full
        config/runtime_config_demo
        config/runtime_config_full
        config/config_center_demo
        config/config_center_full
        tools/control_flow_demo
        tools/control_flow_full
        network/network_demo
        network/sse_basic_demo
        network/sse_full
        concurrency/context_rollback_demo
        logging/log_config_demo
        logging/log_demo
        logging/log_full
        concurrency/timer_task_demo
        concurrency/timer_full
        concurrency/parking_condition_demo
        concurrency/parking_condition_full
        concurrency/scheduler_demo
        concurrency/scheduler_full
        concurrency/thread_policy_demo
        concurrency/thread_policy_full
        concurrency/fiber_local_demo
        concurrency/fiber_local_full
        concurrency/fiber_stack_limit_demo
        concurrency/future_demo
        concurrency/futex_mutex_demo
        network/fd_manager_demo
        network/http_demo
        network/http_full
        network/fd_manager_full
        network/io_backend_demo
        network/io_backend_basic_demo
        network/io_backend_full
        network/address_bytearray_demo
        network/address_full
        network/bytearray_full
        tools/errors_demo
        tools/error_full
        tools/strings_demo
        tools/strings_full
        tools/strconv_demo
        tools/strconv_full
        tools/fmt_demo
        tools/fmt_full
        tools/streams_demo
        tools/streams_full
        tools/time_demo
        tools/time_full)
    if (TARGET go2cpp_hook AND NOT WIN32)  # 测试源码用 POSIX 头，Windows 跳过
        list(APPEND GO2CPP_EXAMPLES network/io_hook_demo)
        list(APPEND GO2CPP_EXAMPLES network/io_hook_full)
    endif()
    # POSIX-only 示例：源码直接用 <sys/socket.h> / <sys/resource.h> / socketpair，
    # Windows 无等价实现，也不做 Winsock 仿真移植——与上面的 io_hook_* 同一处理。
    # Windows 上这些目标**不存在**（ctest 里也没有），不是「跑了但 SKIP」。
    # 明细见 important_docs/platform_diff/WINDOWS-BRANCH-AUDIT.md 附录 C.3。
    if (NOT WIN32)
        list(APPEND GO2CPP_EXAMPLES
            network/io_wait_many_demo
            network/websocket_demo
            network/websocket_full
            network/sse_demo
            concurrency/fiber_stack_limit_full)
    endif()
    foreach(example_name IN LISTS GO2CPP_EXAMPLES)
        get_filename_component(example_target ${example_name} NAME_WE)
        add_executable(go2cpp_${example_target}
            ${CMAKE_CURRENT_SOURCE_DIR}/user/modules/${example_name}.cpp)
        target_link_libraries(go2cpp_${example_target} PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_${example_target} PRIVATE
            ${GO2CPP_WARN_FLAGS})
        if (GO2CPP_BUILD_TESTS)
            add_test(NAME go2cpp_${example_target} COMMAND go2cpp_${example_target})
            set_tests_properties(go2cpp_${example_target} PROPERTIES TIMEOUT 30)
        endif()
    endforeach()
    # `io_wait_many_demo` 里用 socketpair + epoll 做 Select/IO 桥接；与并行测试
    # 同跑时会争 fd 与 epoll 实例，2026-11-30 全量 ctest 抓到一次 0.03 s 失败
    # （单独 rc=0、all_ok=1）。给它独占窗口。
    if (TARGET go2cpp_io_wait_many_demo AND GO2CPP_BUILD_TESTS)
        set_tests_properties(go2cpp_io_wait_many_demo PROPERTIES RUN_SERIAL TRUE)
    endif()
endif()

if (GO2CPP_BUILD_BENCHMARKS)

    add_executable(go2cpp_channel_vs_queue_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/channel_vs_queue_benchmark.cpp)
    target_link_libraries(go2cpp_channel_vs_queue_benchmark PRIVATE go2cpp_runtime)
    add_executable(go2cpp_debug_observer_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/debug_observer_overhead_benchmark.cpp)
    target_link_libraries(go2cpp_debug_observer_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_debug_observer_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_executable(go2cpp_debug_lock_selector_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/debug_lock_selector_overhead_benchmark.cpp)
    target_link_libraries(go2cpp_debug_lock_selector_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_debug_lock_selector_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_executable(go2cpp_debug_event_collector_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/debug_event_collector_benchmark.cpp)
    target_link_libraries(go2cpp_debug_event_collector_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_debug_event_collector_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_executable(go2cpp_parking_condition_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/parking_condition_benchmark.cpp)
    target_link_libraries(go2cpp_parking_condition_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_parking_condition_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_executable(go2cpp_sync_mutex_contention_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/sync_mutex_contention_benchmark.cpp)
    target_link_libraries(go2cpp_sync_mutex_contention_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_sync_mutex_contention_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_executable(go2cpp_futex_mutex_contention_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/futex_mutex_contention_benchmark.cpp)
    target_link_libraries(go2cpp_futex_mutex_contention_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_futex_mutex_contention_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    # X-36：FutexMutex 与 std::mutex 的临界区长度 × 线程数开销矩阵。
    add_executable(go2cpp_lock_overhead_matrix_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/lock_overhead_matrix_benchmark.cpp)
    target_link_libraries(go2cpp_lock_overhead_matrix_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_lock_overhead_matrix_benchmark PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    # X-36：GMP 环境下 FutexMutex（线程级）vs sync::Mutex（协程级）。
    add_executable(go2cpp_futex_mutex_fiber_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/futex_mutex_fiber_benchmark.cpp)
    target_link_libraries(go2cpp_futex_mutex_fiber_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_futex_mutex_fiber_benchmark PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    target_compile_options(go2cpp_channel_vs_queue_benchmark PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_executable(go2cpp_timer_task_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/timer_task_benchmark.cpp)
    target_link_libraries(go2cpp_timer_task_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_timer_task_benchmark PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    add_executable(go2cpp_gmp_compute_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/gmp_compute_benchmark.cpp)
    target_link_libraries(go2cpp_gmp_compute_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_gmp_compute_benchmark PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    add_executable(go2cpp_fiber_stack_probe
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/fiber_stack_probe.cpp)

    # 分层锁：SpinMutex vs Mutex vs std::mutex 的 ns/op（native + fiber 两种口径）。
    add_executable(go2cpp_spin_mutex_benchmark
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/spin_mutex_benchmark.cpp)
    target_link_libraries(go2cpp_spin_mutex_benchmark PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_spin_mutex_benchmark PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    target_link_libraries(go2cpp_fiber_stack_probe PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_fiber_stack_probe PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(go2cpp_io_epoll_fair_benchmark
            ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/io_epoll_fair_benchmark.cpp)
        target_link_libraries(go2cpp_io_epoll_fair_benchmark PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_io_epoll_fair_benchmark PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

        add_executable(go2cpp_mixed_random_benchmark
            ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/mixed_random_benchmark.cpp)
        target_link_libraries(go2cpp_mixed_random_benchmark PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_mixed_random_benchmark PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

        # GMP 协程 vs thread+epoll 的多场景对比（fork 子进程隔离，需要 Linux）
        add_executable(go2cpp_gmp_vs_thread_epoll_benchmark
            ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/gmp_vs_thread_epoll_benchmark.cpp)
        target_link_libraries(go2cpp_gmp_vs_thread_epoll_benchmark PRIVATE go2cpp_runtime)
        target_compile_options(go2cpp_gmp_vs_thread_epoll_benchmark PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()


endif()

# ---- Channel 数据面通道（新增模块；不改现有 Channel）----
# 测试覆盖功能/并发/FIFO/close/随机/Fiber×Thread 四种组合/5 个真实场景；
# 基准不注册 ctest，由 taskset + 手动运行生成报告数据。
if (GO2CPP_BUILD_TESTS)
    add_executable(go2cpp_channel_data_plane_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_channel_data_plane.cpp)
    target_link_libraries(go2cpp_channel_data_plane_test PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_channel_data_plane_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(go2cpp_channel_data_plane_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_channel_data_plane_test COMMAND go2cpp_channel_data_plane_test)
    set_tests_properties(go2cpp_channel_data_plane_test PROPERTIES TIMEOUT 300)

    # ---- FiberChannel：同 Scheduler 线程零锁零原子通道（新增模块）----
    # 独立 target + 独立 ctest 用例，不改 go2cpp_tests 源列表；
    # 失败时可单独定位，不拖累既有测试集合。
    add_executable(go2cpp_fiber_channel_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/test_fiber_channel.cpp)
    target_link_libraries(go2cpp_fiber_channel_test PRIVATE go2cpp_runtime)
    target_include_directories(go2cpp_fiber_channel_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_definitions(go2cpp_fiber_channel_test PRIVATE GO2CPP_FIBER_CHANNEL_CHECK=1)
    target_compile_options(go2cpp_fiber_channel_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_fiber_channel_test COMMAND go2cpp_fiber_channel_test)
    set_tests_properties(go2cpp_fiber_channel_test PROPERTIES TIMEOUT 300)

    add_executable(go2cpp_channel_data_plane_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/bench_channel_data_plane.cpp)
    target_link_libraries(go2cpp_channel_data_plane_bench PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_channel_data_plane_bench PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    # FiberChannel 独立 bench（P3）：单独复测 1P1C Fiber cap0/cap64 与
    # fc-try-1T，不必跑 channel_data_plane 的全套场景。与上面的 bench 一致，不注册
    # ctest（bench 需要独占机器，手工运行）。
    add_executable(go2cpp_fiber_channel_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency/bench_fiber_channel.cpp)
    target_link_libraries(go2cpp_fiber_channel_bench PRIVATE go2cpp_runtime)
    target_compile_options(go2cpp_fiber_channel_bench PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    # Config 独立 bench（B2）：ConfigVar::GetValue 热路径（ns/read）+ 20 行
    # INI 的 Parse + LoadFromIni 端到端（us/load）。与上面的 bench 一致，不
    # 注册 ctest（bench 需要独占机器，手工运行）。
    add_executable(go2cpp_config_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/bench_config.cpp)
    target_include_directories(go2cpp_config_bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_config_bench PRIVATE go2cpp_config)
    target_compile_options(go2cpp_config_bench PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})

    # ---- 韧性三件套（resilience：Retry / CircuitBreaker / RateLimiter）----
    # header-only，不链接 go2cpp_runtime。此前只由
    # tests/resilience/build_and_run.sh 独立编译，ctest / CI 门禁看不到。
    add_executable(go2cpp_resilience_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/resilience/test_resilience.cpp)
    target_include_directories(go2cpp_resilience_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_resilience_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-pthread>)
    target_link_options(go2cpp_resilience_test PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-pthread>)
    add_test(NAME go2cpp_resilience_test COMMAND go2cpp_resilience_test)
    set_tests_properties(go2cpp_resilience_test PROPERTIES TIMEOUT 300)

    # ---- resilience 跨平台时间敏感测试（真实 sleep / 真实时钟）----
    # 上面的 go2cpp_resilience_test 注入假 sleeper/clock，只测逻辑，覆盖不到
    # Windows ~15.6ms 定时器粒度与 Linux ~1ms nanosleep 的差异。本目标专测
    # 真实时间语义；每条容差的理由写在测试文件头部的注释里。
    add_executable(go2cpp_resilience_platform_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/resilience/test_resilience_platform.cpp)
    target_include_directories(go2cpp_resilience_platform_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(go2cpp_resilience_platform_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-pthread>)
    target_link_options(go2cpp_resilience_platform_test PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-pthread>)
    add_test(NAME go2cpp_resilience_platform_test COMMAND go2cpp_resilience_platform_test)
    set_tests_properties(go2cpp_resilience_platform_test PROPERTIES TIMEOUT 300)

    # ---- 用户态网络模拟器（simulated_network）----
    # tc netem 需要 CAP_NET_ADMIN；本机 uid=1000、CapEff=0 且 sudo 不可用，
    # bento_netem 长期 SKIP。用 header-only 的进程内链路注入替代：
    # 丢包/延迟/抖动/乱序/限速都不需要 root，同种子逐包可复现。
    # 依赖 go2cpp_p2p（Endpoint / DatagramTransport），P2P 关闭时跳过。
    # 注意：本文件在 Go2CppP2P.cmake 之前 include，此处无法用 TARGET 判断
    # （目标尚未定义），只能看选项；链接语句可以前向引用后续定义的 target。
    if (NOT DEFINED GO2CPP_WITH_P2P OR GO2CPP_WITH_P2P)
        add_executable(go2cpp_simulated_network_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/net/test_simulated_network.cpp)
        target_link_libraries(go2cpp_simulated_network_test PRIVATE go2cpp_p2p)
        target_compile_options(go2cpp_simulated_network_test PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
        add_test(NAME go2cpp_simulated_network_test
                 COMMAND go2cpp_simulated_network_test)
        set_tests_properties(go2cpp_simulated_network_test PROPERTIES TIMEOUT 300)
    else()
        message(STATUS "skip go2cpp_simulated_network_test (GO2CPP_WITH_P2P=OFF)")
    endif()

    # ---- JSON 引擎（tests/json）：18 个自带 main 的独立用例 ----
    # 背景：这 18 个文件此前在 cmake 里零引用（14-verification-playbook §11.3
    # 实测确认），测试写在仓库里但根 ctest 从不执行。逐文件注册为独立 ctest，
    # 失败时能直接定位到 parser / decimal / escape / pointer / stream / writer
    # 某一项能力，而不是一个巨型二进制的整体失败。
    # 依赖：全部只需 go2cpp_json（PUBLIC 带 go2cpp_error）；其中
    # core_conversion / reflect_cache / error_reflect_slim 三个另用到 reflect
    # 头（ReadJson/WriteJson/DeserializeCompact），故统一链接 go2cpp_reflect
    # （含 src/reflect/json.cpp）；reflect 恒 ON（Go2CppReflect.cmake 对 OFF
    # 直接 FATAL_ERROR），这里无需条件判断。
    set(GO2CPP_JSON_TEST_CASES
        test_core_conversion
        test_core_decimal
        test_cross_check
        test_deep_nesting
        test_error_reflect_slim
        test_escape
        test_integration
        test_error_paths
        test_json_parser
        test_json_reader
        test_json_scan
        test_k_inline_stack
        test_k_inline_vector
        test_number_contract
        test_number_dense
        test_parse_view
        test_pointer
        test_reflect_cache
        test_sax
        test_scenarios
        test_stream
        test_plugins
        test_writer)
    # test_cross_check 需要系统头 nlohmann/json.hpp 与 rapidjson/document.h（Linux
    # 开发镜像已装）；缺失平台（如 Windows 默认环境）跳过，避免拖垮 json 测试集。
    find_path(GO2CPP_NLOHMANN_INCLUDE_DIR nlohmann/json.hpp)
    find_path(GO2CPP_RAPIDJSON_INCLUDE_DIR rapidjson/document.h)
    if (NOT GO2CPP_NLOHMANN_INCLUDE_DIR OR NOT GO2CPP_RAPIDJSON_INCLUDE_DIR)
        list(REMOVE_ITEM GO2CPP_JSON_TEST_CASES test_cross_check)
    endif()
    foreach(json_case IN LISTS GO2CPP_JSON_TEST_CASES)
        add_executable(go2cpp_json_${json_case}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/json/${json_case}.cpp)
        target_include_directories(go2cpp_json_${json_case} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(go2cpp_json_${json_case} PRIVATE
            go2cpp_json go2cpp_reflect)
        target_compile_options(go2cpp_json_${json_case} PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        add_test(NAME go2cpp_json_${json_case}
                 COMMAND go2cpp_json_${json_case})
        # 300s：test_json_parser（100 KB 源，含深层嵌套/随机）与 test_stream
        # 最慢，-O2 下实测秒级；余量留给慢机器 / Sanitizer 构建。
        set_tests_properties(go2cpp_json_${json_case} PROPERTIES TIMEOUT 300)
    endforeach()

    # ---- go2cpp::platform 基础件（tests/platform）：睡眠契约 / 错误码 / 唤醒事件 ----
    # 此前只有 tests/platform/CMakeLists.txt 这个独立最小工程（带 -Werror），
    # 根 ctest 看不到。这里把同一个 test_platform.cpp 接进根工程并**链接已有的
    # go2cpp_platform**（wake_event / last_error / steady_clock / atomic_file /
    # socket_option），避免维护第二份源文件列表与主库漂移。
    # 覆盖：SleepNanos 早醒重算剩余时间（#27）、错误文本尾部 CR/LF 裁剪（#28）、
    # IsConnReset 的 EPIPE/ECONNRESET 判定（#33）、并发睡眠契约。独立工程
    # tests/platform/CMakeLists.txt 保持不变，仍可单独构建。
    # 前置条件：无（不依赖 GO2CPP_DEBUG_DUMP 等开关，默认构建即可跑）。
    add_executable(go2cpp_platform_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/test_platform.cpp)
    target_include_directories(go2cpp_platform_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_platform_test PRIVATE go2cpp_platform)
    target_compile_options(go2cpp_platform_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_platform_test COMMAND go2cpp_platform_test)
    set_tests_properties(go2cpp_platform_test PROPERTIES TIMEOUT 300)

    # platform public API 缺口补测（100% 覆盖，2026-11-18）
    add_executable(go2cpp_platform_api_gaps_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/test_platform_api_gaps.cpp)
    target_include_directories(go2cpp_platform_api_gaps_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_platform_api_gaps_test PRIVATE go2cpp_platform)
    target_compile_options(go2cpp_platform_api_gaps_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_platform_api_gaps_test COMMAND go2cpp_platform_api_gaps_test)
    set_tests_properties(go2cpp_platform_api_gaps_test PROPERTIES TIMEOUT 120)

    # ---- go2cpp::platform 编译器层（compiler.hpp）：4 组合宏自洽 ----
    # 同一份源码编 4 个目标：native / msvc 模拟 / mingw 模拟 / clang 模拟。
    # GO2CPP_TEST_FORCE_* 只改变 compiler.hpp 的宏判定，不改变任何 include 分支；
    # MSVC/MinGW 模拟同时强制平台为 Windows，从而在 Linux 上也能断言
    # HAS_POLL / PID_T_DEFINED 的 Windows 语义（测试只把语法宏字符串化，
    # 不会把 __declspec 真的喂给 GCC）。Windows 下同样编译这四个组合。
    # 覆盖：身份互斥（clang 先于 MSVC、MSVC 先于 GCC）、EXPORT/IMPORT、
    # FORCE_INLINE、ALIGN、PACKED/PACK_BEGIN/PACK_END、STRCASECMP、
    # INTRIN_HEADER、CPU_SUPPORTS、HAS_POLL、PID_T_DEFINED。
    foreach(_go2cpp_cc_case IN ITEMS native msvc mingw clang)
        add_executable(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/test_compiler_layer.cpp)
        target_include_directories(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_options(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
            PRIVATE ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        if (_go2cpp_cc_case STREQUAL "msvc")
            target_compile_definitions(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
                PRIVATE GO2CPP_TEST_FORCE_CC_MSVC=1 GO2CPP_TEST_FORCE_PLATFORM_WIN32=1)
        elseif (_go2cpp_cc_case STREQUAL "mingw")
            target_compile_definitions(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
                PRIVATE GO2CPP_TEST_FORCE_CC_GCC=1 GO2CPP_TEST_FORCE_CC_MINGW=1
                        GO2CPP_TEST_FORCE_PLATFORM_WIN32=1)
        elseif (_go2cpp_cc_case STREQUAL "clang")
            target_compile_definitions(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
                PRIVATE GO2CPP_TEST_FORCE_CC_CLANG=1)
        endif()
        add_test(NAME go2cpp_compiler_layer_${_go2cpp_cc_case}_test
                 COMMAND go2cpp_compiler_layer_${_go2cpp_cc_case}_test)
        set_tests_properties(go2cpp_compiler_layer_${_go2cpp_cc_case}_test
                             PROPERTIES TIMEOUT 60)
    endforeach()

    # ---- go2cpp::platform 跨平台语义测试（第二个目标）----
    # 补现有 test_platform.cpp 未覆盖的 5 个缺口：WakeEvent 合并/累积
    # 语义与 NativeHandle 能力边界（Windows 句柄进 WSAPoll 必须 WSAENOTSOCK）、
    # futex 丢唤醒/代际字回绕/Win7 降级算法、atomic_file 只读目标重试与
    # 跨卷行为、steady_clock 10 万次单调性、socket_option 的 SO_EXCLUSIVEADDRUSE
    # 端口劫持回归与错误码映射。同一份源码两平台都编、都跑，
    # 平台差异在测试内部用 #if defined(_WIN32) 处理。
    # 前置条件：无（默认构建即可跑；Windows 需要 ws2_32）。
    add_executable(go2cpp_platform_cross_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/test_platform_cross.cpp)
    target_include_directories(go2cpp_platform_cross_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_platform_cross_test PRIVATE go2cpp_platform)
    if (WIN32)
        target_link_libraries(go2cpp_platform_cross_test PRIVATE ws2_32)
    endif()
    target_compile_options(go2cpp_platform_cross_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_platform_cross_test
             COMMAND go2cpp_platform_cross_test)
    # 600s：Windows 只读目标重试约 1s、futex 多线程、10 万次采样；实测 < 5s。
    set_tests_properties(go2cpp_platform_cross_test PROPERTIES TIMEOUT 600)

    # ---- go2cpp::network 跨平台测试（tests/network/test_network_cross.cpp）----
    # 背景：tests/network 下 test_io / test_network / test_sse 被上面的
    # `if (NOT WIN32)` 排除，network 模块在 Windows 上零测试覆盖。本目标补
    # 5 个最高价值缺口，同一份源码两平台都编、都跑：
    #   1. R1：wait(0) 忙循环（500 ms 窗口内单次调用，CPU 增量必须 < 20%）；
    #   2. R6：300 个注册 / capacity 256 时尾部 fd 饥饿；
    #   3. EnsureWinsock 幂等 + 只 WSAStartup 一次 + 每个原生入口自初始化
    #      （子进程矩阵；失败注入不可行，见测试文件头部注释）；
    #   4. ListenTCP 的 SO_EXCLUSIVEADDRUSE（Windows）/ SO_REUSEADDR（Linux）
    #      与二次监听必失败；
    #   5. Address::Lookup 的 localhost / 非法主机名 / IPv6。
    # 测试只依赖公开头；EnsureWinsock() 在测试里按符号直接声明（链接期校验签名）。
    # 前置条件：无（默认构建即可跑；Windows 需要 ws2_32）。
    add_executable(go2cpp_network_cross_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/network/test_network_cross.cpp)
    target_include_directories(go2cpp_network_cross_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(go2cpp_network_cross_test PRIVATE go2cpp_network)
    if (WIN32)
        target_link_libraries(go2cpp_network_cross_test PRIVATE ws2_32)
    endif()
    target_compile_options(go2cpp_network_cross_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_network_cross_test COMMAND go2cpp_network_cross_test)
    # 600s：最多 12 次子进程启动（Windows；Linux 7 次）+ R1 的两个 500 ms 窗口
    # + 300 个 UDP socket；
    # 实测 Linux/Windows 均 < 5s，余量留给慢机器与 Sanitizer 构建。
    set_tests_properties(go2cpp_network_cross_test PROPERTIES TIMEOUT 600)

    # ---- go2cpp::storage 跨平台测试（tests/storage/test_storage_cross.cpp）----
    # 背景：Go2CppKv.cmake 顶部是 `if (NOT UNIX) return()`，Windows 上
    # go2cpp_kv 目标根本不存在；而 tests/storage 现有的 10 个用例在编译期就用
    # mkdtemp("/tmp") / fork()，整目录在 Windows 编不过。本目标把同一份源码
    # 两平台都编、都跑，平台差异在测试内部用 #if defined(_WIN32) 处理：
    #   1. DeleteFileIfExists 的父路径判定：父是普通文件 -> 必须失败
    #      （POSIX ENOTDIR / Windows ERROR_DIRECTORY，都映射 kInvalidArgument）；
    #      父路径不存在 -> 幂等成功（POSIX ENOENT）。防「两种错误被合并」回归；
    #   2. AtomicRename 目标只读：Windows 重试 10x100ms 后失败（实测 971-985ms），
    #      POSIX 立即成功（rename 只看目录写权限）；
    #   3. KV close-then-delete：Windows 打开中的 WAL 删不掉，必须 Close 后删；
    #      POSIX 可立即 unlink 且读者仍持 inode。Close 后重开数据必须完整；
    #   4. SSTable 持久化屏障：Finish() 的 fdatasync/fsync/_commit 之后 rename，
    #      close 再 open 必须读回全部条目。
    # 依赖直接编 src/storage 源码：Windows 上没有 go2cpp_kv 可链，复制源文件
    # 会漂移，所以用绝对路径把同一批 .cpp 加进本目标。不含 leveldb_kv.cpp
    # （它依赖第三方 leveldb，不在本测试范围）。
    # 前置条件：无（默认构建即可跑）。
    set(GO2CPP_STORAGE_CROSS_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/arena.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/memtable.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/wal.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/sstable.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/kv.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/seglog.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/queue.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/watch.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage/memcache.cpp)
    add_executable(go2cpp_storage_cross_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/storage/test_storage_cross.cpp
        ${GO2CPP_STORAGE_CROSS_SOURCES})
    target_include_directories(go2cpp_storage_cross_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/storage)
    target_compile_options(go2cpp_storage_cross_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    # 主库按需链接：go2cpp_log 在 Go2CppModules.cmake 已定义（本文件在其后
    # include）；standalone 配置下把日志实现并入本目标，保持可独立编译。
    if (TARGET go2cpp_log)
        target_link_libraries(go2cpp_storage_cross_test PRIVATE
            go2cpp_platform go2cpp_log Threads::Threads)
    else()
        target_sources(go2cpp_storage_cross_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/logging/log.cpp)
        target_link_libraries(go2cpp_storage_cross_test PRIVATE
            go2cpp_platform Threads::Threads)
    endif()
    if (WIN32)
        # go2cpp_platform 的 socket_option/wake_event 在 Windows 走 ws2_32。
        target_link_libraries(go2cpp_storage_cross_test PRIVATE ws2_32)
    endif()
    # kv.cpp 等源码直接编进本目标（不链 go2cpp_kv）：sync::Mutex 的
    # lock/UnlockSlow 是非内联符号，必须显式链接 libgo2cpp_sync。
    if (TARGET go2cpp_sync)
        target_link_libraries(go2cpp_storage_cross_test PRIVATE go2cpp_sync)
    endif()

    add_test(NAME go2cpp_storage_cross_test
             COMMAND go2cpp_storage_cross_test)
    # 600s：Windows 只读目标重试约 1s + 600 条 SSTable + KV 重开；实测 < 2s。
    set_tests_properties(go2cpp_storage_cross_test PROPERTIES TIMEOUT 600)

    # ---- Windows 平台冒烟（tests/windows）：6 个 Linux-free 模块的真实场景 ----
    # 文件名是 windows，但内容是「这些模块在 Windows 上可编译/可链接/可运行」
    # 的冒烟（time 的 UTC 格式化、frame 往返/半包/粘包/坏 CRC、LRU、error、
    # reflect/json 往返、Sleep 下界），Linux 上同样编译并运行，是跨平台回归。
    # include 顺序约束：本文件在根 CMakeLists 第 129 行 include，而
    # Go2CppCache.cmake（168 行）与 Go2CppFrame.cmake（177 行）在其后——此刻
    # go2cpp_frame / go2cpp_cache 目标尚不存在，`if (TARGET ...)` 恒假、
    # 直接 link 会被当成 -l 名字到链接期才报错。因此这里直接编 frame 实现源
    # 文件（cache 本身是 header-only INTERFACE），不引用这两个目标。
    # 前置条件：无（默认构建即可跑）。
    add_executable(go2cpp_windows_smoke_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/windows/test_windows_smoke.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/frame/frame_codec.cpp)
    target_include_directories(go2cpp_windows_smoke_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    # go2cpp_platform 是必须的：include/go2cpp/tools/time.hpp 的 `Sleep`
    # 在 _WIN32 下走 `platform::SleepNanos`（POSIX 侧走 ::nanosleep），
    # 少了它 Windows 链接期报 LNK2019。
    target_link_libraries(go2cpp_windows_smoke_test PRIVATE
        go2cpp_reflect go2cpp_error go2cpp_hash go2cpp_platform)
    target_compile_options(go2cpp_windows_smoke_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_windows_smoke_test COMMAND go2cpp_windows_smoke_test)
    set_tests_properties(go2cpp_windows_smoke_test PROPERTIES TIMEOUT 300)

    # ---- 独立工程 tests/error（6 用例）----
    # tests/error 自带 CMakeLists（project() + add_test + 自己的源文件列表），
    # 此前只能 `ctest --test-dir tests/error` 单独跑，根 ctest 完全看不到。
    # 这里作为子目录并入：它不链接主库目标（自编 error/fiber/log 实现单元），
    # 因此不改变主库依赖图，也不会与根工程的 target 重名。
    add_subdirectory(
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/error
        ${CMAKE_CURRENT_BINARY_DIR}/tests-error)

    # ---- 独立工程 tests/rd_net（4 用例）----
    # tests/rd_net/CMakeLists.txt 的注释明确要求根工程 `add_subdirectory`；
    # 依赖 go2cpp_network / go2cpp_io / go2cpp_context / go2cpp_error，四者均在
    # Go2CppModules.cmake 中、本文件（第 107 行 include）之前定义完毕。
    add_subdirectory(
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/rd_net
        ${CMAKE_CURRENT_BINARY_DIR}/tests-rd-net)

    # ---- tests/enhanced：Python 聚合报告冒烟（1 用例）----
    # tests/enhanced 是 Python/bash 增强工具集（不是 C++ 用例），其中只有
    # report.py 无需 CLI/DebugServer 等构建产物：它把矩阵 TSV + 统计 TSV +
    # defects.md 汇总成 Markdown。这里用合成的一行矩阵做冒烟，验证脚本可执行、
    # 输出文件能落盘、汇总计数正确；缺 python3 时直接不注册（不伪造失败）。
    # SKIP_RETURN_CODE=77 沿用仓库约定（脚本缺依赖时主动 skip）。
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if (Python3_Interpreter_FOUND)
        set(GO2CPP_ENHANCED_MATRIX
            ${CMAKE_CURRENT_BINARY_DIR}/enhanced-matrix.tsv)
        file(WRITE ${GO2CPP_ENHANCED_MATRIX}
            "capability\tcase\tkind\tstatus\tdetail\ncli\twiring-smoke\tnormal\tPASS\tctest wiring smoke\n")
        add_test(NAME enhanced-report
            COMMAND ${CMAKE_COMMAND} -E env
                MATRIX_FILE=${GO2CPP_ENHANCED_MATRIX}
                STATS_FILE=${CMAKE_CURRENT_BINARY_DIR}/enhanced-stats.tsv
                REPORT_FILE=${CMAKE_CURRENT_BINARY_DIR}/enhanced-report.md
                ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/enhanced/report.py)
        set_tests_properties(enhanced-report PROPERTIES
            SKIP_RETURN_CODE 77
            TIMEOUT 120)
    else()
        message(STATUS "skip enhanced-report (python3 not found)")
    endif()

    # ---- tests/bench：仅 GO2CPP_BUILD_BENCHMARKS=ON 时接入 ----
    # tests/bench 此前只有手工编译脚本（每个文件自带 main），根 ctest 零覆盖。
    # 这里只注册**能独立运行、无参数、无外部驱动**的 13 个用例；其余 10 个：
    #   - 需外部脚本组织多进程/多配置对照：concurrency_baseline / debug_overhead /
    #     fiber_vs_thread_memory / channel_thread_mixed_retry / persistence_bench；
    #   - 依赖第三方库或未入库生成代码：bench_tools_industry、bench_reflect_stage
    #     （tools_bench.pb.h）、perf_uncovered/bench_orm（sqlite + db/orm 源）；
    #   - perf_uncovered/bench_arena：需额外编 src/storage/arena.cpp；
    #   - ops_bench：源码仍调用已改名的 File::WriteV/Statx，当前编译不过，
    #     未注册（改名修复后可直接加回下面的列表）。
    # 全部链接 go2cpp_runtime（INTERFACE 汇总库），C++20 是 perf_uncovered
    # README 记录的口径（根工程默认 C++17，这里逐目标提升）。
    if (GO2CPP_BUILD_BENCHMARKS)
        # zlib：bench_gzip_crc 直接调 inflateEnd，主库的 compress 不传递
        # libz（见 Go2CppModules.cmake 的说明），必须由本目标显式链接。
        find_package(ZLIB QUIET)
        set(GO2CPP_BENCH_TEST_CASES
            gzip_crc=bench_gzip_crc.cpp
            fiber_thread_switch=fiber_vs_thread_switch.cpp
            sleep_nanos=p0b_sleep_nanos_concurrent_test.cpp
            perf_json=perf_uncovered/bench_json.cpp
            perf_split=perf_uncovered/bench_split_pv.cpp
            perf_error=perf_uncovered/bench_error.cpp
            perf_resilience=perf_uncovered/bench_resilience.cpp
            perf_trace=perf_uncovered/bench_trace.cpp
            perf_metrics=perf_uncovered/bench_metrics.cpp
            perf_config=perf_uncovered/bench_config.cpp
            perf_log=perf_uncovered/bench_log.cpp
            perf_io=perf_uncovered/bench_io.cpp
            perf_relay=perf_uncovered/bench_relay.cpp
            perf_hook=perf_uncovered/bench_hook.cpp)
        foreach(bench_case IN LISTS GO2CPP_BENCH_TEST_CASES)
            string(REPLACE "=" ";" bench_pair "${bench_case}")
            list(GET bench_pair 0 bench_name)
            list(GET bench_pair 1 bench_source)
            if (bench_name STREQUAL "gzip_crc" AND NOT ZLIB_FOUND)
                message(STATUS "skip go2cpp_bench_gzip_crc (zlib not found)")
                continue()
            endif()
            add_executable(go2cpp_bench_${bench_name}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/${bench_source})
            target_include_directories(go2cpp_bench_${bench_name} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/tests
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/perf_uncovered
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
            target_compile_features(go2cpp_bench_${bench_name} PRIVATE cxx_std_20)
            target_link_libraries(go2cpp_bench_${bench_name} PRIVATE
                go2cpp_runtime)
            if (bench_name STREQUAL "gzip_crc" AND ZLIB_FOUND)
                target_link_libraries(go2cpp_bench_${bench_name} PRIVATE
                    ZLIB::ZLIB)
            endif()
            # perf_relay 用 Hub::Register/Lookup/Unregister 的实现单元；
            # go2cpp_relay 由 Go2CppRelayHubLease.cmake 在本文件之前定义。
            if (TARGET go2cpp_relay)
                target_link_libraries(go2cpp_bench_${bench_name} PRIVATE
                    go2cpp_relay)
            endif()
            target_compile_options(go2cpp_bench_${bench_name} PRIVATE
                ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
            add_test(NAME go2cpp_bench_${bench_name}
                     COMMAND go2cpp_bench_${bench_name})
            # 是基准不是压测：单轮秒级；300s 只给慢机器留余量。
            set_tests_properties(go2cpp_bench_${bench_name} PROPERTIES
                TIMEOUT 300)
        endforeach()
    endif()

    # ---- C-4.3 B 组：encoding/os/platform/reflect/tools 固定工作量 bench ----
    # 只注册可执行目标，**不注册 ctest**（基准需独占机器，手工运行）。
    # 运行：taskset -c 2 .build-c43/go2cpp_bench_<module>
    # 口径：固定迭代 + 进程内 5 sample 的 median/CV；外层 5 进程取跨进程 CV。
    # tools 的三个热路径是 header-only（fmt/strconv/strings），只需 error 库。
    set(GO2CPP_C43_BENCH_CASES
        encoding=go2cpp_encoding
        os=go2cpp_os
        platform=go2cpp_platform
        reflect=go2cpp_reflect
        tools=go2cpp_error)
    foreach(bench_case IN LISTS GO2CPP_C43_BENCH_CASES)
        string(REPLACE "=" ";" bench_pair "${bench_case}")
        list(GET bench_pair 0 bench_name)
        list(GET bench_pair 1 bench_lib)
        add_executable(go2cpp_bench_${bench_name}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/bench/bench_${bench_name}.cpp)
        target_include_directories(go2cpp_bench_${bench_name} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_features(go2cpp_bench_${bench_name} PRIVATE cxx_std_17)
        target_link_libraries(go2cpp_bench_${bench_name} PRIVATE ${bench_lib})
        target_compile_options(go2cpp_bench_${bench_name} PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endforeach()

endif()

# ---- 乱序直方图（P0-2）：纯计算模块，库与测试目标见该文件 ----
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Go2CppReorderHistogram.cmake)

# ---- 自适应 FEC 冗余度（P1-2）：纯计算模块，库与测试目标见该文件 ----
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Go2CppFecController.cmake)

# ---- media 的 bento 子集缺链补丁（GO2CPP_WITH_MEDIA=ON 时链接期才暴露）----
# go2cpp_media_bento_core 直接编入 src/bento/net/channel.cpp，该 TU 调用
# net::ReorderHistogram / net::FecController；两个实现目标由上面两行 include
# 定义，而 Go2CppMedia.cmake 在根 CMakeLists 第 128 行就被 include（早于本
# 文件末尾 include 的这两个 cmake）——它 add_library 时这两个 TARGET 还不存在，
# 所以链接不到。缺符号表现为 media_test_transport / e2e / sfu 等目标在链接期
# undefined reference（GO2CPP_WITH_MEDIA=ON 才暴露；改前 media 默认 OFF，从未
# 走到这条路径）。这里在两者都定义完之后补链；MEDIA=OFF 或用户关掉这两个可选
# 模块时整段跳过，不影响默认构建。
# 注意：本文件在根 CMakeLists 第 107 行 include，此刻 go2cpp_media_bento_core
# 还没创建（Go2CppMedia.cmake 在第 128 行）。所以这里不能直接 if (TARGET ...)
# —— 必须用 cmake_language(DEFER) 把补链推迟到根目录处理结束时（所有目标已
# 定义、生成阶段之前）执行。
function(go2cpp_link_media_bento_core_dependencies)
    if (NOT TARGET go2cpp_media_bento_core)
        return()
    endif()
    if (TARGET go2cpp_reorder_histogram)
        target_link_libraries(go2cpp_media_bento_core
            PUBLIC go2cpp_reorder_histogram)
    endif()
    if (TARGET go2cpp_fec_controller)
        target_link_libraries(go2cpp_media_bento_core
            PUBLIC go2cpp_fec_controller)
    endif()
endfunction()
cmake_language(DEFER CALL go2cpp_link_media_bento_core_dependencies)

# ---- media 跨平台测试（jitter/capture/signaling/codec 的平台语义守卫）----
# Go2CppMedia.cmake 在根 CMakeLists 第 131 行才 include（本文件在第 110 行），
# 此刻 go2cpp_media 还不存在，无法直接 target_link_libraries。用 DEFER 推迟到
# 根目录处理结束时注册（与上面 go2cpp_link_media_bento_core_dependencies 同法）。
# Windows 上 Go2CppMedia.cmake 直接 return()，测试目标自然不存在。
function(go2cpp_add_media_cross_test source_root)
    if (NOT TARGET go2cpp_media)
        return()
    endif()
    add_executable(media_test_cross
        ${source_root}/tests/media/test_media_cross.cpp)
    target_include_directories(media_test_cross PRIVATE
        ${source_root}/tests/media)
    target_link_libraries(media_test_cross PRIVATE go2cpp_media)
    target_compile_options(media_test_cross PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME media_cross COMMAND media_test_cross)
    set_tests_properties(media_cross PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)
endfunction()
cmake_language(DEFER CALL go2cpp_add_media_cross_test "${CMAKE_CURRENT_SOURCE_DIR}")

# ---- WebRTC 最小端到端 demo（大任务 2 / P0，2026-11-28）----
# 与 media_test_cross 同样的原因用 DEFER 推迟：本文件在根 CMakeLists 第 110 行
# include，而 go2cpp_media 在 131 行才创建。demo 与 e2e 测试共享
# examples/webrtc_min/webrtc_min.hpp；POSIX only（Windows 上 media 直接 return）。
# 依赖 go2cpp_p2p 的 Candidate 文本格式，p2p 未构建时跳过而不是编译失败。
function(go2cpp_add_webrtc_min_targets source_root)
    # Windows/MSVC：webrtc_min.hpp 是 POSIX socket 实现（arpa/inet.h、poll、
    # close、ssize_t），且 Windows 构建无 OpenSSL（DTLS 走 null backend），
    # webrtc_e2e 无法跑通。按 WIN32 在 CMake 层排除（与 bento_test_socks5
    # 同款裁剪，见 docs/plans/windows-autopilot.md），不在示例里散写 #ifdef。
    # Linux/POSIX 的默认注册不变。
    if (WIN32)
        message(STATUS "webrtc_min: skipped (POSIX-only example)")
        return()
    endif()
    if (NOT TARGET go2cpp_media OR NOT TARGET go2cpp_p2p)
        message(STATUS "webrtc_min: skipped (go2cpp_media / go2cpp_p2p not built)")
        return()
    endif()
    add_executable(webrtc_min_demo
        ${source_root}/examples/webrtc_min/main.cpp)
    target_include_directories(webrtc_min_demo PRIVATE
        ${source_root}/examples/webrtc_min)
    target_link_libraries(webrtc_min_demo PRIVATE go2cpp_media go2cpp_p2p)
    target_compile_options(webrtc_min_demo PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})

    add_executable(webrtc_e2e_test
        ${source_root}/tests/webrtc_e2e/test_min_e2e.cpp)
    target_include_directories(webrtc_e2e_test PRIVATE
        ${source_root}/examples/webrtc_min)
    target_link_libraries(webrtc_e2e_test PRIVATE go2cpp_media go2cpp_p2p)
    target_compile_options(webrtc_e2e_test PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME webrtc_e2e COMMAND webrtc_e2e_test)
    set_tests_properties(webrtc_e2e PROPERTIES TIMEOUT 120 LABELS webrtc)
endfunction()
cmake_language(DEFER CALL go2cpp_add_webrtc_min_targets "${CMAKE_CURRENT_SOURCE_DIR}")


# ---- A2 补测（2026-11-13）：media ④ 混合 + app ①②④ ----
# 本文件在根 CMakeLists 第 109 行 include，此刻 go2cpp_media / go2cpp_app 还未
# 创建（分别在 130 / 166 行）。与上面的 media_test_cross 相同，用 DEFER 推迟到
# 根目录处理结束再注册，保证两个目标都已存在。
#   - media_test_a2_mixed：并发 + 慢消费者 + 对端断连 + 部分失败同场，含变异靶；
#   - app_test_a2       ：1e6 迭代压测 + 10 万次固定种子随机 + 混合四要素。
# 两个可执行文件都识别 GO2CPP_TEST_FILTER（media / app），便于按模块单跑。
function(go2cpp_add_a2_supplement_tests source_root)
    if (TARGET go2cpp_media AND NOT TARGET media_test_a2_mixed)
        add_executable(media_test_a2_mixed
            ${source_root}/tests/media/test_media_a2_mixed.cpp)
        target_include_directories(media_test_a2_mixed PRIVATE
            ${source_root}/tests/media)
        target_link_libraries(media_test_a2_mixed PRIVATE go2cpp_media)
        target_compile_options(media_test_a2_mixed PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
        add_test(NAME media_a2_mixed COMMAND media_test_a2_mixed)
        set_tests_properties(media_a2_mixed PROPERTIES
            TIMEOUT 120 SKIP_RETURN_CODE 77)
    endif()
    if (TARGET go2cpp_app AND NOT WIN32 AND NOT TARGET app_test_a2)
        add_executable(app_test_a2 ${source_root}/tests/app/app_test_a2.cpp)
        target_include_directories(app_test_a2 PRIVATE ${source_root}/tests/app)
        target_link_libraries(app_test_a2 PRIVATE go2cpp_app)
        target_compile_options(app_test_a2 PRIVATE
            ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${APP_OPT_FLAGS})
        add_test(NAME app_a2 COMMAND app_test_a2)
        set_tests_properties(app_a2 PROPERTIES TIMEOUT 300)
    endif()
endfunction()
cmake_language(DEFER CALL go2cpp_add_a2_supplement_tests "${CMAKE_CURRENT_SOURCE_DIR}")

# ---- p2p cross-platform tests (network enumeration / STUN / TURN / priority) ----
# Go2CppTests.cmake is included before Go2CppP2P.cmake (see the top-level
# CMakeLists.txt), so go2cpp_p2p does not exist yet at this point. Defer the
# registration to directory scope, where the p2p target has been created.
# MSVC builds force GO2CPP_WITH_P2P=OFF, so the target is skipped there.
function(go2cpp_add_p2p_cross_test source_root)
    if (NOT TARGET go2cpp_p2p)
        return()
    endif()
    add_executable(go2cpp_p2p_cross_test
        ${source_root}/tests/p2p/test_p2p_cross.cpp)
    target_link_libraries(go2cpp_p2p_cross_test PRIVATE go2cpp_p2p)
    target_include_directories(go2cpp_p2p_cross_test PRIVATE
        ${source_root}/tests/p2p)
    target_compile_options(go2cpp_p2p_cross_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_p2p_cross_test COMMAND go2cpp_p2p_cross_test)
    set_tests_properties(go2cpp_p2p_cross_test PROPERTIES TIMEOUT 120)
endfunction()
cmake_language(DEFER CALL go2cpp_add_p2p_cross_test "${CMAKE_CURRENT_SOURCE_DIR}")

# ---- RPC public API surface test (standalone main, 2026-11-18) ----
# Go2CppTests.cmake is included before Go2CppRpc.cmake, so defer the target
# creation to directory scope where go2cpp_rpc already exists.
function(go2cpp_add_rpc_api_test source_root)
    if (NOT TARGET go2cpp_rpc OR NOT EXISTS ${source_root}/tests/rpc/test_rpc_api_surface.cpp)
        return()
    endif()
    add_executable(go2cpp_rpc_api_test
        ${source_root}/tests/rpc/test_rpc_api_surface.cpp)
    target_link_libraries(go2cpp_rpc_api_test PRIVATE go2cpp_rpc)
    target_compile_options(go2cpp_rpc_api_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    add_test(NAME go2cpp_rpc_api_test COMMAND go2cpp_rpc_api_test)
    set_tests_properties(go2cpp_rpc_api_test PROPERTIES TIMEOUT 60)
endfunction()
cmake_language(DEFER CALL go2cpp_add_rpc_api_test "${CMAKE_CURRENT_SOURCE_DIR}")

# ---- A3 基准（network/app/media）：只构建、不注册 ctest ----
include(cmake/Go2CppA3Bench.cmake)

# ---- T2-6：A3 bench 入 ctest 标签（ctest -L bench），默认测试集不跑 ----
# 背景与判据见 docs/reports/t3/task2-completion-audit-2026-11-27.md 未完成清单 6。
# A3 bench 是 0.1–1 s 样本 × 5 轮、需要 taskset 绑核的计时负载；混进默认 ctest
# 会被并行/机器负载放大成不稳定用例，因此：
#   * 统一注册 LABELS bench（-L bench 显式选择）；
#   * CMake >= 3.28 用 test property EXCLUDE_FROM_ALL 把它们排除出「无选择参数」
#     的默认 ctest（裸 ctest 不跑），显式 ctest -L bench / -R a3_ 仍会跑；
#   * 旧 CMake 退化为纯标签，裸 ctest 时需加 -LE bench。
# 验收入口：ctest -L bench -N 应列出 5 个（bento 随 WITH_BENTO 开关）。
function(go2cpp_add_a3_bench_tests)
    # 记录「目标名 + 固定参数」对；参数为空表示无参（各 bench 自带默认场景）。
    set(_a3_bench_pairs
        a3_network_bench "--parse 200000"
        a3_app_bench ""
        a3_media_bench ""
        a3_p2p_bench ""
        a3_bento_bench "--frame --rounds 3")
    set(_a3_bench_registered "")
    while(_a3_bench_pairs)
        list(POP_FRONT _a3_bench_pairs _a3_bench_name)
        list(POP_FRONT _a3_bench_pairs _a3_bench_args)
        if (TARGET ${_a3_bench_name})
            if (_a3_bench_args STREQUAL "")
                add_test(NAME ${_a3_bench_name} COMMAND ${_a3_bench_name})
            else()
                separate_arguments(_a3_bench_argv NATIVE_COMMAND "${_a3_bench_args}")
                add_test(NAME ${_a3_bench_name}
                         COMMAND ${_a3_bench_name} ${_a3_bench_argv})
            endif()
            list(APPEND _a3_bench_registered ${_a3_bench_name})
        endif()
    endwhile()
    if (_a3_bench_registered)
        set_tests_properties(${_a3_bench_registered}
            PROPERTIES LABELS bench TIMEOUT 900)
        if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
            set_tests_properties(${_a3_bench_registered}
                PROPERTIES EXCLUDE_FROM_ALL TRUE)
        endif()
    endif()
endfunction()
cmake_language(DEFER CALL go2cpp_add_a3_bench_tests)
