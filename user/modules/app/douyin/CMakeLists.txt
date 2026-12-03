# Go2Cpp 抖音：作为 user/modules/app 的子目录构建（顶层只加一行
# `add_subdirectory(douyin)`）。本文件不再 project()/cmake_minimum_required()，
# 复用顶层的 C++ 标准、编译选项与已构建库目标。
#
# 顶层 `-DGO2CPP_WITH_BENTO=ON` 时 go2cpp_bento_http 在进入本目录前已定义，
# 于是接线 HTTP；否则只构建数据/路由骨架并明确打印跳过原因（不静默产出空壳）。

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DOUYIN_SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)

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
set(DOUYIN_LIBS Threads::Threads PkgConfig::DOUYIN_SQLITE3)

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
