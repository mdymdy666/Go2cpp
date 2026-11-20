/**
 * @file io_backend_wsa_poll.cpp
 * @brief Windows 的 IOBackend 实现——`WSAPoll` + 短超时轮询（**短期方案**）。
 *
 * ## 为什么是这个方案
 * `epoll` 是**就绪通知**，`IOCP` 是**完成通知**——后者无法平移（见
 * `docs/reports/cross-platform-syscall-audit.md` TOP2）。
 * 短期用 `WSAPoll`（语义最接近 `poll`）先把 Windows 跑起来；
 * 长期再写 IOCP 的 completion 后端（`docs/reports/go-cross-platform-study.md` §2 Q2）。
 *
 * ## 契约差异（相对 epoll）
 * | 项 | epoll | 本实现（WSAPoll） |
 * |---|---|---|
 * | 唤醒 poller | `eventfd` 可被 `epoll_wait` 监听 | **`WSAPoll` 无法监听 `HANDLE`** → 用 **10ms 短超时轮询**（最大唤醒延迟 10ms） |
 * | 边缘触发 | 支持 | **不支持**（`WSAPoll` 只有水平触发） |
 * | 一次性布防 | 支持 | 不支持 |
 * | 最大 fd 数 | 大 | `WSAPoll` 单次上限受 `FD_SETSIZE` 影响（本实现分批） |
 *
 * ## 边界与陷阱
 * - **10ms 轮询是真实延迟**：`wake()` 后最长 10ms 才被处理——对延迟敏感的场景需注意；
 * - `WSAPoll` 的已知 bug：连接失败时可能不报 `POLLERR`（Windows 8+ 已修）；
 * - 只接受 socket（`WSAPoll` 不支持普通文件句柄）。
 */
#if !defined(__linux__)

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <mutex>
#include <vector>

#include "go2cpp/network/io_backend.hpp"
#include "go2cpp/platform/compiler.hpp"  // GO2CPP_HAS_POLL：WSAPoll / select 路由
#include "go2cpp/platform/wake_event.hpp"
#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/socket_compat.hpp"

// 进程级 Winsock 初始化的唯一入口（与 socket/address 共用同一个 call_once）。
#include "winsock_init.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

// Sleep/DWORD：WSAPoll 无法等待 WakeEvent 的 HANDLE，无注册 fd 时用短睡眠
// 保持 wait() 的阻塞契约（R1b）。windows.h 必须在 winsock2.h 之后包含，
// 否则会拉入旧版 winsock.h 造成重定义。
#include <windows.h>

namespace go2cpp::io {
namespace {

constexpr int kPollSliceMs = 10;  // 短超时轮询：wake 的最大延迟

// poll 能力路由（大任务 4 阶段 2）：本文件是 Winsock 后端，属「后端例外」，
// 但「有没有可靠的 WSAPoll」由编译器层统一回答，避免 `__MINGW32__` 散落。
#if GO2CPP_HAS_POLL
/// @brief 转发 `WSAPoll`（MSVC / clang-cl：winsock2.h 提供函数声明与 ws2_32 导出）。
/// @return >0 就绪个数；0 超时；SOCKET_ERROR 失败（错误码走 `WSAGetLastError`）。
inline int PollDescriptors(WSAPOLLFD* descriptors, std::size_t count,
                           int timeout_ms) noexcept {
  return ::WSAPoll(descriptors, static_cast<ULONG>(count), timeout_ms);
}
#else
/// @brief MinGW：`winsock2.h` 的 `WSAPoll` 函数声明在目标工具链矩阵中不可靠，
///        改走 `platform/net_types.hpp` 的 `select` 回退（同一 `WSAPOLLFD` 布局）。
/// @return 同 poll 语义：>0 就绪个数；0 超时；-1 失败（select 设置 WSA 错误码）。
/// @note  `net_types.hpp` 的回退只识别 `POLLIN` / `POLLOUT` 事件位（不是
///        `POLLRDNORM` / `POLLWRNORM`），`InterestToEvents` 已按本宏分支适配。
inline int PollDescriptors(WSAPOLLFD* descriptors, std::size_t count,
                           int timeout_ms) noexcept {
  return ::poll(descriptors, static_cast<nfds_t>(count), timeout_ms);
}
#endif

class WsaPollBackend final : public IOBackend {
 public:
  bool initialize(int* error) noexcept override {
    // 与 socket()/getaddrinfo() 共用同一个进程级初始化：WSAStartup 只调一次。
    if (!go2cpp::platform::EnsureWinsockOnce()) {
      if (error != nullptr) *error = errno;
      return false;
    }
    return m_wake.Open();
  }

  int add_or_modify(SocketHandle fd, std::uint32_t interest,
                    std::uint64_t token, bool modify) noexcept override {
    if (!IsValidSocket(fd)) return EINVAL;
    // R7 修复：注册表是 std::vector，而 IOManager 在 m_epoll_mutex 抢不到时
    // 会并发直连本函数；没有这把锁时 push_back 与 wait 的 prepare() 并发会让
    // prepare 读到 reallocate 之前的旧存储（引用/迭代器失效，读已释放内存）。
    // 后端级锁是唯一正确的收口点：IOManager 不知道后端的容器实现。
    std::lock_guard<std::mutex> registration_lock(m_registration_mutex);
    for (auto& entry : m_entries) {
      if (entry.fd == fd) {
        if (!modify) return EEXIST;
        entry.interest = interest;
        entry.token = token;
        return 0;
      }
    }
    if (modify) return ENOENT;
    const bool was_empty = m_entries.empty();
    m_entries.push_back(Entry{fd, interest, token});
    if (was_empty) {
      // poller 在空表时阻塞在 WaitForSingleObject(WakeEvent) 上，看不到
      // 注册表变化；首注册必须通知一次，否则新 fd 要等到超时才会被 poll。
      // 只 SetEvent、不置 m_wakeup_pending：后者代表「一次逻辑 wake」，
      // 首注册只是提示 poller 重看注册表，提前置位会让下一次 wait 误返回 0。
      m_wake.Notify();
    }
    return 0;
  }

  int remove(SocketHandle fd) noexcept override {
    std::lock_guard<std::mutex> registration_lock(m_registration_mutex);
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
      if (it->fd == fd) {
        m_entries.erase(it);
        return 0;
      }
    }
    return 0;  // 不存在也成功（契约）
  }

  /**
   * @brief 等待一批 socket 就绪，按 10ms 片轮询并检查跨线程唤醒。
   *
   * @param output [out] 就绪事件数组；写入不超过 capacity 个。
   * @param capacity [in] output 的容量；必须大于 0。
   * @param timeout_ms [in] 超时毫秒：0 = 非阻塞立即返回；负值 = 无限等待
   *        （仍按 10ms 片检查 wake）；正值 = 最多等待该毫秒数。
   *
   * @return 就绪个数（>=0）；失败返回负 errno 风格码。
   *
   * ## 定位
   * Windows 后端唯一的阻塞点。写错会表现为「poller 永远不返回」（忙循环）
   * 或「wake 丢失 / 尾部 fd 饥饿」，两者都让 IOManager 停摆。
   *
   * ## 0 超时为什么不能进切片循环（R1）
   * `WSAPoll(..., 0)` 立即返回 0，而切片循环只有在 `remaining > 0` 时才递减；
   * `timeout_ms == 0` 会让 `remaining` 永远停在 0 -> `continue` 永久忙循环。
   * `poll_once()` 会把负超时归零，并在最近定时器已到期时改用 0，因此这条
   * 路径在真实负载下必然走到（100ms 等待片到期即触发）。
   * 0 超时在这里单独处理为「一次非阻塞探测」。
   *
   * ## 轮转窗口必须在循环内（R6）
   * 注册数超过 capacity 时只取一批 fd。若窗口只在入口选一次，一次长等待
   * 会始终轮询同一批 fd，尾部 fd 永远收不到事件（实测 300 个注册、capacity
   * 256 时第 300 个永不触发）。因此每片重新按 m_scan_cursor 选窗口。
   *
   * ## 并发/失败语义
   * - 调用约束：同一后端实例只允许一个线程进入 wait（IOManager 的 poller）；
   *   add_or_modify/remove 的线程安全见 R7 注释。
   * - 失败语义：noexcept；WSAPoll 失败返回负错误码；WSAEINTR 重试当前片。
   * - 不变量：返回 >=0 时本轮没有残留的 slice 计时；wake 计数至多消费一次。
   */
  int wait(BackendEvent* output, std::size_t capacity,
           int timeout_ms) noexcept override {
    if (!go2cpp::platform::EnsureWinsockOnce()) return -ENETDOWN;
    if (output == nullptr || capacity == 0) return -EINVAL;

    // 无注册 fd：WSAPoll(NULL, 0, .) 返回 WSAEINVAL，不能当作「等到超时」。
    // 这里退化为「等 WakeEvent（或分片睡眠）」，保持 wait() 的阻塞契约。
    bool registry_empty = false;
    {
      std::lock_guard<std::mutex> registration_lock(m_registration_mutex);
      registry_empty = m_entries.empty();
    }
    if (registry_empty) {
      if (timeout_ms == 0) {
        (void)m_wakeup_pending.exchange(false);
        return 0;
      }
      // WakeEvent 在 Windows 是自动重置 HANDLE：WaitForSingleObject 既能
      // 精确等到超时，也能被 wake() 的 SetEvent 立即打断，不需要 10ms 分片。
      const HANDLE wake_handle =
          reinterpret_cast<HANDLE>(m_wake.NativeHandle());
      if (wake_handle != nullptr && wake_handle != INVALID_HANDLE_VALUE) {
        const DWORD wait_ms =
            (timeout_ms < 0) ? INFINITE : static_cast<DWORD>(timeout_ms);
        const DWORD wait_result = ::WaitForSingleObject(wake_handle, wait_ms);
        if (wait_result == WAIT_OBJECT_0) {
          (void)m_wakeup_pending.exchange(false);
          return 0;
        }
        if (wait_result == WAIT_TIMEOUT) return 0;
      }
      // 句柄不可用或 WaitForSingleObject 失败：退回分片睡眠，保持阻塞契约。
      int fallback_remaining = timeout_ms;
      for (;;) {
        const int slice = (fallback_remaining < 0)
                              ? kPollSliceMs
                              : std::max(1, std::min(fallback_remaining,
                                                     kPollSliceMs));
        ::Sleep(static_cast<DWORD>(slice));
        if (m_wakeup_pending.exchange(false)) return 0;
        if (fallback_remaining > 0) {
          fallback_remaining -= slice;
          if (fallback_remaining <= 0) return 0;
        }
      }
    }

    // 每片重新选择窗口：R6 轮转必须发生在片与片之间。token 复制到本地
    // 数组，poll 期间注册表变化（R7 未加锁）也不会把事件映射到错的 token。
    const auto prepare = [&]() -> std::size_t {
      // 只在本批快照期间持锁：拷走 fd/token 后立即释放；WSAPoll 本身不持锁，
      // 因此注册/注销不会被一次系统调用阻塞。
      std::lock_guard<std::mutex> registration_lock(m_registration_mutex);
      const std::size_t total = m_entries.size();
#if GO2CPP_HAS_POLL
      const std::size_t batch = std::min(capacity, total);
#else
      // MinGW 走 select 回退：`fd_set` 容量由 FD_SETSIZE（winsock 默认 64）限定，
      // 单批超过它会让 FD_SET 越界。下面的 m_scan_cursor 轮转保证剩余 fd 在
      // 下一片被覆盖，不会固定饥饿。
      const std::size_t batch =
          std::min({capacity, total, static_cast<std::size_t>(FD_SETSIZE)});
#endif
      const std::size_t start = (total == 0) ? 0 : (m_scan_cursor % total);
      m_scratch.resize(batch);
      m_batch_tokens.resize(batch);
      for (std::size_t i = 0; i < batch; ++i) {
        const std::size_t index = (start + i) % total;
        // 内部句柄统一经 ToNative 转回原生 `SOCKET`（UINT_PTR），
        // 由 platform/net_types.hpp 保证位模式不变。
        m_scratch[i].fd = ToNative(m_entries[index].fd);
        m_scratch[i].events = InterestToEvents(m_entries[index].interest);
        m_scratch[i].revents = 0;
        m_batch_tokens[i] = m_entries[index].token;
      }
      if (total != 0) {
        m_scan_cursor = (start + batch) % total;
      }
      return batch;
    };
    // 把 revents 转成统一事件位；只写 capacity 个（水平触发下剩余就绪事件
    // 会在下一轮再次上报，不会丢唤醒）。
    const auto collect = [&](std::size_t batch) -> int {
      std::size_t n = 0;
      for (std::size_t i = 0; i < batch && n < capacity; ++i) {
        if (m_scratch[i].revents != 0) {
          output[n].token = m_batch_tokens[i];
          output[n].events = EventsToReady(m_scratch[i].revents);
          ++n;
        }
      }
      return static_cast<int>(n);
    };

    // timeout_ms == 0：一次非阻塞探测后立即返回。绝不能进入切片循环——
    // 0 超时会让 WSAPoll 立即返回且 remaining 不递减，形成永久忙循环（R1）。
    if (timeout_ms == 0) {
      const std::size_t batch = prepare();
      if (batch == 0) {
        (void)m_wakeup_pending.exchange(false);
        return 0;
      }
      const int rc = PollDescriptors(m_scratch.data(), batch, 0);
      if (rc > 0) return collect(batch);
      if (rc == 0) {
        (void)m_wakeup_pending.exchange(false);
        return 0;
      }
      return -::go2cpp::platform::WsaToErrno(::WSAGetLastError());
    }

    // 把用户超时切成 10ms 片，保证 wake() 最多 10ms 生效。slice 下限 1ms：
    // 0 会让本循环失去时间推进（见上）。
    int remaining = timeout_ms;
    for (;;) {
      const int slice = (remaining < 0)
                            ? kPollSliceMs
                            : std::max(1, std::min(remaining, kPollSliceMs));
      const std::size_t batch = prepare();
      if (batch == 0) {
        // 注册表在等待期间被清空：用一个最短睡眠片，不能空转。
        ::Sleep(static_cast<DWORD>(std::max(1, std::min(slice, kPollSliceMs))));
        if (m_wakeup_pending.exchange(false)) return 0;
        if (remaining > 0) {
          remaining -= slice;
          if (remaining <= 0) return 0;
        }
        continue;
      }
      const int rc = PollDescriptors(m_scratch.data(), batch, slice);
      if (rc > 0) return collect(batch);
      if (rc == 0) {
        // 超时片到了：检查是否被 wake
        if (m_wakeup_pending.exchange(false)) return 0;
        if (remaining > 0) {
          remaining -= slice;
          if (remaining <= 0) return 0;
        }
        continue;
      }
      const int error = ::WSAGetLastError();
      // 被信号/APC 打断：重试当前片，不消耗时间预算之外的状态。
      if (error == WSAEINTR) continue;
      return -::go2cpp::platform::WsaToErrno(error);
    }
  }

  void wake() noexcept override {
    m_wakeup_pending.store(true);
    m_wake.Notify();
  }

  void drain_wake() noexcept override {
    m_wakeup_pending.store(false);
    m_wake.Drain();
  }

  void shutdown() noexcept override {
    std::lock_guard<std::mutex> registration_lock(m_registration_mutex);
    m_entries.clear();
    m_scratch.clear();
    m_batch_tokens.clear();
    m_scan_cursor = 0;
    // 不重置 m_wake：WakeEvent 已删除拷贝/赋值（句柄唯一所有权），它的句柄
    // 随成员析构关闭；Open() 是幂等的（已打开直接返回 true），shutdown 后
    // 再 initialize 不会泄漏。
    // 也不 WSACleanup：Winsock 引用计数由进程级 EnsureWinsock() 独占；
    // 这里配对清理会把计数减到 0，让其他仍在使用的 socket 变回 10093。
  }

 private:
  struct Entry {
    SocketHandle fd;
    std::uint32_t interest;
    std::uint64_t token;
  };

  static short InterestToEvents(std::uint32_t interest) noexcept {
    short ev = 0;
#if GO2CPP_HAS_POLL
    if (interest & 0x01U) ev |= POLLRDNORM;
    if (interest & 0x02U) ev |= POLLWRNORM;
#else
    // net_types.hpp 的 select 回退只识别 POLLIN / POLLOUT（Windows 数值：
    // POLLIN=0x0300、POLLOUT=0x0010）；WSAPoll 侧的 POLLRDNORM/POLLWRNORM
    // 在回退实现里不会被检查，必须换成通用事件位。
    if (interest & 0x01U) ev |= POLLIN;
    if (interest & 0x02U) ev |= POLLOUT;
#endif
    return ev;
  }

  static std::uint32_t EventsToReady(short revents) noexcept {
    std::uint32_t ready = 0;
    if (revents & (POLLRDNORM | POLLIN)) ready |= 0x01U;
    if (revents & (POLLWRNORM | POLLOUT)) ready |= 0x02U;
    // 与 epoll 后端对齐：错误/挂断必须是独立事件位（0x04/0x08），不能并入
    // 读就绪。IOManager 的 error_or_hup 判据查 0x0c；若这里只置 0x01，
    // 非阻塞 connect 失败（POLLERR）与对端 RST（POLLHUP）时 kWrite 等待者
    // 永远不会被唤醒（只能等超时）。POLLNVAL 表示句柄已失效，按错误上报。
    if (revents & (POLLERR | POLLNVAL)) ready |= 0x04U;
    if (revents & POLLHUP) ready |= 0x08U;
    return ready;
  }

  // R7（已知并发缺陷，本轮只记录不硬改）：IOManager 的
  // update_interest_locked 用 try_lock 保护 m_epoll_mutex，竞争时仍会直连
  // add_or_modify/remove；而这里是无锁 std::vector。多 worker 并发注册时
  // 存在数据竞争（Linux 的 epoll_ctl 由内核保证线程安全，Windows 没有等价
  // 保证）。彻底修复需要后端级锁或「注册命令队列 + poller 单线程应用」，
  // 改动面较大，先记录待单独处理。
  /// 保护 m_entries / m_scan_cursor / m_scratch / m_batch_tokens。
  /// add_or_modify / remove / prepare / shutdown 全程持锁；wait 只在拷快照
  /// 期间持锁，WSAPoll 在锁外调用。
  std::mutex m_registration_mutex;
  std::vector<Entry> m_entries;
  std::vector<WSAPOLLFD> m_scratch;
  /// @brief R6：下一次 wait 从该下标开始轮转，避免尾部 fd 固定饥饿。
  std::size_t m_scan_cursor{0};
  /// @brief 本轮 WSAPoll 对应的 token 副本（与 m_scratch 同下标）。
  std::vector<std::uint64_t> m_batch_tokens;
  go2cpp::platform::WakeEvent m_wake;
  std::atomic<bool> m_wakeup_pending{false};
};

}  // namespace

/// 供默认后端注册点使用的工厂（实现类型仍是本 TU 私有的）。
IOBackendFactory WsaPollBackendFactory() {
  return [] { return std::make_shared<WsaPollBackend>(); };
}

bool RegisterWsaPollBackend() {
  return RegisterBackend("wsa_poll", WsaPollBackendFactory());
}

}  // namespace go2cpp::io

#endif  // !defined(__linux__)
