# minimal_net_addr —— 证明 `go2cpp_net_addr`（地址层）可以单独使用
#
# 用法：
#   cmake -S <go2cpp>/examples/minimal/net_addr -B /tmp/mna -DGO2CPP_SOURCE_DIR=<go2cpp 根>
#   cmake --build /tmp/mna -j4
#   /tmp/mna/minimal_net_addr
#
# 验收（两条都必须为 0）：
#   ldd /tmp/mna/minimal_net_addr | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler\|libgo2cpp_log'
#   nm -C /tmp/mna/minimal_net_addr | grep -c 'Scheduler\|BlockingRegion\|LogLine'
#
# 说明：DNS 解析（Address::Lookup*）不在本示例里——它需要 BlockingRegion 与日志，
# 属于 go2cpp_network 的 address_resolve.cpp（见 docs/modules/low-dependency-architecture.md）。
cmake_minimum_required(VERSION 3.16)
project(minimal_net_addr CXX)

if(NOT DEFINED GO2CPP_SOURCE_DIR)
    message(FATAL_ERROR "请传 -DGO2CPP_SOURCE_DIR=<go2cpp 根目录>")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 只引入 go2cpp 的构建（复用它的 target 定义）
add_subdirectory(${GO2CPP_SOURCE_DIR} ${CMAKE_BINARY_DIR}/go2cpp)

add_executable(minimal_net_addr main.cpp)

# ★ 唯一链接：go2cpp_net_addr（零 go2cpp 依赖，只用 libc）
target_link_libraries(minimal_net_addr PRIVATE go2cpp_net_addr)
