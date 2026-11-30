/**
 * @file concurrency/select.hpp
 * @brief Go 风格 select 语义（模板，header-only）。
 *
 * ## 模块定位
 *
 * 本文件是 `Select` 语义的**唯一**定义处：类型擦除值（`SelectValue`）、
 * 转换中介（`SelectCaster`）、候选分支（`SelectCase`）、结构化结果
 * （`SelectResult`）、运行期等待节点（`SelectWaitState` / `SelectProbe`）、
 * 锁集（`SelectLockEntry` / `SelectLockSet`）以及分支构造器
 * （`RecvCase` / `SendCase` / `DefaultCase` / `DoneCase` / `AfterCase`）
 * 与 `Select` 主入口都在这里。
 *
 * ## 与 Channel 的关系
 *
 * `ContextChannel` 通过包含本头获得 select 等待节点类型；本头对
 * `ContextChannel` / `SendOnlyChannel` / `RecvOnlyChannel` 只做前置声明，
 * 分支构造器是模板，实例化点要求这几个类的完整定义（由
 * `context_channel.hpp` 提供）。这样两个头不形成循环包含。
 *
 * ## 阅读建议
 *
 * 先看 `ContextChannelStatus` 与 `SelectProbe` 建立「试探结果」心智模型；
 * 再看 `SelectWaitState` 的「单赢家」提交协议；最后看 `Select` 主循环的
 * 「轮询 → 登记 → park」三步。
 *
 * ## 边界与陷阱
 *
 * - 一次 select 最多一个 case 提交成功（`SelectWaitState` 负责）；
 * - 内建 channel case 对不可复制 `T` 显式标记 `unsupported`；
 * - `DoneCase` / `AfterCase` 依赖 `SelectCase::arm/disarm` 成对调用，
 *   漏掉 disarm 会泄漏回调或定时器；
 * - `AfterCase(ContextDuration)` 通过 `detail::SaturatingDeadline` 换算
 *   绝对时刻，避免溢出。
 */
#pragma once

#include "go2cpp/concurrency/context.hpp"
#include "go2cpp/concurrency/core/parking_condition.hpp"
#include "go2cpp/concurrency/core/timer.hpp"
#include "go2cpp/error.hpp"

#include <algorithm>
#include <any>
#include <array>
#include <chrono>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace go2cpp {

// 本头只前置声明通道类型：分支构造器是模板，实例化时要求完整定义。
// `ContextChannelPtr` 原先定义在 context_channel.hpp，随 select 语义一起
// 迁移到这里，保证 channel_data_plane.hpp / context_channel.hpp 的包含顺序无关。
template <typename T>
class ContextChannel;
template <typename T>
class SendOnlyChannel;
template <typename T>
class RecvOnlyChannel;

// 新数据面 `Channel<T, Cap>`（concurrency/channel_data_plane.hpp）同样复用本文件的
// `SelectCase` / `Select`：它与 `ContextChannel` 共用同一套
// `SelectWaitState` / `SelectProbe` / `detail::SelectLockSet` 协议，只是同名
// 的 `RecvCase`/`SendCase` 重载定义在 channel_data_plane.hpp（那里有 FastStatus 与
// Channel 的完整定义，本文件不能反向包含它）。**不存在第二套 Select API。**


/**
 * @brief Channel/Select 操作结果状态。
 * @details kReady 表示成功，kClosed 表示已关闭读取，其他状态描述取消、
 *          超时、空通道和参数错误。
 */
enum class ContextChannelStatus {
  kReady = 0,
  kWouldBlock,
  kClosed,
  kAlreadyClosed,
  kCancelled,
  kDeadlineExceeded,
  kTimedOut,
  kNil,
  kInvalid,
  /// @brief 需要受管 Scheduler 才能 park，但当前上下文没有（典型：手动 Fiber）。
  kNoScheduler,
};

/** @brief 创建 nil channel 错误。
 * @return 进程级共享的 nil channel 错误；只读，调用方不需释放。
 */
ErrorPtr ChannelNilError() noexcept;

// SelectValue 是 select 结果使用的共享类型擦除载体。它不要求实际值可复制，
// 用户可以通过 Get/Take 或 SelectCaster 将它转换成自己的业务类型。
/**
 * Select 结果的类型擦除值。
 *
 * 依赖：内部 Concept/Holder 保存实际对象，std::any 仅作为兼容桥；对上层
 * 提供类型查询、只读 Get、独占 Take 和安全 As 转换。对象可在线程/Fiber
 * 间共享，但只有唯一持有者才能 Take move-only 值。
 */
class SelectValue final {
 private:
  // ---- 小对象内联存储 -------------------------------------------------
  // ≤8 字节且 trivially copyable 的值（int / 指针 / 枚举 / 小 POD）直接
  // 存放在 SelectValue 内部，select 命中路径不再 make_shared，省掉一次
  // 堆分配与原子引用计数。更大或非平凡类型仍走 shared_ptr<Concept> 堆
  // 路径，行为与旧实现一致。
  //
  // 选 trivially copyable 而不是「nothrow move」：内联对象的复制/移动
  // 可以安全地按字节完成，SelectValue 的「可复制、可共享」语义不变；
  // move-only 的小对象仍然走堆路径，避免复制时无法深拷贝。
  static constexpr std::size_t kInlineSize = 8;
  static constexpr std::size_t kInlineAlign = 8;

  struct InlineOps {
    const std::type_info& (*type)() noexcept;
    std::any (*to_any)(const void*);
    void (*copy)(void*, const void*) noexcept;
    void (*move)(void*, void*) noexcept;
  };

  template <typename T>
  struct InlineStorage {
    static const InlineOps& Ops() noexcept {
      // 每个 T 一份；首次构造后只读。From 只在 case 构造/命中时调用一次，
      // 一次函数内 static 的初始化守卫开销可忽略。
      static const InlineOps ops = [] {
        InlineOps value{};
        value.type = []() noexcept -> const std::type_info& {
          return typeid(T);
        };
        value.to_any = [](const void* data) -> std::any {
          return std::any(*static_cast<const T*>(data));
        };
        value.copy = [](void* dst, const void* src) noexcept {
          ::new (dst) T(*static_cast<const T*>(src));
        };
        value.move = [](void* dst, void* src) noexcept {
          ::new (dst) T(std::move(*static_cast<T*>(src)));
        };
        return value;
      }();
      return ops;
    }
  };

  template <typename T>
  static constexpr bool kInlineEligible =
      sizeof(T) <= kInlineSize && alignof(T) <= kInlineAlign &&
      std::is_trivially_copyable<T>::value;

  struct Concept {
    virtual ~Concept() = default;
    virtual const std::type_info& Type() const noexcept = 0;
    virtual const void* Data() const noexcept = 0;
    virtual void* MutableData() noexcept = 0;
    virtual std::any ToAny() const = 0;
  };

  template <typename T>
  struct Holder final : Concept {
    template <typename U>
    explicit Holder(U&& value) : value(std::forward<U>(value)) {}

    const std::type_info& Type() const noexcept override { return typeid(T); }
    /// @brief 返回持有对象的只读地址。
    const void* Data() const noexcept override { return &value; }
    /// @brief 返回持有对象的可写地址。
    void* MutableData() noexcept override { return &value; }
    std::any ToAny() const override {
      if constexpr (std::is_copy_constructible<T>::value) {
        return std::any(value);
      } else {
        return {};
      }
    }

    T value;
  };

  // 兼容用户仍以 std::any 填充自定义 SelectProbe 的场景。类型信息
  // 保留在 any 中，Caster 可通过 As<T>() 取回具体值。
  struct AnyHolder final : Concept {
    explicit AnyHolder(std::any input) : value(std::move(input)) {}

    const std::type_info& Type() const noexcept override {
      return value.has_value() ? value.type() : typeid(void);
    }
    /// @brief 该 holder 不暴露裸对象地址，恒返回 nullptr。
    const void* Data() const noexcept override { return nullptr; }
    /// @brief 该 holder 不暴露可写对象地址，恒返回 nullptr。
    void* MutableData() noexcept override { return nullptr; }
    std::any ToAny() const override { return value; }

    std::any value;
  };

 public:
  SelectValue() noexcept = default;

  /// @brief 从外部值构造 SelectValue。
  template <typename T>
  static SelectValue From(T&& value) {
    using ValueType = std::decay_t<T>;
    SelectValue result;
    if constexpr (kInlineEligible<ValueType>) {
      result.m_inline_ops = &InlineStorage<ValueType>::Ops();
      ::new (static_cast<void*>(result.m_inline))
          ValueType(std::forward<T>(value));
    } else {
      result.m_value = std::make_shared<Holder<ValueType>>(
          std::forward<T>(value));
    }
    return result;
  }

  /// @brief 解析输入并构造 Any；失败时返回 false 或写错误。
  static SelectValue FromAny(std::any value) {
    if (!value.has_value()) {
      return {};
    }
    SelectValue result;
    result.m_value = std::make_shared<AnyHolder>(std::move(value));
    return result;
  }

  /// @brief 判断 Value 是否成立。
  bool HasValue() const noexcept {
    return m_inline_ops != nullptr || static_cast<bool>(m_value);
  }
  /// @brief 是否有效（可用于 if 判断）。
  explicit operator bool() const noexcept { return HasValue(); }

  /// @brief 返回类型。
  const std::type_info& Type() const noexcept {
    if (m_inline_ops != nullptr) {
      return m_inline_ops->type();
    }
    return m_value ? m_value->Type() : typeid(void);
  }

  template <typename T>
  const std::decay_t<T>* Get() const noexcept {
    using ValueType = std::decay_t<T>;
    if (m_inline_ops != nullptr) {
      if (m_inline_ops->type() != typeid(ValueType)) {
        return nullptr;
      }
      return static_cast<const ValueType*>(static_cast<const void*>(m_inline));
    }
    if (!m_value || m_value->Type() != typeid(ValueType)) {
      return nullptr;
    }
    if (const auto* value = m_value->Data()) {
      return static_cast<const ValueType*>(value);
    }
    if (const auto* any_holder = dynamic_cast<const AnyHolder*>(m_value.get())) {
      return std::any_cast<ValueType>(&any_holder->value);
    }
    return nullptr;
  }

  template <typename T>
  std::decay_t<T>* GetMutable() noexcept {
    using ValueType = std::decay_t<T>;
    if (m_inline_ops != nullptr) {
      if (m_inline_ops->type() != typeid(ValueType)) {
        return nullptr;
      }
      return static_cast<ValueType*>(static_cast<void*>(m_inline));
    }
    if (!m_value || m_value->Type() != typeid(ValueType)) {
      return nullptr;
    }
    if (auto* value = m_value->MutableData()) {
      return static_cast<ValueType*>(value);
    }
    if (auto* any_holder = dynamic_cast<AnyHolder*>(m_value.get())) {
      return std::any_cast<ValueType>(&any_holder->value);
    }
    return nullptr;
  }

  template <typename T>
  std::optional<std::decay_t<T>> As() const {
    using ValueType = std::decay_t<T>;
    const auto* value = Get<ValueType>();
    if (value) {
      if constexpr (std::is_copy_constructible<ValueType>::value) {
        try {
          return *value;
        } catch (...) {
          return std::nullopt;
        }
      } else {
        return std::nullopt;
      }
    }

    // AnyHolder 没有可移植的 void* 访问，但 std::any_cast 能保留类型安全。
    if constexpr (std::is_copy_constructible<ValueType>::value) {
      try {
        auto any_value = ToAny();
        return std::any_cast<ValueType>(std::move(any_value));
      } catch (...) {
        return std::nullopt;
      }
    } else {
      return std::nullopt;
    }
  }

  template <typename T>
  std::optional<std::decay_t<T>> Take() {
    using ValueType = std::decay_t<T>;
    if (m_inline_ops != nullptr) {
      if (m_inline_ops->type() != typeid(ValueType)) {
        return std::nullopt;
      }
      if constexpr (std::is_move_constructible<ValueType>::value) {
        return std::move(*static_cast<ValueType*>(static_cast<void*>(m_inline)));
      } else {
        return std::nullopt;
      }
    }
    if (m_value.use_count() != 1) {
      return std::nullopt;
    }
    if (auto* value = GetMutable<ValueType>()) {
      if constexpr (std::is_move_constructible<ValueType>::value) {
        try {
          return std::move(*value);
        } catch (...) {
          return std::nullopt;
        }
      } else {
        return std::nullopt;
      }
    }

    auto* any_holder = dynamic_cast<AnyHolder*>(m_value.get());
    if (!any_holder) {
      return std::nullopt;
    }
    if constexpr (std::is_move_constructible<ValueType>::value) {
      if (auto* value = std::any_cast<ValueType>(&any_holder->value)) {
        try {
          auto result = std::move(*value);
          any_holder->value.reset();
          return result;
        } catch (...) {
          return std::nullopt;
        }
      }
    }
    return std::nullopt;
  }

  // 仅用于兼容旧的 std::any 访问。不可复制对象会返回空 any。
  std::any ToAny() const {
    if (m_inline_ops != nullptr) {
      return m_inline_ops->to_any(static_cast<const void*>(m_inline));
    }
    return m_value ? m_value->ToAny() : std::any{};
  }

  // 内联对象的复制/移动必须显式做 placement new；shared_ptr 路径保持
  // 引用计数共享语义不变。
  SelectValue(const SelectValue& other) : m_value(other.m_value) {
    if (other.m_inline_ops != nullptr) {
      other.m_inline_ops->copy(m_inline, other.m_inline);
      m_inline_ops = other.m_inline_ops;
    }
  }

  SelectValue(SelectValue&& other) noexcept
      : m_value(std::move(other.m_value)) {
    if (other.m_inline_ops != nullptr) {
      other.m_inline_ops->move(m_inline, other.m_inline);
      m_inline_ops = other.m_inline_ops;
      other.m_inline_ops = nullptr;
    }
  }

  SelectValue& operator=(const SelectValue& other) {
    if (this == &other) {
      return *this;
    }
    ResetInline();
    m_value = other.m_value;
    if (other.m_inline_ops != nullptr) {
      other.m_inline_ops->copy(m_inline, other.m_inline);
      m_inline_ops = other.m_inline_ops;
    }
    return *this;
  }

  SelectValue& operator=(SelectValue&& other) noexcept {
    if (this == &other) {
      return *this;
    }
    ResetInline();
    m_value = std::move(other.m_value);
    if (other.m_inline_ops != nullptr) {
      other.m_inline_ops->move(m_inline, other.m_inline);
      m_inline_ops = other.m_inline_ops;
      other.m_inline_ops = nullptr;
    }
    return *this;
  }

  ~SelectValue() { ResetInline(); }

 private:
  /// @brief 清空内联视图。内联类型全部 trivially destructible，无需析构。
  void ResetInline() noexcept { m_inline_ops = nullptr; }

  alignas(kInlineAlign) unsigned char m_inline[kInlineSize]{};
  /// 非空表示 m_inline 里有一个已构造的内联值；空表示走 m_value。
  const InlineOps* m_inline_ops{nullptr};
  std::shared_ptr<Concept> m_value;
};

/**
 * SelectValue 的类型转换中介。
 *
 * 依赖：SelectValue 的类型擦除对象；Select/Channel 用它把不同通道的值
 * 交给统一结果。对上层提供可插拔 Cast 接口，转换失败返回空值，不把用户
 * 异常带入 select 状态机。
 */
class SelectCaster {
 public:
  virtual ~SelectCaster() = default;

  // 工厂转换器会把用户函数异常转换为空值；自定义实现也应返回失败值，
  // 不要把异常带入 select 状态机。SelectResult::Cast 还会做最后一道隔离。
  virtual SelectValue Cast(const SelectValue& source) const = 0;

  template <typename From, typename To, typename Function>
  static std::shared_ptr<const SelectCaster> Create(Function&& function);
};

using Caster = SelectCaster;

template <typename From, typename To, typename Function>
std::shared_ptr<const SelectCaster> MakeSelectCaster(Function&& function) {
  return SelectCaster::Create<From, To>(std::forward<Function>(function));
}

template <typename From, typename To, typename Function>
std::shared_ptr<const SelectCaster> MakeCaster(Function&& function) {
  return MakeSelectCaster<From, To>(std::forward<Function>(function));
}

namespace detail {

template <typename T>
struct IsOptional : std::false_type {};

template <typename T>
struct IsOptional<std::optional<T>> : std::true_type {};

template <typename From, typename To, typename Function>
class FunctionSelectCaster final : public SelectCaster {
 public:
  explicit FunctionSelectCaster(Function&& function)
      : m_function(std::forward<Function>(function)) {}

  SelectValue Cast(const SelectValue& source) const override {
    try {
      const auto* input = source.Get<From>();
      std::optional<From> copied_input;
      if (!input) {
        if constexpr (!std::is_copy_constructible<From>::value) {
          return {};
        } else {
          copied_input = source.As<From>();
          if (!copied_input.has_value()) {
            return {};
          }
          input = &*copied_input;
        }
      }
      using Result = std::invoke_result_t<Function&, const From&>;
      if constexpr (std::is_same<std::decay_t<Result>, SelectValue>::value) {
        return m_function(*input);
      } else if constexpr (IsOptional<std::decay_t<Result>>::value) {
        auto converted = m_function(*input);
        if (!converted.has_value()) {
          return {};
        }
        return SelectValue::From(std::move(*converted));
      } else {
        static_assert(std::is_constructible<To, Result>::value,
                      "SelectCaster result must construct the target type");
        return SelectValue::From(To(m_function(*input)));
      }
    } catch (...) {
      return {};
    }
  }

 private:
  mutable Function m_function;
};

template <typename From, typename To, typename Function>
std::shared_ptr<const SelectCaster> MakeFunctionSelectCaster(
    Function&& function) {
  using FunctionType = std::decay_t<Function>;
  return std::make_shared<FunctionSelectCaster<From, To, FunctionType>>(
      std::forward<Function>(function));
}

// 通道值类型来自用户代码，复制或移动时可能抛异常。异常不能穿过等待状态
// 机：调用方收到 kInvalid，注册仍可重试。错误对象构造尽力完成，失败路径
// 不能破坏通道锁不变量。
inline ErrorPtr ValueOperationError() noexcept {
  try {
    return NewError("channel value construction failed");
  } catch (...) {
    return {};
  }
}

inline ContextTimePoint SaturatingDeadline(ContextDuration timeout) noexcept {
  const auto now = std::chrono::steady_clock::now();
  if (timeout > ContextDuration::zero() &&
      now > ContextTimePoint::max() - timeout) {
    return ContextTimePoint::max();
  }
  if (timeout < ContextDuration::zero() &&
      (timeout.count() ==
           std::numeric_limits<ContextDuration::rep>::min() ||
       now < ContextTimePoint::min() - timeout)) {
    return ContextTimePoint::min();
  }
  return now + timeout;
}

}  // namespace detail

template <typename From, typename To, typename Function>
std::shared_ptr<const SelectCaster> SelectCaster::Create(Function&& function) {
  return detail::MakeFunctionSelectCaster<From, To>(
      std::forward<Function>(function));
}

/** @brief Select case 试探结果，包含可选类型擦除值。 */
struct SelectProbe {
  // 压缩布局：status 提前、两个布尔位紧随其后；std::any value 只服务
  // `SetAny` 这条旧兼容路径，内建 case 的快路径（SetValue）不再碰它 ——
  // 一次 select2 因此省掉两次 std::any 赋值/移动/析构。
  ContextChannelStatus status{ContextChannelStatus::kWouldBlock};
  bool ready{false};
  bool ok{false};
  /// @brief 兼容旧式 std::any 值；快路径不填充，SelectResult 构造时按需生成。
  std::any value;
  SelectValue typed_value;
  ErrorPtr error;

  /// @brief 把任意外部值写入 select 的发送槽；类型不可用时返回 false。
  template <typename T>
  bool SetValue(T&& input) noexcept {
    try {
      typed_value = SelectValue::From(std::forward<T>(input));
      return typed_value.HasValue();
    } catch (...) {
      typed_value = {};
      return false;
    }
  }

  /// @brief 从 std::any 写入 select 的发送槽；失败返回 false。
  bool SetAny(std::any input) noexcept {
    try {
      typed_value = SelectValue::FromAny(input);
      try {
        value = typed_value.ToAny();
      } catch (...) {
        value.reset();
      }
      return typed_value.HasValue();
    } catch (...) {
      value.reset();
      typed_value = {};
      return false;
    }
  }
};

struct SelectCase;

namespace detail {

/// @brief SendCase 的上下文：通道与待发送值裸指针（生命周期由 keepalive 持有）。
template <typename ChannelT, typename ValueT>
struct SendCaseContext {
  ChannelT* channel{nullptr};
  const ValueT* value{nullptr};
};

/// @brief SendCase 的生命周期锚点：持有 channel、待发送值和裸指针上下文。
template <typename ChannelT, typename ValueT>
struct SendCaseKeepalive {
  std::shared_ptr<ChannelT> channel;
  /// @brief 待发送值内嵌，省掉一次 make_shared 与一次引用计数。
  ValueT value{};
  SendCaseContext<ChannelT, ValueT> context;
};

class SelectWaitState;

/// @brief SelectCase 的静态虚表（每个 case 类型 × 每个 T 一份 constexpr 表）。
///
/// ## 为什么不用 std::function
/// 一次 `select2` 需要构造/析构 14 个 `std::function`（2 个 RecvCase × 7 个
/// 回调）；`bc3cf88` 实测该成本 71.5 ns / 136.5 ns（52.4%）。改成「静态表 +
/// void* 上下文」后，case 构造只剩 2 次指针写 + 1 次 keepalive 引用计数，
/// 快路径上不再有任何类型擦除对象需要构造或析构。
///
/// ## 为什么是函数指针而不是继续用 lambda
/// 无捕获 lambda 的调用与函数指针等价，但 lambda 存进 `std::function` 会触发
/// 类型擦除对象构造；直接存函数指针则连这层对象都没有。静态表在编译期
/// 常量初始化（`static constexpr`），运行期零初始化开销。
struct SelectCaseVTable {
  SelectProbe (*probe)(void* ctx);
  void (*arm)(void* ctx, const std::shared_ptr<SelectWaitState>& state,
              std::size_t index);
  void (*disarm)(void* ctx, const std::shared_ptr<SelectWaitState>& state);
  bool (*arm_checked)(void* ctx, const std::shared_ptr<SelectWaitState>& state,
                      std::size_t index);
  SelectProbe (*cancel_probe)(void* ctx);
  bool (*arm_locked)(void* ctx, const std::shared_ptr<SelectWaitState>& state,
                     std::size_t index, bool* notify);
  bool (*disarm_locked)(void* ctx,
                        const std::shared_ptr<SelectWaitState>& state);
  void (*notify_change)(void* ctx);
};

/// @brief 把 SelectValue 转成兼容 std::any；失败时返回空 any。
inline std::any SelectValueToAny(const SelectValue& value) noexcept {
  try {
    return value.ToAny();
  } catch (...) {
    return {};
  }
}

// ---- 三种通道实现共享的 arm/disarm/notify 转发器 ---------------------
// `ContextChannel<T>` / `Channel<T, Cap>` / `FiberChannel<T, Cap>` 都提供
// 同名成员，因此同一组模板即可生成各自静态表项，避免三份重复代码。
template <typename ChannelT>
inline void SelectArmRecv(void* ctx,
                          const std::shared_ptr<SelectWaitState>& state,
                          std::size_t index) {
  auto* channel = static_cast<ChannelT*>(ctx);
  if (channel != nullptr) {
    channel->ArmSelectRecv(state, index);
  }
}

template <typename ChannelT>
inline void SelectDisarm(void* ctx,
                         const std::shared_ptr<SelectWaitState>& state) {
  auto* channel = static_cast<ChannelT*>(ctx);
  if (channel != nullptr) {
    channel->DisarmSelect(state);
  }
}

template <typename ChannelT>
inline bool SelectArmRecvChecked(
    void* ctx, const std::shared_ptr<SelectWaitState>& state,
    std::size_t index) {
  auto* channel = static_cast<ChannelT*>(ctx);
  return channel == nullptr || channel->ArmSelectRecv(state, index);
}

template <typename ChannelT>
inline bool SelectArmRecvLocked(
    void* ctx, const std::shared_ptr<SelectWaitState>& state,
    std::size_t index, bool* notify) {
  auto* channel = static_cast<ChannelT*>(ctx);
  if (channel == nullptr) {
    return false;
  }
  return channel->ArmSelectRecvLocked(state, index, notify);
}

template <typename ChannelT>
inline bool SelectDisarmLocked(
    void* ctx, const std::shared_ptr<SelectWaitState>& state) {
  auto* channel = static_cast<ChannelT*>(ctx);
  return channel != nullptr && channel->DisarmSelectLocked(state);
}

template <typename ChannelT>
inline void SelectNotifyChange(void* ctx) {
  auto* channel = static_cast<ChannelT*>(ctx);
  if (channel != nullptr) {
    channel->NotifySelectChange();
  }
}

// ---- 发送 case 的接入转发器 -----------------------------------------
// 发送 case 的 `ctx` 是 `SendCaseContext<ChannelT, ValueT>`（内含 channel 与
// 待发送值两个裸指针），只有 probe/arm 系列按这个类型解引用。disarm/notify
// 若沿用接收 case 的 `SelectDisarm<ChannelT>` / `SelectNotifyChange<ChannelT>`
// （把 ctx 直接 `static_cast<ChannelT*>`），就是把 `{channel*, value*}`
// 解释成 channel 对象：在假 this 上操作通道锁与代际观察者，轻则拆不掉等待
// 节点（丢唤醒），重则在未构造的 `m_change_mutex` 上 futex 永久等待
// （实测多核 L2 反向 select 因此 40s 超时、单核因内存布局不同而不复现）。
// 这里与 `SelectArmSend*` 保持同一套上下文约定，三个通道工厂共用。
// 记录：tests/concurrency/test_select_lockorder.cpp L2。

/// @brief 发送 case 的 disarm（ctx 为 SendCaseContext，不是 channel）。
template <typename ChannelT, typename ValueT>
inline void SelectSendDisarm(void* ctx,
                             const std::shared_ptr<SelectWaitState>& state) {
  auto* send = static_cast<SendCaseContext<ChannelT, ValueT>*>(ctx);
  if (send != nullptr && send->channel != nullptr) {
    send->channel->DisarmSelect(state);
  }
}

/// @brief 发送 case 的持锁 disarm，返回是否推进了代际。
template <typename ChannelT, typename ValueT>
inline bool SelectSendDisarmLocked(
    void* ctx, const std::shared_ptr<SelectWaitState>& state) {
  auto* send = static_cast<SendCaseContext<ChannelT, ValueT>*>(ctx);
  return send != nullptr && send->channel != nullptr &&
         send->channel->DisarmSelectLocked(state);
}

/// @brief 发送 case 的代际通知（锁外调用）。
template <typename ChannelT, typename ValueT>
inline void SelectSendNotifyChange(void* ctx) {
  auto* send = static_cast<SendCaseContext<ChannelT, ValueT>*>(ctx);
  if (send != nullptr && send->channel != nullptr) {
    send->channel->NotifySelectChange();
  }
}

template <typename ChannelT, typename ValueT>
inline void SelectArmSend(void* ctx,
                          const std::shared_ptr<SelectWaitState>& state,
                          std::size_t index) {
  if constexpr (std::is_copy_constructible<ValueT>::value) {
    auto* send = static_cast<SendCaseContext<ChannelT, ValueT>*>(ctx);
    if (send->channel != nullptr) {
      send->channel->ArmSelectSend(state, index, *send->value);
    }
  } else {
    (void)ctx;
    (void)state;
    (void)index;
  }
}

template <typename ChannelT, typename ValueT>
inline bool SelectArmSendChecked(
    void* ctx, const std::shared_ptr<SelectWaitState>& state,
    std::size_t index) {
  if constexpr (std::is_copy_constructible<ValueT>::value) {
    auto* send = static_cast<SendCaseContext<ChannelT, ValueT>*>(ctx);
    return send->channel == nullptr ||
           send->channel->ArmSelectSend(state, index, *send->value);
  } else {
    (void)ctx;
    (void)state;
    (void)index;
    return true;
  }
}

template <typename ChannelT, typename ValueT>
inline bool SelectArmSendLocked(
    void* ctx, const std::shared_ptr<SelectWaitState>& state,
    std::size_t index, bool* notify) {
  if constexpr (std::is_copy_constructible<ValueT>::value) {
    auto* send = static_cast<SendCaseContext<ChannelT, ValueT>*>(ctx);
    if (send->channel == nullptr) {
      return false;
    }
    return send->channel->ArmSelectSendLocked(state, index, *send->value,
                                              notify);
  } else {
    (void)ctx;
    (void)state;
    (void)index;
    (void)notify;
    return true;
  }
}

template <typename ChannelT>
inline void SelectChannelLock(const void* key) noexcept {
  static_cast<const ChannelT*>(key)->SelectLock();
}

template <typename ChannelT>
inline void SelectChannelUnlock(const void* key) noexcept {
  static_cast<const ChannelT*>(key)->SelectUnlock();
}

// 一个 Select 调用的所有已挂起 case 共享此状态。通道操作在提交传输前必须
// 先取得它，避免两个就绪通道同时选中同一个调用者。
class SelectWaitState final {
 public:
  bool TrySelect(std::size_t index, SelectProbe probe) {
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_selected || m_cancelled) {
        return false;
      }
      m_index = index;
      m_probe = std::move(probe);
      // std::any 赋值可能分配并抛异常；只有 probe 提交成功后才发布 selected。
      m_selected = true;
    }
    m_cv.notify_one();
    return true;
  }

  static bool TrySelectPair(const std::shared_ptr<SelectWaitState>& first,
                            std::size_t first_index,
                            SelectProbe first_probe,
                            const std::shared_ptr<SelectWaitState>& second,
                            std::size_t second_index,
                            SelectProbe second_probe) {
    if (!first || !second || first == second) {
      return false;
    }
    {
      std::scoped_lock lock(first->m_mutex, second->m_mutex);
      if (first->m_selected || first->m_cancelled || second->m_selected ||
          second->m_cancelled) {
        return false;
      }
      first->m_index = first_index;
      first->m_probe = std::move(first_probe);
      second->m_index = second_index;
      second->m_probe = std::move(second_probe);
      first->m_selected = true;
      second->m_selected = true;
    }
    first->m_cv.notify_one();
    second->m_cv.notify_one();
    return true;
  }

  bool IsSelected() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_selected;
  }

  bool WaitFor(ContextDuration timeout, const ContextPtr& context = {}) {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_cv.wait_for(lock, timeout,
                         [this, &context] {
                           return m_selected || m_cancelled ||
                                  (context && context->IsDone());
                         });
  }

  bool Wait(const ContextPtr& context = {}) {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_cv.wait(lock, [this, &context] {
      return m_selected || m_cancelled || (context && context->IsDone());
    });
  }

  void Notify() { m_cv.notify_one(); }

  // 调用方已经选择取消、超时或其他非通道 case 后，阻止迟到的通道操作
  // 再次认领本次 select。
  bool Cancel() {
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_selected) {
        return false;
      }
      m_cancelled = true;
    }
    m_cv.notify_one();
    return true;
  }

  bool Take(std::size_t* index, SelectProbe* probe) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_selected || m_taken) {
      return false;
    }
    *index = m_index;
    // std::any 的复制可能失败；typed_value 使用共享载体，可以在这种
    // 情况下仍然把选择结果交给用户的 Caster。
    SelectProbe copy;
    copy.ready = m_probe.ready;
    copy.ok = m_probe.ok;
    copy.status = m_probe.status;
    copy.error = m_probe.error;
    // Take 只允许成功一次，直接移动共享载体，保留 move-only 结果的所有权。
    copy.typed_value = std::move(m_probe.typed_value);
    try {
      copy.value = m_probe.value;
    } catch (...) {
      copy.value.reset();
    }
    *probe = std::move(copy);
    m_taken = true;
    return true;
  }

 private:
  mutable std::mutex m_mutex;
  core::ParkingCondition m_cv;
  bool m_selected{false};
  bool m_cancelled{false};
  bool m_taken{false};
  std::size_t m_index{static_cast<std::size_t>(-1)};
  SelectProbe m_probe;
};

// ---- select 锁集（对齐 Go selectgo 的 sellock / selunlock） ----

/// @brief 类型擦除后的一把 channel 锁：全序键 + 加/解锁函数。
///
/// 为什么需要类型擦除：`Select` 主循环在非模板的
/// `src/concurrency/channel.cpp` 里实现，拿不到 `Channel<T>` 的类型；而锁
/// 必须由 `Channel<T>` 自己的实例提供，因此把「键 + 函数指针」打包传递。
struct SelectLockEntry {
  /// @brief 全序键：channel 对象地址（生命周期内不变且唯一）。
  const void* key{nullptr};
  /// @brief 加锁；noexcept，与 ChannelSpinLock::lock 一致。
  void (*lock)(const void* key) noexcept = nullptr;
  /// @brief 解锁；必须与 lock 成对且按相反顺序调用。
  void (*unlock)(const void* key) noexcept = nullptr;

  explicit operator bool() const noexcept {
    return key != nullptr && lock != nullptr && unlock != nullptr;
  }
};

/// @brief Go `selectgo` 里 sellock 的对应物：按 channel 地址全序加锁。
///
/// ## 为什么必须排序
/// 一次 select 要同时持有全部参与 channel 的锁，「检查就绪 + 登记等待节点」
/// 才是一个原子步骤（对应 Go 的 `sellock` 之后集中处理所有 case）。若两个
/// select 以各自的 case 顺序加锁，就会形成 A→B / B→A 的锁序环：两个 goroutine
/// 各持一把锁、互等对方的另一把，永久挂起。Go 的解法是先对 hchan 指针做
/// 堆排序得到全局一致的顺序再加锁（`runtime/chan.go` 的 lockorder），这里
/// 用 `std::sort` 达到同样效果。
///
/// ## 去重
/// 同一个 channel 可以同时出现在一个 select 的两个 case 里（例如同一通道
/// 上同时收发）；ChannelSpinLock 不可重入，重复加锁会自锁。排序后相邻同键
/// 只保留一项。
///
/// ## RAII
/// 析构按加锁顺序逆序解锁；Select 的异常/提前返回路径无需手工回滚。锁函数
/// 为 noexcept，加锁过程不会抛异常留下「部分持锁」状态。
class SelectLockSet {
 public:
  /// @brief 栈上直接容纳的锁数量（常见 select 是 2–4 路，8 足够覆盖）。
  ///        超过后走堆溢出，行为与旧实现一致。
  static constexpr std::size_t kInlineCapacity = 8;

  SelectLockSet() = default;
  ~SelectLockSet() { Release(); }
  SelectLockSet(const SelectLockSet&) = delete;
  SelectLockSet& operator=(const SelectLockSet&) = delete;

  /// @brief 登记一个 channel 锁；空 entry（nil channel）被忽略。
  void Add(const SelectLockEntry& entry) {
    if (!entry) {
      return;
    }
    m_prepared = false;
    if (m_inline_count < kInlineCapacity) {
      m_inline[m_inline_count++] = entry;
    } else {
      m_overflow.push_back(entry);
    }
  }

  /// @brief 按 key 排序去重后依次加锁；重复调用是幂等的。
  void Acquire() {
    if (!m_prepared) {
      Prepare();
    }
    if (m_locked == m_unique_count) {
      return;
    }
    for (; m_locked < m_unique_count; ++m_locked) {
      const SelectLockEntry& entry = EntryAt(m_locked);
      entry.lock(entry.key);
    }
  }

  /// @brief 逆序释放已持有的锁；重复调用是幂等的。
  void Release() noexcept {
    while (m_locked > 0) {
      --m_locked;
      const SelectLockEntry& entry = EntryAt(m_locked);
      entry.unlock(entry.key);
    }
  }

  /// @brief 当前已持有的锁数量（调试与测试用）。
  std::size_t LockedCount() const noexcept { return m_locked; }

  /// @brief 去重排序后的锁数量（调试与测试用）。
  std::size_t Size() const {
    if (!m_prepared) {
      const_cast<SelectLockSet*>(this)->Prepare();
    }
    return m_unique_count;
  }

 private:
  static bool Less(const SelectLockEntry& lhs, const SelectLockEntry& rhs) {
    // P2（core v2）：`const void*` 的 `<` 只是实现定义的全序，
    // 标准不承诺跨对象比较；std::less 对指针给出严格全序。
    return std::less<const void*>{}(lhs.key, rhs.key);
  }

  static bool SameKey(const SelectLockEntry& lhs,
                      const SelectLockEntry& rhs) {
    return lhs.key == rhs.key;
  }

  const SelectLockEntry& EntryAt(std::size_t index) const {
    return m_overflow.empty() ? m_inline[index] : m_heap[index];
  }

  /// @brief 排序 + 相邻去重（同一 channel 同时出现在两个 case 里时只留一项，
  ///        ChannelSpinLock 不可重入）。内联路径不分配；只有 >8 路才用堆。
  void Prepare() {
    if (m_overflow.empty()) {
      auto* first = m_inline.data();
      auto* last = first + m_inline_count;
      std::sort(first, last, Less);
      last = std::unique(first, last, SameKey);
      m_unique_count = static_cast<std::size_t>(last - first);
    } else {
      m_heap.clear();
      m_heap.reserve(m_inline_count + m_overflow.size());
      m_heap.insert(m_heap.end(), m_inline.begin(),
                    m_inline.begin() + m_inline_count);
      m_heap.insert(m_heap.end(), m_overflow.begin(), m_overflow.end());
      std::sort(m_heap.begin(), m_heap.end(), Less);
      m_heap.erase(std::unique(m_heap.begin(), m_heap.end(), SameKey),
                   m_heap.end());
      m_unique_count = m_heap.size();
    }
    m_prepared = true;
  }

  // 故意不做值初始化：probe 一次命中的快路径从不读这些槽位（Add 只写
  // [0, m_inline_count)，Prepare 只读同一区间）。每次 Select 构造
  // SelectLockSet 时省掉 8*24=192 B 的 memset（约 2–4 ns），且不改变
  // 任何可观察行为。
  std::array<SelectLockEntry, kInlineCapacity> m_inline;
  std::size_t m_inline_count{0};
  std::vector<SelectLockEntry> m_overflow;
  std::vector<SelectLockEntry> m_heap;
  std::size_t m_unique_count{0};
  std::size_t m_locked{0};
  bool m_prepared{true};
};

}  // namespace detail

template <typename T>
using ContextChannelPtr = std::shared_ptr<ContextChannel<T>>;

/**
 * Select 的一个候选分支。
 *
 * probe 用于非阻塞探测；arm/disarm 分别登记和撤销等待节点；is_default
 * 表示默认分支。Select 会保证最多一个 case 提交成功，unsupported 用于
 * 显式报告当前值类型不满足内建通道 select 的约束。
 */
struct SelectCase {
  /// @brief 静态虚表；nullptr 表示空 case。
  const detail::SelectCaseVTable* vtable{nullptr};
  /// @brief 虚表函数的上下文（case 数据裸地址），生命周期由 keepalive 保证。
  void* ctx{nullptr};
  /// @brief 内建 channel case 的 select 锁集入口（非模板主循环用它加锁）。
  detail::SelectLockEntry lock_entry;
  /// @brief 生命周期锚点：vtable 函数只使用裸指针，对象存活由本字段保证。
  std::shared_ptr<void> keepalive{nullptr};
  bool is_default{false};
  bool unsupported{false};

  bool HasProbe() const noexcept {
    return vtable != nullptr && vtable->probe != nullptr;
  }
  bool HasArm() const noexcept {
    return vtable != nullptr && vtable->arm != nullptr;
  }
  bool HasArmChecked() const noexcept {
    return vtable != nullptr && vtable->arm_checked != nullptr;
  }
  bool HasCancelProbe() const noexcept {
    return vtable != nullptr && vtable->cancel_probe != nullptr;
  }
  bool HasArmLocked() const noexcept {
    return vtable != nullptr && vtable->arm_locked != nullptr;
  }
  bool HasDisarmLocked() const noexcept {
    return vtable != nullptr && vtable->disarm_locked != nullptr;
  }
  bool HasDisarm() const noexcept {
    return vtable != nullptr && vtable->disarm != nullptr;
  }
  bool HasNotifyChange() const noexcept {
    return vtable != nullptr && vtable->notify_change != nullptr;
  }

  /// @brief 是否有效（可用于 if 判断）。
  explicit operator bool() const noexcept {
    return HasProbe() || is_default || HasArm() || HasArmChecked() ||
           unsupported;
  }
};

/**
 * Select 的结构化结果。
 *
 * index 是选中的 case 下标，selected 表示是否有分支完成，status/error
 * 表示通道或超时/取消结果；typed_value 保留不可复制值的类型擦除对象。
 */
struct SelectResult {
  static constexpr std::size_t kNoSelection = static_cast<std::size_t>(-1);

  std::size_t index{kNoSelection};
  bool selected{false};
  bool ok{false};
  std::any value;
  ContextChannelStatus status{ContextChannelStatus::kWouldBlock};
  ErrorPtr error;
  SelectValue typed_value;

  SelectResult() = default;
  SelectResult(std::size_t result_index, bool result_selected,
               bool result_ok, std::any result_value,
               ContextChannelStatus result_status, ErrorPtr result_error,
               SelectValue result_typed_value = {})
      : index(result_index),
        selected(result_selected),
        ok(result_ok),
        value(std::move(result_value)),
        status(result_status),
        error(std::move(result_error)),
        typed_value(std::move(result_typed_value)) {}

  /// @brief 从 probe 一次搬入（快路径）：probe 阶段不再构造 std::any，
  ///        只有真正返回给用户时才生成一次，保持 `SelectResult::value`
  ///        对旧代码可见（inline 小值无堆分配）。
  SelectResult(std::size_t result_index, bool result_selected, bool result_ok,
               SelectProbe&& probe)
      : index(result_index),
        selected(result_selected),
        ok(result_ok),
        value(probe.value.has_value()
                  ? std::move(probe.value)
                  : detail::SelectValueToAny(probe.typed_value)),
        status(probe.status),
        error(std::move(probe.error)),
        typed_value(std::move(probe.typed_value)) {}

  /// @brief 是否有效（可用于 if 判断）。
  explicit operator bool() const noexcept { return selected; }

  template <typename T>
  std::optional<std::decay_t<T>> Value() const {
    using ValueType = std::decay_t<T>;
    // std::any 只能保存可复制值；对 move-only 类型不要实例化
    // std::any_cast<T>()，调用方可使用 SelectResult::TakeValue<T>()。
    if constexpr (!std::is_copy_constructible<ValueType>::value) {
      return std::nullopt;
    } else {
      if (!value.has_value()) {
        return typed_value.As<ValueType>();
      }
      try {
        return std::any_cast<ValueType>(value);
      } catch (...) {
        return typed_value.As<ValueType>();
      }
    }
  }

  /// @brief 返回 select 结果内部保存的类型擦除值。
  const SelectValue& ValueObject() const noexcept { return typed_value; }

  template <typename T>
  std::optional<std::decay_t<T>> TypedValue() const {
    return typed_value.As<T>();
  }

  template <typename T>
  std::optional<std::decay_t<T>> TakeValue() {
    return typed_value.Take<T>();
  }

  template <typename T>
  std::optional<T> Cast(const SelectCaster& caster) const {
    if (!typed_value.HasValue()) {
      return std::nullopt;
    }
    try {
      return caster.Cast(typed_value).As<T>();
    } catch (...) {
      return std::nullopt;
    }
  }

  template <typename T>
  std::optional<T> Cast(
      const std::shared_ptr<const SelectCaster>& caster) const {
    if (!caster) {
      return std::nullopt;
    }
    return Cast<T>(*caster);
  }
};

namespace detail {

// ---- ContextChannel<T> 的 select case 静态表项 ----------------------
template <typename T>
inline SelectProbe ContextRecvProbe(void* ctx) {
  auto* raw = static_cast<ContextChannel<T>*>(ctx);
  if (raw == nullptr) {
    SelectProbe probe;
    probe.ready = true;
    probe.status = ContextChannelStatus::kNil;
    probe.error = ChannelNilError();
    return probe;
  }
  auto value = raw->TryRecv();
  if (!value.ready) {
    return SelectProbe{};
  }
  SelectProbe probe;
  probe.ready = true;
  probe.ok = value.ok;
  probe.status = value.status;
  probe.error = value.error;
  if (value.value.has_value()) {
    if (!probe.SetValue(std::move(*value.value))) {
      probe.ok = false;
      probe.status = ContextChannelStatus::kInvalid;
      probe.error = ValueOperationError();
    }
  }
  return probe;
}

template <typename T>
inline SelectProbe ContextSendProbe(void* ctx) {
  auto* send = static_cast<SendCaseContext<ContextChannel<T>, T>*>(ctx);
  if constexpr (!std::is_copy_constructible<T>::value) {
    SelectProbe probe;
    probe.ready = true;
    probe.status = ContextChannelStatus::kInvalid;
    probe.error = ValueOperationError();
    return probe;
  } else {
    if (send->channel == nullptr) {
      SelectProbe probe;
      probe.ready = true;
      probe.status = ContextChannelStatus::kNil;
      probe.error = ChannelNilError();
      return probe;
    }
    auto send_result = send->channel->TrySend(*send->value);
    if (send_result.status == ContextChannelStatus::kWouldBlock) {
      return SelectProbe{};
    }
    SelectProbe probe;
    probe.ready = true;
    probe.ok = send_result.Ok();
    probe.status = send_result.status;
    probe.error = send_result.error;
    return probe;
  }
}

}  // namespace detail

/// @brief 构造 select 的接收分支。
template <typename T>
SelectCase RecvCase(const ContextChannelPtr<T>& channel) {
  using ChannelT = ContextChannel<T>;
  // 每个 T 一份静态表：常量初始化，运行期零构造成本。
  static constexpr detail::SelectCaseVTable kVTable = {
      &detail::ContextRecvProbe<T>,
      &detail::SelectArmRecv<ChannelT>,
      &detail::SelectDisarm<ChannelT>,
      &detail::SelectArmRecvChecked<ChannelT>,
      nullptr,
      &detail::SelectArmRecvLocked<ChannelT>,
      &detail::SelectDisarmLocked<ChannelT>,
      &detail::SelectNotifyChange<ChannelT>};
  ContextChannel<T>* raw = channel.get();
  SelectCase result;
  result.vtable = &kVTable;
  result.ctx = raw;
  result.lock_entry = detail::SelectLockEntry{
      raw != nullptr ? raw->SelectLockKey() : nullptr,
      &detail::SelectChannelLock<ChannelT>,
      &detail::SelectChannelUnlock<ChannelT>};
  result.unsupported = !std::is_copy_constructible<T>::value;
  result.keepalive = channel;
  return result;
}
/// @brief 构造 select 的发送分支。
template <typename T>
SelectCase SendCase(const ContextChannelPtr<T>& channel, T value) {
  using ChannelT = ContextChannel<T>;
  static constexpr detail::SelectCaseVTable kVTable = {
      &detail::ContextSendProbe<T>,
      &detail::SelectArmSend<ChannelT, T>,
      &detail::SelectSendDisarm<ChannelT, T>,
      &detail::SelectArmSendChecked<ChannelT, T>,
      nullptr,
      &detail::SelectArmSendLocked<ChannelT, T>,
      &detail::SelectSendDisarmLocked<ChannelT, T>,
      &detail::SelectSendNotifyChange<ChannelT, T>};
  // 值内嵌在锚点里：一次 make_shared 同时锚定通道与待发送值。
  auto keep = std::make_shared<detail::SendCaseKeepalive<ChannelT, T>>();
  keep->channel = channel;
  keep->value = std::move(value);
  keep->context.channel = channel.get();
  keep->context.value = &keep->value;
  ContextChannel<T>* raw = channel.get();
  SelectCase result;
  result.vtable = &kVTable;
  result.ctx = &keep->context;
  result.lock_entry = detail::SelectLockEntry{
      raw != nullptr ? raw->SelectLockKey() : nullptr,
      &detail::SelectChannelLock<ChannelT>,
      &detail::SelectChannelUnlock<ChannelT>};
  result.unsupported = !std::is_copy_constructible<T>::value;
  result.keepalive = std::move(keep);
  return result;
}
/// @brief 构造只接收视图上的 select 接收分支。
template <typename T>
SelectCase RecvCase(const RecvOnlyChannel<T>& channel) {
  return RecvCase(channel.m_channel);
}

/// @brief 构造只发送视图上的 select 发送分支。
template <typename T>
SelectCase SendCase(const SendOnlyChannel<T>& channel, T value) {
  return SendCase(channel.m_channel, std::move(value));
}

namespace detail {

/// @brief DefaultCase 的静态表项：只有 probe，恒返回就绪。
inline SelectProbe DefaultCaseProbe(void* /*ctx*/) {
  SelectProbe probe;
  probe.ready = true;
  probe.ok = true;
  probe.status = ContextChannelStatus::kReady;
  return probe;
}

inline constexpr SelectCaseVTable kDefaultCaseVTable{
    &DefaultCaseProbe, nullptr, nullptr, nullptr,
    nullptr,           nullptr, nullptr, nullptr};

}  // namespace detail

/// @brief 构造 select 的 default 分支，无就绪分支时立即命中。
inline SelectCase DefaultCase() {
  SelectCase result;
  result.vtable = &detail::kDefaultCaseVTable;
  result.is_default = true;
  return result;
}

namespace detail {

/**
 * @brief 一次 `Select` 调用期间，非通道 case 的「可撤销注册」登记表。
 *
 * ## 定位
 * `DoneCase` / `AfterCase` 不是 channel：它们靠 `SelectCase::arm` 注册一个外部
 * 事件源、靠 `SelectCase::disarm` 撤销。arm 与 disarm 之间**只有**
 * `SelectWaitState` 这一个共同参数，因此需要一张以它为键的登记表，把「注册时
 * 拿到的句柄」交给「撤销时使用」。本表就是那张表，回调 id 与 Timer 句柄共用。
 *
 * ## 为什么不能用 case 内的单个槽位
 * `Select` 在没有任何分支获胜时会**重新 arm**（`src/concurrency/channel.cpp`
 * 的主循环），同一个 `wait_state` 会被反复使用；同一个 `SelectCase` 对象也可能
 * 被多个线程共享（case 表按值传入，且内部全是 const 可调用的 `std::function`）。
 * 单槽位在并发使用时会互相覆盖，导致 disarm 删错 id —— 前一个回调永远留在
 * `Done` 上，每调用一次 select 就泄漏一个回调。
 *
 * ## 并发/失败语义
 * 所有方法内部加锁；同一个键的 arm/disarm 由同一次 Select 调用发起（同一线程），
 * 不同 Select 的键不同。`Take*` 对不存在的键返回空值 —— `Select` 的回滚路径会对
 * **所有** case 调 disarm（包括从未 arm 成功的），这必须是无害的。
 */
class SelectCaseRegistry final {
 public:
  /** @brief 登记 Done 回调 id；同一键上的旧值由调用方先 Take 清理。
   * @param key [in] 等待状态地址，用作登记键；不得为空。
   * @param id [in] DoneSignal 回调 id；0 也允许（表示无需清理）。
   */
  void StoreCallback(const void* key, DoneSignal::CallbackId id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_callbacks[key] = id;
  }

  /** @brief 取走并删除回调 id；键不存在返回 0（0 是 DoneSignal 的无效哨兵）。
   * @param key [in] 登记键；不存在时不修改。
   * @return 取走的回调 id；键不存在返回 0（DoneSignal 的无效哨兵）。
   */
  DoneSignal::CallbackId TakeCallback(const void* key) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_callbacks.find(key);
    if (found == m_callbacks.end()) {
      return 0;
    }
    const DoneSignal::CallbackId id = found->second;
    m_callbacks.erase(found);
    return id;
  }

  /** @brief 登记定时器句柄；同一键上的旧句柄由调用方先 Take 取消。
   * @param key [in] 登记键；不得为空。
   * @param timer [in] 定时器共享指针；可为空（表示不登记）。
   */
  void StoreTimer(const void* key, std::shared_ptr<core::Timer> timer) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_timers[key] = std::move(timer);
  }

  /** @brief 取走并删除定时器句柄；键不存在返回空指针。
   * @param key [in] 登记键。
   * @return 取走的定时器句柄；键不存在返回空指针。
   */
  std::shared_ptr<core::Timer> TakeTimer(const void* key) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_timers.find(key);
    if (found == m_timers.end()) {
      return {};
    }
    auto timer = std::move(found->second);
    m_timers.erase(found);
    return timer;
  }

 private:
  std::mutex m_mutex;  ///< 保护两张表；arm/disarm 可能来自不同线程
  /// wait_state → Done 回调 id；arm 写入、disarm 取走
  std::unordered_map<const void*, DoneSignal::CallbackId> m_callbacks;
  /// wait_state → 已排程的 Timer；持有句柄避免 arm 返回后析构即取消
  std::unordered_map<const void*, std::shared_ptr<core::Timer>> m_timers;
};

/** @brief 构造「ctx 已取消」的探测结果；probe 与 Done 回调共用同一份语义。
 * @param ctx [in] 取消上下文；可为空，空表示永远不就绪。
 * @return 探测结果；ctx 已取消时 ok=true、状态 kCancelled，错误取 ctx->Err()。
 */
inline SelectProbe CancelledProbe(const ContextPtr& ctx) {
  SelectProbe probe;
  probe.ready = true;
  probe.ok = false;
  probe.status = ContextChannelStatus::kCancelled;
  const auto err = ctx ? ctx->Err() : ErrorPtr{};
  probe.error = err ? err : CanceledError();
  return probe;
}

/** @brief 构造「计时器到期」的探测结果；probe 与 Timer 回调共用。 */
inline SelectProbe TimerFiredProbe() {
  SelectProbe probe;
  probe.ready = true;
  probe.ok = true;
  probe.status = ContextChannelStatus::kReady;
  return probe;
}

}  // namespace detail

/**
 * @brief 构造 `case <-ctx.Done()` 的 select 分支。
 *
 * ## 步骤
 * step1. `probe`：`ctx->IsDone()` 为真时返回就绪，状态 `kCancelled`，错误取
 *        `ctx->Err()`（取消原因为空时退化为 `CanceledError()`）；
 * step2. `arm`：`ctx->Done().AddCallback(...)` 注册回调，回调里只做
 *        `wait_state->TrySelect(index, CancelledProbe(ctx))`；返回的回调 id
 *        存进共享登记表（见 `detail::SelectCaseRegistry`），键是本次 Select 的
 *        `wait_state`；
 * step3. `disarm`：从登记表取回 id 并 `RemoveCallback`，然后删除表项。
 *
 * ## 并发/失败语义
 * - `ctx` 为空时永远不就绪（对齐 Go 的 nil channel）；只有这一个分支的 `Select`
 *   会永久等待，调用方需自行保证非空；
 * - 取消与就绪 channel 同时可选中时，由 `Select` 的轮转探测决定赢家，与 Go 的
 *   随机选择一致，**不保证** context 优先；
 * - arm 时若 `ctx` 已取消，`AddCallback` 会同步执行回调并返回 0，此时 disarm 不再
 *   调用 `RemoveCallback`（0 是无效 id）；
 * - 漏掉 disarm 会让每次 select 在 `Done` 上留下一个永不触发的回调，长期运行等于
 *   按调用次数泄漏内存，因此 disarm 必须与 arm 成对。
 * @param ctx [in] 取消上下文；可为空（对齐 Go 的 nil channel，永远不就绪）。
 * @return 带 probe/arm/disarm 的 SelectCase；disarm 必须与 arm 成对调用，否则泄漏 Done 回调。
 */
namespace detail {

/// @brief DoneCase 的上下文：取消上下文 + arm/disarm 登记表。
struct DoneCaseState {
  ContextPtr context;
  std::shared_ptr<SelectCaseRegistry> registry;
};

inline SelectProbe DoneCaseProbe(void* ctx) {
  auto* state = static_cast<DoneCaseState*>(ctx);
  if (state->context && state->context->IsDone()) {
    return CancelledProbe(state->context);
  }
  return SelectProbe{};
}

inline void DoneCaseArm(void* ctx,
                        const std::shared_ptr<SelectWaitState>& wait_state,
                        std::size_t index) {
  auto* state = static_cast<DoneCaseState*>(ctx);
  // step2.1: Select 重试会复用同一个 wait_state，先清掉上一轮残留的 id，
  //          否则旧回调既不会被触发也不会被移除。
  const auto previous = state->registry->TakeCallback(wait_state.get());
  if (state->context && previous != 0) {
    state->context->Done().RemoveCallback(previous);
  }
  if (!state->context) {
    return;
  }
  // step2.2: 回调在 Done 完成时由 Signal 在锁外调用，且 Done 状态先发布，
  //          所以这里读 ctx->Err() 拿到的一定是最终原因。
  const ContextPtr context = state->context;
  const auto id = context->Done().AddCallback([context, wait_state, index] {
    try {
      (void)wait_state->TrySelect(index, CancelledProbe(context));
    } catch (...) {
      // 回调只负责唤醒；构造失败时 Select 侧另有错误返回路径。
    }
  });
  if (id != 0) {
    state->registry->StoreCallback(wait_state.get(), id);
  }
}

inline void DoneCaseDisarm(
    void* ctx, const std::shared_ptr<SelectWaitState>& wait_state) {
  auto* state = static_cast<DoneCaseState*>(ctx);
  const auto id = state->registry->TakeCallback(wait_state.get());
  if (state->context && id != 0) {
    state->context->Done().RemoveCallback(id);
  }
}

/// @brief 无副作用取消探测：与 probe 同一份语义。
inline SelectProbe DoneCaseCancelProbe(void* ctx) { return DoneCaseProbe(ctx); }

inline constexpr SelectCaseVTable kDoneCaseVTable{
    &DoneCaseProbe,       &DoneCaseArm, &DoneCaseDisarm,      nullptr,
    &DoneCaseCancelProbe, nullptr,      nullptr,              nullptr};

}  // namespace detail

inline SelectCase DoneCase(const ContextPtr& ctx) {
  auto state = std::make_shared<detail::DoneCaseState>();
  state->context = ctx;
  state->registry = std::make_shared<detail::SelectCaseRegistry>();
  SelectCase result;
  result.vtable = &detail::kDoneCaseVTable;
  result.ctx = state.get();
  result.keepalive = std::move(state);
  return result;
}

/**
 * @brief 构造 `case <-time.After(d)` 的 select 分支。
 *
 * ## 步骤
 * step1. `probe`：`steady_clock::now() >= deadline` 即就绪（等价于 Go 的
 *        `time.After` 已经触发），命中结果 `ok=true`、`status=kReady`；
 * step2. `arm`：`core::TimerService::Default().Schedule(deadline, cb)` 排程一次性
 *        定时器，回调里 `wait_state->TrySelect(index, TimerFiredProbe())`；
 *        **Timer 句柄存进 `std::shared_ptr` 登记表**——局部 `Timer` 在 arm 返回时
 *        析构，而析构等价于 Cancel，回调将永远不会触发，这是最容易踩的坑；
 * step3. `disarm`：取回 `Timer` 并 `Cancel()`，然后删除表项。
 *
 * ## 并发/失败语义
 * - 传入过去的 deadline 时 probe 立即就绪，不会排程任何定时器（无泄漏）；
 * - 定时器回调可能已经进入执行队列，`Cancel()` 只能撤销尚未执行的触达；此时
 *   回调里的 `TrySelect` 会因状态已被其他分支选中或已取消而返回 false；
 * - `TimerService::Default()` 已停止时 `Schedule` 抛异常，`Select` 会按注册失败
 *   走统一回滚路径并返回 `kInvalid`；
 * - 未 disarm 的 `Timer` 会一直挂在服务队列里直到到期（`PendingCount()` 可见），
 *   大批量使用必须依靠 disarm 取消。
 * @param deadline [in] 绝对触发时刻（steady_clock 时间轴）。
 * @return 定时器 SelectCase；过去时刻在 probe 阶段即就绪，不会排程定时器。
 */
namespace detail {

/// @brief AfterCase 的上下文：绝对截止时刻 + 定时器登记表。
struct AfterCaseState {
  ContextTimePoint deadline{};
  std::shared_ptr<SelectCaseRegistry> registry;
};

inline SelectProbe AfterCaseProbe(void* ctx) {
  auto* state = static_cast<AfterCaseState*>(ctx);
  if (std::chrono::steady_clock::now() >= state->deadline) {
    return TimerFiredProbe();
  }
  return SelectProbe{};
}

inline void AfterCaseArm(void* ctx,
                         const std::shared_ptr<SelectWaitState>& wait_state,
                         std::size_t index) {
  auto* state = static_cast<AfterCaseState*>(ctx);
  // step2.1: Select 重试复用 wait_state，先把上一轮没撤掉的定时器取消。
  if (auto previous = state->registry->TakeTimer(wait_state.get())) {
    previous->Cancel();
  }
  // step2.2: Timer 必须由 shared_ptr 持有到 disarm；局部变量析构即取消。
  auto timer = std::make_shared<core::Timer>(
      core::TimerService::Default().Schedule(state->deadline,
                                             [wait_state, index] {
                                               try {
                                                 (void)wait_state->TrySelect(
                                                     index, TimerFiredProbe());
                                               } catch (...) {
                                                 // 已由其他分支获胜。
                                               }
                                             }));
  state->registry->StoreTimer(wait_state.get(), std::move(timer));
}

inline void AfterCaseDisarm(
    void* ctx, const std::shared_ptr<SelectWaitState>& wait_state) {
  auto* state = static_cast<AfterCaseState*>(ctx);
  if (auto timer = state->registry->TakeTimer(wait_state.get())) {
    timer->Cancel();
  }
}

inline constexpr SelectCaseVTable kAfterCaseVTable{
    &AfterCaseProbe, &AfterCaseArm, &AfterCaseDisarm, nullptr,
    nullptr,         nullptr,       nullptr,          nullptr};

}  // namespace detail

inline SelectCase AfterCase(std::chrono::steady_clock::time_point deadline) {
  auto state = std::make_shared<detail::AfterCaseState>();
  state->deadline = deadline;
  state->registry = std::make_shared<detail::SelectCaseRegistry>();
  SelectCase result;
  result.vtable = &detail::kAfterCaseVTable;
  result.ctx = state.get();
  result.keepalive = std::move(state);
  return result;
}

/** @brief `AfterCase` 的相对时长版本，等价 Go 的 `time.After(d)`。
 * @param timeout [in] 相对时长；<=0 时立即就绪。
 * @return 等价于 AfterCase(now + timeout)；定时器句柄由内部登记表持有到 disarm。
 */
inline SelectCase AfterCase(ContextDuration timeout) {
  return AfterCase(detail::SaturatingDeadline(timeout));
}

namespace detail {
/// @brief 非拥有、连续存放的一组 SelectCase（C++17 构建没有 std::span）。
class SelectCaseView {
 public:
  SelectCaseView() noexcept = default;
  SelectCaseView(const SelectCase* data, std::size_t count) noexcept
      : m_data(data), m_count(count) {}

  const SelectCase* begin() const noexcept { return m_data; }
  const SelectCase* end() const noexcept { return m_data + m_count; }
  const SelectCase& operator[](std::size_t index) const noexcept {
    return m_data[index];
  }
  std::size_t size() const noexcept { return m_count; }
  bool empty() const noexcept { return m_count == 0; }
  const SelectCase* data() const noexcept { return m_data; }

 private:
  const SelectCase* m_data{nullptr};
  std::size_t m_count{0};
};

/// @brief Select 的实现入口：直接消费调用方栈上的 case 数组，不复制。
/// @note `std::initializer_list` 的元素本身就是调用方栈上的数组，因此
///       `Select({...})` 走这里时**零拷贝、零分配**（旧实现会先构造一个
///       `std::vector<SelectCase>`，把每个 case 的 10 个 std::function 全部
///       拷贝一遍）。
SelectResult SelectImpl(const SelectCase* cases, std::size_t count,
                        const ContextPtr& context,
                        std::optional<ContextDuration> timeout);
}  // namespace detail

// 执行多路 select。cases 是候选分支，context 可取消，timeout 是可选相对
// 超时；返回选中下标、值和状态。没有就绪分支且无 default 时会等待。
SelectResult Select(const std::vector<SelectCase>& cases,
                    const ContextPtr& context = {},
                    std::optional<ContextDuration> timeout = std::nullopt);

/// @brief 选择。
inline SelectResult Select(std::initializer_list<SelectCase> cases,
                           const ContextPtr& context = {},
                           std::optional<ContextDuration> timeout = std::nullopt) {
  return detail::SelectImpl(cases.begin(), cases.size(), context, timeout);
}

}  // namespace go2cpp
