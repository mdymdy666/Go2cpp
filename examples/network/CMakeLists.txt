# network 最小示例（独立 CMake 工程）
#
# 用法：
#   cmake -S examples/network -B /tmp/t3n-example -G Ninja \
#         -DGO2CPP_SOURCE_DIR=/UserData/CodexWorkSpace/Go2cpp
#   cmake --build /tmp/t3n-example
#   /tmp/t3n-example/http_minimal
#
# 说明：add_subdirectory 主工程会复用它的 target 定义；这里只关掉测试/示例，
# 避免为跑一个 HTTP 示例构建整套 ctest 目标。
cmake_minimum_required(VERSION 3.16)
project(go2cpp_network_example CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT DEFINED GO2CPP_SOURCE_DIR)
    get_filename_component(GO2CPP_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
endif()
if(NOT EXISTS "${GO2CPP_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "GO2CPP_SOURCE_DIR 不是 go2cpp 根目录: ${GO2CPP_SOURCE_DIR}")
endif()

set(GO2CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GO2CPP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${GO2CPP_SOURCE_DIR} ${CMAKE_BINARY_DIR}/go2cpp)

add_executable(http_minimal http_minimal.cpp)
target_link_libraries(http_minimal PRIVATE go2cpp_network)
