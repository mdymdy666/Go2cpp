# demo 03：WebRTC 媒体栈仪表盘（端口 30303）
#
# 依赖主仓的 go2cpp_media / go2cpp_network target。两种构建方式：
#   1) 主构建（需要 -DGO2CPP_WITH_MEDIA=ON，且根 CMakeLists 注册本目录）：
#        cmake --build .build-gmp --target demo03_media
#   2) 独立 demo 工程（推荐本目录自己的 README 流程）：
#        cmake -S demo -B .build-demo03 -G Ninja \
#              -DGO2CPP_SOURCE_DIR=/UserData/CodexWorkSpace/Go2cpp
#        cmake --build .build-demo03 --target demo03_media
#
# 本文件不自带 add_subdirectory 主仓，避免在主构建里重复定义 target。

if(NOT TARGET go2cpp_media)
    message(WARNING
        "demo03_media 未构建：当前配置没有 go2cpp_media target。"
        "请用 demo/CMakeLists.txt 的独立工程，或在主构建打开 -DGO2CPP_WITH_MEDIA=ON。")
    return()
endif()

find_package(Threads REQUIRED)

add_executable(demo03_media
    main.cpp
    demo_engine.cpp
    http_api.cpp
    json_util.cpp
    p2p_link.cpp
    scenario_common.cpp
    scenario_rtp.cpp
    scenario_srtp.cpp
    scenario_jitter.cpp
    scenario_nack.cpp
    scenario_twcc.cpp
    scenario_p2p.cpp
    web_ui.cpp
)

target_link_libraries(demo03_media PRIVATE
    go2cpp_media
    go2cpp_network
    Threads::Threads
)

target_compile_options(demo03_media PRIVATE -Wall -Wextra -Wpedantic)

# 统一放到构建根目录，验收命令写 `.build-*/demo03_media` 即可。
set_target_properties(demo03_media PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
