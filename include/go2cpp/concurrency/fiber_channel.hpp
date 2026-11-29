/**
 * @file go2cpp/concurrency/fiber_channel.hpp
 * @brief 同 Scheduler 线程专用的零锁零原子数据面通道 `FiberChannel<T, Cap>`。
 *
 * ## 定位
 *
 * `Channel<T, Cap>`（`channel_data_plane.hpp`）要同时服务 Fiber 与原生线程，因此
 * 数据面需要原子序号、futex 与等待锁。`FiberChannel<T, Cap>` 把使用范围收窄
 * 到**同一个 Scheduler 的同一个 worker 线程**：在该线程内所有收发天然顺序
 * 一致，于是环缓冲只需要普通 `std::size_t` 头尾、等待队列只需要普通链表，
 * 不需要任何原子、互斥量或 futex。
 *
 * ## 契约
 *
 * - **构造与使用必须在同一线程**：构造时记录 `Scheduler::current_scheduler()`
 *   与线程 id；若构造发生在受管 Fiber 之外（如 `main`），首次收发/Select
 *   操作时绑定，此后跨线程或跨 Scheduler 调用**直接打印诊断并 `std::abort()`**，
 *   不静默降级、不返回错误码；
 * - **阻塞收发依赖 `Scheduler::park_wait`**：不在受管 G 中（无 Scheduler 或
 *   手工 Fiber）时 `Send`/`Recv` 返回 `FastStatus::kUnsupported`，不忙等；
 * - **cap0**：无缓冲 rendezvous。发送者登记后 park，接收者直接交接并
 *   `Wake` 发送者；反之亦然；
 * - **capN**：环缓冲快路径 + 满/空时 park；FIFO 由环的 head/tail 保证；
 * - **Close**：幂等；先排空缓冲再让接收者看到 `kClosed`；唤醒全部等待者，
 *   select 等待节点提交 `kClosed` probe。
 *
 * ## Select 复用
 *
 * 本文件**不新增任何 Select API**：`SelectCase` / `SelectResult` /
 * `SelectProbe` / `detail::SelectWaitState` 全部来自 `select.hpp`，`Select`
 * 主循环也是同一份实现。这里只提供与 `Channel` 同名的
 * `TrySelect`/`ArmSelectRecv`/`ArmSelectSend`/`DisarmSelect` 及
 * `ArmSelectRecvLocked`/`ArmSelectSendLocked`/`DisarmSelectLocked` 协议方法，
 * 并在文件末尾追加 `RecvCase`/`SendCase` 的 `shared_ptr<FiberChannel<T, Cap>>`
 * 重载（与 `channel_data_plane.hpp` 中的版本同名同语义）。
 *
 * ## 与 `Channel` 的差异（有意的）
 *
 * - 没有 `FastSpscChannel` 那样的跨线程 SPSC 变体：跨线程直接拒绝；
 * - `IsClosed`/`Len` 是普通读取（调用方须与收发同线程）；
 * - Select 的等待节点没有自己的 park 线程，由对端在同一线程内直接
 *   `TrySelect` 交接；`Select` 主循环的 `Wait` 语义保持不变（受管 Fiber 内
 *   若没有就绪分支，`Select` 依既有约定返回 `kNoScheduler`，不会阻塞调度器）。
 *
 * ## 零虚函数
 *
 * 继承 `ChannelBase<FiberChannel<T, Cap>, T>` 满足 `is_channel_like<C, T>`；
 * 基类为空类型（EBO），本类没有虚函数、没有原子成员。
 */

#pragma once

#include "go2cpp/concurrency/channel_base.hpp"
#include "go2cpp/concurrency/channel_data_plane.hpp"
#include "go2cpp/concurrency/scheduler/scheduler.hpp"
#include "go2cpp/concurrency/select.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>

// 热路径校验开关。
// - release（默认）：关闭；`Send`/`Recv`/`TrySend`/`TryRecv`/Select 协议路径
//   没有任何断言、线程/Scheduler 比对、原子或锁，绑定只在构造时记录一次；
// - `GO2CPP_DEBUG` 或显式 `-DGO2CPP_FIBER_CHANNEL_CHECK=1`：开启逐次校验，
//   跨线程/跨 Scheduler 误用直接诊断 + abort（测试 target 用它覆盖误用路径）。
#if defined(GO2CPP_DEBUG) && GO2CPP_DEBUG
#ifndef GO2CPP_FIBER_CHANNEL_CHECK
#define GO2CPP_FIBER_CHANNEL_CHECK 1
#endif
#endif
#ifndef GO2CPP_FIBER_CHANNEL_CHECK
#define GO2CPP_FIBER_CHANNEL_CHECK 0
#endif

namespace go2cpp {
namespace detail {

/**
 * @brief 单槽就地存储：不要求 `T` 默认构造，`Cap == 0` 时数组大小为 0。
 *
 * @tparam T 元素类型；析构由通道显式调用（`Destroy()`），生命周期与
 *         `std::optional` 等价但不引入第二份对齐/标志逻辑。
 */
template <typename T>
class FiberChannelSlot final {
 public:
  FiberChannelSlot() noexcept = default;
  ~FiberChannelSlot() noexcept = default;
  FiberChannelSlot(const FiberChannelSlot&) = delete;
  FiberChannelSlot& operator=(const FiberChannelSlot&) = delete;

  /// @brief 就地构造元素；调用方保证该槽当前没有存活元素。
  template <typename U>
  void Construct(U&& value) {
    ::new (static_cast<void*>(m_storage)) T(std::forward<U>(value));
  }

  /// @brief 析构槽内元素；调用方保证该槽有存活元素。
  void Destroy() noexcept { Ptr()->~T(); }

  /// @brief 返回元素指针；仅在元素存活时有效。
  T* Ptr() noexcept { return std::launder(reinterpret_cast<T*>(m_storage)); }
  /// @brief 返回元素的 const 指针；仅在元素存活时有效。
  const T* Ptr() const noexcept {
    return std::launder(reinterpret_cast<const T*>(m_storage));
  }

 private:
  alignas(T) unsigned char m_storage[sizeof(T)];
};

/** @brief 等待者种类：普通收发节点与 Select 收发节点共用同一条侵入式链表。 */
enum class FiberWaiterKind : std::uint8_t {
  kSend = 0,        ///< 普通阻塞发送者（有自己的 park 线程）。
  kRecv = 1,        ///< 普通阻塞接收者（有自己的 park 线程）。
  kSelectSend = 2,  ///< Select 发送节点（没有 park 线程，由对端 `TrySelect`）。
  kSelectRecv = 3,  ///< Select 接收节点（没有 park 线程，由对端 `TrySelect`）。
};

/**
 * @brief 等待者上下文（同线程，因此不需要任何原子字段）。
 *
 * @tparam T 元素类型。
 *
 * 普通收发：**栈上对象**，链表节点直接复用 `Task::wait_node()`，因此
 * 阻塞路径**零分配**；Select：池化对象，链表节点用本对象的
 * `node_storage`（deque 地址稳定）。`node->user` 指回本对象，服务方由此
 * 取得 out/值/select 状态；摘链时清空。
 */
template <typename T>
class FiberWaiter final {
 public:
  TaskWaitNode* node{nullptr};      ///< 链表节点（Task 内嵌或 node_storage）。
  TaskWaitNode node_storage;        ///< Select 节点专用（池内稳定地址）。
  FiberWaiter* free_next{nullptr};  ///< Select 节点池的空闲链。
  FiberWaiterKind kind{FiberWaiterKind::kSend};  ///< 节点种类。
  bool linked{false};  ///< 当前是否挂在 sender/receiver 链表上。
  bool ready{false};   ///< 普通节点：对端已完成交接（接收者 out 已写/发送者值已入环）。
  bool closed{false};  ///< 通道已关闭，节点被唤醒。

  std::shared_ptr<Task> task;  ///< 普通节点的 park 任务（Select 节点为空）。
  Scheduler* scheduler{nullptr};  ///< 普通节点所属 Scheduler（Select 节点为空）。

  T* out{nullptr};  ///< 普通接收者：指向调用方栈上的输出变量。

  std::optional<T> value;  ///< 发送节点：待发送值（普通节点与 Select 节点共用）。

  std::shared_ptr<SelectWaitState> select_state;  ///< Select 节点所属等待状态。
  std::size_t select_index{0};                    ///< Select 节点在本次 Select 中的下标。
};

/**
 * @brief 以 `TaskWaitNode` 为链接的侵入式双向链表（只持有 head/tail）。
 *
 * 普通节点的 `TaskWaitNode` 内嵌在 `Task` 里（零分配）；Select 节点的
 * `TaskWaitNode` 在池化 `FiberWaiter` 内。两种节点都通过 `user` 指回
 * `FiberWaiter`，因此链表操作不需要额外的节点存储。
 *
 * @tparam T 元素类型（用于把 `user` 转回具体 `FiberWaiter<T>`）。
 */
template <typename T>
class FiberWaiterList final {
 public:
  /// @brief 追加到尾部；设置 `node->user` 并标记链接。
  void PushBack(FiberWaiter<T>* waiter) noexcept {
    TaskWaitNode* const node = waiter->node;
    node->prev = m_tail;
    node->next = nullptr;
    node->user = waiter;
    if (m_tail != nullptr) {
      m_tail->next = node;
    } else {
      m_head = node;
    }
    m_tail = node;
    waiter->linked = true;
  }

  /// @brief 从链表摘除；幂等（未链接时无操作），并清空 `node->user`。
  void Unlink(FiberWaiter<T>* waiter) noexcept {
    if (!waiter->linked) {
      return;
    }
    TaskWaitNode* const node = waiter->node;
    if (node->prev != nullptr) {
      node->prev->next = node->next;
    } else {
      m_head = node->next;
    }
    if (node->next != nullptr) {
      node->next->prev = node->prev;
    } else {
      m_tail = node->prev;
    }
    node->prev = nullptr;
    node->next = nullptr;
    node->user = nullptr;
    waiter->linked = false;
  }

  /// @brief 返回队首；空链表返回 nullptr。
  FiberWaiter<T>* Front() const noexcept {
    return m_head != nullptr ? static_cast<FiberWaiter<T>*>(m_head->user)
                             : nullptr;
  }

  /// @brief 返回下一个等待者；用于遍历（需在 Unlink 当前节点前调用）。
  FiberWaiter<T>* Next(FiberWaiter<T>* waiter) const noexcept {
    TaskWaitNode* const next = waiter->node->next;
    return next != nullptr ? static_cast<FiberWaiter<T>*>(next->user)
                           : nullptr;
  }

  /// @brief 链表是否为空。
  bool Empty() const noexcept { return m_head == nullptr; }

 private:
  TaskWaitNode* m_head{nullptr};
  TaskWaitNode* m_tail{nullptr};
};

}  // namespace detail

/**
 * @brief 同一 Scheduler 线程内的零锁、零原子数据面通道。
 *
 * @tparam T   元素类型；要求 nothrow 移动构造/移动赋值/默认构造/析构
 *             （与 `Channel<T, Cap>` 相同，`closed` 接收写零值依赖默认构造）。
 * @tparam Cap 缓冲容量；`0` 表示无缓冲 rendezvous，`> 0` 表示环缓冲容量。
 *
 * ## 调用约束
 *
 * 构造后所有 `Send`/`TrySend`/`Recv`/`TryRecv`/`Close`/Select 协议方法必须
 * 在**同一线程**、且**同一 Scheduler** 上调用。release 构建**不做任何逐次
 * 校验**（零开销）；开启 `GO2CPP_FIBER_CHANNEL_CHECK`（或 `GO2CPP_DEBUG`）
 * 时，跨线程/跨 Scheduler 调用会打印诊断并 `std::abort()`。
 *
 * ## 并发/失败语义
 *
 * - 单线程内无数据竞争：环的 head/tail/count 与等待链表都只在调用线程读写；
 * - `Send`/`Recv` 在满/空时 `park_wait`；`FastStatus::kUnsupported` 表示当前
 *   上下文无法 park（无 Scheduler/手工 Fiber/被取消）；
 * - `Close` 幂等；关闭不销毁缓冲，接收者先排空再看到 `kClosed`；
 * - 析构 = `Close` + 销毁环内剩余元素。
 */
template <typename T, std::size_t Cap>
class FiberChannel final : public ChannelBase<FiberChannel<T, Cap>, T> {
 public:
  static_assert(std::is_nothrow_move_constructible<T>::value,
                "FiberChannel<T, Cap> requires a nothrow move constructor");
  static_assert(std::is_nothrow_move_assignable<T>::value,
                "FiberChannel<T, Cap> requires a nothrow move assignment");
  static_assert(std::is_nothrow_default_constructible<T>::value,
                "FiberChannel<T, Cap> requires a nothrow default constructor "
                "(closed Receive writes a zero value like Go)");
  static_assert(std::is_nothrow_destructible<T>::value,
                "FiberChannel<T, Cap> requires a nothrow destructor");

  static constexpr std::size_t kCapacity = Cap;

  /**
   * @brief 构造通道并记录所属 Scheduler/线程（**唯一一次**绑定记录）。
   *
   * @details 受管 Fiber 内构造时立即记录当前 `Scheduler*` 与线程 id；在
   *          `main` 等无 Scheduler 上下文构造时保持“未绑定”，`debug`
   *          校验开启时由首次收发/Select 操作完成绑定（典型用法：`main`
   *          里 make，然后在目标 Scheduler 的 G 里使用）。release 构建下
   *          热路径不再读取这些字段，任何跨线程误用都不会被检测——这是
   *          设计取舍（零校验换最低延迟）。
   */
  FiberChannel() noexcept {
    m_owner_scheduler = Scheduler::current_scheduler();
    m_owner_thread = std::this_thread::get_id();
    m_bound = (m_owner_scheduler != nullptr);
  }

  /// @brief 析构 = Close + 回收环内元素（Close 保持“不清缓冲”的排空语义）。
  ~FiberChannel() noexcept {
    Close();
    DestroyBuffered();
  }

  FiberChannel(const FiberChannel&) = delete;
  FiberChannel& operator=(const FiberChannel&) = delete;

  /// @brief 返回环形缓冲容量（编译期常量）。
  static constexpr std::size_t Capacity() noexcept { return Cap; }

  /// @brief 返回当前缓冲元素数；cap0 恒为 0。
  std::size_t Len() const noexcept {
    if constexpr (Cap == 0) {
      return 0;
    } else {
      return m_count;
    }
  }

  /// @brief 判断通道是否已关闭；调用方须与收发同线程。
  bool IsClosed() const noexcept { return m_closed; }

  /**
   * @brief 非阻塞发送；满（capN）或无等待接收者（cap0）时返回 `kWouldBlock`。
   *
   * @param value [in] 待发送值；成功时被移动，失败时被销毁（与
   *              `Channel::TrySend` 一致，调用方需自行保留副本）。
   * @return `kOk` / `kWouldBlock` / `kClosed`；跨线程误用直接 abort。
   */
  FastStatus TrySend(T value) {
#if GO2CPP_FIBER_CHANNEL_CHECK
    CheckOwner();
#endif
    if (m_closed) {
      return FastStatus::kClosed;
    }
    if constexpr (Cap > 0) {
      if (m_count == Cap) {
        return FastStatus::kWouldBlock;
      }
      Enqueue(std::move(value));
      // 入环后必须交付等待中的 Select 接收者（它们没有 park 线程）。
      CompleteWaitingReceivers();
      return FastStatus::kOk;
    } else {
      return TryHandoffSend(value);
    }
  }

  /**
   * @brief 非阻塞接收；空时返回 `kWouldBlock`，关闭且排空后返回 `kClosed`。
   *
   * @param out [out] 成功时写入取到的值；`kClosed` 时写零值；
   *            `kWouldBlock` 时保持原值不动。
   * @return `kOk` / `kWouldBlock` / `kClosed`；跨线程误用直接 abort。
   */
  FastStatus TryRecv(T& out) {
#if GO2CPP_FIBER_CHANNEL_CHECK
    CheckOwner();
#endif
    if constexpr (Cap > 0) {
      if (TryDequeue(out)) {
        CompleteWaitingSenders();
        return FastStatus::kOk;
      }
    } else {
      if (TryHandoffRecv(out) == FastStatus::kOk) {
        return FastStatus::kOk;
      }
      if (m_closed) {
        out = T{};
        return FastStatus::kClosed;
      }
      return FastStatus::kWouldBlock;
    }
    if (m_closed) {
      out = T{};
      return FastStatus::kClosed;
    }
    return FastStatus::kWouldBlock;
  }

  /**
   * @brief 阻塞发送：满或 rendezvous 无接收者时 `park_wait`，直到交接、关闭
   *        或无法 park。
   *
   * @param value [in] 待发送值；成功时被移动，失败（`kClosed`/`kUnsupported`）
   *              时由调用方负责丢弃。
   * @return `kOk` / `kClosed` / `kUnsupported`。
   *
   * ## 步骤
   * step1. 先走快路径（capN 入环 / cap0 直接握手）；
   * step2. 无进展且当前在受管 G 中：把值放进栈上节点并挂到 sender 链表；
   * step3. `park_wait` 自己；被接收者交接（ready）返回 kOk，被 Close 返回
   *        kClosed；spurious 唤醒把值取回并重试；
   * step4. 不在受管 G 中时返回 kUnsupported，绝不忙等。
   */
  FastStatus Send(T value) {
#if GO2CPP_FIBER_CHANNEL_CHECK
    CheckOwner();
#endif
    for (;;) {
      if (m_closed) {
        return FastStatus::kClosed;
      }
      if constexpr (Cap > 0) {
        if (m_count < Cap) {
          Enqueue(std::move(value));
          CompleteWaitingReceivers();
          return FastStatus::kOk;
        }
      } else {
        if (TryHandoffSend(value) == FastStatus::kOk) {
          return FastStatus::kOk;
        }
      }
      const FastStatus parked = ParkSender(value);
      if (parked != FastStatus::kWouldBlock) {
        return parked;
      }
      // kWouldBlock：spurious 唤醒，值已取回，重试。
    }
  }

  /**
   * @brief 阻塞接收：空时 `park_wait`，直到有值、关闭（排空后）或无法 park。
   *
   * @param out [out] 成功时写入取到的值；`kClosed` 时写零值。
   * @return `kOk` / `kClosed` / `kUnsupported`。
   *
   * ## 步骤
   * step1. 先走快路径（capN 出环 / cap0 从等待发送者交接）；
   * step2. 缓冲空且已关闭 -> 写零并返回 kClosed（排空语义）；
   * step3. 无进展且当前在受管 G 中：登记接收节点并 park；
   * step4. 被发送者交接（ready）返回 kOk，被 Close 返回 kClosed；
   *        spurious 唤醒重试；不在受管 G 中返回 kUnsupported。
   */
  FastStatus Recv(T& out) {
#if GO2CPP_FIBER_CHANNEL_CHECK
    CheckOwner();
#endif
    for (;;) {
      if constexpr (Cap > 0) {
        if (TryDequeue(out)) {
          CompleteWaitingSenders();
          return FastStatus::kOk;
        }
      } else {
        if (TryHandoffRecv(out) == FastStatus::kOk) {
          return FastStatus::kOk;
        }
      }
      if (m_closed) {
        out = T{};
        return FastStatus::kClosed;
      }
      const FastStatus parked = ParkReceiver(out);
      if (parked != FastStatus::kWouldBlock) {
        return parked;
      }
      // kWouldBlock：spurious 唤醒，重试。
    }
  }

  /**
   * @brief 关闭通道并唤醒全部等待者；幂等。
   *
   * @details 关闭后缓冲仍保留，接收者先排空再看到 `kClosed`（与 Go 语义
   *          一致）。Select 等待节点没有 park 线程，这里直接 `TrySelect`
   *          提交 `kClosed` probe；接收节点先尝试从缓冲/发送者取值，确实
   *          无值才提交关闭。
   */
  void Close() noexcept {
    if (m_closed) {
      return;
    }
    m_closed = true;
    while (detail::FiberWaiter<T>* const sender = m_senders.Front()) {
      m_senders.Unlink(sender);
      if (sender->kind == detail::FiberWaiterKind::kSelectSend) {
        if (sender->select_state) {
          (void)sender->select_state->TrySelect(sender->select_index,
                                                MakeClosedProbe());
        }
        ReleaseWaiter(sender);
        continue;
      }
      sender->closed = true;
      WakeWaiter(sender);
    }
    while (detail::FiberWaiter<T>* const receiver = m_receivers.Front()) {
      m_receivers.Unlink(receiver);
      if (receiver->kind == detail::FiberWaiterKind::kSelectRecv) {
        if (TryCompleteSelectReceiver(receiver)) {
          continue;
        }
        if (receiver->select_state) {
          (void)receiver->select_state->TrySelect(receiver->select_index,
                                                  MakeClosedProbe());
        }
        ReleaseWaiter(receiver);
        continue;
      }
      receiver->closed = true;
      WakeWaiter(receiver);
    }
  }

  // ---- select 统一协议（复用 select.hpp；同线程，无锁） --------------------

  /// @brief 返回 select 锁集的排序键；同线程下仅用于去重，不实际加锁。
  const void* SelectLockKey() const noexcept { return this; }

  /// @brief 空实现：同线程使用，Select 主循环的锁集在这里退化为无操作。
  void SelectLock() const noexcept {}

  /// @brief 空实现：与 SelectLock 配对。
  void SelectUnlock() const noexcept {}

  /// @brief 无 `WaitForChange` 观察者，空实现；保持与 `Channel` 同名协议。
  void NotifySelectChange() noexcept {}

  /// @brief 为 select 接收 case 注册（单 case 兼容包装）。
  bool ArmSelectRecv(const std::shared_ptr<detail::SelectWaitState>& state,
                     std::size_t index) {
    bool notify = false;
    return ArmSelectRecvLocked(state, index, &notify);
  }

  /// @brief 为 select 发送 case 注册（单 case 兼容包装）。
  bool ArmSelectSend(const std::shared_ptr<detail::SelectWaitState>& state,
                     std::size_t index, const T& value) {
    bool notify = false;
    return ArmSelectSendLocked(state, index, value, &notify);
  }

  /// @brief 撤销本 channel 上属于 `state` 的全部 select 等待节点。
  void DisarmSelect(
      const std::shared_ptr<detail::SelectWaitState>& state) noexcept {
    (void)DisarmSelectLocked(state);
  }

  /**
   * @brief 注册 select 接收 case（Select 锁集内调用）。
   *
   * @param state  [in] 本次 Select 的共享等待状态；可为空，空表示失败。
   * @param index  [in] 本 case 在 cases 中的下标。
   * @param notify [out] 是否真的登记了等待节点；不得为空。
   * @return true 表示注册成功或已在本次调用内提交；false 表示该 Select
   *         已被其他 case 选中（调用方不应视为错误）。
   *
   * ## 步骤
   * step1. 状态/参数校验；
   * step2. 重验就绪：有值则复制进 probe 并 `TrySelect`，成功直接返回；
   * step3. 已关闭且无值 -> 提交 `kClosed` probe；
   * step4. 登记 select 接收节点（池化），`*notify = true`。
   */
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
#if GO2CPP_FIBER_CHANNEL_CHECK
    CheckOwner();
#endif
    if constexpr (!std::is_copy_constructible<T>::value) {
      // 内建 select 分支要求可复制 T；RecvCase 已在 unsupported 里拒绝。
      return false;
    } else {
      if (TryCompleteSelectReceiverLocked(state, index)) {
        return true;
      }
      if (m_closed) {
        return state->TrySelect(index, MakeClosedProbe());
      }
      detail::FiberWaiter<T>* const waiter = AcquireWaiter();
      waiter->kind = detail::FiberWaiterKind::kSelectRecv;
      waiter->select_state = state;
      waiter->select_index = index;
      m_receivers.PushBack(waiter);
      *notify = true;
      return true;
    }
  }

  /**
   * @brief 注册 select 发送 case（Select 锁集内调用）。
   *
   * @param state  [in] 本次 Select 的共享等待状态。
   * @param index  [in] 本 case 下标。
   * @param value  [in] 待发送值；节点内保存一份副本。
   * @param notify [out] 是否登记了等待节点；不得为空。
   * @return true 表示注册成功或已提交；false 表示已被其他 case 选中。
   *
   * ## 步骤
   * step1. 状态/参数校验；不可复制 T 直接失败；
   * step2. 已关闭 -> 提交 `kClosed` probe；
   * step3. 与等待中的接收者配对（Select 接收者用 `TrySelectPair` 原子提交，
   *        普通接收者先提交发送 probe 再写 out + Wake）；
   * step4. capN 环未满（防御分支）直接入环并提交；
   * step5. 登记 select 发送节点（池化），`*notify = true`。
   */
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
#if GO2CPP_FIBER_CHANNEL_CHECK
    CheckOwner();
#endif
    if constexpr (!std::is_copy_constructible<T>::value) {
      return false;
    } else {
      if (m_closed) {
        return state->TrySelect(index, MakeClosedProbe());
      }
      // step3: 与等待接收者配对。
      for (;;) {
        detail::FiberWaiter<T>* const receiver = m_receivers.Front();
        if (receiver == nullptr) {
          break;
        }
        if (receiver->kind == detail::FiberWaiterKind::kSelectRecv) {
          if (!receiver->select_state ||
              receiver->select_state->IsSelected()) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            continue;
          }
          SelectProbe send_probe = MakeReadyProbe();
          SelectProbe recv_probe;
          if (!SetReadyProbe(value, &recv_probe)) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            return false;
          }
          if (detail::SelectWaitState::TrySelectPair(
                  state, index, std::move(send_probe), receiver->select_state,
                  receiver->select_index, std::move(recv_probe))) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            return true;
          }
          if (state->IsSelected()) {
            return false;
          }
          m_receivers.Unlink(receiver);
          ReleaseWaiter(receiver);
          continue;
        }
        // 普通接收者：可抛的值复制必须发生在「提交」之前，提交后只做
        // nothrow 的移动赋值 + 唤醒（P1-①：原实现先 TrySelect 再 copy
        // assign，拷贝抛异常时接收者已 park 却永远不会被唤醒）。
        // 若复制/提交抛异常，接收者已经 park，必须摘除节点并以 closed
        // 唤醒它，否则该节点会永久留在接收队列里，接收者永久 park。
        try {
          T local(value);  // 唯一可抛点：拷贝构造
          SelectProbe send_probe = MakeReadyProbe();
          if (!state->TrySelect(index, std::move(send_probe))) {
            return false;
          }
          *receiver->out = std::move(local);  // static_assert 保证 nothrow
        } catch (...) {
          m_receivers.Unlink(receiver);
          receiver->closed = true;
          WakeWaiter(receiver);
          throw;
        }
        receiver->ready = true;
        m_receivers.Unlink(receiver);
        WakeWaiter(receiver);
        return true;
      }
      // step4: capN 环未满（正常 probe 阶段就会成功；这里防御窗口闭合）。
      if constexpr (Cap > 0) {
        if (m_count < Cap) {
          SelectProbe send_probe = MakeReadyProbe();
          if (!state->TrySelect(index, std::move(send_probe))) {
            return false;
          }
          Enqueue(T{value});
          CompleteWaitingReceivers();
          return true;
        }
      }
      // step5: 登记 select 发送节点。
      detail::FiberWaiter<T>* const waiter = AcquireWaiter();
      waiter->kind = detail::FiberWaiterKind::kSelectSend;
      waiter->select_state = state;
      waiter->select_index = index;
      waiter->value.emplace(value);
      m_senders.PushBack(waiter);
      *notify = true;
      return true;
    }
  }

  /**
   * @brief 撤销本 channel 上属于 `state` 的全部 select 等待节点。
   *
   * @return 是否真的摘除了节点（决定 Select 是否通知观察者）。
   */
  bool DisarmSelectLocked(
      const std::shared_ptr<detail::SelectWaitState>& state) noexcept {
    if (!state) {
      return false;
    }
    bool changed = false;
    for (detail::FiberWaiter<T>* waiter = m_senders.Front(); waiter != nullptr;) {
      detail::FiberWaiter<T>* const next = m_senders.Next(waiter);
      if (waiter->kind == detail::FiberWaiterKind::kSelectSend &&
          waiter->select_state.get() == state.get()) {
        m_senders.Unlink(waiter);
        ReleaseWaiter(waiter);
        changed = true;
      }
      waiter = next;
    }
    for (detail::FiberWaiter<T>* waiter = m_receivers.Front();
         waiter != nullptr;) {
      detail::FiberWaiter<T>* const next = m_receivers.Next(waiter);
      if (waiter->kind == detail::FiberWaiterKind::kSelectRecv &&
          waiter->select_state.get() == state.get()) {
        m_receivers.Unlink(waiter);
        ReleaseWaiter(waiter);
        changed = true;
      }
      waiter = next;
    }
    return changed;
  }

 private:
  // ---- 等待者原语 -------------------------------------------------------

  /// @brief 打诊断并 abort：跨线程/跨 Scheduler 误用是契约违反，不降级。
  [[noreturn]] static void ReportMisuse() noexcept {
    std::fputs(
        "[fiber-channel] 契约违反：FiberChannel 只能在构造/首次绑定所在的"
        "同一 Scheduler 线程内使用（跨线程或跨 Scheduler 调用）；"
        "已中止。\n",
        stderr);
    std::fflush(stderr);
    std::abort();
  }

  /// @brief 校验当前线程/Scheduler 与绑定一致；未绑定时完成首次绑定。
  /// @note 只在 `GO2CPP_FIBER_CHANNEL_CHECK` 开启时被调用；release 构建里
  ///       本函数不参与任何热路径（不读取 `m_owner_*`）。
  [[maybe_unused]] void CheckOwner() noexcept {
    const std::thread::id thread = std::this_thread::get_id();
    if (!m_bound) {
      m_bound = true;
      m_owner_scheduler = Scheduler::current_scheduler();
      m_owner_thread = thread;
      return;
    }
    if (thread == m_owner_thread &&
        Scheduler::current_scheduler() == m_owner_scheduler) {
      return;
    }
    ReportMisuse();
  }

  /// @brief 唤醒普通等待者；Select 节点没有 task，不经过这里。
  void WakeWaiter(detail::FiberWaiter<T>* waiter) noexcept {
    if (waiter->scheduler == nullptr || !waiter->task) {
      return;
    }
    try {
      (void)waiter->scheduler->wake_or_cancel(waiter->task);
    } catch (...) {
      // 唤醒失败不应在 noexcept 路径上抛出；等待方会因超时/关闭再次检查。
    }
  }

  /**
   * @brief park 当前 G 直到节点被交接、关闭或无法继续。
   *
   * @param waiter [in,out] 已挂到链表上的节点；`ready`/`closed` 由对端设置。
   * @return false 表示当前上下文没有可用 Scheduler/Task（未 park）。
   *
   * ## 并发/失败语义
   * - 单线程：节点字段只在 `park_wait` 让出执行流后被对端修改；
   * - 取消、Scheduler 变化、执行流迁移都视为“中断”，返回 true 由调用方
   *   摘节点并按 `kUnsupported` 处理（不会死循环重 park）。
   */
  bool ParkWaiter(detail::FiberWaiter<T>* waiter) {
    Scheduler* const scheduler = Scheduler::current_scheduler();
    if (scheduler == nullptr || !waiter->task) {
      return false;
    }
    waiter->scheduler = scheduler;
    const std::shared_ptr<Task>& task = waiter->task;
    for (;;) {
      if (waiter->ready || waiter->closed) {
        return true;
      }
      if (task->cancellation_requested()) {
        return true;
      }
      const bool suspended = scheduler->park_wait(task);
      if (waiter->ready || waiter->closed) {
        return true;
      }
      if (task->cancellation_requested() ||
          (!suspended && !scheduler->is_running()) ||
          Scheduler::current_scheduler() != scheduler ||
          Scheduler::current_task_ptr() != task.get()) {
        return true;
      }
      // spurious：继续 park。
    }
  }

  /// @brief 节点被中断（取消/迁移）时判断，避免外层把它当成 spurious 重试。
  bool ParkInterrupted(const detail::FiberWaiter<T>& waiter) const noexcept {
    if (waiter.ready || waiter.closed) {
      return false;
    }
    const std::shared_ptr<Task> task = Scheduler::current_task();
    return !task || task->cancellation_requested() ||
           Scheduler::current_scheduler() != waiter.scheduler;
  }

  // ---- 环缓冲 -----------------------------------------------------------

  /// @brief 入环；调用方保证未满（`Cap > 0`）。
  void Enqueue(T&& value) {
    static_assert(Cap > 0, "Enqueue requires Cap > 0");
    m_slots[m_tail].Construct(std::move(value));
    m_tail = (m_tail + 1) % Cap;
    ++m_count;
  }

  /// @brief 出环；空返回 false。成功时 `out` 被赋值。
  bool TryDequeue(T& out) {
    static_assert(Cap > 0, "TryDequeue requires Cap > 0");
    if (m_count == 0) {
      return false;
    }
    out = std::move(*m_slots[m_head].Ptr());
    m_slots[m_head].Destroy();
    m_head = (m_head + 1) % Cap;
    --m_count;
    return true;
  }

  /// @brief 销毁环内剩余元素（析构路径）。
  void DestroyBuffered() noexcept {
    if constexpr (Cap > 0) {
      while (m_count > 0) {
        m_slots[m_head].Destroy();
        m_head = (m_head + 1) % Cap;
        --m_count;
      }
    }
  }

  // ---- cap0 直接交接 ----------------------------------------------------

  /**
   * @brief cap0 发送握手：把值交给队首接收者。
   *
   * @param value [in,out] 待发送值；只有真正交付时才被移动。
   * @return `kOk` 已交接；`kWouldBlock` 当前没有可用接收者（值保持原样）。
   *
   * ## 步骤
   * step1. 队列空 -> kWouldBlock；
   * step2. 失效的 Select 接收者（已被其他 case 选中）摘除并继续；
   * step3. Select 接收者：复制值构造 probe，`TrySelect` 成功才返回 kOk
   *        （失败说明该 Select 已由别处赢，摘除节点继续）；
   * step4. 普通接收者：写入其 out、置 ready、摘除并 Wake。
   */
  FastStatus TryHandoffSend(T& value) {
    for (;;) {
      detail::FiberWaiter<T>* const receiver = m_receivers.Front();
      if (receiver == nullptr) {
        return FastStatus::kWouldBlock;
      }
      if (receiver->kind == detail::FiberWaiterKind::kSelectRecv) {
        if (!receiver->select_state || receiver->select_state->IsSelected()) {
          m_receivers.Unlink(receiver);
          ReleaseWaiter(receiver);
          continue;
        }
        if constexpr (!std::is_copy_constructible<T>::value) {
          return FastStatus::kWouldBlock;
        } else {
          SelectProbe probe;
          if (!SetReadyProbe(value, &probe)) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            continue;
          }
          if (receiver->select_state->TrySelect(receiver->select_index,
                                                std::move(probe))) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            return FastStatus::kOk;
          }
          m_receivers.Unlink(receiver);
          ReleaseWaiter(receiver);
          continue;
        }
      }
      *receiver->out = std::move(value);
      receiver->ready = true;
      m_receivers.Unlink(receiver);
      WakeWaiter(receiver);
      return FastStatus::kOk;
    }
  }

  /**
   * @brief cap0 接收握手：从队首发送者取值。
   *
   * @param out [out] 成功时写入值。
   * @return `kOk` 已取到；`kWouldBlock` 当前没有可用发送者。
   *
   * ## 步骤
   * step1. 队列空 -> kWouldBlock；
   * step2. 失效的 Select 发送者摘除并继续；
   * step3. Select 发送者：复制其值构造 probe，`TrySelect` 成功才写入 out；
   * step4. 普通发送者：移出其值、置 ready、摘除并 Wake（发送方返回 kOk）。
   */
  FastStatus TryHandoffRecv(T& out) {
    for (;;) {
      detail::FiberWaiter<T>* const sender = m_senders.Front();
      if (sender == nullptr) {
        return FastStatus::kWouldBlock;
      }
      if (sender->kind == detail::FiberWaiterKind::kSelectSend) {
        if (!sender->select_state || sender->select_state->IsSelected()) {
          m_senders.Unlink(sender);
          ReleaseWaiter(sender);
          continue;
        }
        if constexpr (!std::is_copy_constructible<T>::value) {
          return FastStatus::kWouldBlock;
        } else {
          T value{*sender->value};
          SelectProbe probe = MakeReadyProbe();
          if (sender->select_state->TrySelect(sender->select_index,
                                              std::move(probe))) {
            out = std::move(value);
            m_senders.Unlink(sender);
            ReleaseWaiter(sender);
            return FastStatus::kOk;
          }
          m_senders.Unlink(sender);
          ReleaseWaiter(sender);
          continue;
        }
      }
      out = std::move(*sender->value);
      sender->value.reset();
      sender->ready = true;
      m_senders.Unlink(sender);
      WakeWaiter(sender);
      return FastStatus::kOk;
    }
  }

  // ---- capN 等待者服务 ---------------------------------------------------

  /**
   * @brief 入环后服务等待接收者：Select 节点直接交付，普通节点也直接交付。
   *
   * ## 步骤
   * step1. 环空或无接收者 -> 返回；
   * step2. Select 接收者：复制环头值构造 probe，`TrySelect` 成功才出环；
   *        失败（已被其他 case 选中）摘除节点继续；
   * step3. 普通接收者：服务方直接从环头 `TryDequeue` 写入其 `out`，再
   *        `ready` + `Wake`。**唤醒即交付**：接收者从 park 醒来看到 ready
   *        时数据已经在 out 里，不会出现"返回 kOk 但 out 未写"的语义缺口。
   */
  void CompleteWaitingReceivers() {
    static_assert(Cap > 0, "CompleteWaitingReceivers requires Cap > 0");
    for (;;) {
      detail::FiberWaiter<T>* const receiver = m_receivers.Front();
      if (receiver == nullptr || m_count == 0) {
        return;
      }
      if (receiver->kind == detail::FiberWaiterKind::kSelectRecv) {
        if (!receiver->select_state || receiver->select_state->IsSelected()) {
          m_receivers.Unlink(receiver);
          ReleaseWaiter(receiver);
          continue;
        }
        if constexpr (!std::is_copy_constructible<T>::value) {
          m_receivers.Unlink(receiver);
          ReleaseWaiter(receiver);
          continue;
        } else {
          SelectProbe probe;
          if (!SetReadyProbe(*m_slots[m_head].Ptr(), &probe)) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            continue;
          }
          if (!receiver->select_state->TrySelect(receiver->select_index,
                                                 std::move(probe))) {
            m_receivers.Unlink(receiver);
            ReleaseWaiter(receiver);
            continue;
          }
          m_slots[m_head].Destroy();
          m_head = (m_head + 1) % Cap;
          --m_count;
          m_receivers.Unlink(receiver);
          ReleaseWaiter(receiver);
          continue;
        }
      }
      // 普通接收者：直接从环头取值写入 out，再 ready + Wake（唤醒即交付）。
      if (!TryDequeue(*receiver->out)) {
        return;
      }
      receiver->ready = true;
      m_receivers.Unlink(receiver);
      WakeWaiter(receiver);
      return;
    }
  }

  /**
   * @brief 出环后服务等待发送者：Select 节点提交后入环，普通节点直接入环。
   *
   * ## 步骤
   * step1. 环满或无发送者 -> 返回；
   * step2. Select 发送者：`TrySelect` 成功后才把值移入环（失败不消费值）；
   * step3. 普通发送者：把值移入环、置 ready、摘除并 Wake（发送方返回 kOk）。
   */
  void CompleteWaitingSenders() {
    static_assert(Cap > 0, "CompleteWaitingSenders requires Cap > 0");
    while (m_count < Cap) {
      detail::FiberWaiter<T>* const sender = m_senders.Front();
      if (sender == nullptr) {
        return;
      }
      if (sender->kind == detail::FiberWaiterKind::kSelectSend) {
        if (!sender->select_state || sender->select_state->IsSelected()) {
          m_senders.Unlink(sender);
          ReleaseWaiter(sender);
          continue;
        }
        SelectProbe probe = MakeReadyProbe();
        if (!sender->select_state->TrySelect(sender->select_index,
                                             std::move(probe))) {
          m_senders.Unlink(sender);
          ReleaseWaiter(sender);
          continue;
        }
        Enqueue(std::move(*sender->value));
        sender->value.reset();
        m_senders.Unlink(sender);
        ReleaseWaiter(sender);
        continue;
      }
      Enqueue(std::move(*sender->value));
      sender->value.reset();
      sender->ready = true;
      m_senders.Unlink(sender);
      WakeWaiter(sender);
      return;
    }
  }

  // ---- 阻塞路径 ---------------------------------------------------------

  /**
   * @brief 登记为发送者并 park。
   *
   * @param value [in,out] 待发送值；被移入栈上节点。
   * @return `kOk` 已交接；`kClosed`；`kUnsupported`（无法 park 或取消）；
   *         `kWouldBlock` spurious 唤醒（值已写回 `value`，调用方重试）。
   */
  FastStatus ParkSender(T& value) {
    std::shared_ptr<Task> task = Scheduler::current_task();
    if (!task || Scheduler::current_scheduler() == nullptr) {
      return FastStatus::kUnsupported;
    }
    // 栈上上下文 + Task 内嵌 WaitNode：普通收发路径零分配。
    detail::FiberWaiter<T> waiter;
    waiter.kind = detail::FiberWaiterKind::kSend;
    waiter.task = std::move(task);
    waiter.node = &waiter.task->wait_node();
    waiter.node->prev = nullptr;
    waiter.node->next = nullptr;
    waiter.value.emplace(std::move(value));
    try {
      const FastStatus status = [&]() -> FastStatus {
        m_senders.PushBack(&waiter);
        if (!ParkWaiter(&waiter)) {
          value = std::move(*waiter.value);
          return FastStatus::kUnsupported;
        }
        if (waiter.ready) {
          return FastStatus::kOk;
        }
        if (waiter.closed) {
          return FastStatus::kClosed;
        }
        value = std::move(*waiter.value);
        return ParkInterrupted(waiter) ? FastStatus::kUnsupported
                                       : FastStatus::kWouldBlock;
      }();
      m_senders.Unlink(&waiter);  // 幂等：服务方通常已摘除
      return status;
    } catch (...) {
      m_senders.Unlink(&waiter);
      throw;
    }
  }

  /**
   * @brief 登记为接收者并 park。
   *
   * @param out [out] 成功时由发送方直接写入；关闭时写零值。
   * @return `kOk`；`kClosed`；`kUnsupported`；或 `kWouldBlock`（spurious）。
   */
  FastStatus ParkReceiver(T& out) {
    std::shared_ptr<Task> task = Scheduler::current_task();
    if (!task || Scheduler::current_scheduler() == nullptr) {
      return FastStatus::kUnsupported;
    }
    detail::FiberWaiter<T> waiter;
    waiter.kind = detail::FiberWaiterKind::kRecv;
    waiter.task = std::move(task);
    waiter.node = &waiter.task->wait_node();
    waiter.node->prev = nullptr;
    waiter.node->next = nullptr;
    waiter.out = &out;
    try {
      const FastStatus status = [&]() -> FastStatus {
        m_receivers.PushBack(&waiter);
        if (!ParkWaiter(&waiter)) {
          return FastStatus::kUnsupported;
        }
        if (waiter.ready) {
          return FastStatus::kOk;
        }
        if (waiter.closed) {
          out = T{};
          return FastStatus::kClosed;
        }
        return ParkInterrupted(waiter) ? FastStatus::kUnsupported
                                       : FastStatus::kWouldBlock;
      }();
      m_receivers.Unlink(&waiter);
      return status;
    } catch (...) {
      m_receivers.Unlink(&waiter);
      throw;
    }
  }

  // ---- Select 节点池（普通收发走 Task::wait_node，不经过这里）----------

  /// @brief 取一个 Select 节点（deque 地址稳定 + 空闲链复用）。
  detail::FiberWaiter<T>* AcquireWaiter() {
    if (m_free_waiters != nullptr) {
      detail::FiberWaiter<T>* const waiter = m_free_waiters;
      m_free_waiters = waiter->free_next;
      waiter->free_next = nullptr;
      return waiter;
    }
    m_waiter_pool.emplace_back();
    detail::FiberWaiter<T>* const waiter = &m_waiter_pool.back();
    // Select 节点的链表节点放在池对象内（地址随 deque 稳定）。
    waiter->node = &waiter->node_storage;
    waiter->node->prev = nullptr;
    waiter->node->next = nullptr;
    waiter->node->user = nullptr;
    return waiter;
  }

  /// @brief 归还 Select 节点：先从所在链表摘除（幂等），再放回空闲链。
  void ReleaseWaiter(detail::FiberWaiter<T>* waiter) noexcept {
    if (waiter == nullptr) {
      return;
    }
    if (waiter->linked) {
      if (waiter->kind == detail::FiberWaiterKind::kSend ||
          waiter->kind == detail::FiberWaiterKind::kSelectSend) {
        m_senders.Unlink(waiter);
      } else {
        m_receivers.Unlink(waiter);
      }
    }
    waiter->select_state.reset();
    waiter->value.reset();
    waiter->task.reset();
    waiter->scheduler = nullptr;
    waiter->out = nullptr;
    waiter->ready = false;
    waiter->closed = false;
    waiter->select_index = 0;
    waiter->free_next = m_free_waiters;
    m_free_waiters = waiter;
  }

  // ---- Select probe 构造与完成 ------------------------------------------

  /// @brief 构造 `ready && ok` 的空 probe（发送成功/计时器类结果）。
  static SelectProbe MakeReadyProbe() noexcept {
    SelectProbe probe;
    probe.ready = true;
    probe.ok = true;
    probe.status = ContextChannelStatus::kReady;
    return probe;
  }

  /// @brief 构造“收到值”的 probe；值复制失败时降级为 `kInvalid`。
  static bool SetReadyProbe(const T& value, SelectProbe* probe) {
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

  /// @brief 构造“通道已关闭”的 probe。
  static SelectProbe MakeClosedProbe() {
    SelectProbe probe;
    probe.ready = true;
    probe.ok = false;
    probe.status = ContextChannelStatus::kClosed;
    probe.error = ChannelClosedError();
    return probe;
  }

  /**
   * @brief 尝试用当前可交付的值完成一个 select 接收节点的 `TrySelect`。
   *
   * @param state [in] 本次 Select 的共享等待状态。
   * @param index [in] case 下标。
   * @return true 表示已提交（值已取走或已关闭）。
   *
   * ## 步骤
   * step1. capN：环里有值 -> 复制环头值构造 probe，`TrySelect` 成功才出环；
   * step2. cap0：从队首发送者取值（Select 发送者配对 / 普通发送者直接交付）；
   * step3. 无可交付值返回 false，由调用方决定登记或关闭分支。
   */
  bool TryCompleteSelectReceiverLocked(
      const std::shared_ptr<detail::SelectWaitState>& state, std::size_t index) {
    if constexpr (!std::is_copy_constructible<T>::value) {
      return false;
    } else {
      if constexpr (Cap > 0) {
        if (m_count == 0) {
          return false;
        }
        SelectProbe probe;
        if (!SetReadyProbe(*m_slots[m_head].Ptr(), &probe)) {
          return false;
        }
        if (!state->TrySelect(index, std::move(probe))) {
          return false;
        }
        m_slots[m_head].Destroy();
        m_head = (m_head + 1) % Cap;
        --m_count;
        CompleteWaitingSenders();
        return true;
      } else {
        for (;;) {
          detail::FiberWaiter<T>* const sender = m_senders.Front();
          if (sender == nullptr) {
            return false;
          }
          if (sender->kind == detail::FiberWaiterKind::kSelectSend) {
            if (!sender->select_state ||
                sender->select_state->IsSelected()) {
              m_senders.Unlink(sender);
              ReleaseWaiter(sender);
              continue;
            }
            SelectProbe recv_probe;
            if (!SetReadyProbe(*sender->value, &recv_probe)) {
              m_senders.Unlink(sender);
              ReleaseWaiter(sender);
              continue;
            }
            SelectProbe send_probe = MakeReadyProbe();
            if (detail::SelectWaitState::TrySelectPair(
                    state, index, std::move(recv_probe), sender->select_state,
                    sender->select_index, std::move(send_probe))) {
              m_senders.Unlink(sender);
              ReleaseWaiter(sender);
              return true;
            }
            if (state->IsSelected()) {
              return false;
            }
            m_senders.Unlink(sender);
            ReleaseWaiter(sender);
            continue;
          }
          SelectProbe probe;
          if (!SetReadyProbe(*sender->value, &probe)) {
            return false;
          }
          if (!state->TrySelect(index, std::move(probe))) {
            return false;
          }
          sender->value.reset();
          sender->ready = true;
          m_senders.Unlink(sender);
          WakeWaiter(sender);
          return true;
        }
      }
    }
  }

  /// @brief Close 路径：尝试用环内剩余值完成 select 接收节点（排空语义）。
  bool TryCompleteSelectReceiver(detail::FiberWaiter<T>* receiver) {
    if (!receiver->select_state) {
      return false;
    }
    return TryCompleteSelectReceiverLocked(receiver->select_state,
                                           receiver->select_index);
  }

  // ---- 数据成员 ---------------------------------------------------------

  bool m_bound{false};                   ///< 是否已完成线程/Scheduler 绑定。
  Scheduler* m_owner_scheduler{nullptr}; ///< 绑定的 Scheduler；nullptr 表示无调度器。
  std::thread::id m_owner_thread{};      ///< 绑定的线程 id。
  bool m_closed{false};                  ///< 关闭标志（同线程普通读取）。

  std::array<detail::FiberChannelSlot<T>, Cap> m_slots{};  ///< 环缓冲（Cap>0）。
  std::size_t m_head{0};   ///< 环头下标（最旧元素）。
  std::size_t m_tail{0};   ///< 环尾下标（下一个空槽）。
  std::size_t m_count{0};  ///< 环内元素数。

  detail::FiberWaiterList<T> m_senders;    ///< 等待发送者（普通 + Select）。
  detail::FiberWaiterList<T> m_receivers;  ///< 等待接收者（普通 + Select）。

  std::deque<detail::FiberWaiter<T>> m_waiter_pool;  ///< 等待节点稳定存储（栈不可用，异常安全）。
  detail::FiberWaiter<T>* m_free_waiters{nullptr};   ///< Select 节点空闲链。
};

// ===========================================================================
// Select 支持：`FiberChannel<T, Cap>` 的 RecvCase / SendCase 重载
// ===========================================================================
//
// 与 `channel_data_plane.hpp` 中 `Channel<T, Cap>` 的版本同名同语义，`SelectCase`
// 仍是同一个类型、同一套 `Select` 主循环；这里只是多一个通道实现的实例化。
// 放在本文件末尾：`FastStatus` 与 `FiberChannel` 的完整定义都在这里，
// `select.hpp` 不能反向包含本文件（否则形成头文件循环）。

/**
 * @brief 构造 `FiberChannel<T, Cap>` 上的 select 接收分支。
 *
 * @param channel [in] 目标通道；可为空（对齐 Go 的 nil channel，立即 kNil）。
 * @return 统一 `SelectCase`；可直接传给 `Select(...)`。
 *
 * @note 与 `Channel` 版本一致：`probe` 用 `TryRecv` 真正完成一次接收；
 *       `arm_locked`/`disarm_locked` 登记/摘除 select 等待节点；不可复制
 *       `T` 显式标记 `unsupported`。
 */
template <typename T, std::size_t Cap>
SelectCase RecvCase(const std::shared_ptr<FiberChannel<T, Cap>>& channel) {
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
        static_cast<const FiberChannel<T, Cap>*>(key)->SelectLock();
      },
      [](const void* key) noexcept {
        static_cast<const FiberChannel<T, Cap>*>(key)->SelectUnlock();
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
 * @brief 构造 `FiberChannel<T, Cap>` 上的 select 发送分支。
 *
 * @param channel [in] 目标通道；可为空（立即 kNil）。
 * @param value   [in] 待发送值；要求可复制（与 ContextChannel/Channel 的
 *                SendCase 一致）。
 * @return 统一 `SelectCase`；可直接传给 `Select(...)`。
 */
template <typename T, std::size_t Cap>
SelectCase SendCase(const std::shared_ptr<FiberChannel<T, Cap>>& channel,
                    T value) {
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
        static_cast<const FiberChannel<T, Cap>*>(key)->SelectLock();
      },
      [](const void* key) noexcept {
        static_cast<const FiberChannel<T, Cap>*>(key)->SelectUnlock();
      }};
  result.arm_locked =
      [channel, shared_value](const std::shared_ptr<detail::SelectWaitState>&
                                  state,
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
