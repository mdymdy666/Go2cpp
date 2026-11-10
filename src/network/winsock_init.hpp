/**
 * @file winsock_init.hpp
 * @brief `src/network` 内部的 Winsock 初始化统一入口（**不进公开 include/**）。
 *
 * @details Windows 上任何 Winsock API（`getaddrinfo`/`socket`/`WSAPoll`…）都要求
 *          进程先调用过 `WSAStartup`；否则统一返回 10093
 *          （`WSANOTINITIALISED`），而且往往表现为「监听/连接失败但错误码缺失」。
 *          本文件把「只初始化一次」的责任收口到 `go2cpp::net::EnsureWinsock()`，
 *          `socket.cpp` / `address_resolve.cpp` / `io_backend_wsa_poll.cpp` 的
 *          所有原生 Winsock 入口都必须先经过它。
 *
 * @note 本头只给 `go2cpp_network` 内部 TU 使用：公开头文件（`include/go2cpp/**`）
 *       不得暴露平台初始化细节。
 */
#pragma once

namespace go2cpp::net {

/**
 * @brief 保证当前进程已完成 Winsock 初始化（非 Windows 平台恒返回 true）。
 *
 * @return
 * - true：Winsock 可用——调用方可以继续调用 `socket`/`getaddrinfo`/`WSAPoll`；
 * - false：`WSAStartup` 失败——调用方**必须**走原有错误路径返回失败（`errno`
 *   与 `WSAGetLastError()` 均已被设置为 `WSAStartup` 的错误码），**不要**重试。
 *
 * ## 定位
 * 进程级唯一初始化点。所有原生 Winsock 调用（不只是 `socket()`：`getaddrinfo()`
 * 与 `WSAPoll()` 同样要求初始化）之前都必须调用。漏掉一处的后果是 10093，
 * 表现为「服务端直接启动失败」或「地址解析返回空」，从调用点很难看出根因。
 *
 * ## 生命周期
 * - 用 `std::call_once` 保证只调用一次 `WSAStartup`，**不配对 `WSACleanup`**；
 * - 不配对清理是刻意为之：Winsock 的引用计数由进程退出时系统回收；若各模块
 *   各自 init/fini，一次 `WSACleanup` 就可能把计数减到 0，让仍在运行的
 *   socket 重新变成 10093；
 * - 因此调用方**不得**再自行 `WSAStartup`/`WSACleanup`（`bento`/`rd_net`
 *   各自的初始化不在本模块管辖内，但它们只增加引用计数，不会破坏本入口）。
 *
 * ## 并发/失败语义
 * - 线程安全：`std::call_once` 是唯一同步点；
 * - noexcept：初始化失败通过返回值报告，不抛异常；
 * - 失败后状态：保持「未初始化」，后续调用直接返回 false（不重试 `WSAStartup`）。
 */
bool EnsureWinsock() noexcept;

}  // namespace go2cpp::net
