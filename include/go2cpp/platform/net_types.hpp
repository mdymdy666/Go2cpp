/**
 * @file net_types.hpp
 * @brief 网络/系统类型统一入口：保证 `winsock2.h` 严格先于 `windows.h`。
 *
 * ## 定位
 * Windows SDK 的 `windows.h` 会拉入旧版 `winsock.h`；若它先于 `winsock2.h`
 * 出现，MinGW-w64 / MSVC 都会报重定义或给出「winsock2.h included after
 * windows.h」警告。凡是需要 socket 类型 + Win32 API 的翻译单元，**先包含本
 * 头**再包含平台头，即可消除该顺序问题。
 *
 * ## 边界
 * - 不定义 `socklen_t`：MinGW 的 `ws2tcpip.h` 已提供，重复定义会冲突；
 * - POSIX 分支只做头文件聚合，不引入任何额外符号。
 */
#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#endif
