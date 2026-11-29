/**
 * @file go2cpp/concurrency/fast_channel.hpp —— 数据面通道实现（新 Channel，原 FastChannel）
 * @brief 数据面极简通道 v2：SPSC 无锁 ring / MPMC Vyukov 无锁 ring / 对照单锁版。
 *
 * 与工作树 v1 的差别（只改热路径，等待协议沿用 context_channel.hpp 的 detail 设施）：
 *
 * 1. `FastSpscChannel`：保持「head/tail 各一条 cacheline + acquire/release」，
 *    取模改编译期掩码，热路径不再读 closed（只在失败路径读）。
 * 2. `Channel`：有缓冲时改用 **Vyukov 有界 MPMC ring**：
 *    - `enqueue_pos`（生产者 CAS）/ `dequeue_pos`（消费者 CAS）分处两条
 *      cacheline，每槽一个 `seq` 序号；
 *    - 稳态 1P1C 下生产者只碰 enqueue_pos + 自己写的槽，消费者只碰
 *      dequeue_pos + 槽的 seq，**没有同一地址上的 RMW 争用**；
 *    - 满/空才进入「锁 + 等待队列 + park」冷路径（与 v1 相同协议）。
 * 3. `FastChannelLock`：精简单锁对照实现（Go chansend/chanrecv 快路径的
 *    最小化版本），用于证明无锁 ring 的收益不是靠运气。
 *
 * 四种组合（Fiber↔Fiber、Fiber↔Thread、Thread↔Fiber、Thread↔Thread）共用
 * 同一套等待节点协议：交接方在锁内发布 signal + 推进 seq，原生线程的
 * FUTEX_WAKE 放到解锁之后；等待方先查 signal 再 park。
 */

#pragma once

#include "go2cpp/concurrency/channel_base.hpp"
#include "go2cpp/concurrency/context_channel.hpp"
#include "go2cpp/concurrency/select.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace go2cpp {

/** @brief Channel/FastSpscChannel 的操作结果。 */
enum class FastStatus : std::uint8_t {
  /// @brief 成功。
  kOk = 0,
  /// @brief 非阻塞操作当前无法完成（满/空）。
  kWouldBlock = 1,
  /// @brief 通道已关闭（接收方在排空缓冲后才会看到）。
  kClosed = 2,
  /// @brief 当前上下文无法阻塞（手动 Fiber/无 Scheduler），或 park 被打断。
  kUnsupported = 3,
};

/** @brief `FastStatus::kOk` 的便捷判断。 */
constexpr bool FastOk(FastStatus status) noexcept {
  return status == FastStatus::kOk;
}

/**
 * @brief 把 `FastStatus` 翻译成具体含义与调用方处置建议。
 *
 * @param status [in] 任意 `FastStatus` 值。
 * @return 静态字符串（进程生命周期有效，不需释放）；未知值返回
 *         `"unknown FastStatus"`。
 *
 * @note `noexcept` 且无分配；诊断接口，不参与控制流。
 */
inline const char* FastStatusMessage(FastStatus status) noexcept {
  switch (status) {
    case FastStatus::kOk:
      return "操作成功完成（值已入槽或已取出）；调用方继续正常流程";
    case FastStatus::kWouldBlock:
      return "非阻塞操作当前无法完成（通道满/空），本次没有传输；调用方"
             "应稍后重试或改阻塞接口";
    case FastStatus::kClosed:
      return "通道已关闭，接收方在排空缓冲后看到该状态；调用方应结束"
             "收发循环并收尾";
    case FastStatus::kUnsupported:
      return "当前上下文无法安全阻塞（手动 Fiber/无 Scheduler）或 park 被"
             "打断；调用方应改用非阻塞接口或先绑定 Scheduler，不要忙等";
  }
  return "unknown FastStatus";
}

namespace detail {

/** @brief 就地构造槽位（不要求 T 默认构造；Cap==0 时可定义空数组）。 */
template <typename T>
class FastSlot final {
 public:
  FastSlot() noexcept = default;
  ~FastSlot() noexcept = default;
  FastSlot(const FastSlot&) = delete;
  FastSlot& operator=(const FastSlot&) = delete;

  template <typename U>
  void Construct(U&& value) {
    ::new (static_cast<void*>(m_storage)) T(std::forward<U>(value));
  }

  void Destroy() noexcept { Ptr()->~T(); }

  T* Ptr() noexcept { return std::launder(reinterpret_cast<T*>(m_storage)); }
  const T* Ptr() const noexcept {
    return std::launder(reinterpret_cast<const T*>(m_storage));
  }

 private:
  alignas(T) unsigned char m_storage[sizeof(T)];
};

/** @brief 池化的发送等待节点。 */
template <typename T>
struct FastSendNode final : WaitNodeBase {
  std::optional<T> value;
  bool accepted{false};
  bool closed{false};

  /// @brief 把本节点所属的 select case 提交为本次 Select 的赢家。
  ///
  /// 与 `ContextChannel` 的 select 等待节点使用同一套 `SelectWaitState`
  /// 协议：交接方（持 channel 锁）在确认本 case 就绪后调用；返回 false
  /// 表示该 Select 已被其他 case 选中或已取消，本节点随即失效。
  bool TrySelect(std::size_t index, SelectProbe probe) {
    return select_state != nullptr &&
           select_state->TrySelect(index, std::move(probe));
  }

  void Reset() noexcept {
    ResetBase();
    value.reset();
    accepted = false;
    closed = false;
  }
};

/** @brief 池化的接收等待节点。 */
template <typename T>
struct FastRecvNode final : WaitNodeBase {
  std::optional<T> value;
  bool ready{false};
  bool closed{false};

  /// @brief 把本节点所属的 select case 提交为本次 Select 的赢家。
  /// @see FastSendNode::TrySelect
  bool TrySelect(std::size_t index, SelectProbe probe) {
    return select_state != nullptr &&
           select_state->TrySelect(index, std::move(probe));
  }

  void Reset() noexcept {
    ResetBase();
    value.reset();
    ready = false;
    closed = false;
  }
};

/// @brief 节点是否已被唤醒。
inline bool FastNodeSignaled(const WaitNodeBase* node) noexcept {
  return node->signal.load(std::memory_order_acquire) !=
         static_cast<std::uint32_t>(WaitSignal::kWaiting);
}

/// @brief CPU 自旋提示。
inline void FastRelax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield" ::: "memory");
#else
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

/** @brief 一次唤醒目标：只带出 futex 字地址，唤醒在解锁后执行。 */
struct FastWakeHint {
  std::atomic<std::uint32_t>* futex_word{nullptr};
};

/// @brief 持锁发布节点结果（调用契约：结果标志已写完，必须在锁内）。
inline void FastPublishNodeLocked(WaitNodeBase* node, std::uint32_t signal,
                                  FastWakeHint* hint) noexcept {
  node->signal.store(signal, std::memory_order_release);
  node->seq.fetch_add(1, std::memory_order_release);
  if (node->managed) {
    ChannelWakeManaged(node);
    return;
  }
  if (hint != nullptr && node->parked.load(std::memory_order_relaxed) != 0) {
    hint->futex_word = &node->seq;
  }
}

/**
 * @brief 等待一个节点被唤醒；返回 false 表示当前上下文无法继续等待。
 *
 * 原生线程先做一小段无锁自旋，再交给 `ChannelWaitNative`；后者带 **1ms
 * 兜底超时**：SPSC 的等待槽协议里，等待者「注册 → 重检 → park」与交接方
 * 「推进 head/tail → 查等待槽」之间存在窗口，极端交错下双方会同时 park。
 * 超时重试让等待者重新检查 ring 状态，把这类丢唤醒从「永久挂起」降级为
 * 「最多 1ms 的一次多余往返」；正常交接仍在几十纳秒内完成，走不到超时。
 *
 * 受管 Fiber 走 `Scheduler::park_wait`（由调度器保证唤醒不丢）。
 */
inline bool FastWaitNode(WaitNodeBase* node) noexcept {
  if (!node->managed) {
    constexpr int kPreSpin = 256;
    for (int i = 0; i < kPreSpin; ++i) {
      if (FastNodeSignaled(node)) {
        return true;
      }
      FastRelax();
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
    for (;;) {
      ChannelWaitNative(node, deadline);
      if (FastNodeSignaled(node)) {
        return true;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return true;  // 超时：当作 spurious 唤醒，调用方重试。
      }
    }
  }
  for (;;) {
    if (FastNodeSignaled(node)) {
      return true;
    }
    if (!ChannelParkOnce(node)) {
      return false;
    }
  }
}

/// @brief 解锁后唤醒（热路径为空操作）。
inline void FastWakeIfNeeded(const FastWakeHint& hint) noexcept {
  if (hint.futex_word != nullptr) [[unlikely]] {
    ChannelFutexWake(hint.futex_word);
  }
}

}  // namespace detail

// ===========================================================================
// FastSpscChannel：单生产者单消费者无锁 ring
// ===========================================================================

/**
 * @brief 单生产者/单消费者无锁 ring（数据面 1P1C 首选）。
 *
 * 热路径：生产者只读 head、只写 tail；消费者只读 tail、只写 head。
 * 不取锁、不 CAS、不跨核 RMW。阻塞路径（满/空）用一把 mutex 登记等待者。
 */
template <typename T, std::size_t Cap>
class FastSpscChannel final {
 public:
  static_assert(Cap > 0, "FastSpscChannel requires a positive capacity");
  static_assert(std::is_nothrow_move_constructible<T>::value,
                "FastSpscChannel<T, Cap> requires a nothrow move constructor");
  static_assert(std::is_nothrow_move_assignable<T>::value,
                "FastSpscChannel<T, Cap> requires a nothrow move assignment");
  static_assert(std::is_nothrow_default_constructible<T>::value,
                "FastSpscChannel<T, Cap> requires a nothrow default ctor");
  static_assert(std::is_nothrow_destructible<T>::value,
                "FastSpscChannel<T, Cap> requires a nothrow destructor");

  static constexpr std::size_t kCapacity = Cap;

  FastSpscChannel() = default;
  // 析构 = Close() + 回收环内元素。Close() 本身**不清空缓冲**（关闭后
  // 仍允许排空，Go 语义），环内已构造元素只能在对象销毁时逐个 ~T()。
  ~FastSpscChannel() noexcept {
    Close();
    DestroyBuffered();
  }

  FastSpscChannel(const FastSpscChannel&) = delete;
  FastSpscChannel& operator=(const FastSpscChannel&) = delete;

  /// @brief 返回环形缓冲容量（编译期常量）。
  static constexpr std::size_t Capacity() noexcept { return Cap; }

  /** @brief 非阻塞发送（仅生产者调用）。 */
  FastStatus TrySend(T value) {
    if (m_closed.load(std::memory_order_acquire)) {
      return FastStatus::kClosed;
    }
    return Push(value) ? FastStatus::kOk : FastStatus::kWouldBlock;
  }

  /** @brief 非阻塞接收（仅消费者调用）。 */
  FastStatus TryRecv(T& out) {
    if (Pop(out)) {
      return FastStatus::kOk;
    }
    if (m_closed.load(std::memory_order_acquire)) {
      // 关闭语义：先排空缓冲再返回 kClosed。上面的 Pop 与本次 closed 检查
      // 之间，生产者可能刚 push 最后一个值再 Close；这里再取一次，避免
      // kClosed 遮蔽 Close 前入环的值。
      if (Pop(out)) {
        return FastStatus::kOk;
      }
      out = T{};
      return FastStatus::kClosed;
    }
    return FastStatus::kWouldBlock;
  }

  /**
   * @brief 非阻塞批量发送（仅生产者调用）。
   *
   * @details 逐条 `Push`，因此同样只在**单生产者**上下文调用；每条成功后
   *          `Push` 会对接收等待槽做一次 relaxed 探测，但只有第一条会真正
   *          唤醒等待者（唤醒后槽位被清空），不会产生 N 次 FUTEX_WAKE。
   *          满时返回已发送条数（可能为 0），不阻塞、不 park。
   *
   * @param values [in] 待发送数组首地址；count > 0 时不可为空，仅在调用期间借用。
   * @param count [in] 待发送条数；0 表示无操作并返回 0。
   * @return 实际发送条数；关闭后返回 0。
   */
  std::size_t TrySendBatch(const T* values, std::size_t count) {
    if constexpr (!std::is_copy_constructible<T>::value) {
      return 0;
    } else {
      if (values == nullptr || count == 0) {
        return 0;
      }
      if (m_closed.load(std::memory_order_acquire)) {
        return 0;
      }
      std::size_t sent = 0;
      while (sent < count) {
        T value(values[sent]);
        if (!Push(value)) {
          break;
        }
        ++sent;
      }
      return sent;
    }
  }

  /**
   * @brief 非阻塞批量接收（仅消费者调用）。
   *
   * @details 逐条 `Pop`；关闭后先排空环内值，排空后返回已取条数（0 表示
   *          空或已关闭，调用方用 `IsClosed()` 区分）。不阻塞、不 park。
   *
   * @param values [out] 接收数组首地址；max_count > 0 时不可为空。
   * @param max_count [in] 最多接收条数；0 表示无操作并返回 0。
   * @return 实际取走条数。
   */
  std::size_t TryRecvBatch(T* values, std::size_t max_count) {
    if constexpr (!std::is_move_assignable<T>::value) {
      return 0;
    } else {
      if (values == nullptr || max_count == 0) {
        return 0;
      }
      std::size_t received = 0;
      while (received < max_count && Pop(values[received])) {
        ++received;
      }
      return received;
    }
  }

  /** @brief 阻塞发送（仅生产者调用）。 */
  FastStatus Send(T value) {
    for (;;) {
      if (Push(value)) {
        return FastStatus::kOk;
      }
      if (m_closed.load(std::memory_order_acquire)) {
        return FastStatus::kClosed;
      }
      // 线程归属判定只做一次：两次调用之间只有 SpinForSpace 自旋（纯
      // pause，不 park、不切换 Fiber），结果必然相同。原实现每轮付两次
      // 跨库调用链（CanSpinWait → current_task_ptr + Fiber::Current）。
      const bool native_caller = detail::CanSpinWait();
      if (native_caller && SpinForSpace()) {
        continue;
      }
      SpscWaiter node;
      node.Reset();
      if (!native_caller && !detail::ChannelBindManaged(&node)) {
        return FastStatus::kUnsupported;
      }
      {
        std::lock_guard<core::FutexMutex> lock(m_wait_mutex);
        if (m_closed.load(std::memory_order_acquire)) {
          return FastStatus::kClosed;
        }
        if (HasSpace()) {
          continue;
        }
        m_sender_waiter.store(&node, std::memory_order_release);
        if (HasSpace()) {
          m_sender_waiter.store(nullptr, std::memory_order_release);
          continue;
        }
      }
      const bool signaled = detail::FastWaitNode(&node);
      Unregister(m_sender_waiter, &node);
      if (!signaled) {
        return FastStatus::kUnsupported;
      }
      if (node.signal.load(std::memory_order_acquire) ==
          static_cast<std::uint32_t>(detail::WaitSignal::kClosed)) {
        return FastStatus::kClosed;
      }
    }
  }

  /** @brief 阻塞接收（仅消费者调用）。 */
  FastStatus Recv(T& out) {
    for (;;) {
      if (Pop(out)) {
        return FastStatus::kOk;
      }
      if (m_closed.load(std::memory_order_acquire)) {
        // 同 TryRecv：关闭后先把 Close 前入环的值排空，再返回 kClosed。
        if (Pop(out)) {
          return FastStatus::kOk;
        }
        out = T{};
        return FastStatus::kClosed;
      }
      // 同 Send：自旋不改变线程归属，一次判定即可。
      const bool native_caller = detail::CanSpinWait();
      if (native_caller && SpinForData()) {
        continue;
      }
      SpscWaiter node;
      node.Reset();
      if (!native_caller && !detail::ChannelBindManaged(&node)) {
        return FastStatus::kUnsupported;
      }
      {
        std::lock_guard<core::FutexMutex> lock(m_wait_mutex);
        if (m_closed.load(std::memory_order_acquire)) {
          out = T{};
          return FastStatus::kClosed;
        }
        if (m_head.load(std::memory_order_acquire) !=
            m_tail.load(std::memory_order_acquire)) {
          continue;
        }
        m_receiver_waiter.store(&node, std::memory_order_release);
        if (m_head.load(std::memory_order_acquire) !=
            m_tail.load(std::memory_order_acquire)) {
          m_receiver_waiter.store(nullptr, std::memory_order_release);
          continue;
        }
      }
      const bool signaled = detail::FastWaitNode(&node);
      Unregister(m_receiver_waiter, &node);
      if (!signaled) {
        return FastStatus::kUnsupported;
      }
      if (node.signal.load(std::memory_order_acquire) ==
          static_cast<std::uint32_t>(detail::WaitSignal::kClosed)) {
        out = T{};
        return FastStatus::kClosed;
      }
    }
  }

  /** @brief 关闭通道并唤醒两个方向上的等待者；幂等。 */
  void Close() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    std::lock_guard<core::FutexMutex> lock(m_wait_mutex);
    WakeLocked(m_sender_waiter);
    WakeLocked(m_receiver_waiter);
  }

  /// @brief 判断 Closed 是否成立。
  bool IsClosed() const noexcept {
    return m_closed.load(std::memory_order_acquire);
  }

  /// @brief 返回当前队列中的元素数。
  std::size_t Len() const noexcept {
    const std::size_t head = m_head.load(std::memory_order_acquire);
    const std::size_t tail = m_tail.load(std::memory_order_acquire);
    return tail - head;
  }

 private:
  static constexpr int kSpscSpin = 512;

  struct SpscWaiter final : detail::WaitNodeBase {
    /// @brief 把等待节点复位到初始状态。
    void Reset() noexcept { ResetBase(); }
  };

  /// @brief 环形下标（Cap 为 2 的幂时是掩码）。
  static constexpr std::size_t Index(std::size_t pos) noexcept {
    if constexpr ((Cap & (Cap - 1)) == 0) {
      return pos & (Cap - 1);
    } else {
      return pos % Cap;
    }
  }

  /**
   * @brief 析构时按 `[head, tail)` 回收仍留在环内的已构造元素。
   *
   * `Close()` 只清等待队列、不清空缓冲（关闭后仍允许排空，Go 语义），
   * 因此环内元素只能在本对象销毁时回收。析构要求无并发访问，此时
   * `head`/`tail` 稳定，`[head, tail)` 内每个槽都持有一个活对象：
   * `Push` 先构造再发布 `tail`，`Pop` 先析构再推进 `head`。
   */
  void DestroyBuffered() noexcept {
    const std::size_t head = m_head.load(std::memory_order_acquire);
    const std::size_t tail = m_tail.load(std::memory_order_acquire);
    for (std::size_t pos = head; pos != tail; ++pos) {
      m_slots[Index(pos)].Destroy();
    }
  }

  bool Push(T& value) {
    const std::size_t tail = m_tail.load(std::memory_order_relaxed);
    const std::size_t head = m_head.load(std::memory_order_acquire);
    if (tail - head >= Cap) {
      return false;
    }
    const std::size_t index = Index(tail);
    m_slots[index].Construct(std::move(value));
    m_tail.store(tail + 1, std::memory_order_release);
    // 无条件查一次等待槽（内部先 relaxed load，无等待者时只有一条 load）：
    // 不依赖「由空变非空」这类水位判断，避免唤醒丢失。
    WakeWaiter(m_receiver_waiter);
    return true;
  }

  bool Pop(T& out) {
    const std::size_t head = m_head.load(std::memory_order_relaxed);
    const std::size_t tail = m_tail.load(std::memory_order_acquire);
    if (head == tail) {
      return false;
    }
    const std::size_t index = Index(head);
    out = std::move(*m_slots[index].Ptr());
    m_slots[index].Destroy();
    m_head.store(head + 1, std::memory_order_release);
    // 同 Push：无条件查一次等待槽，不依赖「由满变非满」的水位判断。
    WakeWaiter(m_sender_waiter);
    return true;
  }

  bool HasSpace() const noexcept {
    const std::size_t tail = m_tail.load(std::memory_order_relaxed);
    const std::size_t head = m_head.load(std::memory_order_acquire);
    return tail - head < Cap;
  }

  bool SpinForSpace() const noexcept {
    const std::size_t tail = m_tail.load(std::memory_order_relaxed);
    for (int i = 0; i < kSpscSpin; ++i) {
      if (m_closed.load(std::memory_order_relaxed)) {
        return true;
      }
      if (tail - m_head.load(std::memory_order_acquire) < Cap) {
        return true;
      }
      detail::FastRelax();
    }
    return false;
  }

  bool SpinForData() const noexcept {
    const std::size_t head = m_head.load(std::memory_order_relaxed);
    for (int i = 0; i < kSpscSpin; ++i) {
      if (m_closed.load(std::memory_order_relaxed)) {
        return true;
      }
      if (m_tail.load(std::memory_order_acquire) != head) {
        return true;
      }
      detail::FastRelax();
    }
    return false;
  }

  void WakeWaiter(std::atomic<detail::WaitNodeBase*>& slot) {
    if (slot.load(std::memory_order_relaxed) == nullptr) {
      return;
    }
    std::lock_guard<core::FutexMutex> lock(m_wait_mutex);
    WakeLocked(slot);
  }

  static void WakeLocked(std::atomic<detail::WaitNodeBase*>& slot) noexcept {
    detail::WaitNodeBase* const node =
        slot.exchange(nullptr, std::memory_order_acq_rel);
    if (node == nullptr) {
      return;
    }
    node->signal.store(static_cast<std::uint32_t>(detail::WaitSignal::kReady),
                       std::memory_order_release);
    node->seq.fetch_add(1, std::memory_order_release);
    if (node->managed) {
      detail::ChannelWakeManaged(node);
      return;
    }
    if (node->parked.load(std::memory_order_relaxed) != 0) {
      detail::ChannelFutexWake(&node->seq);
    }
  }

  void Unregister(std::atomic<detail::WaitNodeBase*>& slot,
                  detail::WaitNodeBase* node) noexcept {
    std::lock_guard<core::FutexMutex> lock(m_wait_mutex);
    detail::WaitNodeBase* const registered =
        slot.load(std::memory_order_acquire);
    if (registered == node) {
      slot.store(nullptr, std::memory_order_release);
    }
  }

  alignas(64) std::atomic<std::size_t> m_tail{0};
  alignas(64) std::atomic<std::size_t> m_head{0};
  alignas(64) std::atomic<bool> m_closed{false};
  alignas(64) mutable core::FutexMutex m_wait_mutex;
  std::atomic<detail::WaitNodeBase*> m_sender_waiter{nullptr};
  std::atomic<detail::WaitNodeBase*> m_receiver_waiter{nullptr};
  alignas(64) std::array<detail::FastSlot<T>, Cap> m_slots;
};

// ===========================================================================
// Channel：Vyukov 有界 MPMC ring + 锁回退（Cap > 0）
// ===========================================================================

/**
 * @brief 数据面 MPMC 通道：Vyukov 有界队列热路径 + 锁保护的 park 冷路径。
 *
 * ## 热路径（Cap > 0）
 *
 * 每个槽位带一个序号 `seq`：
 * - 生产者：`pos = enqueue_pos`；槽 `pos % Cap` 的 `seq == pos` 时该槽可写，
 *   CAS 推进 `enqueue_pos` 后写入值，再 release 发布 `seq = pos + 1`；
 * - 消费者：`pos = dequeue_pos`；槽的 `seq == pos + 1` 时可读，CAS 推进
 *   `dequeue_pos` 后读值，再 release 发布 `seq = pos + Cap`。
 *
 * 生产者只写 `enqueue_pos` 与自己写的槽，消费者只写 `dequeue_pos` 与槽序号，
 * 两个位置分处不同 cacheline，**没有同一地址的 RMW 争用**；这是它比「单锁
 * 快路径」更快的原因（见 bench 里 `FastChannelLock` 的对照）。
 *
 * ## 冷路径
 *
 * 满/空才进锁：`m_wait_lock` 只保护两向等待队列（侵入式链表），
 * **绝不持锁 park、不持锁 futex**。有等待的接收者时发送方优先直接交接
 * （绕过 ring），与 Go 的 `send`/`recv` 快路径语义一致。
 *
 * ## Cap == 0
 *
 * 无缓冲 rendezvous：没有 ring，只有「锁内直接交接 + park」。
 */
template <typename T, std::size_t Cap>
class Channel final : public ChannelBase<Channel<T, Cap>, T> {
 public:
  static_assert(std::is_nothrow_move_constructible<T>::value,
                "Channel<T, Cap> requires a nothrow move constructor");
  static_assert(std::is_nothrow_move_assignable<T>::value,
                "Channel<T, Cap> requires a nothrow move assignment");
  static_assert(std::is_nothrow_default_constructible<T>::value,
                "Channel<T, Cap> requires a nothrow default constructor "
                "(closed Receive writes a zero value like Go)");
  static_assert(std::is_nothrow_destructible<T>::value,
                "Channel<T, Cap> requires a nothrow destructor");

  static constexpr std::size_t kCapacity = Cap;

  Channel() {
    if constexpr (Cap > 0) {
      for (std::size_t i = 0; i < Cap; ++i) {
        m_buf[i].seq.store(i, std::memory_order_relaxed);
      }
    }
  }
  // 析构 = Close() + 回收环内元素（Close 保持「不清缓冲」的排空语义）。
  ~Channel() noexcept {
    Close();
    DestroyBuffered();
  }

  Channel(const Channel&) = delete;
  Channel& operator=(const Channel&) = delete;

  /// @brief 返回环形缓冲容量（编译期常量）。
  static constexpr std::size_t Capacity() noexcept { return Cap; }

  /** @brief 非阻塞发送；满时返回 `kWouldBlock`，关闭后返回 `kClosed`。 */
  FastStatus TrySend(T value) {
    if (m_closed.load(std::memory_order_acquire)) {
      return FastStatus::kClosed;
    }
    if constexpr (Cap > 0) {
      if (TryEnqueue(value)) {
        // select 接收者没有自己的 park 线程：入环后必须在这里交付/唤醒。
        if (m_waiting_receivers.load(std::memory_order_relaxed) != 0)
            [[unlikely]] {
          WakeOneReceiver();
        }
        return FastStatus::kOk;
      }
      return FastStatus::kWouldBlock;
    } else {
      detail::FastWakeHint hint;
      const FastStatus status = HandoffSend(value, &hint);
      detail::FastWakeIfNeeded(hint);
      return status;
    }
  }

  /** @brief 非阻塞接收；空时返回 `kWouldBlock`，关闭且排空后返回 `kClosed`。 */
  FastStatus TryRecv(T& out) {
    // select 回退值优先于环值（它们原本更早被取出，维持 FIFO）。
    if (m_has_rollback.load(std::memory_order_relaxed)) [[unlikely]] {
      if (TryPopRollback(out)) {
        return FastStatus::kOk;
      }
    }
    if constexpr (Cap > 0) {
      if (TryDequeue(out)) {
        if (m_waiting_senders.load(std::memory_order_relaxed) != 0)
            [[unlikely]] {
          WakeOneSender();
        }
        return FastStatus::kOk;
      }
    }
    if (m_closed.load(std::memory_order_acquire)) {
      // 关闭语义：先排空缓冲再返回 kClosed（TryDequeue 与 closed 检查之间
      // 的入环窗口）。
      if constexpr (Cap > 0) {
        if (TryDequeue(out)) {
          return FastStatus::kOk;
        }
      }
      out = T{};
      return FastStatus::kClosed;
    }
    if constexpr (Cap == 0) {
      detail::FastWakeHint hint;
      const FastStatus status = HandoffRecv(out, &hint);
      detail::FastWakeIfNeeded(hint);
      return status;
    } else {
      // 环空：等待中的 select 发送节点没有自己的 park 线程，必须由当前
      // 接收者直接取走；先 TrySelect 成功再把副本交给 out。
      if (m_waiting_senders.load(std::memory_order_relaxed) != 0)
          [[unlikely]] {
        bool got = false;
        {
          detail::FastWakeHint hint;
          std::unique_lock<core::FutexMutex> lock(m_wait_lock);
          got = TryHandoffSelectSenderLocked(out, &hint);
        }
        if (got) {
          return FastStatus::kOk;
        }
      }
      return FastStatus::kWouldBlock;
    }
  }

  /**
   * @brief 非阻塞批量发送：每批只做一次 CAS 预留连续槽位。
   *
   * ## 与逐条 TrySend 的差异
   * - 逐条：每个元素一次 `CAS(m_enqueue)` + 一次 `seq.store(release)`；
   * - 批量：每批一次 `CAS(m_enqueue, pos + n)`，随后按序写入 n 个槽。
   *   原子 RMW 从 O(n) 降到 O(1)，n 受 `Cap` 与当前空位限制。
   *
   * ## 语义约束
   * - FIFO：批内顺序与环内顺序一致；
   * - 有阻塞接收者时退回逐条 `TrySend`（每条唤醒一个接收者），避免批量
   *   入环绕过等待者造成「值在环里、人在睡」；
   * - `Cap == 0`（rendezvous）同样退回逐条，遇 `kWouldBlock` 即停；
   * - 关闭后返回 0；已入环的值仍可由接收方排空。
   *
   * @param values [in] 待发送数组首地址；count > 0 时不可为空，仅调用期间借用。
   * @param count [in] 待发送条数；0 表示无操作并返回 0。
   * @return 实际发送条数；可能小于 count（环满或遇到等待者）。
   */
  std::size_t TrySendBatch(const T* values, std::size_t count) {
    if constexpr (!std::is_copy_constructible<T>::value) {
      return 0;
    } else {
      if (values == nullptr || count == 0) {
        return 0;
      }
      if (m_closed.load(std::memory_order_acquire)) {
        return 0;
      }
      if constexpr (Cap == 0) {
        std::size_t sent = 0;
        while (sent < count) {
          if (TrySend(values[sent]) != FastStatus::kOk) {
            break;
          }
          ++sent;
        }
        return sent;
      } else if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
        std::size_t sent = 0;
        while (sent < count) {
          if (TrySend(values[sent]) != FastStatus::kOk) {
            break;
          }
          ++sent;
        }
        return sent;
      } else {
        std::size_t sent = 0;
        while (sent < count) {
          std::size_t chunk = count - sent;
          if (chunk > Cap) {
            chunk = Cap;
          }
          const std::size_t n = TryEnqueueBatch(values + sent, chunk);
          sent += n;
          if (n < chunk) {
            break;
          }
        }
        if (sent != 0 &&
            m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
          WakeOneReceiver();
        }
        return sent;
      }
    }
  }

  /**
   * @brief 非阻塞批量接收：每批只做一次 CAS 预留连续槽位。
   *
   * ## 语义
   * - select 回退值优先（与 `TryRecv` 一致），再按 FIFO 从环取；
   * - 有阻塞发送者时退回逐条 `TryRecv`：等待者的值不在环里，逐条路径
   *   负责交接并唤醒发送者，批量路径不能把它们跳过；
   * - 关闭后先排空环内值；返回值 0 表示空或已关闭，用 `IsClosed()` 区分。
   *
   * @param values [out] 接收数组首地址；max_count > 0 时不可为空。
   * @param max_count [in] 最多接收条数；0 表示无操作并返回 0。
   * @return 实际取走条数。
   */
  std::size_t TryRecvBatch(T* values, std::size_t max_count) {
    if constexpr (!std::is_move_assignable<T>::value) {
      return 0;
    } else {
      if (values == nullptr || max_count == 0) {
        return 0;
      }
      std::size_t received = 0;
      if (m_has_rollback.load(std::memory_order_relaxed)) [[unlikely]] {
        while (received < max_count && TryPopRollback(values[received])) {
          ++received;
        }
      }
      if constexpr (Cap == 0) {
        while (received < max_count) {
          T value{};
          if (TryRecv(value) != FastStatus::kOk) {
            break;
          }
          values[received++] = std::move(value);
        }
      } else if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
        while (received < max_count) {
          T value{};
          if (TryRecv(value) != FastStatus::kOk) {
            break;
          }
          values[received++] = std::move(value);
        }
      } else {
        while (received < max_count) {
          std::size_t chunk = max_count - received;
          if (chunk > Cap) {
            chunk = Cap;
          }
          const std::size_t n = TryDequeueBatch(values + received, chunk);
          received += n;
          if (n < chunk) {
            break;
          }
        }
        if (received != 0 &&
            m_waiting_senders.load(std::memory_order_relaxed) != 0) {
          WakeOneSender();
        }
      }
      return received;
    }
  }

  /**
   * @brief 阻塞发送：满时先自旋、再 park，直到有空位或通道关闭。
   */
  FastStatus Send(T value) {
    for (;;) {
      if (m_closed.load(std::memory_order_acquire)) {
        return FastStatus::kClosed;
      }
      if constexpr (Cap > 0) {
        // FIFO 由 ring 独占保证：**绝不绕过 ring 直交**（直交会让等待者先拿到
        // 新值、再取到环里的旧值，破坏顺序）。等待者由「入环后唤醒」覆盖。
        if (TryEnqueue(value)) {
          if (m_waiting_receivers.load(std::memory_order_relaxed) != 0)
              [[unlikely]] {
            WakeOneReceiver();
          }
          return FastStatus::kOk;
        }
      } else {
        if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
          detail::FastWakeHint hint;
          const FastStatus status = HandoffSend(value, &hint);
          detail::FastWakeIfNeeded(hint);
          if (status != FastStatus::kWouldBlock) {
            return status;
          }
        }
      }
      if (detail::CanSpinWait() && SpinForSpace()) {
        continue;
      }
      const FastStatus parked = ParkAsSender(value);
      if (parked != FastStatus::kWouldBlock) {
        return parked;
      }
      // kWouldBlock：spurious 唤醒，value 已取回，循环重试。
    }
  }

  /**
   * @brief 阻塞接收：空时先自旋、再 park，直到有值或关闭（排空后）。
   */
  FastStatus Recv(T& out) {
    for (;;) {
      // select 回退值优先（它们原本比环里的值更早被取出）。
      if (m_has_rollback.load(std::memory_order_relaxed)) [[unlikely]] {
        if (TryPopRollback(out)) {
          return FastStatus::kOk;
        }
      }
      if constexpr (Cap > 0) {
        if (TryDequeue(out)) {
          // 有空位了：叫醒一个阻塞发送者，让它自己重新入环。
          if (m_waiting_senders.load(std::memory_order_relaxed) != 0)
              [[unlikely]] {
            WakeOneSender();
          }
          return FastStatus::kOk;
        }
      }
      if (m_closed.load(std::memory_order_acquire)) {
        // 关闭语义：先排空缓冲再返回 kClosed。上一条 TryDequeue 与本次
        // closed 检查之间 producer 可能刚入环最后一个值再 Close。
        if constexpr (Cap > 0) {
          if (TryDequeue(out)) {
            return FastStatus::kOk;
          }
        }
        out = T{};
        return FastStatus::kClosed;
      }
      if constexpr (Cap == 0) {
        // 无缓冲 rendezvous：只能直接交接。
        if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
          detail::FastWakeHint hint;
          const FastStatus status = HandoffRecv(out, &hint);
          detail::FastWakeIfNeeded(hint);
          if (status != FastStatus::kWouldBlock) {
            return status;
          }
        }
      } else {
        // 环空：等待中的 select 发送节点由当前接收者直接取走。
        if (m_waiting_senders.load(std::memory_order_relaxed) != 0)
            [[unlikely]] {
          bool got = false;
          {
            detail::FastWakeHint hint;
            std::unique_lock<core::FutexMutex> lock(m_wait_lock);
            got = TryHandoffSelectSenderLocked(out, &hint);
          }
          if (got) {
            return FastStatus::kOk;
          }
        }
      }
      if (detail::CanSpinWait() && SpinForData()) {
        continue;
      }
      const FastStatus parked = ParkAsReceiver(out);
      if (parked != FastStatus::kWouldBlock) {
        return parked;
      }
    }
  }

  /** @brief 关闭通道并唤醒全部等待者；幂等。 */
  void Close() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    detail::FastWakeHint hint;
    std::unique_lock<core::FutexMutex> lock(m_wait_lock);
    while (SendNode* const sender = m_senders.front()) {
      m_senders.pop_front();
      if (sender->IsSelect()) {
        // select 发送者没有自己的 park 线程：直接提交 kClosed。
        SelectProbe probe = MakeClosedProbe();
        (void)sender->TrySelect(sender->select_index, std::move(probe));
        detail::WaitNodePool<SendNode>::Release(sender);
        continue;
      }
      sender->closed = true;
      detail::FastPublishNodeLocked(
          sender, static_cast<std::uint32_t>(detail::WaitSignal::kClosed),
          nullptr);
      if (!sender->managed &&
          sender->parked.load(std::memory_order_relaxed) != 0) {
        detail::ChannelFutexWake(&sender->seq);
      }
    }
    while (RecvNode* const receiver = m_receivers.front()) {
      m_receivers.pop_front();
      if (receiver->IsSelect()) {
        // 关闭语义是「排空缓冲后才看到 kClosed」：select 接收者无法醒来
        // 自己排空，因此这里先从环/回退交付，确实无值才提交 kClosed。
        if (TryCompleteSelectRecvLocked(receiver)) {
          detail::WaitNodePool<RecvNode>::Release(receiver);
          continue;
        }
        SelectProbe probe = MakeClosedProbe();
        (void)receiver->TrySelect(receiver->select_index, std::move(probe));
        detail::WaitNodePool<RecvNode>::Release(receiver);
        continue;
      }
      receiver->closed = true;
      detail::FastPublishNodeLocked(
          receiver, static_cast<std::uint32_t>(detail::WaitSignal::kClosed),
          nullptr);
      if (!receiver->managed &&
          receiver->parked.load(std::memory_order_relaxed) != 0) {
        detail::ChannelFutexWake(&receiver->seq);
      }
    }
    m_waiting_senders.store(0, std::memory_order_relaxed);
    m_waiting_receivers.store(0, std::memory_order_relaxed);
    lock.unlock();
  }

  /// @brief 判断 Closed 是否成立。
  bool IsClosed() const noexcept {
    return m_closed.load(std::memory_order_acquire);
  }

  /// @brief 返回当前队列中的元素数。
  std::size_t Len() const noexcept {
    if constexpr (Cap == 0) {
      return 0;
    } else {
      const std::size_t enq = m_enqueue.load(std::memory_order_acquire);
      const std::size_t deq = m_dequeue.load(std::memory_order_acquire);
      return enq - deq;
    }
  }

  // ---- select 统一加锁（复用 select.hpp，对齐 Go selectgo 的 sellock） ----

  /// @brief 返回 select 锁集的排序键。channel 对象地址在生命周期内不变，
  ///        足以作为全序键；同一 channel 在一个 select 中出现多次时由
  ///        `detail::SelectLockSet` 去重（FutexMutex 不可重入）。
  const void* SelectLockKey() const noexcept { return this; }

  /// @brief 按 lockorder 加锁。调用方必须已按 SelectLockKey 排序后调用。
  void SelectLock() const noexcept { m_wait_lock.lock(); }

  /// @brief 按 lockorder 逆序解锁。
  void SelectUnlock() const noexcept { m_wait_lock.unlock(); }

  /// @brief arm/disarm 在锁内推进代际后，由 Select 在锁外调用。
  /// @note fast_channel 没有 `WaitForChange` 代际观察者，空实现即可；
  ///       保留同名接口是为了让 `SelectCase` 的两类通道分支共用同一套
  ///       `Select` 主循环（select.hpp 不区分通道实现）。
  void NotifySelectChange() noexcept {}

  /// @brief 为 select 接收 case 注册等待（单 case 加锁的兼容包装）。
  /// @details 新代码由 `Select` 主循环持锁集直接调用
  ///          `ArmSelectRecvLocked`，保证「重验就绪 + 登记等待节点」原子。
  bool ArmSelectRecv(const std::shared_ptr<detail::SelectWaitState>& state,
                     std::size_t index) {
    if (!state || state->IsSelected()) {
      return false;
    }
    bool armed = false;
    bool notify = false;
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      armed = ArmSelectRecvLocked(state, index, &notify);
    }
    (void)notify;
    return armed;
  }

  /// @brief 为 select 发送 case 注册等待（单 case 加锁的兼容包装）。
  bool ArmSelectSend(const std::shared_ptr<detail::SelectWaitState>& state,
                     std::size_t index, const T& value) {
    if (!state || state->IsSelected()) {
      return false;
    }
    bool armed = false;
    bool notify = false;
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      armed = ArmSelectSendLocked(state, index, value, &notify);
    }
    (void)notify;
    return armed;
  }

  /// @brief 撤销本 channel 上属于 `state` 的全部 select 等待节点。
  void DisarmSelect(const std::shared_ptr<detail::SelectWaitState>& state) {
    bool changed = false;
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      changed = DisarmSelectLocked(state);
    }
    (void)changed;
  }

 private:
  using SendNode = detail::FastSendNode<T>;
  using RecvNode = detail::FastRecvNode<T>;

  /// @brief Vyukov 槽位：每槽独占一条 cacheline（`seq` 被生产者和消费者双向
  ///        读写，和相邻槽挤在一起会造成伪共享）。
  struct alignas(64) Slot final {
    std::atomic<std::size_t> seq{0};
    detail::FastSlot<T> value;
  };

  static constexpr std::size_t Index(std::size_t pos) noexcept {
    if constexpr ((Cap & (Cap - 1)) == 0) {
      return pos & (Cap - 1);
    } else {
      return pos % Cap;
    }
  }

  // ---- Vyukov 队列 -------------------------------------------------------

  /**
   * @brief 析构时按 `[dequeue, enqueue)` 回收仍留在环内的已构造元素。
   *
   * 主模板是 Vyukov 环：`seq == pos + 1` 表示该槽已由生产者发布且尚未
   * 被消费者取走（取走后 seq 会被推到 `pos + Cap`）。析构要求无并发访问；
   * 这里仍按 seq 校验，避免把「CAS 已占位、值尚未构造」的在途槽当成
   * 活对象（防御性判定，正常生命周期下不会出现该状态）。
   */
  void DestroyBuffered() noexcept {
    if constexpr (Cap > 0) {
      const std::size_t deq = m_dequeue.load(std::memory_order_acquire);
      const std::size_t enq = m_enqueue.load(std::memory_order_acquire);
      for (std::size_t pos = deq; pos != enq; ++pos) {
        Slot& slot = m_buf[Index(pos)];
        if (slot.seq.load(std::memory_order_acquire) == pos + 1) {
          slot.value.Destroy();
        }
      }
    }
  }

  /// @brief 入环；失败表示满。
  bool TryEnqueue(T& value) {
    static_assert(Cap > 0, "TryEnqueue requires Cap > 0");
    std::size_t pos = m_enqueue.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = m_buf[Index(pos)];
      const std::size_t seq = slot.seq.load(std::memory_order_acquire);
      const std::intptr_t diff =
          static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
      if (diff == 0) {
        if (m_enqueue.compare_exchange_weak(pos, pos + 1,
                                            std::memory_order_relaxed,
                                            std::memory_order_relaxed)) {
          slot.value.Construct(std::move(value));
          slot.seq.store(pos + 1, std::memory_order_release);
          return true;
        }
        // CAS 失败：pos 已被刷新为最新值，继续。
      } else if (diff < 0) {
        return false;  // 满
      } else {
        pos = m_enqueue.load(std::memory_order_relaxed);
      }
    }
  }

  /// @brief 出环；失败表示空。
  bool TryDequeue(T& out) {
    static_assert(Cap > 0, "TryDequeue requires Cap > 0");
    std::size_t pos = m_dequeue.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = m_buf[Index(pos)];
      const std::size_t seq = slot.seq.load(std::memory_order_acquire);
      const std::intptr_t diff = static_cast<std::intptr_t>(seq) -
                                 static_cast<std::intptr_t>(pos + 1);
      if (diff == 0) {
        if (m_dequeue.compare_exchange_weak(pos, pos + 1,
                                            std::memory_order_relaxed,
                                            std::memory_order_relaxed)) {
          out = std::move(*slot.value.Ptr());
          slot.value.Destroy();
          slot.seq.store(pos + Cap, std::memory_order_release);
          return true;
        }
      } else if (diff < 0) {
        return false;  // 空
      } else {
        pos = m_dequeue.load(std::memory_order_relaxed);
      }
    }
  }

  /// @brief 批量入环：一次 CAS 预留 `[pos, pos+n)`，返回实际入环条数。
  ///
  /// 前置条件：`Cap > 0` 且调用方已确认没有阻塞接收者（否则应走逐条
  /// `TrySend`，保证每条唤醒一个等待者）。扫描只读 `seq`，CAS 成功后才
  /// 写入槽位；任何在扫描期间被其他生产者推进的槽都会让 CAS 失败并重读。
  std::size_t TryEnqueueBatch(const T* values, std::size_t count) {
    static_assert(Cap > 0, "TryEnqueueBatch requires Cap > 0");
    std::size_t pos = m_enqueue.load(std::memory_order_relaxed);
    for (;;) {
      std::size_t n = 0;
      bool advanced = false;
      for (; n < count; ++n) {
        const std::size_t p = pos + n;
        const std::size_t seq =
            m_buf[Index(p)].seq.load(std::memory_order_acquire);
        const std::intptr_t diff =
            static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(p);
        if (diff == 0) {
          continue;
        }
        advanced = diff > 0;
        break;
      }
      if (n == 0) {
        if (!advanced) {
          return 0;  // 满
        }
        pos = m_enqueue.load(std::memory_order_relaxed);
        continue;
      }
      if (m_enqueue.compare_exchange_weak(pos, pos + n,
                                          std::memory_order_relaxed,
                                          std::memory_order_relaxed)) {
        for (std::size_t i = 0; i < n; ++i) {
          Slot& slot = m_buf[Index(pos + i)];
          T copy(values[i]);
          slot.value.Construct(std::move(copy));
          slot.seq.store(pos + i + 1, std::memory_order_release);
        }
        return n;
      }
      // CAS 失败：pos 已被刷新为最新值，重新扫描。
    }
  }

  /// @brief 批量出环：一次 CAS 预留 `[pos, pos+n)`，返回实际出环条数。
  ///
  /// 前置条件：`Cap > 0` 且没有阻塞发送者（等待者的值不在环里）。
  std::size_t TryDequeueBatch(T* values, std::size_t max_count) {
    static_assert(Cap > 0, "TryDequeueBatch requires Cap > 0");
    std::size_t pos = m_dequeue.load(std::memory_order_relaxed);
    for (;;) {
      std::size_t n = 0;
      bool advanced = false;
      for (; n < max_count; ++n) {
        const std::size_t p = pos + n;
        const std::size_t seq =
            m_buf[Index(p)].seq.load(std::memory_order_acquire);
        const std::intptr_t diff = static_cast<std::intptr_t>(seq) -
                                   static_cast<std::intptr_t>(p + 1);
        if (diff == 0) {
          continue;
        }
        advanced = diff > 0;
        break;
      }
      if (n == 0) {
        if (!advanced) {
          return 0;  // 空
        }
        pos = m_dequeue.load(std::memory_order_relaxed);
        continue;
      }
      if (m_dequeue.compare_exchange_weak(pos, pos + n,
                                          std::memory_order_relaxed,
                                          std::memory_order_relaxed)) {
        for (std::size_t i = 0; i < n; ++i) {
          Slot& slot = m_buf[Index(pos + i)];
          values[i] = std::move(*slot.value.Ptr());
          slot.value.Destroy();
          slot.seq.store(pos + i + Cap, std::memory_order_release);
        }
        return n;
      }
    }
  }

  // ---- select 等待节点（复用 select.hpp 的 SelectWaitState 协议）--------
  //
  // fast_channel 的数据面（环/CAS）不持 `m_wait_lock`，因此 select 的
  // 「重验就绪 + 登记等待节点」只能与冷路径互斥。窗口闭合靠三点：
  //   1) arm 在锁内先探测（环/回退/发送者），就绪就 TrySelect；
  //   2) 未就绪才登记 select 节点，登记完在锁内**再探测一次**；
  //   3) 热路径入环/出环成功后按 `m_waiting_*` 计数唤醒等待者。
  // select 节点不 park 在自己身上：交接方调用节点上的 `TrySelect`，
  // 由 `SelectWaitState` 的通知唤醒 Select 调用者（普通线程/Fiber 均可）。

  /// @brief 取回退队列头部的值（持 `m_wait_lock`）。
  bool TryPopRollbackLocked(T& out) {
    if (m_rollback.empty()) {
      m_has_rollback.store(false, std::memory_order_relaxed);
      return false;
    }
    out = std::move(m_rollback.front());
    m_rollback.pop_front();
    if (m_rollback.empty()) {
      m_has_rollback.store(false, std::memory_order_release);
    }
    return true;
  }

  /// @brief 取回退值（锁外入口，内部加锁）。
  bool TryPopRollback(T& out) {
    if (!m_has_rollback.load(std::memory_order_acquire)) {
      return false;
    }
    std::unique_lock<core::FutexMutex> lock(m_wait_lock);
    return TryPopRollbackLocked(out);
  }

  /// @brief 把已从环取出、但 select 提交失败的值放回（持 `m_wait_lock`）。
  /// @details 回退队列优先于环：被取出的值原本比环里所有值都旧，放回后
  ///          由下一次接收先取走，维持 FIFO。
  void PushRollbackLocked(T&& value) {
    m_rollback.push_back(std::move(value));
    m_has_rollback.store(true, std::memory_order_release);
  }

  /// @brief 构造「收到值」的 select 就绪结果；值复制失败时置 kInvalid。
  bool SetReadyProbe(SelectProbe* probe, const T& value) {
    probe->ready = true;
    probe->ok = true;
    probe->status = ContextChannelStatus::kReady;
    if (!probe->SetValue(value)) {
      probe->ok = false;
      probe->status = ContextChannelStatus::kInvalid;
      probe->error = detail::ValueOperationError();
      return false;
    }
    return true;
  }

  /// @brief 构造「通道已关闭」的 select 就绪结果。
  static SelectProbe MakeClosedProbe() {
    SelectProbe probe;
    probe.ready = true;
    probe.ok = false;
    probe.status = ContextChannelStatus::kClosed;
    probe.error = ChannelClosedError();
    return probe;
  }

  /// @brief 从回退队列/环取一个值并提交给 select 接收节点（持锁）。
  /// @return true 表示节点所属的 Select 已被选中（值已写进 probe）；
  ///         false 表示当前没有值，或该 Select 已被其他 case 选中。
  bool TryCompleteSelectRecvLocked(RecvNode* node) {
    T value{};
    bool taken = TryPopRollbackLocked(value);
    if (!taken) {
      if constexpr (Cap > 0) {
        taken = TryDequeue(value);
      }
    }
    if (!taken) {
      return false;
    }
    SelectProbe probe;
    if (!SetReadyProbe(&probe, value)) {
      PushRollbackLocked(std::move(value));
      return false;
    }
    if (node->TrySelect(node->select_index, std::move(probe))) {
      return true;
    }
    // 提交失败：值放回，节点由调用方清理（它所属的 Select 已由别的 case 赢）。
    PushRollbackLocked(std::move(value));
    return false;
  }

  /// @brief 从队首发送者取值并提交给当前 select 接收 case（持锁）。
  /// @details 普通发送者：复制其值，TrySelect 成功后才 pop 并发布唤醒；
  ///          select 发送者：用 `TrySelectPair` 原子提交双方，避免一边已赢、
  ///          另一边丢值。队首是同一 Select 的发送 case 时直接返回 false
  ///          （Go 语义：select 不能与自己通信）。
  bool TryTakeFromSenderLocked(
      const std::shared_ptr<detail::SelectWaitState>& state, std::size_t index,
      T& out, detail::FastWakeHint* hint) {
    (void)out;
    for (;;) {
      SendNode* const sender = m_senders.front();
      if (sender == nullptr) {
        return false;
      }
      if (sender->select_state.get() == state.get()) {
        return false;
      }
      if (sender->IsSelect() && sender->select_state->IsSelected()) {
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(sender);
        continue;
      }
      if (!sender->IsSelect()) {
        SelectProbe probe;
        if (!SetReadyProbe(&probe, *sender->value)) {
          return false;
        }
        if (!state->TrySelect(index, std::move(probe))) {
          return false;
        }
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        sender->accepted = true;
        detail::FastPublishNodeLocked(
            sender, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
            hint);
        return true;
      }
      SelectProbe recv_probe;
      if (!SetReadyProbe(&recv_probe, *sender->value)) {
        return false;
      }
      SelectProbe send_probe;
      send_probe.ready = true;
      send_probe.ok = true;
      send_probe.status = ContextChannelStatus::kReady;
      if (detail::SelectWaitState::TrySelectPair(
              state, index, std::move(recv_probe), sender->select_state,
              sender->select_index, std::move(send_probe))) {
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(sender);
        return true;
      }
      if (state->IsSelected()) {
        return false;
      }
      if (sender->select_state->IsSelected()) {
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(sender);
        continue;
      }
      return false;
    }
  }

 public:
  /// @brief 注册 select 接收 case（持 `m_wait_lock`）。
  ///
  /// @param notify [out] 是否登记/摘除了等待节点（Select 在锁外通知观察者）。
  /// @return true 表示注册成功或已在锁内提交；false 表示该 Select 已由其他
  ///         case 选中（调用方不应报错）。
  bool ArmSelectRecvLocked(
      const std::shared_ptr<detail::SelectWaitState>& state, std::size_t index,
      bool* notify) {
    if (notify == nullptr) {
      return false;
    }
    *notify = false;
    if (!state || state->IsSelected()) {
      return false;
    }
    if constexpr (!std::is_copy_constructible<T>::value) {
      // 内建 select 分支要求可复制 T（见 select.hpp 的 SendCase/RecvCase）；
      // 不可复制时 Select 入口已按 unsupported 拒绝，这里保持不注册。
      return false;
    } else {
      // step1: 锁内先探测（回退值优先于环值）。
      T value{};
      bool taken = TryPopRollbackLocked(value);
      if (!taken) {
        if constexpr (Cap > 0) {
          taken = TryDequeue(value);
        }
      }
      if (taken) {
        SelectProbe probe;
        if (!SetReadyProbe(&probe, value)) {
          PushRollbackLocked(std::move(value));
          return false;
        }
        if (state->TrySelect(index, std::move(probe))) {
          return true;
        }
        PushRollbackLocked(std::move(value));
        return false;
      }
      // step2: 从等待中的发送者直接取值（含 select 发送者配对）。
      {
        detail::FastWakeHint hint;
        const bool taken_from_sender =
            TryTakeFromSenderLocked(state, index, value, &hint);
        detail::FastWakeIfNeeded(hint);
        if (taken_from_sender) {
          return true;
        }
      }
      // step3: 已关闭且无值 -> 立刻提交 kClosed。
      if (m_closed.load(std::memory_order_relaxed)) {
        SelectProbe probe = MakeClosedProbe();
        return state->TrySelect(index, std::move(probe));
      }
      // step4: 登记 select 接收节点。
      RecvNode* const node = detail::WaitNodePool<RecvNode>::Acquire();
      node->select_state = state;
      node->select_index = index;
      node->ready = false;
      node->closed = false;
      m_receivers.push_back(node);
      m_waiting_receivers.fetch_add(1, std::memory_order_acq_rel);
      *notify = true;
      // step5: 窗口闭合 —— 登记前可能有生产者刚入环且没看到计数。
      if (TryCompleteSelectRecvLocked(node)) {
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(node);
        return true;
      }
      if (state->IsSelected()) {
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(node);
        return false;
      }
      // step6: 登记期间关闭 -> 提交 kClosed 并摘除节点。
      if (m_closed.load(std::memory_order_relaxed)) {
        SelectProbe probe = MakeClosedProbe();
        const bool selected = state->TrySelect(index, std::move(probe));
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(node);
        return selected;
      }
      return true;
    }
  }

  /// @brief 注册 select 发送 case（持 `m_wait_lock`）。
  ///
  /// 不直接把值塞进 ring：ring 的入队是**不可撤销**的，而 TrySelect 可能
  /// 因另一个 case 先赢而失败。这里先尝试与队首 select 接收者配对
  /// （无环值可绕过的前提下），否则登记发送节点，由接收者在环空时直接
  /// 取走（先 TrySelect 成功、再把值交给接收者）。
  bool ArmSelectSendLocked(
      const std::shared_ptr<detail::SelectWaitState>& state, std::size_t index,
      const T& value, bool* notify) {
    if (notify == nullptr) {
      return false;
    }
    *notify = false;
    if (!state || state->IsSelected()) {
      return false;
    }
    if constexpr (!std::is_copy_constructible<T>::value) {
      return false;
    } else {
      if (m_closed.load(std::memory_order_relaxed)) {
        SelectProbe probe = MakeClosedProbe();
        return state->TrySelect(index, std::move(probe));
      }
      // step1: 环里没有更早的值时，可以与队首 select 接收者直接配对。
      if (m_waiting_receivers.load(std::memory_order_acquire) != 0 &&
          RingEmptyLocked()) {
        for (;;) {
          RecvNode* const receiver = m_receivers.front();
          if (receiver == nullptr) {
            break;
          }
          if (!receiver->IsSelect()) {
            break;  // 普通接收者交给唤醒链（见 step3）
          }
          if (receiver->select_state.get() == state.get()) {
            break;  // 同一 Select 的接收 case：不能配对
          }
          if (receiver->select_state->IsSelected()) {
            m_receivers.pop_front();
            m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<RecvNode>::Release(receiver);
            continue;
          }
          SelectProbe recv_probe;
          if (!SetReadyProbe(&recv_probe, value)) {
            break;
          }
          SelectProbe send_probe;
          send_probe.ready = true;
          send_probe.ok = true;
          send_probe.status = ContextChannelStatus::kReady;
          if (detail::SelectWaitState::TrySelectPair(
                  state, index, std::move(send_probe), receiver->select_state,
                  receiver->select_index, std::move(recv_probe))) {
            m_receivers.pop_front();
            m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<RecvNode>::Release(receiver);
            return true;
          }
          if (state->IsSelected()) {
            return false;
          }
          if (receiver->select_state->IsSelected()) {
            m_receivers.pop_front();
            m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<RecvNode>::Release(receiver);
            continue;
          }
          break;
        }
      }
      // step2: 登记 select 发送节点（值复制进节点，接收者读副本）。
      SendNode* const node = detail::WaitNodePool<SendNode>::Acquire();
      node->select_state = state;
      node->select_index = index;
      node->value.emplace(value);
      node->accepted = false;
      node->closed = false;
      m_senders.push_back(node);
      m_waiting_senders.fetch_add(1, std::memory_order_acq_rel);
      *notify = true;
      // step3: 有接收者在等就推一把：普通接收者被唤醒后会走 HandoffRecv
      //        取本节点的值；select 接收者若因环非空未被配对，会由后续
      //        `WakeOneReceiver` 从环取到更早的值。
      if (m_waiting_receivers.load(std::memory_order_acquire) != 0) {
        detail::FastWakeHint hint;
        WakeOneReceiverLocked(&hint);
        detail::FastWakeIfNeeded(hint);
      }
      return true;
    }
  }

  /// @brief 撤销本 channel 上属于 `state` 的所有 select 节点（持锁）。
  /// @return 是否真的摘除了节点（决定 Select 是否通知观察者）。
  bool DisarmSelectLocked(
      const std::shared_ptr<detail::SelectWaitState>& state) {
    if (!state) {
      return false;
    }
    bool changed = false;
    for (detail::WaitNodeBase* base = m_senders.head(); base != nullptr;) {
      detail::WaitNodeBase* const next = base->next;
      if (base->select_state.get() == state.get()) {
        auto* const node = static_cast<SendNode*>(base);
        m_senders.erase(node);
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(node);
        changed = true;
      }
      base = next;
    }
    for (detail::WaitNodeBase* base = m_receivers.head(); base != nullptr;) {
      detail::WaitNodeBase* const next = base->next;
      if (base->select_state.get() == state.get()) {
        auto* const node = static_cast<RecvNode*>(base);
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(node);
        changed = true;
      }
      base = next;
    }
    return changed;
  }

 private:
  /// @brief 环是否为空（只看 ring 与回退队列；持锁）。
  bool RingEmptyLocked() const {
    if (!m_rollback.empty()) {
      return false;
    }
    if constexpr (Cap > 0) {
      const std::size_t enq = m_enqueue.load(std::memory_order_acquire);
      const std::size_t deq = m_dequeue.load(std::memory_order_acquire);
      return enq == deq;
    }
    return true;
  }

  /// @brief 接收者从队首 select 发送者取值（环空时；持锁）。
  /// @details 先 TrySelect 成功、再把值交给 `out`；失败则摘除失效节点并
  ///          继续看下一个。普通发送者不在这里处理（它自己会重试入环）。
  bool TryHandoffSelectSenderLocked(T& out, detail::FastWakeHint* hint) {
    if constexpr (!std::is_copy_constructible<T>::value) {
      (void)out;
      (void)hint;
      return false;
    } else {
      for (;;) {
        SendNode* const sender = m_senders.front();
        if (sender == nullptr) {
          return false;
        }
        if (!sender->IsSelect()) {
          return false;
        }
        if (sender->select_state->IsSelected()) {
          m_senders.pop_front();
          m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
          detail::WaitNodePool<SendNode>::Release(sender);
          continue;
        }
        T value_copy{*sender->value};
        SelectProbe probe;
        probe.ready = true;
        probe.ok = true;
        probe.status = ContextChannelStatus::kReady;
        if (sender->TrySelect(sender->select_index, std::move(probe))) {
          m_senders.pop_front();
          m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
          detail::WaitNodePool<SendNode>::Release(sender);
          out = std::move(value_copy);
          (void)hint;
          return true;
        }
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(sender);
      }
    }
  }

  // ---- 冷路径：直接交接 / park -------------------------------------------

  /// @brief 发送者把值直接交给一个等待中的接收者（锁内）。
  ///
  /// 队首可能是普通接收节点（原逻辑：写值 + 发布唤醒），也可能是 select
  /// 接收节点（没有自己的 park 线程）：对后者先用副本提交 `TrySelect`，
  /// 成功才摘除节点；失败说明该 Select 已被别的 case 选中，继续看下一个。
  FastStatus HandoffSend(T& value, detail::FastWakeHint* hint) {
    std::unique_lock<core::FutexMutex> lock(m_wait_lock);
    if (m_closed.load(std::memory_order_relaxed)) {
      return FastStatus::kClosed;
    }
    if constexpr (!std::is_copy_constructible<T>::value) {
      // 不可复制 T 无法构造 select 就绪结果；若队首是 select 节点，
      // 不能越过它交付（会打破 FIFO），直接返回让调用方 park。
      RecvNode* const receiver = m_receivers.front();
      if (receiver != nullptr && receiver->IsSelect()) {
        return FastStatus::kWouldBlock;
      }
      if (receiver == nullptr) {
        return FastStatus::kWouldBlock;
      }
      m_receivers.pop_front();
      m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
      receiver->value.emplace(std::move(value));
      receiver->ready = true;
      detail::FastPublishNodeLocked(
          receiver, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
          hint);
      lock.unlock();
      return FastStatus::kOk;
    } else {
      for (;;) {
        RecvNode* const receiver = m_receivers.front();
        if (receiver == nullptr) {
          return FastStatus::kWouldBlock;
        }
        if (!receiver->IsSelect()) {
          m_receivers.pop_front();
          m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
          receiver->value.emplace(std::move(value));
          receiver->ready = true;
          detail::FastPublishNodeLocked(
              receiver, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
              hint);
          lock.unlock();
          return FastStatus::kOk;
        }
        if (receiver->select_state->IsSelected()) {
          m_receivers.pop_front();
          m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
          detail::WaitNodePool<RecvNode>::Release(receiver);
          continue;
        }
        SelectProbe probe;
        if (!SetReadyProbe(&probe, value)) {
          return FastStatus::kWouldBlock;
        }
        if (receiver->TrySelect(receiver->select_index, std::move(probe))) {
          m_receivers.pop_front();
          m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
          detail::WaitNodePool<RecvNode>::Release(receiver);
          lock.unlock();
          return FastStatus::kOk;
        }
        m_receivers.pop_front();
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(receiver);
      }
    }
  }

  /// @brief 接收者从一个等待中的发送者直接取值（锁内）。
  ///
  /// 队首是 select 发送节点时，值只有在 `TrySelect` 成功后才交给 `out`；
  /// 失败（该 Select 已被别的 case 选中）则摘除节点、继续看下一个。
  FastStatus HandoffRecv(T& out, detail::FastWakeHint* hint) {
    std::unique_lock<core::FutexMutex> lock(m_wait_lock);
    for (;;) {
      SendNode* const sender = m_senders.front();
      if (sender == nullptr) {
        return FastStatus::kWouldBlock;
      }
      if (!sender->IsSelect()) {
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        out = std::move(*sender->value);
        sender->value.reset();
        sender->accepted = true;
        detail::FastPublishNodeLocked(
            sender, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
            hint);
        lock.unlock();
        return FastStatus::kOk;
      }
      if (sender->select_state->IsSelected()) {
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(sender);
        continue;
      }
      if constexpr (!std::is_copy_constructible<T>::value) {
        return FastStatus::kWouldBlock;
      } else {
        T value_copy{*sender->value};
        SelectProbe probe;
        probe.ready = true;
        probe.ok = true;
        probe.status = ContextChannelStatus::kReady;
        const bool selected =
            sender->TrySelect(sender->select_index, std::move(probe));
        m_senders.pop_front();
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<SendNode>::Release(sender);
        if (selected) {
          out = std::move(value_copy);
          lock.unlock();
          return FastStatus::kOk;
        }
      }
    }
  }

  /// @brief 唤一个等待中的接收者（ring 里已有值）。
  ///
  /// 对普通接收者只推进唤醒字（不设置 `ready`：它醒来自己从 ring 取）；
  /// 对队首 select 接收者，环里的值已经可交付，直接把值写进 probe 并
  /// `TrySelect`。无值可交付时保留节点，避免丢唤醒。
  void WakeOneReceiver() {
    detail::FastWakeHint hint;
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      WakeOneReceiverLocked(&hint);
    }
    detail::FastWakeIfNeeded(hint);
  }

  /// @brief `WakeOneReceiver` 的持锁版本（arm/Park 的窗口闭合路径使用）。
  void WakeOneReceiverLocked(detail::FastWakeHint* hint) {
    for (;;) {
      RecvNode* const receiver = m_receivers.front();
      if (receiver == nullptr) {
        return;
      }
      if (!receiver->IsSelect()) {
        m_receivers.pop_front();
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::FastPublishNodeLocked(
            receiver, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
            hint);
        return;
      }
      if (receiver->select_state->IsSelected()) {
        m_receivers.pop_front();
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(receiver);
        continue;
      }
      if (TryCompleteSelectRecvLocked(receiver)) {
        m_receivers.pop_front();
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(receiver);
        return;
      }
      if (receiver->select_state->IsSelected()) {
        m_receivers.pop_front();
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        detail::WaitNodePool<RecvNode>::Release(receiver);
        continue;
      }
      // 环空：没有可交付的值，保留队首节点（后续生产者会再次触发）。
      return;
    }
  }

  /// @brief 出队空出一个位置后叫醒一个阻塞发送者（**不搬值**）。
  ///
  /// 数据只走 ring 这一条通道：搬值会把「生产者尚未发布 seq 的在途槽」
  /// 绕过去，消费者因此能提前拿到更新的值（实测表现为 delta == Cap 的
  /// FIFO 违规）。这里只推进唤醒字，发送者醒来自己重新 TryEnqueue。
  ///
  /// select 发送节点没有自己的 park 线程，不能用唤醒字；它由下一次接收
  /// （环空时）直接取走值并 `TrySelect`。因此队首是 select 节点时保留它。
  void WakeOneSender() {
    detail::FastWakeHint hint;
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      for (;;) {
        SendNode* const sender = m_senders.front();
        if (sender == nullptr) {
          return;
        }
        if (!sender->IsSelect()) {
          m_senders.pop_front();
          m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
          detail::FastPublishNodeLocked(
              sender, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
              &hint);
          break;
        }
        if (sender->select_state->IsSelected()) {
          m_senders.pop_front();
          m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
          detail::WaitNodePool<SendNode>::Release(sender);
          continue;
        }
        // 有效的 select 发送者：不搬值、也不越过它（FIFO）。
        break;
      }
    }
    detail::FastWakeIfNeeded(hint);
  }

  /**
   * @brief 登记为发送者并 park。
   *
   * @return `kOk`（值已被取走）、`kClosed`、`kUnsupported`（无法 park），或
   *         `kWouldBlock`（spurious 唤醒，值已写回 `value`，调用方重试）。
   */
  FastStatus ParkAsSender(T& value) {
    SendNode* const node = detail::WaitNodePool<SendNode>::Acquire();
    {
      detail::FastWakeHint hint;
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      if (m_closed.load(std::memory_order_relaxed)) {
        lock.unlock();
        detail::WaitNodePool<SendNode>::Release(node);
        return FastStatus::kClosed;
      }
      // 锁内重试（窗口闭合）：有缓冲时只入环；无缓冲才直交。
      if constexpr (Cap > 0) {
        if (TryEnqueue(value)) {
          lock.unlock();
          detail::WaitNodePool<SendNode>::Release(node);
          if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
            WakeOneReceiver();
          }
          return FastStatus::kOk;
        }
        // 环满但可能有 select 接收者在等：把环里的一个值交付给它，
        // 既避免「有值却无人消费」，也为本次发送腾出位置。
        if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
          WakeOneReceiverLocked(&hint);
          detail::FastWakeIfNeeded(hint);
        }
      } else {
        for (;;) {
          RecvNode* const receiver = m_receivers.front();
          if (receiver == nullptr) {
            break;
          }
          if (!receiver->IsSelect()) {
            m_receivers.pop_front();
            m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
            receiver->value.emplace(std::move(value));
            receiver->ready = true;
            detail::FastPublishNodeLocked(
                receiver,
                static_cast<std::uint32_t>(detail::WaitSignal::kReady),
                &hint);
            lock.unlock();
            detail::FastWakeIfNeeded(hint);
            detail::WaitNodePool<SendNode>::Release(node);
            return FastStatus::kOk;
          }
          if (receiver->select_state->IsSelected()) {
            m_receivers.pop_front();
            m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<RecvNode>::Release(receiver);
            continue;
          }
          if constexpr (!std::is_copy_constructible<T>::value) {
            break;
          } else {
            SelectProbe probe;
            if (!SetReadyProbe(&probe, value)) {
              break;
            }
            if (receiver->TrySelect(receiver->select_index,
                                    std::move(probe))) {
              m_receivers.pop_front();
              m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
              detail::WaitNodePool<RecvNode>::Release(receiver);
              lock.unlock();
              detail::FastWakeIfNeeded(hint);
              detail::WaitNodePool<SendNode>::Release(node);
              return FastStatus::kOk;
            }
            m_receivers.pop_front();
            m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<RecvNode>::Release(receiver);
          }
        }
      }
      if (!detail::CanSpinWait() && !detail::ChannelBindManaged(node)) {
        lock.unlock();
        detail::WaitNodePool<SendNode>::Release(node);
        return FastStatus::kUnsupported;
      }
      node->value.emplace(std::move(value));
      node->accepted = false;
      node->closed = false;
      m_senders.push_back(node);
      m_waiting_senders.fetch_add(1, std::memory_order_relaxed);
      // 窗口闭合：登记后必须再试一次入环。否则「生产者登记 / 消费者搬值」
      // 交错时双方都会错过对方，导致双向 park 死锁。
      if constexpr (Cap > 0) {
        if (TryEnqueue(*node->value)) {
          m_senders.erase(node);
          m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
          lock.unlock();
          detail::WaitNodePool<SendNode>::Release(node);
          if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
            WakeOneReceiver();
          }
          return FastStatus::kOk;
        }
      }
      lock.unlock();
    }
    const bool signaled = detail::FastWaitNode(node);
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      if (node->accepted) {
        lock.unlock();
        detail::WaitNodePool<SendNode>::Release(node);
        return FastStatus::kOk;
      }
      if (node->closed) {
        lock.unlock();
        detail::WaitNodePool<SendNode>::Release(node);
        return FastStatus::kClosed;
      }
      if (node->linked) {
        m_senders.erase(node);
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
      }
      value = std::move(*node->value);
      node->value.reset();
      lock.unlock();
      detail::WaitNodePool<SendNode>::Release(node);
    }
    if (!signaled) {
      return FastStatus::kUnsupported;
    }
    // spurious：值已取回，回外层重试。
    return FastStatus::kWouldBlock;
  }

  /**
   * @brief 登记为接收者并 park。
   *
   * @return `kOk`（`out` 已填）、`kClosed`（`out` 已写零）、`kUnsupported`，
   *         或 `kWouldBlock`（spurious，调用方重试）。
   */
  FastStatus ParkAsReceiver(T& out) {
    RecvNode* const node = detail::WaitNodePool<RecvNode>::Acquire();
    {
      detail::FastWakeHint hint;
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      // 锁内重试：有缓冲时**只出环**（数据只走 ring）。此时节点尚未入队，
      // 成功路径不能动等待计数。select 回退值优先，环空时才看 select 发送者。
      if (TryPopRollbackLocked(out)) {
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        return FastStatus::kOk;
      }
      if constexpr (Cap > 0) {
        if (TryDequeue(out)) {
          lock.unlock();
          detail::WaitNodePool<RecvNode>::Release(node);
          if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
            WakeOneSender();
          }
          return FastStatus::kOk;
        }
        // 环空：select 发送者的值由当前接收者直接取走。
        if (m_senders.front() != nullptr &&
            m_senders.front()->IsSelect()) {
          if (TryHandoffSelectSenderLocked(out, &hint)) {
            lock.unlock();
            detail::FastWakeIfNeeded(hint);
            detail::WaitNodePool<RecvNode>::Release(node);
            return FastStatus::kOk;
          }
        }
      } else {
        for (;;) {
          SendNode* const sender = m_senders.front();
          if (sender == nullptr) {
            break;
          }
          if (!sender->IsSelect()) {
            m_senders.pop_front();
            m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
            out = std::move(*sender->value);
            sender->value.reset();
            sender->accepted = true;
            detail::FastPublishNodeLocked(
                sender,
                static_cast<std::uint32_t>(detail::WaitSignal::kReady),
                &hint);
            lock.unlock();
            detail::FastWakeIfNeeded(hint);
            detail::WaitNodePool<RecvNode>::Release(node);
            return FastStatus::kOk;
          }
          if (sender->select_state->IsSelected()) {
            m_senders.pop_front();
            m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<SendNode>::Release(sender);
            continue;
          }
          if constexpr (!std::is_copy_constructible<T>::value) {
            break;
          } else {
            T value_copy{*sender->value};
            SelectProbe probe;
            probe.ready = true;
            probe.ok = true;
            probe.status = ContextChannelStatus::kReady;
            const bool selected =
                sender->TrySelect(sender->select_index, std::move(probe));
            m_senders.pop_front();
            m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
            detail::WaitNodePool<SendNode>::Release(sender);
            if (selected) {
              out = std::move(value_copy);
              lock.unlock();
              detail::WaitNodePool<RecvNode>::Release(node);
              return FastStatus::kOk;
            }
          }
        }
      }
      if (m_closed.load(std::memory_order_relaxed)) {
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        out = T{};
        return FastStatus::kClosed;
      }
      if (!detail::CanSpinWait() && !detail::ChannelBindManaged(node)) {
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        return FastStatus::kUnsupported;
      }
      node->ready = false;
      node->closed = false;
      m_receivers.push_back(node);
      m_waiting_receivers.fetch_add(1, std::memory_order_relaxed);
      // 窗口闭合：登记后必须再试一次（与 ParkAsSender 对称）。
      if (TryPopRollbackLocked(out)) {
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        return FastStatus::kOk;
      }
      if constexpr (Cap > 0) {
        if (TryDequeue(out)) {
          m_receivers.erase(node);
          m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
          lock.unlock();
          detail::WaitNodePool<RecvNode>::Release(node);
          if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
            WakeOneSender();
          }
          return FastStatus::kOk;
        }
      }
      if (m_senders.front() != nullptr && m_senders.front()->IsSelect()) {
        if (TryHandoffSelectSenderLocked(out, &hint)) {
          m_receivers.erase(node);
          m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
          lock.unlock();
          detail::FastWakeIfNeeded(hint);
          detail::WaitNodePool<RecvNode>::Release(node);
          return FastStatus::kOk;
        }
      }
      lock.unlock();
    }
    const bool signaled = detail::FastWaitNode(node);
    {
      std::unique_lock<core::FutexMutex> lock(m_wait_lock);
      if (node->ready) {
        out = std::move(*node->value);
        node->value.reset();
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        return FastStatus::kOk;
      }
      if (node->closed) {
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        // 关闭时缓冲里可能还有 close 前入队的值：排空后再返回。
        if constexpr (Cap > 0) {
          if (TryDequeue(out)) {
            return FastStatus::kOk;
          }
        }
        out = T{};
        return FastStatus::kClosed;
      }
      if (node->linked) {
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
      }
      lock.unlock();
      detail::WaitNodePool<RecvNode>::Release(node);
    }
    if (!signaled) {
      return FastStatus::kUnsupported;
    }
    return FastStatus::kWouldBlock;
  }

  bool SpinForSpace() const noexcept {
    for (int i = 0; i < kSpinBudget; ++i) {
      if (m_closed.load(std::memory_order_relaxed)) {
        return true;
      }
      if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
        return true;
      }
      if constexpr (Cap > 0) {
        const std::size_t enq = m_enqueue.load(std::memory_order_relaxed);
        const std::size_t deq = m_dequeue.load(std::memory_order_acquire);
        if (enq - deq < Cap) {
          return true;
        }
      }
      detail::FastRelax();
    }
    return false;
  }

  bool SpinForData() const noexcept {
    for (int i = 0; i < kSpinBudget; ++i) {
      if (m_closed.load(std::memory_order_relaxed)) {
        return true;
      }
      if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
        return true;
      }
      if constexpr (Cap > 0) {
        const std::size_t deq = m_dequeue.load(std::memory_order_relaxed);
        const std::size_t enq = m_enqueue.load(std::memory_order_acquire);
        if (deq != enq) {
          return true;
        }
      }
      detail::FastRelax();
    }
    return false;
  }

  /// @brief 阻塞前自旋预算：有缓冲时 ring 吸收抖动，值得多自旋一会儿再进 futex。
  /// @note **无缓冲（cap0）取 0**：rendezvous 的交接窗口由 ParkAsSender /
  ///       ParkAsReceiver 的「锁内互查 + FastWaitNode 预自旋」闭合，入口处
  ///       再自旋 64 次只是推迟入队。实测 1P1C 绑定同核 SMT 兄弟时，64 次
  ///       PAUSE 把等待方拖到自旋末尾才入队（每消息约 0.8µs），而自旋 0 后
  ///       交接方一到达就能在锁内重试或 2 次预自旋内命中（1.07µs → 0.21µs）。
  static constexpr int kSpinBudget = Cap == 0 ? 0 : 2048;

  // 生产者独占写：入队位置（单独一条 cacheline）。
  alignas(64) std::atomic<std::size_t> m_enqueue{0};
  // 消费者独占写：出队位置（单独一条 cacheline）。
  alignas(64) std::atomic<std::size_t> m_dequeue{0};
  // 关闭标记（读多写少，独立 cacheline）。
  alignas(64) std::atomic<bool> m_closed{false};
  // 等待队列互斥量（冷路径）。
  alignas(64) mutable core::FutexMutex m_wait_lock;
  // 阻塞中的发送者/接收者计数（锁内维护；热路径 relaxed 读）。
  std::atomic<std::uint32_t> m_waiting_senders{0};
  std::atomic<std::uint32_t> m_waiting_receivers{0};
  // select 回退队列：从环里取出值后若 TrySelect 失败（另一个 case 先赢），
  // 值必须放回，否则用户丢数据。回退值比环里所有值都旧，因此接收入口优先
  // 取它；`m_has_rollback` 是热路径上的无锁提示（几乎总是 false）。
  std::deque<T> m_rollback;
  std::atomic<bool> m_has_rollback{false};
  // 等待队列（裸指针；节点由等待者线程持有）。
  detail::WaitQueue<SendNode> m_senders;
  detail::WaitQueue<RecvNode> m_receivers;

  // 编译期定长 ring。
  alignas(64) std::array<Slot, Cap> m_buf;
};

// ===========================================================================
// FastChannelLock：单锁 MPMC 对照实现
// ===========================================================================

/**
 * @brief 精简单锁 MPMC（Go `chansend`/`chanrecv` 快路径的最小化版本）。
 *
 * 只保留「lock → 判满/判空 → 入缓冲/出缓冲 → unlock」四步，用于和
 * `Channel`（Vyukov ring）做同场对照，量化「去掉同一地址 RMW 争用」
 * 带来的收益。语义与 `Channel` 完全一致。
 *
 * 刻意**不声明为 final**：`Channel<T, 1>` 的单槽特化直接继承本类
 * （1 槽容量下 Vyukov ring 的 seq 协议退化，见文件末尾特化注释）。
 */
template <typename T, std::size_t Cap>
class FastChannelLock {
 public:
  static_assert(std::is_nothrow_move_constructible<T>::value, "");
  static_assert(std::is_nothrow_move_assignable<T>::value, "");
  static_assert(std::is_nothrow_default_constructible<T>::value, "");
  static_assert(std::is_nothrow_destructible<T>::value, "");

  static constexpr std::size_t kCapacity = Cap;

  FastChannelLock() = default;
  // 析构 = Close() + 回收环内元素；`Channel<T, 1>` 特化也走这条路径。
  ~FastChannelLock() noexcept {
    Close();
    DestroyBuffered();
  }
  FastChannelLock(const FastChannelLock&) = delete;
  FastChannelLock& operator=(const FastChannelLock&) = delete;

  /// @brief 返回环形缓冲容量（编译期常量）。
  static constexpr std::size_t Capacity() noexcept { return Cap; }

  /// @brief 尝试 Send；失败返回 false。
  FastStatus TrySend(T value) {
    detail::FastWakeHint hint;
    FastStatus status;
    {
      std::lock_guard<detail::ChannelSpinLock> lock(m_lock);
      status = PushLocked(value, &hint);
    }
    detail::FastWakeIfNeeded(hint);
    return status;
  }

  /// @brief 尝试 Recv；失败返回 false。
  FastStatus TryRecv(T& out) {
    detail::FastWakeHint hint;
    FastStatus status;
    {
      std::lock_guard<detail::ChannelSpinLock> lock(m_lock);
      status = PopLocked(out, &hint);
    }
    detail::FastWakeIfNeeded(hint);
    return status;
  }

  /// @brief 发送数据。
  FastStatus Send(T value) {
    for (;;) {
      if (m_closed.load(std::memory_order_acquire)) {
        return FastStatus::kClosed;
      }
      detail::FastWakeHint hint;
      FastStatus status = FastStatus::kWouldBlock;
      {
        std::lock_guard<detail::ChannelSpinLock> lock(m_lock);
        status = PushLocked(value, &hint);
      }
      detail::FastWakeIfNeeded(hint);
      if (status != FastStatus::kWouldBlock) {
        return status;
      }
      // 一次判定覆盖「自旋」与「登记」两个分支：两者之间只做
      // WaitNode 池获取与一次 PushLocked 重试，都不 park，线程归属不变。
      const bool native_caller = detail::CanSpinWait();
      if (native_caller && SpinForSpace()) {
        continue;
      }
      SendNode* const node = detail::WaitNodePool<SendNode>::Acquire();
      {
        detail::FastWakeHint hint2;
        std::unique_lock<detail::ChannelSpinLock> lock(m_lock);
        const FastStatus retry = PushLocked(value, &hint2);
        if (retry != FastStatus::kWouldBlock) {
          lock.unlock();
          detail::FastWakeIfNeeded(hint2);
          detail::WaitNodePool<SendNode>::Release(node);
          return retry;
        }
        if (m_closed.load(std::memory_order_relaxed)) {
          lock.unlock();
          detail::WaitNodePool<SendNode>::Release(node);
          return FastStatus::kClosed;
        }
        if (!native_caller && !detail::ChannelBindManaged(node)) {
          lock.unlock();
          detail::WaitNodePool<SendNode>::Release(node);
          return FastStatus::kUnsupported;
        }
        node->value.emplace(std::move(value));
        m_senders.push_back(node);
        m_waiting_senders.fetch_add(1, std::memory_order_relaxed);
        lock.unlock();
      }
      const bool signaled = detail::FastWaitNode(node);
      std::unique_lock<detail::ChannelSpinLock> lock(m_lock);
      if (node->accepted) {
        lock.unlock();
        detail::WaitNodePool<SendNode>::Release(node);
        return FastStatus::kOk;
      }
      if (node->closed) {
        lock.unlock();
        detail::WaitNodePool<SendNode>::Release(node);
        return FastStatus::kClosed;
      }
      if (node->linked) {
        m_senders.erase(node);
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
      }
      value = std::move(*node->value);
      node->value.reset();
      lock.unlock();
      detail::WaitNodePool<SendNode>::Release(node);
      if (!signaled) {
        return FastStatus::kUnsupported;
      }
    }
  }

  /// @brief 接收数据。
  FastStatus Recv(T& out) {
    for (;;) {
      if (m_closed.load(std::memory_order_acquire) && !HasData()) {
        out = T{};
        return FastStatus::kClosed;
      }
      detail::FastWakeHint hint;
      FastStatus status = FastStatus::kWouldBlock;
      {
        std::lock_guard<detail::ChannelSpinLock> lock(m_lock);
        status = PopLocked(out, &hint);
      }
      detail::FastWakeIfNeeded(hint);
      if (status != FastStatus::kWouldBlock) {
        return status;
      }
      // 同 Send：自旋与登记之间不 park，一次判定即可。
      const bool native_caller = detail::CanSpinWait();
      if (native_caller && SpinForData()) {
        continue;
      }
      RecvNode* const node = detail::WaitNodePool<RecvNode>::Acquire();
      {
        detail::FastWakeHint hint2;
        std::unique_lock<detail::ChannelSpinLock> lock(m_lock);
        const FastStatus retry = PopLocked(out, &hint2);
        if (retry != FastStatus::kWouldBlock) {
          lock.unlock();
          detail::FastWakeIfNeeded(hint2);
          detail::WaitNodePool<RecvNode>::Release(node);
          return retry;
        }
        if (m_closed.load(std::memory_order_relaxed)) {
          out = T{};
          lock.unlock();
          detail::WaitNodePool<RecvNode>::Release(node);
          return FastStatus::kClosed;
        }
        if (!native_caller && !detail::ChannelBindManaged(node)) {
          lock.unlock();
          detail::WaitNodePool<RecvNode>::Release(node);
          return FastStatus::kUnsupported;
        }
        m_receivers.push_back(node);
        m_waiting_receivers.fetch_add(1, std::memory_order_relaxed);
        lock.unlock();
      }
      const bool signaled = detail::FastWaitNode(node);
      std::unique_lock<detail::ChannelSpinLock> lock(m_lock);
      if (node->ready) {
        out = std::move(*node->value);
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        return FastStatus::kOk;
      }
      if (node->closed) {
        out = T{};
        lock.unlock();
        detail::WaitNodePool<RecvNode>::Release(node);
        return FastStatus::kClosed;
      }
      if (node->linked) {
        m_receivers.erase(node);
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
      }
      lock.unlock();
      detail::WaitNodePool<RecvNode>::Release(node);
      if (!signaled) {
        return FastStatus::kUnsupported;
      }
    }
  }

  /// @brief 关闭连接/资源。
  void Close() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    std::lock_guard<detail::ChannelSpinLock> lock(m_lock);
    while (SendNode* const sender = m_senders.pop_front()) {
      sender->closed = true;
      detail::FastPublishNodeLocked(
          sender, static_cast<std::uint32_t>(detail::WaitSignal::kClosed),
          nullptr);
      if (!sender->managed &&
          sender->parked.load(std::memory_order_relaxed) != 0) {
        detail::ChannelFutexWake(&sender->seq);
      }
    }
    while (RecvNode* const receiver = m_receivers.pop_front()) {
      receiver->closed = true;
      detail::FastPublishNodeLocked(
          receiver, static_cast<std::uint32_t>(detail::WaitSignal::kClosed),
          nullptr);
      if (!receiver->managed &&
          receiver->parked.load(std::memory_order_relaxed) != 0) {
        detail::ChannelFutexWake(&receiver->seq);
      }
    }
    m_waiting_senders.store(0, std::memory_order_relaxed);
    m_waiting_receivers.store(0, std::memory_order_relaxed);
  }

  /// @brief 判断 Closed 是否成立。
  bool IsClosed() const noexcept {
    return m_closed.load(std::memory_order_acquire);
  }

  /// @brief 返回当前队列元素数（加锁读取）。
  std::size_t Len() {
    std::lock_guard<detail::ChannelSpinLock> lock(m_lock);
    return m_count;
  }

 private:
  using SendNode = detail::FastSendNode<T>;
  using RecvNode = detail::FastRecvNode<T>;

  static constexpr int kSpinBudget = 128;

  static constexpr std::size_t Index(std::size_t pos) noexcept {
    if constexpr (Cap > 0 && (Cap & (Cap - 1)) == 0) {
      return pos & (Cap - 1);
    } else if constexpr (Cap > 0) {
      return pos % Cap;
    } else {
      return 0;
    }
  }

  /**
   * @brief 析构时回收 `[head, head + count)` 内的已构造元素。
   *
   * 单锁版用单调计数器定位：`tail - head == count`，所以有效槽是
   * `Index(head + i)`（i < count）。`Close()` 保持「不清缓冲」语义，
   * 回收只在析构时发生。
   */
  void DestroyBuffered() noexcept {
    if constexpr (Cap > 0) {
      for (std::size_t i = 0; i < m_count; ++i) {
        m_slots[Index(m_head + i)].Destroy();
      }
      m_count = 0;
      m_tail = m_head;
    }
  }

  bool HasData() const noexcept {
    if constexpr (Cap == 0) {
      return false;
    } else {
      return m_count != 0;
    }
  }

  FastStatus PushLocked(T& value, detail::FastWakeHint* hint) {
    if (m_closed.load(std::memory_order_relaxed)) {
      return FastStatus::kClosed;
    }
    if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
      RecvNode* const receiver = m_receivers.pop_front();
      if (receiver != nullptr) {
        m_waiting_receivers.fetch_sub(1, std::memory_order_relaxed);
        receiver->value.emplace(std::move(value));
        receiver->ready = true;
        detail::FastPublishNodeLocked(
            receiver, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
            hint);
        return FastStatus::kOk;
      }
    }
    if constexpr (Cap > 0) {
      if (m_count < Cap) {
        m_slots[Index(m_tail)].Construct(std::move(value));
        ++m_tail;
        ++m_count;
        return FastStatus::kOk;
      }
    }
    return FastStatus::kWouldBlock;
  }

  FastStatus PopLocked(T& out, detail::FastWakeHint* hint) {
    if constexpr (Cap > 0) {
      if (m_count != 0) {
        out = std::move(*m_slots[Index(m_head)].Ptr());
        m_slots[Index(m_head)].Destroy();
        ++m_head;
        --m_count;
        RefillLocked(hint);
        return FastStatus::kOk;
      }
    }
    if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
      SendNode* const sender = m_senders.pop_front();
      if (sender != nullptr) {
        m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
        out = std::move(*sender->value);
        sender->value.reset();
        sender->accepted = true;
        detail::FastPublishNodeLocked(
            sender, static_cast<std::uint32_t>(detail::WaitSignal::kReady),
            hint);
        return FastStatus::kOk;
      }
    }
    if (m_closed.load(std::memory_order_relaxed)) {
      out = T{};
      return FastStatus::kClosed;
    }
    return FastStatus::kWouldBlock;
  }

  void RefillLocked(detail::FastWakeHint* hint) noexcept {
    if constexpr (Cap > 0) {
      if (m_waiting_senders.load(std::memory_order_relaxed) == 0) {
        return;
      }
      SendNode* const sender = m_senders.pop_front();
      if (sender == nullptr) {
        return;
      }
      m_waiting_senders.fetch_sub(1, std::memory_order_relaxed);
      m_slots[Index(m_tail)].Construct(std::move(*sender->value));
      sender->value.reset();
      ++m_tail;
      ++m_count;
      sender->accepted = true;
      detail::FastPublishNodeLocked(
          sender, static_cast<std::uint32_t>(detail::WaitSignal::kReady), hint);
    }
  }

  bool SpinForSpace() const noexcept {
    for (int i = 0; i < kSpinBudget; ++i) {
      if (m_closed.load(std::memory_order_relaxed)) {
        return true;
      }
      if (m_waiting_receivers.load(std::memory_order_relaxed) != 0) {
        return true;
      }
      if constexpr (Cap > 0) {
        if (m_count < Cap) {
          return true;
        }
      }
      detail::FastRelax();
    }
    return false;
  }

  bool SpinForData() const noexcept {
    for (int i = 0; i < kSpinBudget; ++i) {
      if (m_closed.load(std::memory_order_relaxed)) {
        return true;
      }
      if (m_waiting_senders.load(std::memory_order_relaxed) != 0) {
        return true;
      }
      if (HasData()) {
        return true;
      }
      detail::FastRelax();
    }
    return false;
  }

  alignas(64) mutable detail::ChannelSpinLock m_lock;
  std::size_t m_head{0};
  std::size_t m_tail{0};
  std::size_t m_count{0};
  std::atomic<bool> m_closed{false};
  std::atomic<std::uint32_t> m_waiting_senders{0};
  std::atomic<std::uint32_t> m_waiting_receivers{0};
  detail::WaitQueue<SendNode> m_senders;
  detail::WaitQueue<RecvNode> m_receivers;
  alignas(64) std::array<detail::FastSlot<T>, Cap> m_slots;
};

// ===========================================================================
// Channel<T, 1>：单槽特化（Vyukov ring 在 Cap == 1 时协议退化）
// ===========================================================================

/**
 * @brief `Channel<T, 1>` 特化：单槽容量退化为单锁实现。
 *
 * ## 为什么必须特化（而不是继续用 Vyukov ring）
 *
 * 主模板用「每槽 seq 序号」区分可写/可读：生产者写完后把 seq 置为
 * `pos + 1`，消费者读完后再置为 `pos + Cap`。容量为 1 时
 * `pos + Cap == pos + 1`，两个状态退化成同一个值：
 *
 * - 消费者刚 CAS 推进 `dequeue_pos`、还没读走值时，槽 seq 仍是 `pos + 1`；
 *   生产者下一轮的 `pos' = pos + 1` 看到 `seq == pos'`，判定「可写」，直接
 *   覆盖消费者尚未取走的值（数据竞争 + 丢值）；
 * - 生产者因此永远看不到「满」（`seq < pos` 不会出现），可以无限入队把
 *   seq 推到很远。消费者随后在 `TryDequeue` 的 `diff > 0` 分支里不断把
 *   `pos` 重置回原地，形成**活锁**。实测：producer 连续 TrySend 2000 个
 *   后 `dequeue_pos == 0`、`slot.seq == 2000`，consumer 在
 *   `FastChannel::Recv -> TryDequeue` 永久自旋，`Close()` 也无法把它唤醒
 *   （它根本没走到 park / closed 检查）。
 *
 * Vyukov 队列的协议要求 `Cap >= 2`：生产者绕回同一槽之前，消费者至少有
 * 一步余量发布新 seq。1 槽容量不硬套无锁 ring，直接复用单锁版
 * `FastChannelLock<T, 1>`：锁内「直交 / 入槽 / 出槽」是全序的，不存在 seq
 * 歧义；Close 的唤醒与关闭后排空语义也与主模板一致（先取缓冲，再返回
 * `kClosed`）。
 *
 * ## 语义与主模板的一致性
 *
 * - `TrySend` 满时 `kWouldBlock`、关闭后 `kClosed`；
 * - `Recv` 空时 park，关闭后在排空缓冲的前提下返回 `kClosed`；
 * - `Close` 幂等并唤醒全部等待者（`FastChannelLock::Close` 逐个
 *   `pop_front` + 发布 `kClosed` + futex/scheduler 唤醒）；
 * - `Len()` / `Capacity()` / `IsClosed()` 与主模板同名同义。
 */
template <typename T>
class Channel<T, 1> final : public FastChannelLock<T, 1>,
                            public ChannelBase<Channel<T, 1>, T> {
 public:
  using Base = FastChannelLock<T, 1>;

  static constexpr std::size_t kCapacity = 1;

  Channel() = default;
  ~Channel() noexcept { this->Close(); }

  Channel(const Channel&) = delete;
  Channel& operator=(const Channel&) = delete;

  /// @brief 返回固定容量 1。
  static constexpr std::size_t Capacity() noexcept { return 1; }

  /// @brief 返回当前队列元素数。
  std::size_t Len() const noexcept {
    return const_cast<Base*>(static_cast<const Base*>(this))->Len();
  }
};

/**
 * @brief 兼容旧名：`FastChannel<T, Cap>` 等价于 `Channel<T, Cap>`。
 *
 * 保留旧名供既有调用点平滑迁移；新代码应直接使用 `Channel`。
 */
template <typename T, std::size_t Cap = 0>
using FastChannel = Channel<T, Cap>;

// ===========================================================================
// Select 支持：`Channel<T, Cap>` 的 RecvCase / SendCase 重载
// ===========================================================================
//
// 与 `select.hpp` 里 `ContextChannel` 的版本**同名同语义**，`SelectCase` 仍是
// 同一个类型、同一套 `Select` 主循环；这里只是多一个通道实现的实例化。
// 之所以放在本文件而不是 select.hpp：`FastStatus` 与 `Channel` 的完整定义
// 都在这里，select.hpp 只前置声明 ContextChannel，不能反过来包含本文件
// （否则形成头文件循环）。

/**
 * @brief 构造 `Channel<T, Cap>` 上的 select 接收分支。
 *
 * ## 与 ContextChannel 版本的一致性
 * - `probe`：用 `TryRecv` 真正完成一次接收（有值优先），kWouldBlock 表示
 *   本轮未就绪；kClosed 映射为 `kClosed`；
 * - `arm_locked` / `disarm_locked`：在 `Select` 的锁集内登记/摘除 select
 *   等待节点，cap0（rendezvous）与 capN（环形缓冲）都走同一条路径；
 * - `unsupported`：不可复制 `T` 与 ContextChannel 一样显式拒绝。
 *
 * @param channel [in] 目标通道；可为空（对齐 Go 的 nil channel，立即 kNil）。
 * @return 统一 `SelectCase`；可直接传给 `Select(...)`。
 */
template <typename T, std::size_t Cap>
SelectCase RecvCase(const std::shared_ptr<Channel<T, Cap>>& channel) {
  SelectCase result;
  result.probe = [channel] {
    if (!channel) {
      SelectProbe probe;
      probe.ready = true;
      probe.status = ContextChannelStatus::kNil;
      probe.error = ChannelNilError();
      return probe;
    }
    T value{};
    const FastStatus status = channel->TryRecv(value);
    if (status == FastStatus::kWouldBlock) {
      return SelectProbe{};
    }
    SelectProbe probe;
    probe.ready = true;
    if (status == FastStatus::kOk) {
      probe.ok = true;
      probe.status = ContextChannelStatus::kReady;
      if (!probe.SetValue(std::move(value))) {
        probe.ok = false;
        probe.status = ContextChannelStatus::kInvalid;
        probe.error = detail::ValueOperationError();
      }
    } else if (status == FastStatus::kClosed) {
      probe.ok = false;
      probe.status = ContextChannelStatus::kClosed;
      probe.error = ChannelClosedError();
    } else {
      probe.ok = false;
      probe.status = ContextChannelStatus::kNoScheduler;
      probe.error = ChannelNoSchedulerError();
    }
    return probe;
  };
  result.arm = [channel](const std::shared_ptr<detail::SelectWaitState>& state,
                         std::size_t index) {
    if (channel) {
      channel->ArmSelectRecv(state, index);
    }
  };
  result.disarm = [channel](
      const std::shared_ptr<detail::SelectWaitState>& state) {
    if (channel) {
      channel->DisarmSelect(state);
    }
  };
  result.arm_checked = [channel](
      const std::shared_ptr<detail::SelectWaitState>& state,
      std::size_t index) {
    return !channel || channel->ArmSelectRecv(state, index);
  };
  result.unsupported = !std::is_copy_constructible<T>::value;
  result.lock_entry = detail::SelectLockEntry{
      channel ? channel->SelectLockKey() : nullptr,
      [](const void* key) noexcept {
        static_cast<const Channel<T, Cap>*>(key)->SelectLock();
      },
      [](const void* key) noexcept {
        static_cast<const Channel<T, Cap>*>(key)->SelectUnlock();
      }};
  result.arm_locked =
      [channel](const std::shared_ptr<detail::SelectWaitState>& state,
                std::size_t index, bool* notify) {
        if (!channel) {
          return false;
        }
        return channel->ArmSelectRecvLocked(state, index, notify);
      };
  result.disarm_locked =
      [channel](const std::shared_ptr<detail::SelectWaitState>& state) {
        return channel ? channel->DisarmSelectLocked(state) : false;
      };
  result.notify_change = [channel] {
    if (channel) {
      channel->NotifySelectChange();
    }
  };
  return result;
}

/**
 * @brief 构造 `Channel<T, Cap>` 上的 select 发送分支。
 *
 * @details 语义与 `RecvCase` 对称：probe 用 `TrySend` 真正完成一次发送；
 *          arm_locked 在锁集内登记 select 发送节点（接收者在环空时直接
 *          取走并 `TrySelect`）；kClosed 映射为 `kClosed`。
 * @param channel [in] 目标通道；可为空（立即 kNil）。
 * @param value [in] 待发送值；要求可复制（与 ContextChannel 的 SendCase 一致）。
 * @return 统一 `SelectCase`；可直接传给 `Select(...)`。
 */
template <typename T, std::size_t Cap>
SelectCase SendCase(const std::shared_ptr<Channel<T, Cap>>& channel, T value) {
  auto shared_value = std::make_shared<T>(std::move(value));
  SelectCase result;
  result.probe = [channel, shared_value] {
    if (!channel) {
      SelectProbe probe;
      probe.ready = true;
      probe.status = ContextChannelStatus::kNil;
      probe.error = ChannelNilError();
      return probe;
    }
    if constexpr (!std::is_copy_constructible<T>::value) {
      SelectProbe probe;
      probe.ready = true;
      probe.status = ContextChannelStatus::kInvalid;
      probe.error = detail::ValueOperationError();
      return probe;
    } else {
      const FastStatus status = channel->TrySend(*shared_value);
      if (status == FastStatus::kWouldBlock) {
        return SelectProbe{};
      }
      SelectProbe probe;
      probe.ready = true;
      if (status == FastStatus::kOk) {
        probe.ok = true;
        probe.status = ContextChannelStatus::kReady;
      } else if (status == FastStatus::kClosed) {
        probe.ok = false;
        probe.status = ContextChannelStatus::kClosed;
        probe.error = ChannelClosedError();
      } else {
        probe.ok = false;
        probe.status = ContextChannelStatus::kNoScheduler;
        probe.error = ChannelNoSchedulerError();
      }
      return probe;
    }
  };
  result.arm = [channel, shared_value](
                   const std::shared_ptr<detail::SelectWaitState>& state,
                   std::size_t index) {
    if constexpr (std::is_copy_constructible<T>::value) {
      if (channel) {
        channel->ArmSelectSend(state, index, *shared_value);
      }
    }
  };
  result.disarm = [channel](
      const std::shared_ptr<detail::SelectWaitState>& state) {
    if (channel) {
      channel->DisarmSelect(state);
    }
  };
  result.arm_checked = [channel, shared_value](
      const std::shared_ptr<detail::SelectWaitState>& state,
      std::size_t index) {
    if constexpr (std::is_copy_constructible<T>::value) {
      return !channel || channel->ArmSelectSend(state, index, *shared_value);
    }
    return true;
  };
  result.unsupported = !std::is_copy_constructible<T>::value;
  result.lock_entry = detail::SelectLockEntry{
      channel ? channel->SelectLockKey() : nullptr,
      [](const void* key) noexcept {
        static_cast<const Channel<T, Cap>*>(key)->SelectLock();
      },
      [](const void* key) noexcept {
        static_cast<const Channel<T, Cap>*>(key)->SelectUnlock();
      }};
  result.arm_locked =
      [channel, shared_value](const std::shared_ptr<detail::SelectWaitState>& state,
                              std::size_t index, bool* notify) {
        if constexpr (std::is_copy_constructible<T>::value) {
          if (!channel) {
            return false;
          }
          return channel->ArmSelectSendLocked(state, index, *shared_value,
                                              notify);
        }
        return true;
      };
  result.disarm_locked =
      [channel](const std::shared_ptr<detail::SelectWaitState>& state) {
        return channel ? channel->DisarmSelectLocked(state) : false;
      };
  result.notify_change = [channel] {
    if (channel) {
      channel->NotifySelectChange();
    }
  };
  return result;
}

}  // namespace go2cpp
