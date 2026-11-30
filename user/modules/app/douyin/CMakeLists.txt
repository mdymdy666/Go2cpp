# Go2Cpp 抖音骨架的**独立**构建（不改仓库顶层 CMakeLists）。
#
# 为什么独立：文件所有权限制本轮只允许写 user/modules/app/douyin/**，而
# user/modules/app/CMakeLists.txt 属于共享文件。接入 HTTP 服务端后，把
# `add_subdirectory(douyin)` 加到 user/modules/app/CMakeLists.txt（一个逻辑
# 单元一个 commit）即可复用顶层已构建的 go2cpp_bento_http 目标。
#
# 用法：
#   cmake -S user/modules/app/douyin -B .build-douyin -DCMAKE_BUILD_TYPE=Release
#   cmake --build .build-douyin -j"$(nproc)"
cmake_minimum_required(VERSION 3.20)
project(go2cpp_douyin_skeleton LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(REPO_INCLUDE "${REPO_ROOT}/include")
if (NOT EXISTS "${REPO_INCLUDE}/go2cpp/storage/db.hpp")
    message(FATAL_ERROR "找不到仓库头文件：${REPO_INCLUDE}（请从真树构建）")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
find_package(Threads REQUIRED)

# 只编译骨架真正用到的两个仓库实现：
#   - storage/db.cpp：SQLite 封装（含 WAL/事务/预编译语句）；
#   - logging/log.cpp：db.cpp 的日志依赖。
# 不链 http.cpp/socket.cpp：那会拖入 io/scheduler 全栈（见 README「接入 HTTP」）。
add_library(go2cpp_support STATIC
    "${REPO_ROOT}/src/storage/db.cpp"
    "${REPO_ROOT}/src/logging/log.cpp"
)
target_include_directories(go2cpp_support PUBLIC "${REPO_INCLUDE}")
target_link_libraries(go2cpp_support PUBLIC PkgConfig::SQLITE3 Threads::Threads)

add_executable(douyin
    main.cpp
    store/database.cpp
    store/dao.cpp
    server/http_types.cpp
    server/handlers.cpp
    media/media_pipeline.cpp
)
target_include_directories(douyin PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${REPO_INCLUDE}"
)
target_link_libraries(douyin PRIVATE go2cpp_support Threads::Threads)
target_compile_options(douyin PRIVATE -Wall -Wextra -Wpedantic)
