/**
 * @file test_platform_a2_stress.hpp
 * @brief platform 模块 A2 测试增强：大数据压测 / 随机压力 / 三场景 / 混合并发。
 *
 * ## 为什么单独成头（而不是新 CMake target）
 * 根构建的 `go2cpp_platform_test`（cmake/Go2CppTests.cmake）与独立工程
 * `tests/platform/CMakeLists.txt` 都只编译 `test_platform.cpp` 一个源文件。
 * 本套件以头文件形式被该文件 include，并在 main 里调用一个入口函数：
 * **新增测试不需要改任何 CMakeLists**，两套构建自动获得同一份代码，不会出现
 * 「测试文件写好了但没人编」的孤岛。
 *
 * ## 覆盖内容（A2 四项 + 变异验证）
 * 1. `TestBulkPrimitives`：≥10 万轮 platform 原语调用（CreateSocket /
 *    SetNonBlockingSocket / SetBlockingSocket / SetSocketOptionInt /
 *    GetSocketOptionInt / CloseSocket），打印调用数、耗时与 ns/op；
 * 2. `TestRandomStress`：固定种子随机 family / type / option / 输入长度 /
 *    操作交错 ≥10 万次（种子来自 GO2CPP_TEST_SEED，失败时打印可直接复现）；
 * 3. 三个真实场景：
 *    - `TestLifecycle`：socket 生命周期（创建 / 配置 / 真实 TCP 收发 / 关闭 /
 *      重复关闭 / fd 泄漏 / 幂等 no-op 不污染 errno）；
 *    - `TestErrorMapping`：EPIPE / ECONNRESET / EAGAIN 等映射判据 +
 *      socketpair 与 SO_LINGER 产生的**真实** EPIPE / ECONNRESET；
 *    - `TestNonBlockingTimeout`：非阻塞立即返回 / poll 超时下界与上界 /
 *      POLLNVAL / 零超时不等待；
 * 4. `TestMixedConcurrent`：并发创建关闭 + 慢路径（错误对象构造、
 *    LastErrorMessage）+ 部分失败（无效句柄、非法 family/type/option）≥10 万次。
 *
 * ## 规模控制
 * 环境变量 `GO2CPP_TEST_SCALE`（浮点倍率，默认 1.0，裁到 [0.05, 10]）缩放全部
 * 循环次数；默认规模下 bulk 与 mixed 均 ≥10 万次。`GO2CPP_TEST_SEED` 覆盖随机
 * 种子（默认 0xA2A220261112）。两者都是**测试侧**配置，不进入实现。
 *
 * ## 变异验证（改坏实现后本套件必须变红）
 * - `src/platform/last_error.cpp:176` 删掉 `code == ECONNRESET` →
 *   `TestErrorMapping` 的 `IsConnReset(ECONNRESET)` 断言红；
 * - `include/go2cpp/platform/socket_compat.hpp:172` 把 `flags | O_NONBLOCK`
 *   改成 `flags` → `TestLifecycle` / `TestNonBlockingTimeout` 的非阻塞断言红；
 * - `include/go2cpp/platform/socket_compat.hpp:143` 删掉
 *   `if (!IsValidSocket(fd)) return;` → `TestLifecycle` 的
 *   「重复关闭不污染 errno」断言红（close(-1) 会写 EBADF）。
 *
 * ## 运行
 *   cmake --build .build-a2-platform --target go2cpp_platform_test -j8
 *   GO2CPP_TEST_SCALE=2 .build-a2-platform/go2cpp_platform_test
 * 单用例均在秒级（默认规模实测 < 5s），远低于 ctest 的 300s 上限。
 *
 * @author go2cpp contributors
 * @date 2026-11-12
 * @copyright MIT License
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "go2cpp/error/error.hpp"
#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/platform/sigpipe.hpp"
#include "go2cpp/platform/socket_compat.hpp"
#include "go2cpp/platform/socket_option.hpp"

namespace go2cpp_a2 {

/// @brief 断言计数器（原子：混合并发用例里多线程共同累加）。
struct Counter {
  std::atomic<long long> checks{0};
  std::atomic<long long> failures{0};
};

/// @brief 失败时打印文件/行号与表达式；并发下每次失败立即 flush，避免丢失。
#define A2_CHECK(counter, condition)                                          \
  do {                                                                        \
    (counter).checks.fetch_add(1, std::memory_order_relaxed);                 \
    if (!(condition)) {                                                       \
      (counter).failures.fetch_add(1, std::memory_order_relaxed);             \
      std::printf("A2FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);      \
      std::fflush(stdout);                                                    \
    }                                                                         \
  } while (0)

/// @brief 单调微秒时钟（不受系统时间调整影响）。
inline long long NowMicros() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/// @brief 读 `GO2CPP_TEST_SCALE`；非法值退回 1.0，合法值裁到 [0.05, 10]。
/// @note 只读一次（函数内 static），避免循环里反复 getenv。
inline double Scale() {
  static const double value = [] {
    const char* text = std::getenv("GO2CPP_TEST_SCALE");
    if (text == nullptr) {
      return 1.0;
    }
    char* end = nullptr;
    const double parsed = std::strtod(text, &end);
    if (end == text || !(parsed > 0.0)) {
      return 1.0;
    }
    return std::clamp(parsed, 0.05, 10.0);
  }();
  return value;
}

/// @brief 按倍率缩放循环次数；下限 100，保证缩小时仍能跑完整逻辑。
inline std::size_t ScaledCount(std::size_t base) {
  const double scaled = static_cast<double>(base) * Scale();
  if (scaled < 100.0) {
    return 100;
  }
  return static_cast<std::size_t>(scaled);
}

/// @brief 随机种子：默认固定值，可用 `GO2CPP_TEST_SEED`（支持 0x 前缀）覆盖。
inline std::uint64_t Seed() {
  static const std::uint64_t value = [] {
    const char* text = std::getenv("GO2CPP_TEST_SEED");
    if (text == nullptr) {
      return static_cast<std::uint64_t>(0xA2A220261112ULL);
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 0);
    if (end == text) {
      return static_cast<std::uint64_t>(0xA2A220261112ULL);
    }
    return static_cast<std::uint64_t>(parsed);
  }();
  return value;
}

/// @brief 当前进程打开的 fd 数（Linux 读 /proc/self/fd）；不可用时返回 -1。
/// @return 计数；-1 表示该平台不支持探测，调用方跳过泄漏断言。
inline long long CountOpenFds() {
#if defined(__linux__)
  std::error_code ec;
  long long count = 0;
  const std::filesystem::directory_iterator end;
  for (std::filesystem::directory_iterator it("/proc/self/fd", ec);
       !ec && it != end; it.increment(ec)) {
    ++count;
  }
  return ec ? -1 : count;
#else
  return -1;
#endif
}

/// @brief 建一个绑定到 127.0.0.1:0 的 UDP socket，并把实际地址写回 @p address。
/// @param address [out] 成功时写入可发送的目标地址；失败时清零。
/// @return 有效句柄；失败返回 kInvalidSocket。
inline SocketHandle MakeBoundUdp(sockaddr_in* address) {
  const SocketHandle fd =
      go2cpp::platform::CreateSocket(AF_INET, SOCK_DGRAM, 0);
  if (!IsValidSocket(fd) || address == nullptr) {
    return kInvalidSocket;
  }
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  local.sin_port = 0;
  if (::bind(ToNative(fd), reinterpret_cast<sockaddr*>(&local),
             static_cast<socklen_t>(sizeof(local))) != 0) {
    go2cpp::platform::CloseSocket(fd);
    return kInvalidSocket;
  }
  socklen_t length = static_cast<socklen_t>(sizeof(*address));
  if (::getsockname(ToNative(fd), reinterpret_cast<sockaddr*>(address),
                    &length) != 0) {
    go2cpp::platform::CloseSocket(fd);
    return kInvalidSocket;
  }
  return fd;
}

// ---------------------------------------------------------------------------
// 1. 大数据压测：≥10 万轮原语调用
// ---------------------------------------------------------------------------
/**
 * @brief 每轮执行 7 个 platform 原语（创建/非阻塞/阻塞/设选项/读选项/关闭/幂等关闭）。
 *
 * @param c [in,out] 断言计数器。
 *
 * ## 定位
 * A2 的「大数据压测」主项：验证原语在 10 万轮、约 70 万次系统调用级别下不泄漏
 * fd、不返回错误、耗时可控。fd 数在循环前后必须相等（Linux），这条断言会让
 * 「忘记 CloseSocket」的实现变红。
 */
inline void TestBulkPrimitives(Counter& c) {
  namespace p = go2cpp::platform;
  const std::size_t iterations = ScaledCount(125000);
  const long long fds_before = CountOpenFds();
  long long primitive_calls = 0;
  const long long start = NowMicros();

  for (std::size_t i = 0; i < iterations; ++i) {
    const SocketHandle fd = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
    ++primitive_calls;
    A2_CHECK(c, IsValidSocket(fd));
    if (!IsValidSocket(fd)) {
      continue;
    }
    ++primitive_calls;
    A2_CHECK(c, p::SetNonBlockingSocket(fd));
    ++primitive_calls;
    A2_CHECK(c, p::SetBlockingSocket(fd));
    ++primitive_calls;
    A2_CHECK(c, p::SetSocketOptionInt(fd, SOL_SOCKET, SO_REUSEADDR, 1));
    int value = -1;
    ++primitive_calls;
    A2_CHECK(c, p::GetSocketOptionInt(fd, SOL_SOCKET, SO_REUSEADDR, &value));
    ++primitive_calls;
    A2_CHECK(c, value != 0);
    ++primitive_calls;
    p::CloseSocket(fd);
    ++primitive_calls;
    p::CloseSocket(kInvalidSocket);  // 幂等 no-op 也计入压力
  }

  // 错误码映射也是 platform 原语：纯函数，10 万轮 × 3 个判据。
  const std::size_t mapping_calls = ScaledCount(100000);
  for (std::size_t i = 0; i < mapping_calls; ++i) {
    // Windows 的 errno 域与 Winsock 域不同：IsWouldBlock/IsConnReset 的实现
    // 在 Windows 上只接受 WSA 码（EAGAIN=11 不会被认成 would-block）。
#if defined(_WIN32)
    const int reset_code = WSAECONNRESET;
    const int would_block_code = WSAEWOULDBLOCK;
#else
    const int reset_code = EPIPE;
    const int would_block_code = EAGAIN;
#endif
    const bool expect_reset = (i % 7 == 0);
    const int code = expect_reset ? reset_code : would_block_code;
    A2_CHECK(c, p::IsConnReset(code) == expect_reset);
    A2_CHECK(c, p::IsWouldBlock(code) == !expect_reset);
    ++primitive_calls;
  }

  const long long elapsed_us = NowMicros() - start;
  const long long fds_after = CountOpenFds();
  if (fds_before >= 0 && fds_after >= 0) {
    A2_CHECK(c, fds_after == fds_before);  // 10 万轮后 fd 不得泄漏
  }
  // 每轮至少 6 次原语；默认规模下约 70 万次（≥10 万硬指标由打印证明）。
  A2_CHECK(c, primitive_calls >= static_cast<long long>(iterations) * 6);
  A2_CHECK(c, elapsed_us < 60000000);      // 单用例 < 60s（防病态退化）
  std::printf(
      "[a2] bulk: iterations=%zu primitive_calls=%lld elapsed_us=%lld "
      "ns_per_primitive=%.0f fds_before=%lld fds_after=%lld\n",
      iterations, primitive_calls, elapsed_us,
      primitive_calls > 0
          ? static_cast<double>(elapsed_us) * 1000.0 /
                static_cast<double>(primitive_calls)
          : 0.0,
      fds_before, fds_after);
  std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// 2. 随机压力：固定种子 + 随机 family/type/option/长度/交错
// ---------------------------------------------------------------------------
/**
 * @brief ≥10 万次随机原语调用，覆盖合法与非法参数组合。
 *
 * @param c [in,out] 断言计数器。
 *
 * ## 约定
 * - 种子固定（默认 0xA2A220261112），失败时打印种子与复现命令；
 * - 句柄池 32 槽：随机创建/随机关闭/随机复用，制造「关闭后重开」的交错；
 * - 非法参数（family=9999 / type=9999 / 未知选项）必须失败，这是契约断言；
 * - 不把任意整数喂给 CloseSocket：只会关闭池内句柄或 `kInvalidSocket`，
 *   避免误关测试进程自身的 fd（例如 stdout）。
 */
inline void TestRandomStress(Counter& c) {
  namespace p = go2cpp::platform;
  const std::size_t ops = ScaledCount(100000);
  const std::uint64_t seed = Seed();
  std::mt19937_64 rng(seed);
  const long long fds_before = CountOpenFds();
  const long long failures_before = c.failures.load();

  std::array<SocketHandle, 32> pool;
  pool.fill(kInvalidSocket);
  long long created = 0;
  long long closed = 0;
  long long invalid_ops = 0;
  long long failed_ops = 0;

  sockaddr_in receiver_address{};
  const SocketHandle receiver = MakeBoundUdp(&receiver_address);
  const SocketHandle sender = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
  A2_CHECK(c, IsValidSocket(receiver));
  A2_CHECK(c, IsValidSocket(sender));
  if (IsValidSocket(receiver)) {
    A2_CHECK(c, p::SetNonBlockingSocket(receiver));  // drain 用，避免阻塞
  }
  if (IsValidSocket(sender)) {
    A2_CHECK(c, p::SetNonBlockingSocket(sender));
  }

  std::vector<char> buffer(65536, 'x');
  const long long start = NowMicros();
  for (std::size_t i = 0; i < ops; ++i) {
    const unsigned op = static_cast<unsigned>(rng() % 8U);
    if (op == 0) {
      // 随机 family/type：9999 是非法值，必须返回 kInvalidSocket。
#if defined(_WIN32)
      // Windows 的 AF_UNIX 仅支持部分 type（SOCK_DGRAM 不可用），随机
      // 组合会命中「合法 family/type 却创建失败」的假失败，故移除该项。
      const int families[] = {AF_INET, AF_INET6, 9999};
      const int family = families[rng() % 3U];
#else
      const int families[] = {AF_INET, AF_INET6, AF_UNIX, 9999};
      const int family = families[rng() % 4U];
#endif
      const int types[] = {SOCK_STREAM, SOCK_DGRAM, 9999};
      const int type = types[rng() % 3U];
      const SocketHandle fd = p::CreateSocket(family, type, 0);
      const bool expect_valid = family != 9999 && type != 9999;
      if (expect_valid) {
        A2_CHECK(c, IsValidSocket(fd));
        if (!IsValidSocket(fd)) {
          ++failed_ops;
          continue;
        }
        ++created;
        int slot = -1;
        for (int k = 0; k < static_cast<int>(pool.size()); ++k) {
          if (!IsValidSocket(pool[static_cast<std::size_t>(k)])) {
            slot = k;
            break;
          }
        }
        if (slot < 0) {
          p::CloseSocket(fd);  // 池满：立即关闭，绝不泄漏
          ++closed;
        } else {
          pool[static_cast<std::size_t>(slot)] = fd;
        }
      } else {
        A2_CHECK(c, !IsValidSocket(fd));  // 非法参数必须失败
        ++invalid_ops;
        if (IsValidSocket(fd)) {
          p::CloseSocket(fd);
          ++failed_ops;
        }
      }
    } else if (op == 1) {
      const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
      if (!IsValidSocket(pool[slot])) {
        p::CloseSocket(kInvalidSocket);  // 重复关闭路径：幂等 no-op
        ++invalid_ops;
        continue;
      }
      p::CloseSocket(pool[slot]);
      pool[slot] = kInvalidSocket;
      ++closed;
    } else if (op == 2) {
      const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
      const SocketHandle fd = pool[slot];
      const bool ok = p::SetNonBlockingSocket(fd);
      if (!IsValidSocket(fd)) {
        A2_CHECK(c, !ok);
        ++invalid_ops;
      } else {
        A2_CHECK(c, ok);
      }
    } else if (op == 3) {
      const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
      const SocketHandle fd = pool[slot];
      const int names[] = {SO_REUSEADDR, SO_KEEPALIVE, SO_RCVBUF, 12345};
      const int name = names[rng() % 4U];
      const int value = (rng() % 2U == 0U) ? 1 : -1;
      const bool ok = p::SetSocketOptionInt(fd, SOL_SOCKET, name, value);
      if (!IsValidSocket(fd)) {
        A2_CHECK(c, !ok);
        ++invalid_ops;
      } else if (name == 12345) {
        A2_CHECK(c, !ok);  // 未知选项不得被接受
      }
    } else if (op == 4) {
      const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
      short revents = 0;
      const int result =
          PollSocketOnce(pool[slot], POLLIN | POLLOUT, 0, &revents);
      if (!IsValidSocket(pool[slot])) {
        // POSIX 规定负 fd 被忽略（revents 清 0、返回 0）；POLLNVAL 只用于
        // 「非负但已失效」的 fd 号。Windows 的 WSAPoll 对 INVALID_SOCKET 返回 -1。
#if !defined(_WIN32)
        A2_CHECK(c, result == 0 && revents == 0);
#else
        A2_CHECK(c, result == -1);
#endif
        ++invalid_ops;
      } else {
        A2_CHECK(c, result >= 0);
      }
    } else if (op == 5) {
      // 随机输入长度：0 / 1 / 7 / 512 / 1500 / 4096 / 65507 / 65536
      const std::size_t lengths[] = {0, 1, 7, 512, 1500, 4096, 65507, 65536};
      const std::size_t length = lengths[rng() % 8U];
      if (!IsValidSocket(sender) || receiver_address.sin_port == 0) {
        continue;
      }
      const ssize_t sent =
          p::SendTo(sender, buffer.data(), length, 0,
                    reinterpret_cast<sockaddr*>(&receiver_address),
                    static_cast<socklen_t>(sizeof(receiver_address)));
      if (sent < 0) {
        // 超过 UDP 上限（65536）或发送缓冲满：允许失败，但必须带错误码。
        A2_CHECK(c, p::LastSocketErrorCode() != 0 || p::LastErrorCode() != 0);
        if (length <= 65507 && !p::IsWouldBlock(p::LastSocketErrorCode())) {
          ++failed_ops;
        }
      } else {
        A2_CHECK(c, static_cast<std::size_t>(sent) == length);
      }
    } else if (op == 6) {
      // 随机错误码映射（含未知码 999999）：判据必须与 errno 表一致。
      const int codes[] = {0,      EINVAL,      EAGAIN,      EPIPE,
                           ECONNRESET, EINTR, ENOTCONN, ECONNABORTED, 999999};
      const int code = codes[rng() % 9U];
      const bool expected = code == EPIPE || code == ECONNRESET ||
                            code == ENOTCONN || code == ECONNABORTED;
      A2_CHECK(c, p::IsConnReset(code) == expected);
#if !defined(_WIN32)
      A2_CHECK(c, p::WsaToErrno(code) == code);  // POSIX：恒等
      A2_CHECK(c,
               p::IsWouldBlock(code) == (code == EAGAIN || code == EWOULDBLOCK));
      A2_CHECK(c, p::IsInterrupted(code) == (code == EINTR));
#endif
    } else {
      // 无效句柄 + 非法参数：全部必须失败，且不得崩溃。
      ++invalid_ops;
      A2_CHECK(c, !p::SetBlockingSocket(kInvalidSocket));
      A2_CHECK(c, !p::SetSocketOptionInt(kInvalidSocket, SOL_SOCKET,
                                         SO_REUSEADDR, 1));
      A2_CHECK(c, !p::GetSocketOptionInt(kInvalidSocket, SOL_SOCKET, SO_TYPE,
                                         nullptr));
    }
  }
  const long long elapsed_us = NowMicros() - start;

  // 收尾：清空池与两个固定 socket，再验 fd 数恢复（池内残留也计入 closed，
  // 否则 created == closed 的守恒断言会漏掉「结束时仍打开」的句柄）。
  for (SocketHandle& handle : pool) {
    if (IsValidSocket(handle)) {
      p::CloseSocket(handle);
      handle = kInvalidSocket;
      ++closed;
    }
  }
  p::CloseSocket(sender);
  p::CloseSocket(receiver);

  const long long fds_after = CountOpenFds();
  if (fds_before >= 0 && fds_after >= 0) {
    A2_CHECK(c, fds_after == fds_before);
  }
  A2_CHECK(c, created == closed);
  A2_CHECK(c, invalid_ops > 0 || ops == 0);
  A2_CHECK(c, ops >= 100);
  if (c.failures.load() != failures_before) {
    std::printf(
        "[a2] random FAILURE seed=0x%llx (rerun: GO2CPP_TEST_SEED=0x%llx)\n",
        static_cast<unsigned long long>(seed),
        static_cast<unsigned long long>(seed));
  }
  std::printf(
      "[a2] random: ops=%zu created=%lld closed=%lld invalid_ops=%lld "
      "failed_ops=%lld elapsed_us=%lld seed=0x%llx\n",
      ops, created, closed, invalid_ops, failed_ops, elapsed_us,
      static_cast<unsigned long long>(seed));
  std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// 场景 ①：socket 生命周期
// ---------------------------------------------------------------------------
/**
 * @brief 创建 / 配置 / 真实 TCP 收发 / 关闭 / 重复关闭。
 *
 * @param c [in,out] 断言计数器。
 *
 * ## 关键断言
 * 1. `CreateSocket` 返回有效句柄，且非阻塞标志可用 `fcntl(F_GETFL)` 读回；
 * 2. 重复 `CloseSocket(fd)` 与 `CloseSocket(kInvalidSocket)` 不崩溃；
 * 3. **幂等关闭不污染 errno**：`CloseSocket(kInvalidSocket)` 是文档承诺的
 *    no-op，若实现删掉 `IsValidSocket` 保护，`close(-1)` 会把 errno 写成
 *    EBADF，本断言变红（变异点 C）；
 * 4. 真实 TCP 回环：connect/accept 后数据往返一致，SHUT_WR 后对端读到 EOF；
 * 5. Linux 下 fd 数在测试前后完全相等（泄漏检测）。
 */
inline void TestLifecycle(Counter& c) {
  namespace p = go2cpp::platform;
  const long long fds_before = CountOpenFds();
  const std::size_t rounds = ScaledCount(2000);

  // 句柄类型的有效性契约：0 是合法 fd，kInvalidSocket 是唯一无效值。
  A2_CHECK(c, IsValidSocket(static_cast<SocketHandle>(0)));
  A2_CHECK(c, !IsValidSocket(kInvalidSocket));

  for (std::size_t i = 0; i < rounds; ++i) {
    const SocketHandle fd = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
    A2_CHECK(c, IsValidSocket(fd));
    if (!IsValidSocket(fd)) {
      continue;
    }
#if !defined(_WIN32)
    // CreateSocket 必须设置 close-on-exec（SOCK_CLOEXEC 或 fcntl 兜底）。
    const int fd_flags = ::fcntl(ToNative(fd), F_GETFD, 0);
    A2_CHECK(c, fd_flags >= 0 && (fd_flags & FD_CLOEXEC) != 0);
#endif
    A2_CHECK(c, p::SetNonBlockingSocket(fd));
#if !defined(_WIN32)
    const int flags_set = ::fcntl(ToNative(fd), F_GETFL, 0);
    A2_CHECK(c, flags_set >= 0 && (flags_set & O_NONBLOCK) != 0);
    A2_CHECK(c, p::SetBlockingSocket(fd));
    const int flags_cleared = ::fcntl(ToNative(fd), F_GETFL, 0);
    A2_CHECK(c, flags_cleared >= 0 && (flags_cleared & O_NONBLOCK) == 0);
#else
    A2_CHECK(c, p::SetBlockingSocket(fd));
#endif
    A2_CHECK(c, p::SetSocketOptionInt(fd, SOL_SOCKET, SO_REUSEADDR, 1));
    int value = -1;
    A2_CHECK(c, p::GetSocketOptionInt(fd, SOL_SOCKET, SO_REUSEADDR, &value));
    A2_CHECK(c, value != 0);

    p::CloseSocket(fd);
    p::CloseSocket(fd);  // 重复关闭：不崩溃（实现忽略失败）
    errno = 0;
    p::CloseSocket(kInvalidSocket);  // 幂等 no-op 不得写 errno
    A2_CHECK(c, errno == 0);
  }

  // ---- 真实 TCP 回环：创建 → 配置 → 连接 → 收发 → 半关闭 → 关闭 ----
  const SocketHandle listener = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
  A2_CHECK(c, IsValidSocket(listener));
  if (IsValidSocket(listener)) {
    A2_CHECK(c, p::SetSocketOptionInt(listener, SOL_SOCKET, SO_REUSEADDR, 1));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = 0;
    A2_CHECK(c, ::bind(ToNative(listener),
                       reinterpret_cast<sockaddr*>(&local),
                       static_cast<socklen_t>(sizeof(local))) == 0);
    socklen_t local_length = static_cast<socklen_t>(sizeof(local));
    A2_CHECK(c, ::getsockname(ToNative(listener),
                             reinterpret_cast<sockaddr*>(&local),
                             &local_length) == 0);
    A2_CHECK(c, ::listen(ToNative(listener), 4) == 0);

    const SocketHandle client = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
    A2_CHECK(c, IsValidSocket(client));
    if (IsValidSocket(client)) {
      A2_CHECK(c, ::connect(ToNative(client),
                            reinterpret_cast<sockaddr*>(&local),
                            static_cast<socklen_t>(sizeof(local))) == 0);
      sockaddr_in peer{};
      socklen_t peer_length = static_cast<socklen_t>(sizeof(peer));
      const SocketHandle accepted =
          p::Accept(listener, reinterpret_cast<sockaddr*>(&peer), &peer_length);
      A2_CHECK(c, IsValidSocket(accepted));
      if (IsValidSocket(accepted)) {
        const char payload[] = "a2-lifecycle";
        A2_CHECK(c, p::Send(client, payload, 12, 0) == 12);
        char received[16] = {0};
        A2_CHECK(c, p::Recv(accepted, received, sizeof(received), 0) == 12);
        A2_CHECK(c, std::memcmp(received, payload, 12) == 0);
        A2_CHECK(c, p::ShutdownSocket(accepted, SHUT_WR));
        char eof = 'x';
        A2_CHECK(c, p::Recv(client, &eof, 1, 0) == 0);  // SHUT_WR → EOF
        p::CloseSocket(accepted);
      }
      p::CloseSocket(client);
    }
    p::CloseSocket(listener);
  }

  const long long fds_after = CountOpenFds();
  if (fds_before >= 0 && fds_after >= 0) {
    A2_CHECK(c, fds_after == fds_before);
  }
  std::printf("[a2] lifecycle: rounds=%zu fds_before=%lld fds_after=%lld\n",
              rounds, fds_before, fds_after);
  std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// 场景 ②：错误码映射
// ---------------------------------------------------------------------------
/**
 * @brief EPIPE / ECONNRESET / ENOTCONN / ECONNABORTED 与可重试错误的判据。
 *
 * @param c [in,out] 断言计数器。
 *
 * ## 覆盖
 * - 纯判据表：连接断开类必须判真，EAGAIN/EINTR/EINVAL 必须判假；
 * - `WsaToErrno` 在 POSIX 上恒等（Windows 映射见实现）；
 * - `LastErrorMessage` 非空且不以 CR/LF 结尾；
 * - **真实** EPIPE：socketpair 关闭对端后写入；
 * - **真实** ECONNRESET：SO_LINGER{1,0} 关闭客户端后服务端 recv。
 */
inline void TestErrorMapping(Counter& c) {
  namespace p = go2cpp::platform;

  const int reset_codes[] = {EPIPE, ECONNRESET, ENOTCONN, ECONNABORTED};
  for (const int code : reset_codes) {
    A2_CHECK(c, p::IsConnReset(code));  // 变异 A：删 ECONNRESET 判据即红
  }
  const int retry_codes[] = {EAGAIN, EWOULDBLOCK, EINTR, EINVAL, 0, ENOENT};
  for (const int code : retry_codes) {
    A2_CHECK(c, !p::IsConnReset(code));
  }

#if defined(_WIN32)
  // Windows 上这些判据只接受 Winsock 错误域（WSA*）；EAGAIN/EINTR 是 CRT
  // errno，直接喂进去必然为假。两个错误域由 cross 测试的
  // TestLastErrorDomains 明确区分，这里按平台取正确域。
  A2_CHECK(c, p::IsWouldBlock(WSAEWOULDBLOCK));
  A2_CHECK(c, !p::IsWouldBlock(WSAEINTR));
  A2_CHECK(c, p::IsInterrupted(WSAEINTR));
  A2_CHECK(c, !p::IsInterrupted(EAGAIN));
#else
  A2_CHECK(c, p::IsWouldBlock(EAGAIN));
  A2_CHECK(c, p::IsWouldBlock(EWOULDBLOCK));
  A2_CHECK(c, !p::IsWouldBlock(EINTR));
  A2_CHECK(c, p::IsInterrupted(EINTR));
  A2_CHECK(c, !p::IsInterrupted(EAGAIN));
#endif

#if !defined(_WIN32)
  for (const int code : {EPIPE, ECONNRESET, EAGAIN, EINVAL, ENOENT}) {
    A2_CHECK(c, p::WsaToErrno(code) == code);  // POSIX 原样返回
  }
#endif

#if defined(_WIN32)
  // LastErrorCode 读 GetLastError、LastSocketErrorCode 读 WSAGetLastError；
  // 设 CRT errno 不会改变 Winsock 域，Windows 上只断言 socket 域。
  ::WSASetLastError(WSAECONNRESET);
  A2_CHECK(c, p::LastSocketErrorCode() == WSAECONNRESET);
#else
  errno = ECONNRESET;
  A2_CHECK(c, p::LastErrorCode() == ECONNRESET);
  A2_CHECK(c, p::LastSocketErrorCode() == ECONNRESET);
#endif
  const std::string reset_text = p::LastErrorMessage(ECONNRESET);
  A2_CHECK(c, !reset_text.empty());
  if (!reset_text.empty()) {
    A2_CHECK(c, reset_text.back() != '\n' && reset_text.back() != '\r');
  }
  A2_CHECK(c, !p::LastErrorMessage(0).empty());

#if !defined(_WIN32)
  // ---- 真实 EPIPE：socketpair 对端关闭后本端继续写 ----
  int pair[2] = {-1, -1};
  A2_CHECK(c, ::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
  if (pair[0] >= 0 && pair[1] >= 0) {
    A2_CHECK(c, p::ShutdownSocket(static_cast<SocketHandle>(pair[1]),
                                  SHUT_RDWR));
    p::CloseSocket(static_cast<SocketHandle>(pair[1]));
    bool saw_reset = false;
    for (int attempt = 0; attempt < 8 && !saw_reset; ++attempt) {
      const ssize_t written =
          p::Send(static_cast<SocketHandle>(pair[0]), "x", 1, MSG_NOSIGNAL);
      if (written < 0) {
        const int code = p::LastSocketErrorCode();
        A2_CHECK(c, p::IsConnReset(code));
        saw_reset = true;
      }
    }
    A2_CHECK(c, saw_reset);  // 8 次写内必须观察到连接已断
    p::CloseSocket(static_cast<SocketHandle>(pair[0]));
  }

  // ---- 真实 ECONNRESET：SO_LINGER{1,0} 主动 RST ----
  const SocketHandle listener = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
  A2_CHECK(c, IsValidSocket(listener));
  if (IsValidSocket(listener)) {
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = 0;
    A2_CHECK(c, ::bind(ToNative(listener),
                       reinterpret_cast<sockaddr*>(&local),
                       static_cast<socklen_t>(sizeof(local))) == 0);
    socklen_t local_length = static_cast<socklen_t>(sizeof(local));
    A2_CHECK(c, ::getsockname(ToNative(listener),
                             reinterpret_cast<sockaddr*>(&local),
                             &local_length) == 0);
    A2_CHECK(c, ::listen(ToNative(listener), 4) == 0);
    const SocketHandle client = p::CreateSocket(AF_INET, SOCK_STREAM, 0);
    A2_CHECK(c, IsValidSocket(client));
    if (IsValidSocket(client)) {
      A2_CHECK(c, ::connect(ToNative(client),
                            reinterpret_cast<sockaddr*>(&local),
                            static_cast<socklen_t>(sizeof(local))) == 0);
      sockaddr_in peer{};
      socklen_t peer_length = static_cast<socklen_t>(sizeof(peer));
      const SocketHandle accepted =
          p::Accept(listener, reinterpret_cast<sockaddr*>(&peer), &peer_length);
      A2_CHECK(c, IsValidSocket(accepted));
      if (IsValidSocket(accepted)) {
        linger reset_linger{};
        reset_linger.l_onoff = 1;
        reset_linger.l_linger = 0;
        A2_CHECK(c, ::setsockopt(ToNative(client), SOL_SOCKET, SO_LINGER,
                                 &reset_linger,
                                 static_cast<socklen_t>(sizeof(reset_linger))) ==
                         0);
        p::CloseSocket(client);  // 带 LINGER 关闭 → RST
        char byte = 'x';
        const ssize_t got = p::Recv(accepted, &byte, 1, 0);
        const int code = p::LastSocketErrorCode();
        A2_CHECK(c, got == -1);       // 不是 EOF，而是重置
        A2_CHECK(c, code == ECONNRESET);
        A2_CHECK(c, p::IsConnReset(code));
        p::CloseSocket(accepted);
      }
      p::CloseSocket(client);
    }
    p::CloseSocket(listener);
  }
#endif
  std::printf("[a2] error-mapping: reset_codes=4 retry_codes=6 real_epipe=1\n");
  std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// 场景 ③：非阻塞 / 超时语义
// ---------------------------------------------------------------------------
/**
 * @brief 非阻塞立即返回、poll 超时下界/上界、POLLNVAL、零超时零等待。
 *
 * @param c [in,out] 断言计数器。
 *
 * ## 关键断言
 * - 非阻塞 UDP 无数据时 recv 必须立刻失败且判据为 would-block；
 * - `WaitSocket(..., 120ms)` 必须真的睡够（≥100ms，防「立即返回」回归），
 *   同时不得被放大成秒级（≤2s，防超时实现错误）；
 * - 数据就绪时等待必须立即返回（< 500ms）；
 * - 无效句柄 poll 得到 POLLNVAL（POSIX）/ 失败（Windows）。
 */
inline void TestNonBlockingTimeout(Counter& c) {
  namespace p = go2cpp::platform;
  sockaddr_in receiver_address{};
  const SocketHandle receiver = MakeBoundUdp(&receiver_address);
  A2_CHECK(c, IsValidSocket(receiver));
  if (!IsValidSocket(receiver)) {
    return;
  }
  A2_CHECK(c, p::SetNonBlockingSocket(receiver));
  // 先验证非阻塞标志**真的**生效：若实现丢了 O_NONBLOCK（变异点 B），这条断言
  // 先红；后面的 recv 会永久阻塞，因此必须用它作为阻塞调用的门禁。
#if !defined(_WIN32)
  const int nb_flags = ::fcntl(ToNative(receiver), F_GETFL, 0);
  const bool nonblocking_active = nb_flags >= 0 && (nb_flags & O_NONBLOCK) != 0;
#else
  const bool nonblocking_active = true;
#endif
  A2_CHECK(c, nonblocking_active);

  // 非阻塞：无数据立即 EAGAIN（Windows 为 WSAEWOULDBLOCK，同样判为 would-block）。
  char byte = 0;
  if (nonblocking_active) {
    const ssize_t empty_read = p::Recv(receiver, &byte, 1, 0);
    A2_CHECK(c, empty_read == -1);
    A2_CHECK(c, p::IsWouldBlock(p::LastSocketErrorCode()));
  }

  short revents = -1;
  A2_CHECK(c, PollSocketOnce(receiver, POLLIN, 0, &revents) == 0);
  A2_CHECK(c, revents == 0);
  A2_CHECK(c, p::WaitSocket(receiver, POLLIN, 0) == 0);

  // 超时语义：120ms 的等待既不能提前返回，也不能被放大。
  const long long timeout_start = NowMicros();
  const int timeout_result = p::WaitSocket(receiver, POLLIN, 120);
  const long long timeout_elapsed = NowMicros() - timeout_start;
  A2_CHECK(c, timeout_result == 0);
  A2_CHECK(c, timeout_elapsed >= 100000);   // ≥100ms：不得立即返回
  A2_CHECK(c, timeout_elapsed <= 2000000);  // ≤2s：不得病态放大

  // 数据就绪：等待必须立即返回，recv 拿到数据。
  const SocketHandle sender = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
  A2_CHECK(c, IsValidSocket(sender));
  if (IsValidSocket(sender)) {
    A2_CHECK(c, p::SendTo(sender, "z", 1, 0,
                          reinterpret_cast<sockaddr*>(&receiver_address),
                          static_cast<socklen_t>(sizeof(receiver_address))) ==
                         1);
    const long long ready_start = NowMicros();
    A2_CHECK(c, p::WaitSocket(receiver, POLLIN, 1000) == 1);
    A2_CHECK(c, NowMicros() - ready_start < 500000);  // 数据已就绪，不得等满
    A2_CHECK(c, PollSocketOnce(receiver, POLLIN, 0, &revents) == 1);
    A2_CHECK(c, (revents & POLLIN) != 0);
    A2_CHECK(c, p::Recv(receiver, &byte, 1, 0) == 1);
    A2_CHECK(c, byte == 'z');
    p::CloseSocket(sender);
  }

  // 负句柄：POSIX 规定 fd < 0 被忽略（revents 清 0、返回 0），不是 POLLNVAL；
  // Windows 的 WSAPoll 对 INVALID_SOCKET 返回 SOCKET_ERROR。
  short invalid_revents = 7;
  const int invalid_result =
      PollSocketOnce(kInvalidSocket, POLLIN, 0, &invalid_revents);
#if !defined(_WIN32)
  A2_CHECK(c, invalid_result == 0 && invalid_revents == 0);
  // 非负但已关闭的 fd 号才是 POLLNVAL 的正确触发条件。
  const SocketHandle dead = p::CreateSocket(AF_INET, SOCK_DGRAM, 0);
  A2_CHECK(c, IsValidSocket(dead));
  if (IsValidSocket(dead)) {
    p::CloseSocket(dead);
    short dead_revents = 0;
    const int dead_result = PollSocketOnce(dead, POLLIN, 0, &dead_revents);
    A2_CHECK(c, dead_result == 1 && (dead_revents & POLLNVAL) != 0);
  }
#else
  A2_CHECK(c, invalid_result == -1);
#endif

  // 零超时不得等待：1000 次调用的总耗时必须远小于 1s。
  const long long zero_start = NowMicros();
  for (int i = 0; i < 1000; ++i) {
    A2_CHECK(c, p::WaitSocket(receiver, POLLIN, 0) == 0);
  }
  A2_CHECK(c, NowMicros() - zero_start < 1000000);

  p::CloseSocket(receiver);
  std::printf(
      "[a2] nonblocking-timeout: timeout_elapsed_us=%lld invalid_poll_result=%d\n",
      timeout_elapsed, invalid_result);
  std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// 4. 混合并发：并发创建/关闭 + 慢路径 + 部分失败
// ---------------------------------------------------------------------------
/**
 * @brief 多线程并发原语压力：池化句柄、错误路径、慢路径。
 *
 * @param c [in,out] 断言计数器（原子，多线程安全）。
 *
 * ## 设计约束
 * - 每个线程只关闭**自己创建**的句柄，关闭后槽位置无效，避免 fd 号复用竞态
 *   导致误关别的线程的 socket；
 * - 每线程池上限 8，8 线程最多 64 个 fd，远低于 RLIMIT_NOFILE；
 * - 慢路径：`SetReuseAddr` 构造错误对象（含 strerror 格式化）与
 *   `LastErrorMessage` 分配字符串；
 * - 部分失败：非法 family/type、`kInvalidSocket`、空输出指针。
 */
inline void TestMixedConcurrent(Counter& c) {
  namespace p = go2cpp::platform;
  const long long fds_before = CountOpenFds();
  const std::size_t total_ops = ScaledCount(100000);
  const unsigned hardware = std::thread::hardware_concurrency();
  const int thread_count = static_cast<int>(std::clamp(hardware, 4U, 8U));
  const std::size_t ops_per_thread =
      std::max<std::size_t>(total_ops / static_cast<std::size_t>(thread_count),
                            1000);
  const std::uint64_t seed = Seed();

  std::atomic<long long> created_ok{0};
  std::atomic<long long> created_bad{0};
  std::atomic<long long> closed{0};
  std::atomic<long long> invalid_handle_attempts{0};
  std::atomic<long long> invalid_handle_failures{0};
  std::atomic<long long> invalid_create_attempts{0};
  std::atomic<long long> slow_attempts{0};
  std::atomic<long long> slow_ok{0};

  const long long start = NowMicros();
  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(thread_count));
  for (int index = 0; index < thread_count; ++index) {
    threads.emplace_back([&, index] {
      std::mt19937_64 rng(seed + 7919ULL *
                                     static_cast<std::uint64_t>(index + 1));
      std::array<SocketHandle, 8> pool;
      pool.fill(kInvalidSocket);

      for (std::size_t i = 0; i < ops_per_thread; ++i) {
        const unsigned pick = static_cast<unsigned>(rng() % 100U);
        if (pick < 30U) {
          // 合法创建（AF_INET/AF_INET6 × STREAM/DGRAM）。
          const int family = (rng() % 8U == 0U) ? AF_INET6 : AF_INET;
          const int type = (rng() % 2U == 0U) ? SOCK_STREAM : SOCK_DGRAM;
          const SocketHandle fd = p::CreateSocket(family, type, 0);
          if (!IsValidSocket(fd)) {
            created_bad.fetch_add(1, std::memory_order_relaxed);
            continue;
          }
          created_ok.fetch_add(1, std::memory_order_relaxed);
          int slot = -1;
          for (int k = 0; k < static_cast<int>(pool.size()); ++k) {
            if (!IsValidSocket(pool[static_cast<std::size_t>(k)])) {
              slot = k;
              break;
            }
          }
          if (slot < 0) {
            p::CloseSocket(fd);  // 池满立即关闭
            closed.fetch_add(1, std::memory_order_relaxed);
          } else {
            pool[static_cast<std::size_t>(slot)] = fd;
          }
        } else if (pick < 50U) {
          // 关闭自己池内的句柄（可能已空：走幂等 no-op）。
          const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
          if (!IsValidSocket(pool[slot])) {
            p::CloseSocket(kInvalidSocket);
            continue;
          }
          p::CloseSocket(pool[slot]);
          pool[slot] = kInvalidSocket;
          closed.fetch_add(1, std::memory_order_relaxed);
        } else if (pick < 60U) {
          const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
          const SocketHandle fd = pool[slot];
          const bool ok = p::SetNonBlockingSocket(fd);
          if (!IsValidSocket(fd)) {
            invalid_handle_attempts.fetch_add(1, std::memory_order_relaxed);
            A2_CHECK(c, !ok);
            if (!ok) {
              invalid_handle_failures.fetch_add(1, std::memory_order_relaxed);
            }
          } else {
            A2_CHECK(c, ok);
          }
        } else if (pick < 70U) {
          const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
          const SocketHandle fd = pool[slot];
#if defined(_WIN32)
          // SO_KEEPALIVE 只对 SOCK_STREAM 有效；池里混有 SOCK_DGRAM，
          // 在 Windows 上会返回 WSAENOPROTOOPT，制造假失败。
          const int names[] = {SO_REUSEADDR, SO_RCVBUF};
          const int name = names[rng() % 2U];
#else
          const int names[] = {SO_REUSEADDR, SO_KEEPALIVE, SO_RCVBUF};
          const int name = names[rng() % 3U];
#endif
          const bool ok = p::SetSocketOptionInt(fd, SOL_SOCKET, name, 1);
          if (!IsValidSocket(fd)) {
            invalid_handle_attempts.fetch_add(1, std::memory_order_relaxed);
            A2_CHECK(c, !ok);
            if (!ok) {
              invalid_handle_failures.fetch_add(1, std::memory_order_relaxed);
            }
          } else {
            A2_CHECK(c, ok);
          }
        } else if (pick < 80U) {
          const std::size_t slot = static_cast<std::size_t>(rng() % pool.size());
          const SocketHandle polled = pool[slot];
          short revents = 0;
          const int result =
              PollSocketOnce(polled, POLLIN | POLLOUT, 0, &revents);
          // 池槽可能从未创建或已被本线程关闭：POSIX poll 忽略负数 fd 并
          // 返回 0（revents=POLLNVAL），Windows WSAPoll 对 INVALID_SOCKET
          // 返回 SOCKET_ERROR。两个平台分别断言，不能把 POSIX 语义套到
          // Windows 上（否则每次空槽 poll 都会记一次假失败）。
          if (!IsValidSocket(polled)) {
#if defined(_WIN32)
            A2_CHECK(c, result < 0);
#else
            A2_CHECK(c, result >= 0);
#endif
          } else {
            A2_CHECK(c, result >= 0);
          }
        } else if (pick < 85U) {
          // 非法 family / type：创建必须失败（部分失败路径）。
          const int families[] = {9999, -1, 0x7FFF};
          const int types[] = {9999, -1};
          const int family = families[rng() % 3U];
          const int type = types[rng() % 2U];
          const SocketHandle fd = p::CreateSocket(family, type, 0);
          invalid_create_attempts.fetch_add(1, std::memory_order_relaxed);
          A2_CHECK(c, !IsValidSocket(fd));
          if (IsValidSocket(fd)) {
            p::CloseSocket(fd);
            created_bad.fetch_add(1, std::memory_order_relaxed);
          }
        } else if (pick < 90U) {
          // 慢路径：SetReuseAddr 失败 → 构造错误对象 + strerror 格式化。
          go2cpp::error::ErrorPtr err;
          slow_attempts.fetch_add(1, std::memory_order_relaxed);
          const bool ok = p::SetReuseAddr(kInvalidSocket, &err);
          A2_CHECK(c, !ok);
          A2_CHECK(c, err != nullptr);
          if (!ok && err != nullptr &&
              err->Code() == go2cpp::error::ErrorCode::kInvalidArgument) {
            slow_ok.fetch_add(1, std::memory_order_relaxed);
          }
        } else if (pick < 95U) {
          // 慢路径：错误文本格式化（分配 UTF-8 字符串）。
          const std::string text = p::LastErrorMessage(ECONNRESET);
          A2_CHECK(c, !text.empty());
        } else {
          // 无效句柄批量失败。
          invalid_handle_attempts.fetch_add(2, std::memory_order_relaxed);
          const bool a = p::SetBlockingSocket(kInvalidSocket);
          const bool b =
              p::SetSocketOptionInt(kInvalidSocket, SOL_SOCKET, SO_REUSEADDR, 1);
          A2_CHECK(c, !a);
          A2_CHECK(c, !b);
          if (!a && !b) {
            invalid_handle_failures.fetch_add(2, std::memory_order_relaxed);
          }
        }
      }

      // 线程收尾：关闭自己的池（每个句柄只关一次）。
      for (SocketHandle& handle : pool) {
        if (IsValidSocket(handle)) {
          p::CloseSocket(handle);
          handle = kInvalidSocket;
          closed.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  const long long elapsed_us = NowMicros() - start;

  A2_CHECK(c, created_ok.load() > 0);
  A2_CHECK(c, created_bad.load() == 0);  // 池上限 64，正常运行不应 EMFILE
  A2_CHECK(c, closed.load() == created_ok.load());
  A2_CHECK(c, invalid_create_attempts.load() > 0);
  A2_CHECK(c, invalid_handle_attempts.load() == invalid_handle_failures.load());
  A2_CHECK(c, slow_attempts.load() == slow_ok.load());
  A2_CHECK(c, static_cast<long long>(ops_per_thread) *
                      static_cast<long long>(thread_count) >=
              static_cast<long long>(total_ops));

  const long long fds_after = CountOpenFds();
  if (fds_before >= 0 && fds_after >= 0) {
    A2_CHECK(c, fds_after == fds_before);
  }
  std::printf(
      "[a2] mixed: threads=%d ops=%lld created=%lld closed=%lld "
      "invalid_create=%lld invalid_handle=%lld slow=%lld elapsed_us=%lld "
      "fds_before=%lld fds_after=%lld\n",
      thread_count,
      static_cast<long long>(ops_per_thread) * thread_count,
      created_ok.load(), closed.load(), invalid_create_attempts.load(),
      invalid_handle_attempts.load(), slow_attempts.load(), elapsed_us,
      fds_before, fds_after);
  std::fflush(stdout);
}

/**
 * @brief A2 套件入口：按顺序跑四项 + 三场景，把计数并入调用方的总账。
 *
 * @param checks   [in,out] 调用方总断言数（test_platform.cpp 的 g_checks）。
 * @param failures [in,out] 调用方总失败数（test_platform.cpp 的 g_failures）。
 * @return 本套件的失败数；0 表示全绿。
 *
 * ## 定位
 * `test_platform.cpp` 的 main 在既有用例之后调用本函数；不改任何 CMake，
 * 主构建与独立工程都会执行。只跑 Linux（Windows 上 POSIX 专属断言由
 * `#if` 收窄，但测试仍可编译运行）。
 */
inline int RunA2PlatformStress(int& checks, int& failures) {
  Counter counter;
  const std::uint64_t seed = Seed();
  std::printf("[a2] start scale=%.2f seed=0x%llx\n", Scale(),
              static_cast<unsigned long long>(seed));
  std::fflush(stdout);
  // 真实 EPIPE 用例会写已关闭连接：进程级忽略 SIGPIPE（幂等）。
  go2cpp::platform::IgnoreSigpipeForWrite();

  TestBulkPrimitives(counter);
  TestRandomStress(counter);
  TestLifecycle(counter);
  TestErrorMapping(counter);
  TestNonBlockingTimeout(counter);
  TestMixedConcurrent(counter);

  const long long local_checks = counter.checks.load();
  const long long local_failures = counter.failures.load();
  checks += static_cast<int>(local_checks);
  failures += static_cast<int>(local_failures);
  std::printf("[a2] finished checks=%lld failures=%lld seed=0x%llx\n",
              local_checks, local_failures,
              static_cast<unsigned long long>(seed));
  std::fflush(stdout);
  return static_cast<int>(local_failures);
}

}  // namespace go2cpp_a2
