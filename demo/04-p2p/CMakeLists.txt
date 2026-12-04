# ---------------------------------------------------------------------------
# demo 04：P2P 公网穿透实验台（STUN / ICE / 打洞 / TURN / NAT 探测，端口 30304）
#
# 作为主构建的子目录使用（根 CMakeLists 已注册 demo/04-p2p）：
#   cmake -S . -B .build-gmp -DGO2CPP_BUILD_DEMOS=ON
#   cmake --build .build-gmp --target demo04_p2p -j4
#   ./.build-gmp/demo-04-p2p/demo04_p2p          # 默认 30304
#
# 依赖全部来自基座：
#   go2cpp_p2p       STUN / 候选 / 信令 / ICE pair / TURN / UDP transport
#   go2cpp_platform  跨平台 socket 基础类型（由 go2cpp_p2p 传递链接）
#   Threads          本 demo 的 HTTP 线程与 NAT 模拟线程
#
# 注意：本 demo 不链接 runtime / bento，避免 hook 拦截 P2P 的独立 poll 路径；
# HTTP 层用最小 POSIX socket 实现（见 http_server.cpp），只服务本机演示。
# ---------------------------------------------------------------------------
add_executable(demo04_p2p
    main.cpp
    http_server.cpp
    demo_state.cpp
    nat_sim.cpp
    stun_card.cpp
    candidate_card.cpp
    punch_card.cpp
    turn_card.cpp
    nat_card.cpp
    netinfo_card.cpp
)

target_include_directories(demo04_p2p PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(demo04_p2p PRIVATE
    go2cpp_p2p
    go2cpp_platform
    Threads::Threads)
target_compile_features(demo04_p2p PRIVATE cxx_std_17)
target_compile_options(demo04_p2p PRIVATE ${GO2CPP_WARN_FLAGS})

# 固定输出到 .build-gmp/demo-04-p2p/demo04_p2p，README / verify 脚本按此路径找。
set_target_properties(demo04_p2p PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
