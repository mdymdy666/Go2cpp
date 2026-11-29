/**
 * @file go2cpp/concurrency/channel_base.hpp
 * @brief Channel 族的 C++17 CRTP 编译期契约：能力探测 + 空基类自检。
 *
 * ## 定位
 *
 * 本文件不实现任何通道，只回答两个编译期问题：
 *
 * 1. 某个类型是否具备 `Send` / `TrySend` / `Recv` / `TryRecv` / `Close`
 *    五项能力（**只检测“可调用”，不统一返回类型**）；
 * 2. `Channel<T, Cap>` 与 `ContextChannel<T>` 是否都满足同一份契约。
 *
 * ## 为什么只探测“可调用”
 *
 * 两族通道的状态表达刻意不同：
 * - `Channel<T, Cap>`（`concurrency/channel_data_plane.hpp`）：
 *   `FastStatus Send(T)` / `FastStatus TrySend(T)` /
 *   `FastStatus Recv(T&)` / `FastStatus TryRecv(T&)` / `void Close() noexcept`；
 * - `ContextChannel<T>`（`concurrency/context_channel.hpp`）：
 *   `ContextChannelSendResult Send(T, context = {})` /
 *   `ContextChannelSendResult TrySend(T)` /
 *   `ContextChannelRecvResult<T> Recv(context = {})` /
 *   `ContextChannelRecvResult<T> TryRecv()` /
 *   `ContextChannelCloseResult Close() noexcept`。
 *
 * 返回类型与 `Recv` 的形参个数都不同。若 trait 强行要求统一返回类型，
 * 两族通道必有一族无法通过；若基类强行统一转发，则 `FastStatus::kClosed`
 * 与 `ContextChannelStatus::kCancelled` 等状态信息会在转换中丢失，或改变
 * 现有 API 的静态类型。因此这里只做“能力存在性”约束。
 *
 * ## 零运行时开销
 *
 * `ChannelBase` 没有数据成员、没有虚函数，是空类型：作为基类时受 EBO
 * 约束不增加对象大小；`self()` 仅做 `static_cast`，内联后无指令。
 */

#pragma once

#include <type_traits>
#include <utility>

namespace go2cpp {

/** @brief 检测 `C&` 是否可调用 `Send(T)`；不约束返回类型。 */
template <typename C, typename T, typename = void>
struct has_send : std::false_type {};

template <typename C, typename T>
struct has_send<
    C, T,
    std::void_t<decltype(std::declval<C&>().Send(std::declval<T>()))>>
    : std::true_type {};

/** @brief 检测 `C&` 是否可调用 `TrySend(T)`；不约束返回类型。 */
template <typename C, typename T, typename = void>
struct has_try_send : std::false_type {};

template <typename C, typename T>
struct has_try_send<
    C, T,
    std::void_t<decltype(std::declval<C&>().TrySend(std::declval<T>()))>>
    : std::true_type {};

namespace detail {

/// @brief `Recv(T&)` 形态（数据面 `Channel<T, Cap>`）。
template <typename C, typename T, typename = void>
struct ChannelHasRecvOut : std::false_type {};

template <typename C, typename T>
struct ChannelHasRecvOut<
    C, T,
    std::void_t<decltype(std::declval<C&>().Recv(std::declval<T&>()))>>
    : std::true_type {};

/// @brief `Recv()` 返回结果对象的形态（`ContextChannel<T>`）。
template <typename C, typename T, typename = void>
struct ChannelHasRecvNoArg : std::false_type {};

template <typename C, typename T>
struct ChannelHasRecvNoArg<C, T,
                           std::void_t<decltype(std::declval<C&>().Recv())>>
    : std::true_type {};

/// @brief `TryRecv(T&)` 形态（数据面 `Channel<T, Cap>`）。
template <typename C, typename T, typename = void>
struct ChannelHasTryRecvOut : std::false_type {};

template <typename C, typename T>
struct ChannelHasTryRecvOut<
    C, T,
    std::void_t<decltype(std::declval<C&>().TryRecv(std::declval<T&>()))>>
    : std::true_type {};

/// @brief `TryRecv()` 返回结果对象的形态（`ContextChannel<T>`）。
template <typename C, typename T, typename = void>
struct ChannelHasTryRecvNoArg : std::false_type {};

template <typename C, typename T>
struct ChannelHasTryRecvNoArg<
    C, T, std::void_t<decltype(std::declval<C&>().TryRecv())>>
    : std::true_type {};

}  // namespace detail

/**
 * @brief 检测 `C&` 是否可接收：`Recv(T&)` 或 `Recv()` 任一成立。
 *
 * 两种形态分别对应数据面 `Channel<T, Cap>` 与旧 `ContextChannel<T>`；
 * 允许“任一成立”而不是要求同时具备，是因为统一的接收 API 不在本任务
 * 范围内，强行要求会制造无意义的适配层。
 */
template <typename C, typename T>
struct has_recv
    : std::integral_constant<bool,
                             detail::ChannelHasRecvOut<C, T>::value ||
                                 detail::ChannelHasRecvNoArg<C, T>::value> {};

/** @brief 检测 `C&` 是否可非阻塞接收：`TryRecv(T&)` 或 `TryRecv()`。 */
template <typename C, typename T>
struct has_try_recv
    : std::integral_constant<
          bool, detail::ChannelHasTryRecvOut<C, T>::value ||
                    detail::ChannelHasTryRecvNoArg<C, T>::value> {};

/** @brief 检测 `C&` 是否可调用 `Close()`；不约束返回类型。 */
template <typename C, typename = void>
struct has_close : std::false_type {};

template <typename C>
struct has_close<C, std::void_t<decltype(std::declval<C&>().Close())>>
    : std::true_type {};

/**
 * @brief 综合能力约束：`C` 对元素 `T` 是否像一个 Channel。
 *
 * 五项能力必须**同时**可调用；返回值类型、是否 `noexcept`、是否 `const`
 * 均不参与判定（与现有两族通道的差异兼容）。
 */
template <typename C, typename T>
struct is_channel_like
    : std::integral_constant<bool, has_send<C, T>::value &&
                                       has_try_send<C, T>::value &&
                                       has_recv<C, T>::value &&
                                       has_try_recv<C, T>::value &&
                                       has_close<C>::value> {};

/**
 * @brief Channel 族的 CRTP 契约基类（空类型，零虚函数、零数据成员）。
 *
 * @tparam Derived 派生通道类型（CRTP）。
 * @tparam T       元素类型。
 *
 * ## 契约
 *
 * `Derived` 必须提供可调用的 `Send(T)`、`TrySend(T)`、`Recv(...)`、
 * `TryRecv(...)`、`Close()`（`Recv`/`TryRecv` 接受带 out 参数或无参两种
 * 形态之一，见 `has_recv`/`has_try_recv`）。
 *
 * ## 为什么 static_assert 在 self() 里
 *
 * CRTP 基类在派生类定义处就会被实例化，此时 `Derived` 仍是不完整类型，
 * `decltype` 探测不到任何成员；若把断言放在类作用域会无条件失败。放进
 * `self()` 函数体后，首次实例化 `self()` 时 `Derived` 已完整。测试里另有
 * 对完整类型的直接断言（`is_channel_like<Channel<int, 0>, int>` 等）。
 *
 * ## 为什么基类不提供转发方法
 *
 * 两族通道连 `Recv` 的签名都不同（`Recv(T&)` vs 无参返回结果对象），返回
 * 类型也不同（`FastStatus` vs `ContextChannel*Result`）。任何统一转发都
 * 必须选边：选 `FastStatus` 会丢掉 `kAlreadyClosed`/`kCancelled`/
 * `kDeadlineExceeded` 等状态，选结果对象则改变 `Channel` 现有 API 的静态
 * 类型并引入构造开销。故基类只提供 `self()`，**不新增、不改名、不包装**
 * 任何收发方法。
 */
template <typename Derived, typename T>
class ChannelBase {
 protected:
  ChannelBase() noexcept = default;
  ~ChannelBase() noexcept = default;
  ChannelBase(const ChannelBase&) noexcept = default;
  ChannelBase& operator=(const ChannelBase&) noexcept = default;

 public:
  /**
   * @brief 返回派生类引用（CRTP 下行转换）。
   *
   * @return `static_cast<Derived&>(*this)`；调用点内联后无运行时开销。
   *
   * @note 首次实例化时校验 `is_channel_like<Derived, T>`；不满足则编译期
   *       报错，错误消息即下方 static_assert 文本。
   */
  Derived& self() noexcept {
    static_assert(is_channel_like<Derived, T>::value,
                  "Derived must provide Send/TrySend/Recv/TryRecv/Close");
    return static_cast<Derived&>(*this);
  }

  /// @brief 返回 const 派生类引用；契约校验同非 const 版本。
  const Derived& self() const noexcept {
    static_assert(is_channel_like<Derived, T>::value,
                  "Derived must provide Send/TrySend/Recv/TryRecv/Close");
    return static_cast<const Derived&>(*this);
  }
};

}  // namespace go2cpp
