# ---------------------------------------------------------------------------
# net_addr 模块：地址层（Address 家族 + ByteArray），零 go2cpp 运行时依赖
#
# 为什么单独成 target：
#   `go2cpp_network` 是 L3（`io` + `context` + `scheduler` + `sync`）。但地址层
#   ——地址族工厂 / IPv4/IPv6 掩码运算 / Unix 地址 / `ByteArray`——只用 libc，
#   不需要事件循环，也不需要协程调度。拆出来以后，只想解析、格式化和比较地址
#   的使用者不再被迫拖入整个并发运行时。
#
# 依赖：**无**（只有 libc）。include/ 目录、-Wall、安装与导出属性由
#      `Go2CppModules.cmake` 的 `GO2CPP_MODULE_TARGETS` 循环统一追加。
#
# 边界（不要往这里塞 DNS）：
#   `Address::Lookup*()` 要在受管 Fiber 里声明 `Scheduler::BlockingRegion`
#   （H-04：getaddrinfo 是不可中断的同步调用）并打日志，因此它的实现留在
#   `go2cpp_network` 的 `src/network/address_resolve.cpp`。本 target 的产物里
#   不得出现 `Scheduler` / `BlockingRegion` / `LogLine` 符号，验收命令：
#     nm -C -u libgo2cpp_net_addr.so | grep -E 'Scheduler|BlockingRegion|LogLine'  # 空
#     ldd examples/minimal/net_addr 产物 | grep -c 'network|fiber|scheduler|log'  # 0
# ---------------------------------------------------------------------------
add_library(go2cpp_net_addr
    ${CMAKE_CURRENT_SOURCE_DIR}/src/network/address.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/network/byte_array.cpp)

set_target_properties(go2cpp_net_addr PROPERTIES EXPORT_NAME net_addr)
add_library(go2cpp::net_addr ALIAS go2cpp_net_addr)

# Windows：htons/ntohs/inet_ntop 等符号来自 ws2_32（MSVC 由目录级 link_libraries 兜底，
# MinGW 必须显式链接，否则 __imp_ntohs 等全部 undefined）。
if (WIN32)
    target_link_libraries(go2cpp_net_addr PUBLIC ws2_32)
endif()
