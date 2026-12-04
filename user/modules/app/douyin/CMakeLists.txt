# Go2Cpp 抖音：作为 user/modules/app 的子目录构建（顶层只加一行
# `add_subdirectory(douyin)`）。本文件不再 project()/cmake_minimum_required()，
# 复用顶层的 C++ 标准、编译选项与已构建库目标。
#
# 顶层 `-DGO2CPP_WITH_BENTO=ON` 时 go2cpp_bento_http 在进入本目录前已定义，
# 于是接线 HTTP；否则只构建数据/路由骨架并明确打印跳过原因（不静默产出空壳）。

find_package(Threads REQUIRED)

# SQLite3 探测按平台分派（Windows 适配）：
#   * Linux 保持原有 pkg-config 行为，不改动既有构建语义；
#   * Windows 上 pkg-config 常命中 Cygwin/MSYS 的 pkgconf，返回
#     `-I/usr/include -L/usr/lib` 这类宿主路径，generate 阶段直接失败
#     （Imported target "PkgConfig::DOUYIN_SQLITE3" includes non-existent
#     path "/usr/include"）。改为显式探测：
#       1) 调用方传入 -DSQLITE3_INCLUDE_DIR=... -DSQLITE3_LIBRARY=...
#          （预编译静态库场景；变量已在缓存时 find_* 不再搜索）；
#       2) 否则 find_path/find_library 兜底；
#     两者的产物统一挂到 INTERFACE 目标 douyin_sqlite3 上。
if (WIN32)
    find_path(SQLITE3_INCLUDE_DIR sqlite3.h)
    find_library(SQLITE3_LIBRARY NAMES sqlite3)
    if (NOT SQLITE3_INCLUDE_DIR OR NOT SQLITE3_LIBRARY)
        message(FATAL_ERROR
            "douyin: Windows 下未找到 sqlite3。请显式传 "
            "-DSQLITE3_INCLUDE_DIR=<含 sqlite3.h 的目录> "
            "-DSQLITE3_LIBRARY=<libsqlite3.a 或 sqlite3.lib>")
    endif()
    add_library(douyin_sqlite3 INTERFACE)
    target_include_directories(douyin_sqlite3 INTERFACE ${SQLITE3_INCLUDE_DIR})
    target_link_libraries(douyin_sqlite3 INTERFACE ${SQLITE3_LIBRARY})
    message(STATUS "douyin: sqlite3 = ${SQLITE3_LIBRARY}（include ${SQLITE3_INCLUDE_DIR}）")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DOUYIN_SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
endif()

set(DOUYIN_SOURCES
    main.cpp
    store/database.cpp
    store/database_pool.cpp
    store/dao.cpp
    server/http_types.cpp
    server/handlers.cpp
    server/security.cpp
    server/auth.cpp
    server/multipart.cpp
    server/stream_multipart.cpp
    store/dao_social.cpp
    store/dao_transcode.cpp
    media/media_pipeline.cpp
    media/transcode_queue.cpp
)
set(DOUYIN_LIBS Threads::Threads)
if (WIN32)
    list(APPEND DOUYIN_LIBS douyin_sqlite3)
else()
    list(APPEND DOUYIN_LIBS PkgConfig::DOUYIN_SQLITE3)
endif()

# db.cpp 的 IO 锁依赖 go2cpp::sync::Mutex。GMP 构建已通过 go2cpp_runtime
# 间接带入；非 GMP 构建（裁剪 network/runtime）必须显式补上，否则链接失败。
if (TARGET go2cpp_sync)
    list(APPEND DOUYIN_LIBS go2cpp_sync)
endif()

# go2cpp_storage 在顶层 CMakeLists 第 238 行才 include，晚于第 188 行的
# add_subdirectory(user/modules/app)，所以在 douyin 里通常看不到该目标。
# 这里沿用原独立构建的做法：直接编 src/storage/db.cpp（+ go2cpp_log），
# 只在目标确实存在时才复用（未来顶层调整顺序后自动切换）。
if (TARGET go2cpp_storage)
    list(APPEND DOUYIN_LIBS go2cpp_storage)
else()
    list(APPEND DOUYIN_SOURCES ${CMAKE_SOURCE_DIR}/src/storage/db.cpp)
    if (TARGET go2cpp_log)
        list(APPEND DOUYIN_LIBS go2cpp_log)
    else()
        list(APPEND DOUYIN_SOURCES ${CMAKE_SOURCE_DIR}/src/logging/log.cpp)
    endif()
endif()

if (TARGET go2cpp_bento_http)
    list(APPEND DOUYIN_SOURCES server/bento_adapter.cpp)
    list(APPEND DOUYIN_LIBS go2cpp_bento_http)
endif()

# GMP 连接层（Stage 1 PoC）：--gmp / DOUYIN_GMP=1 时用 Scheduler + hook 承载
# accept 与每连接。go2cpp_network 已 PUBLIC 依赖 io/scheduler/context/sync；
# go2cpp_runtime 额外带上 go2cpp_hook 与 `--no-as-needed`，保证 recv/send 的
# libc 拦截符号不被链接器丢弃（否则 hook 加载了也不会生效）。
# Windows 例外（适配层）：hook 依赖 LD_PRELOAD + dlsym(RTLD_NEXT)，Windows
# 没有等价机制，go2cpp_hook 在 Windows 上只是空实现（enabled() 恒 false），
# GMP 连接层的 park/wake 全部失效、退化成阻塞线程。因此 Windows 不编 GMP
# 连接层、也不显式链 go2cpp_runtime（network/io 仍会经 go2cpp_bento_http 的
# PUBLIC 依赖传递进来，但编译期不再定义 DOUYIN_HAVE_GMP_HTTP）。
# main.cpp 的 `#if !defined(DOUYIN_HAVE_GMP_HTTP)` 分支会自动回退 bento 并
# 打印原因，所以这里只影响连接层选择，不影响数据/路由/静态文件。
if (WIN32)
    message(STATUS "douyin: Windows 无 hook interposition，GMP 连接层不参与构建（自动回退 bento）")
elseif (TARGET go2cpp_network AND TARGET go2cpp_runtime)
    list(APPEND DOUYIN_SOURCES server/gmp_http_server.cpp)
    list(APPEND DOUYIN_LIBS go2cpp_runtime)
    set(DOUYIN_HAVE_GMP_HTTP TRUE)
endif()

# 调试探针（GO2CPP_DEBUG_HTTP_PORT 设置时才启动；默认 OFF 构建 Start 返回 false）。
if (TARGET go2cpp_debug)
    list(APPEND DOUYIN_LIBS go2cpp_debug)
endif()

add_executable(douyin ${DOUYIN_SOURCES})
target_include_directories(douyin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(douyin PRIVATE ${DOUYIN_LIBS})
target_compile_options(douyin PRIVATE -Wall -Wextra -Wpedantic)

if (TARGET go2cpp_bento_http)
    target_compile_definitions(douyin PRIVATE DOUYIN_HAVE_BENTO_HTTP=1)
    message(STATUS "douyin: HTTP 接线已启用（go2cpp_bento_http，默认 127.0.0.1:30080）")
else()
    message(STATUS "douyin: bento http 未启用，跳过")
endif()

if (DOUYIN_HAVE_GMP_HTTP)
    target_compile_definitions(douyin PRIVATE DOUYIN_HAVE_GMP_HTTP=1)
    message(STATUS "douyin: GMP HTTP 连接层已启用（--gmp / DOUYIN_GMP=1）")
else()
    message(STATUS "douyin: GMP HTTP 连接层跳过（go2cpp_network/go2cpp_runtime 不可用）")
endif()
