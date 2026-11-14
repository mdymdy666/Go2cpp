# ============================================================================
# A3 性能基准（network / app / media / bento）
#
# 背景：A3 要求每个模块有「5 轮中位 + CV、绑核、同窗口 A/B、工业对照、RSS/数据量、
# 指令数」六项可复现证据。本文件只新增 bench 可执行文件，**不改任何生产代码**。
#
# 注册方式：由 cmake/Go2CppTests.cmake 末尾 `include(cmake/Go2CppA3Bench.cmake)`
# 引入。Go2CppTests.cmake 在根 CMakeLists 的第 109 行就被 include，那时
# go2cpp_network / go2cpp_app / go2cpp_media 还没有创建（分别在 103/130/166 行），
# 因此这里用 cmake_language(DEFER) 推迟到目录处理结束再建目标 —— 与同文件里
# go2cpp_add_media_cross_test / go2cpp_add_p2p_cross_test 的做法一致。
#
# 只构建、不注册 ctest：这些基准是计时基准（0.1–1 s 样本、5 轮、需要绑核），
# 放进 ctest 会被机器负载放大成不稳定用例；报告里给出完整运行命令。
#
# 运行示例（见 docs/reports/a3-*.md）：
#   cmake -B .build-a3 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
#         -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_MEDIA=ON
#   cmake --build .build-a3 --target a3_network_bench a3_app_bench a3_media_bench -j8
# ============================================================================

function(go2cpp_add_a3_bench_targets source_root)
    if (NOT GO2CPP_BUILD_TESTS)
        return()
    endif()
    # benchmark 直接使用 POSIX 头（socket / /proc），Windows 无等价实现，
    # 与 bench_net_batch 的处理一致：Windows 上该目标不存在。
    if (WIN32)
        message(STATUS "A3 bench: Windows 不构建（POSIX-only）")
        return()
    endif()

    # ---- network：HTTP/1.1 静态文件服务（对 nginx）+ 解析/序列化 ----
    if (TARGET go2cpp_network AND NOT TARGET a3_network_bench)
        add_executable(a3_network_bench
            ${source_root}/tests/bench/a3_network_bench.cpp)
        target_include_directories(a3_network_bench PRIVATE ${source_root}/include)
        target_link_libraries(a3_network_bench PRIVATE go2cpp_network)
        target_compile_options(a3_network_bench PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()

    # ---- app：StreamTable 调度 + frame 编解码 ----
    if (TARGET go2cpp_app AND NOT TARGET a3_app_bench)
        add_executable(a3_app_bench
            ${source_root}/tests/bench/a3_app_bench.cpp)
        target_include_directories(a3_app_bench PRIVATE ${source_root}/include)
        target_link_libraries(a3_app_bench PRIVATE go2cpp_app)
        target_compile_options(a3_app_bench PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()

    # ---- media：SRTP / JitterBuffer / RTP；SRTP 对照需要 libcrypto ----
    if (TARGET go2cpp_media AND NOT TARGET a3_media_bench)
        find_library(A3_BENCH_CRYPTO_LIBRARY crypto)
        if (A3_BENCH_CRYPTO_LIBRARY)
            add_executable(a3_media_bench
                ${source_root}/tests/bench/a3_media_bench.cpp)
            target_include_directories(a3_media_bench PRIVATE ${source_root}/include)
            target_link_libraries(a3_media_bench PRIVATE go2cpp_media
                ${A3_BENCH_CRYPTO_LIBRARY})
            target_compile_options(a3_media_bench PRIVATE
                ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
        else()
            message(STATUS "A3 bench: 跳过 a3_media_bench（找不到 libcrypto，"
                           "SRTP 的 OpenSSL 对照不可用）")
        endif()
    endif()
    # ---- bento：HTTP 1KB（对 nginx）+ WS echo + 帧编解码（对 protobuf）----
    # 依赖 go2cpp_bento_http / go2cpp_bento_ws（GO2CPP_WITH_BENTO=ON 且
    # go2cpp_network 存在时才有）；两者缺一不建目标，不静默降级。
    if (TARGET go2cpp_bento_http AND TARGET go2cpp_bento_ws
        AND NOT TARGET a3_bento_bench)
        add_executable(a3_bento_bench
            ${source_root}/tests/bench/a3_bento_bench.cpp)
        target_include_directories(a3_bento_bench PRIVATE ${source_root}/include)
        target_link_libraries(a3_bento_bench PRIVATE go2cpp_bento_http go2cpp_bento_ws)
        # 帧编解码的工业对照：系统 libprotobuf（CodedStream）。找不到时 bench
        # 仍可构建，--frame 只测 bento 并打印 no_libprotobuf，不编造对照数字。
        find_library(A3_BENCH_PROTOBUF_LIBRARY protobuf)
        if (A3_BENCH_PROTOBUF_LIBRARY)
            target_link_libraries(a3_bento_bench PRIVATE ${A3_BENCH_PROTOBUF_LIBRARY})
            target_compile_definitions(a3_bento_bench
                PRIVATE GO2CPP_A3_BENTO_WITH_PROTOBUF=1)
        else()
            message(STATUS "A3 bench: a3_bento_bench 无 libprotobuf，帧对照被跳过")
        endif()
        target_compile_options(a3_bento_bench PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()
    # ---- p2p：STUN Binding 往返 / TURN Allocate 与中继数据面 / ICE 收敛 / 打洞建链 ----
    if (TARGET go2cpp_p2p AND NOT TARGET a3_p2p_bench)
        add_executable(a3_p2p_bench
            ${source_root}/tests/bench/a3_p2p_bench.cpp)
        target_include_directories(a3_p2p_bench PRIVATE ${source_root}/include)
        target_link_libraries(a3_p2p_bench PRIVATE go2cpp_p2p)
        target_compile_options(a3_p2p_bench PRIVATE
            ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS})
    endif()
endfunction()

cmake_language(DEFER CALL go2cpp_add_a3_bench_targets "${CMAKE_CURRENT_SOURCE_DIR}")
