# ---------------------------------------------------------------------------
# demo 06：网络 + 存储演示台（HTTP/1.1 · HTTP/2 · epoll · SQLite · KV，30306）
#
# ## 作为主工程子目录（验收路径）
#   cmake -S . -B .build-gmp -DGO2CPP_BUILD_DEMOS=ON -DGO2CPP_WITH_SQLITE=ON
#   cmake --build .build-gmp --target demo06_netstorage -j4
# 主 CMakeLists.txt 的 demo 注册块会 add_subdirectory 本目录。
#
# ## 作为独立工程（不依赖其它 demo 的源码完整性）
#   cmake -S demo/06-network-storage -B .build-demo06 -G Ninja \
#         -DCMAKE_BUILD_TYPE=Release
#   cmake --build .build-demo06 --target demo06_netstorage -j8
# 此时本文件会先把主工程 add_subdirectory 进来，并关闭测试/示例/其它 demo。
#
# 依赖三个基座 target：
#   go2cpp_network  —— http::Server/Client、http2::Connection、io::IOBackend
#   go2cpp_storage  —— storage::DB（需要 GO2CPP_WITH_SQLITE=ON）
#   go2cpp_kv       —— storage::KV（默认 ON）
# 缺任何一个都直接 FATAL_ERROR，不静默降级（演示不能假装跑了）。
# ---------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(go2cpp_demo06_netstorage CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)

    if(NOT DEFINED GO2CPP_SOURCE_DIR)
        get_filename_component(GO2CPP_SOURCE_DIR
                               "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    endif()
    if(NOT EXISTS "${GO2CPP_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "GO2CPP_SOURCE_DIR 不是 go2cpp 真树根目录: ${GO2CPP_SOURCE_DIR}")
    endif()
    # 主工程顶层用 CMAKE_SOURCE_DIR 推断仓库根；作为子目录加入时必须显式覆盖。
    set(GO2CPP_PROJECT_ROOT "${GO2CPP_SOURCE_DIR}" CACHE PATH "" FORCE)
    set(GO2CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GO2CPP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(GO2CPP_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
    set(GO2CPP_WITH_BENTO OFF CACHE BOOL "" FORCE)
    set(GO2CPP_WITH_SQLITE ON CACHE BOOL "" FORCE)
    set(GO2CPP_WITH_KV ON CACHE BOOL "" FORCE)
    find_package(Threads REQUIRED)
    add_subdirectory("${GO2CPP_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/go2cpp")
endif()

if(NOT TARGET go2cpp_network)
    message(FATAL_ERROR
        "demo06_netstorage 需要 go2cpp_network（主工程默认构建）；"
        "请确认 add_subdirectory 顺序与 GO2CPP_BUILD_DEMOS=ON。")
endif()
if(NOT TARGET go2cpp_storage)
    message(FATAL_ERROR
        "demo06_netstorage 需要 go2cpp_storage；"
        "请用 -DGO2CPP_WITH_SQLITE=ON 重新 configure（需要系统 libsqlite3）。")
endif()
if(NOT TARGET go2cpp_kv)
    message(FATAL_ERROR
        "demo06_netstorage 需要 go2cpp_kv；请用 -DGO2CPP_WITH_KV=ON 重新 configure。")
endif()

add_executable(demo06_netstorage
    main.cpp
    common.cpp
    net_bench.cpp
    storage_bench.cpp
    handlers.cpp)

target_compile_features(demo06_netstorage PRIVATE cxx_std_20)
target_include_directories(demo06_netstorage PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(demo06_netstorage PRIVATE
    go2cpp_network
    go2cpp_storage
    go2cpp_kv
    Threads::Threads)
target_compile_options(demo06_netstorage PRIVATE -Wall -Wextra)

# 固定输出到构建根，README 里的运行命令不依赖子目录名。
set_target_properties(demo06_netstorage PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
