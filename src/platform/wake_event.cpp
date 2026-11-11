/**
 * @file wake_event.cpp
 * @brief 跨平台唤醒事件实现（Linux eventfd / Windows CreateEventW）。
 *
 * ## 契约差异（重要）
 * | 平台 | 底层 | 多次 Notify |
 * |---|---|---|
 * | Linux | eventfd | **累积**（Drain 一次读走全部计数） |
 * | Windows | CreateEventW(FALSE) | **合并**（多次 SetEvent 只算一次） |
 *
 * 调用方**不要依赖通知次数**——Notify 只是提示，真正的状态从共享数据结构读。
 *
 * ## 并发（句柄生命周期）
 * m_handle 是原子值：Close()/析构先把它置 -1，再等 m_users（在途 Notify/Drain
 * 的数量）归零后才 CloseHandle/close。因此「析构与 Notify 并发」不会出现
 * 「句柄已关闭、SetEvent 仍在使用」的窗口。对象销毁之后才进入 Notify 仍是
 * 调用方契约错误，内部无法补救。
 */
#include "go2cpp/platform/wake_event.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#include <sys/eventfd.h>
#include <cerrno>
#endif

#include <thread>

namespace go2cpp::platform {

WakeEvent::~WakeEvent() { Close(); }

void WakeEvent::Close() noexcept {
  // step1: 原子地摘掉句柄；之后进入的 Notify/Drain 读到 -1 直接返回。
  const std::intptr_t handle =
      m_handle.exchange(-1, std::memory_order_acq_rel);
  if (handle < 0) {
    return;  // 幂等：从未打开或已关闭。
  }
  // step2: 等在途使用者退出。窗口只覆盖一次 SetEvent/write，不会无界。
  while (m_users.load(std::memory_order_acquire) != 0) {
    std::this_thread::yield();
  }
  // step3: 没有在途使用者，释放句柄。
#if defined(_WIN32)
  ::CloseHandle(reinterpret_cast<HANDLE>(handle));
#else
  ::close(static_cast<int>(handle));
#endif
}

bool WakeEvent::Open(std::string* err) {
  if (m_handle.load(std::memory_order_acquire) >= 0) {
    return true;  // 已打开，幂等
  }
#if defined(_WIN32)
  // 自动重置（bManualReset=FALSE）：Wait 成功后自动清信号。
  HANDLE h = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (h == nullptr) {
    if (err != nullptr) {
      *err = "CreateEventW failed: " + std::to_string(::GetLastError());
    }
    return false;
  }
  const std::intptr_t candidate = reinterpret_cast<std::intptr_t>(h);
#else
  const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (fd < 0) {
    if (err != nullptr) {
      *err = "eventfd failed: errno=" + std::to_string(errno);
    }
    return false;
  }
  const std::intptr_t candidate = static_cast<std::intptr_t>(fd);
#endif
  // 并发 Open 只允许一个赢：输家关掉自己刚创建的句柄，保持幂等语义。
  std::intptr_t expected = -1;
  if (!m_handle.compare_exchange_strong(expected, candidate,
                                        std::memory_order_acq_rel,
                                        std::memory_order_acquire)) {
#if defined(_WIN32)
    ::CloseHandle(reinterpret_cast<HANDLE>(candidate));
#else
    ::close(static_cast<int>(candidate));
#endif
  }
  return true;
}

void WakeEvent::Notify() noexcept {
  // 先登记在途，再读句柄：与 Close() 的「先摘句柄、再等归零」配对。
  m_users.fetch_add(1, std::memory_order_acq_rel);
  const std::intptr_t handle = m_handle.load(std::memory_order_acquire);
  if (handle >= 0) {
#if defined(_WIN32)
    ::SetEvent(reinterpret_cast<HANDLE>(handle));
#else
    // eventfd 写 8 字节计数值 1（累积）。
    const std::uint64_t one = 1;
    ssize_t n = ::write(static_cast<int>(handle), &one, sizeof(one));
    (void)n;  // 非阻塞写，EAGAIN 表示计数已满（保守忽略）
#endif
  }
  m_users.fetch_sub(1, std::memory_order_release);
}

void WakeEvent::Drain() noexcept {
  m_users.fetch_add(1, std::memory_order_acq_rel);
  const std::intptr_t handle = m_handle.load(std::memory_order_acquire);
  if (handle >= 0) {
#if defined(_WIN32)
    // 自动重置事件：WaitForSingleObject(0) 成功后自动清信号。
    (void)::WaitForSingleObject(reinterpret_cast<HANDLE>(handle), 0);
#else
    std::uint64_t value = 0;
    ssize_t n = ::read(static_cast<int>(handle), &value, sizeof(value));
    (void)n;
#endif
  }
  m_users.fetch_sub(1, std::memory_order_release);
}

std::intptr_t WakeEvent::NativeHandle() const noexcept {
  return m_handle.load(std::memory_order_acquire);
}

}  // namespace go2cpp::platform
