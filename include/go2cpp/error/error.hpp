#pragma once

/**
 * @file error.hpp
 * @brief 带类型链的不可变错误体系：错误码、类型反射、包装/聚合与图查询。
 *
 * @details 本文件是 `go2cpp::error` 的核心，沿用「不可变错误节点 + 类型链
 *          + 错误图」的模型；错误码词表是 Go2Cpp 自研的（见 `code.hpp`）：
 *
 * - **类型链**：每个错误类型自报 `TypeName()` / `ParentTypeName()` /
 *   `InheritanceDepth()`，`Is()` 沿类型链判断“是不是某种错误”；
 *   这与指针身份判断（`go2cpp::Is`）是两件事；
 * - **不可变值语义**：错误以 `ErrorPtr = shared_ptr<const Error>` 传递，
 *   构造后不再修改，可跨线程/Fiber 共享；
 * - **错误图**：单原因由 `WrappedError` 表达，多原因由 `JoinError` 表达，
 *   因此错误实际构成有向无环图；所有图查询都用地址去重，遇到自指图
 *   （自定义 `UnwrapAll()` 造成的环）不会死循环；
 * - **零外部依赖**：只依赖标准库，可被任意模块（含 Bento）单独 include。
 *
 * ## 与 Go 风格错误值层的关系
 *
 * `go2cpp::Error`（`go2cpp/error/legacy.hpp`）是 Go `error` 接口的等价物，
 * 只承载文本与原因；本文件是类型链层，额外提供错误码、类型名与祖先链。
 * 两套 `ErrorPtr` 是不同 C++ 类型，`Is`/`WalkErrors` 的语义也不同，不能
 * 隐式互转；跨层时按文本显式叶子化：
 * `NewError(::go2cpp::ErrorMessage(err))`。
 *
 * ## 类型链的写法
 *
 * 内置类型全部用 `GO2CPP_ERROR_TYPE` 生成反射函数；自定义类型照抄一行宏
 * 即可获得祖先链：
 *
 * ```cpp
 * class MyError final : public go2cpp::error::IOError {
 *  public:
 *     GO2CPP_ERROR_TYPE("demo.MyError", go2cpp::error::IOError)
 *     MyError() = default;
 *     // Message()/Code() 仍由派生类实现（IOError 已提供时无需重复）
 * };
 * ```
 *
 * 宏生成的是**编译期**父链（`ParentType::StaticIsA`），因此 `Is()` 不需要
 * 任何运行期注册表即可工作；`Registry` 只负责“名字 → 工厂/元数据”的
 * 反射查询，两者不重复存同一事实。
 *
 * ## 内存与并发
 *
 * 错误对象不可变，`Message()` / `Code()` / `Is()` 等只读方法可并发调用。
 * `WrappedError` / `JoinError` 的析构通过**当前执行上下文**的工作表迭代
 * 展开，十万层的深链析构不会爆栈（见 `detail::DestroyWorkTable`）；工作表
 * 由 `ErrorLocal` 承载，链接 Fiber 后随 G 迁移，普通线程退化为线程局部。
 *
 * @author go2cpp contributors
 * @date 2026-10-30
 * @copyright MIT License
 */

#include "go2cpp/config/env.hpp"
#include "go2cpp/error/code.hpp"
#include "go2cpp/error/error_local.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace go2cpp::error {

/// @brief 根类型名；所有错误类型的父链最终落到这里。
inline constexpr std::string_view kErrorRootTypeName = "go2cpp.Error";

/// @brief 允许的最大继承层数：根类型为 0，直接派生为 1。
/// @details 与参考实现 csvp 的 `kMaxErrorDepth` 一致；`Registry` 注册时
///          用该值拒绝异常深的反射链，避免 `Is()` 的字符串比较退化成
///          无界循环。
inline constexpr std::uint8_t kMaxErrorDepth = 32;

class Error;
/// @brief 不可变错误指针；所有接口都以它传递失败。
using ErrorPtr = std::shared_ptr<const Error>;

/**
 * @brief 错误节点接口（类型链版本）。
 *
 * @details 派生类必须实现 `Message()`、`Code()`、`TypeName()`、
 *          `ParentTypeName()`、`InheritanceDepth()`；有子节点的类型覆写
 *          `IsWrapping()` / `UnwrapAll()` / `Unwrap()`。
 *
 *          默认 `Is(target)` 实现为 `IsA(target.TypeName())`，即“目标的
 *          类型名是否在本对象的祖先链上”；根类型 `go2cpp.Error` 对任何
 *          错误都返回 true。
 *
 * @note 本接口的 `UnwrapAll(level)` 约定：`level == 0` 返回全部后代
 *       （去重、环安全），`level != 0` 只返回直接原因。默认参数为 1。
 */
class Error {
 public:
    virtual ~Error() = default;

    /// @brief 面向用户的错误文本。
    virtual std::string Message() const = 0;
    /// @brief 错误码。
    virtual ErrorCode Code() const noexcept = 0;
    /// @brief 运行期类型名；由 `GO2CPP_ERROR_TYPE` 或手写实现提供。
    virtual std::string_view TypeName() const noexcept = 0;
    /// @brief 父类型名；直接派生自根类型的错误返回 `"go2cpp.Error"`。
    virtual std::string_view ParentTypeName() const noexcept = 0;
    /// @brief 继承深度；根类型为 0，直接派生为 1。
    virtual std::uint8_t InheritanceDepth() const noexcept = 0;

    /**
     * @brief 本对象是否属于 `type_name` 类型（自身或其后代）。
     * @param type_name 类型名，例如 `"go2cpp.IOError"`。
     * @return 类型链包含该名字返回 true。
     * @note 宏生成的实现走编译期父链；手写类型若不覆写，默认只匹配自身
     *       的 `TypeName()`（不会误判为祖先）。
     */
    virtual bool IsA(std::string_view type_name) const noexcept {
        return TypeName() == type_name;
    }

    /// @brief 是否可能包含子节点；默认 false。
    virtual bool IsWrapping() const noexcept { return false; }

    /// @brief 返回直接包装的原因；无原因时返回空指针。
    virtual ErrorPtr Unwrap() const { return {}; }

    /**
     * @brief 返回直接原因（`level != 0`）或全部后代（`level == 0`）。
     * @param level 0 = 全部后代（去重、环安全）；其他值 = 直接原因。
     */
    virtual std::vector<ErrorPtr> UnwrapAll(std::size_t level = 1) const {
        (void)level;
        return {};
    }

    /**
     * @brief 追加一个内层错误。
     * @param cause 要追加的错误；基类默认**空实现**（无链结构，不改变任何状态）。
     * @return 基类默认 false（不支持追加）；`WrappedError` 覆盖并返回是否成功。
     * @note 可变接口：`ErrorPtr` 是 const 视图，需要可变对象时先取得 `WrappedError*`
     *       （见 `tests/error/test_wrapped_add_error.cpp`）。
     */
    virtual bool AddError(ErrorPtr cause) {
        (void)cause;
        return false;
    }

    /**
     * @brief 类型链身份判断：`target` 的类型名是否在本对象祖先链上。
     * @note 与旧体系 `go2cpp::Is(error, target)`（指针身份）语义不同：
     *       这里判的是“是不是某种错误”，不是“是不是同一条错误”。
     */
    virtual bool Is(const Error& target) const noexcept {
        return IsA(target.TypeName());
    }

    /// @brief Go 风格文本别名，便于调用方统一按 `ErrorString()` 取值。
    std::string ErrorString() const { return Message(); }

    /// @brief 根类型的静态元数据；宏生成的父链最终递归到这里。
    static constexpr std::string_view ErrorTypeName() noexcept {
        return kErrorRootTypeName;
    }

    /// @brief 根类型深度恒为 0。
    static constexpr std::uint8_t ErrorDepth() noexcept { return 0; }

    /// @brief 根类型的静态类型判断：只有根类型名匹配。
    static bool StaticIsA(std::string_view type_name) noexcept {
        return type_name == kErrorRootTypeName;
    }
};

/**
 * @brief 为派生类生成类型链所需的静态元数据与虚函数覆写。
 *
 * @param TypeNameValue 反射类型名（字符串字面量），例如 `"demo.MyError"`。
 * @param ParentType    直接基类的类型名（不带引号），例如
 *                      `go2cpp::error::IOError`。
 *
 * @note 宏应放在类的 `public:` 区域。只生成 `TypeName` / `ParentTypeName` /
 *       `InheritanceDepth` / `IsA` 与三个静态元数据函数；`Message()` 与
 *       `Code()` 仍由派生类（或其基类）提供。
 */
#define GO2CPP_ERROR_TYPE(TypeNameValue, ParentType)                                               \
    static constexpr std::string_view ErrorTypeName() noexcept { return (TypeNameValue); }         \
    static constexpr std::string_view ErrorParentTypeName() noexcept {                             \
        return ParentType::ErrorTypeName();                                                        \
    }                                                                                              \
    static constexpr std::uint8_t ErrorDepth() noexcept {                                          \
        return static_cast<std::uint8_t>(ParentType::ErrorDepth() + 1U);                           \
    }                                                                                              \
    static bool StaticIsA(std::string_view type_name) noexcept {                                   \
        return type_name == ErrorTypeName() || ParentType::StaticIsA(type_name);                   \
    }                                                                                              \
    std::string_view TypeName() const noexcept override { return ErrorTypeName(); }                \
    std::string_view ParentTypeName() const noexcept override {                                    \
        return ErrorParentTypeName();                                                              \
    }                                                                                              \
    std::uint8_t InheritanceDepth() const noexcept override { return ErrorDepth(); }               \
    bool IsA(std::string_view type_name) const noexcept override {                                 \
        return StaticIsA(type_name);                                                               \
    }

// ---------------------------------------------------------------------------
// 常用错误类型
// ---------------------------------------------------------------------------

/// @brief 叶子错误：只有文本与错误码（`NewError()` 的产物）。
class StringError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.StringError", Error)

    StringError() = default;

    /**
     * @brief 创建不可变文本错误。
     * @param message 错误文本，可为空。
     * @param code 错误码，默认 `kUnknown`；业务私有码用 `static_cast` 传入。
     */
    explicit StringError(std::string message, ErrorCode code = ErrorCode::kUnknown)
        : m_message(std::move(message)), m_code(code) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override { return m_message; }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return m_code; }

 private:
    std::string m_message;                          ///< 不可变错误文本。
    ErrorCode m_code = ErrorCode::kUnknown;         ///< 错误码。
};

/// @brief 参数错误：`kInvalidArgument`，可附带出错的参数名。
class ArgumentError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.ArgumentError", Error)

    ArgumentError() = default;

    /**
     * @brief 创建参数错误。
     * @param message 错误说明。
     * @param argument 出错的参数名；非空时 `Message()` 追加 `[argument=...]`。
     */
    explicit ArgumentError(std::string message, std::string argument = {})
        : m_message(std::move(message)), m_argument(std::move(argument)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_argument.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [argument=";
        result += m_argument;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kInvalidArgument; }

    /// @brief 出错的参数名；未提供时为空。
    const std::string& Argument() const noexcept { return m_argument; }

 private:
    std::string m_message;  ///< 错误说明。
    std::string m_argument; ///< 参数名；构造时设置。
};

/// @brief 类型错误：`kTypeMismatch`，可携带期望/实际类型名。
class TypeMismatchError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.TypeMismatchError", Error)

    TypeMismatchError() = default;

    /**
     * @brief 创建类型错误。
     * @param message 错误说明。
     * @param expected 期望的类型名；非空时 `Message()` 追加 `[expected=...]`。
     * @param actual 实际类型名；非空时追加 `[actual=...]`。
     */
    explicit TypeMismatchError(std::string message, std::string expected = {},
                               std::string actual = {})
        : m_message(std::move(message)),
          m_expected(std::move(expected)),
          m_actual(std::move(actual)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        std::string result = m_message;
        if (!m_expected.empty()) {
            result += " [expected=";
            result += m_expected;
            result += ']';
        }
        if (!m_actual.empty()) {
            result += " [actual=";
            result += m_actual;
            result += ']';
        }
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kTypeMismatch; }

    /// @brief 期望的类型名；未提供时为空。
    const std::string& Expected() const noexcept { return m_expected; }
    /// @brief 实际类型名；未提供时为空。
    const std::string& Actual() const noexcept { return m_actual; }

 private:
    std::string m_message;  ///< 错误说明。
    std::string m_expected; ///< 期望类型名。
    std::string m_actual;   ///< 实际类型名。
};

/// @brief 格式错误：`kFormatError`，解析失败时携带格式名（json/csv/frame 等）。
class FormatError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.FormatError", Error)

    FormatError() = default;

    /**
     * @brief 创建格式错误。
     * @param message 错误说明。
     * @param format 出错的格式名；非空时 `Message()` 追加 `[format=...]`。
     */
    explicit FormatError(std::string message, std::string format = {})
        : m_message(std::move(message)), m_format(std::move(format)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_format.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [format=";
        result += m_format;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kFormatError; }

    /// @brief 出错的格式名；未提供时为空。
    const std::string& Format() const noexcept { return m_format; }

 private:
    std::string m_message; ///< 错误说明。
    std::string m_format;  ///< 格式名。
};

/// @brief 越界错误：`kOutOfRange`，可携带下标与上限。
class OutOfRangeError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.OutOfRangeError", Error)

    OutOfRangeError() = default;

    /**
     * @brief 创建越界错误。
     * @param message 错误说明。
     * @param index 越界下标；负数表示未记录。
     * @param limit 允许的上限（不含）；负数表示未记录。
     */
    explicit OutOfRangeError(std::string message, std::int64_t index = -1,
                             std::int64_t limit = -1)
        : m_message(std::move(message)), m_index(index), m_limit(limit) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        std::string result = m_message;
        if (m_index >= 0) {
            result += " [index=";
            result += std::to_string(m_index);
            result += ']';
        }
        if (m_limit >= 0) {
            result += " [limit=";
            result += std::to_string(m_limit);
            result += ']';
        }
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kOutOfRange; }

    /// @brief 越界下标；负数表示未记录。
    std::int64_t Index() const noexcept { return m_index; }
    /// @brief 允许上限（不含）；负数表示未记录。
    std::int64_t Limit() const noexcept { return m_limit; }

 private:
    std::string m_message;  ///< 错误说明。
    std::int64_t m_index = -1; ///< 越界下标。
    std::int64_t m_limit = -1; ///< 允许上限。
};

/**
 * @brief I/O 错误：读写失败、设备错误等，默认码 `kIOError`。
 *
 * @details 作为 `TimeoutError` / `NotFoundError` / `PermissionError` 的
 *          基类提供路径上下文；子类通过构造函数指定更精确的错误码。
 *          「对端暂不可用」用 `kUnavailable`，不归入 IO：前者通常可重试，
 *          后者说明数据面已经失败。
 */
class IOError : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.IOError", Error)

    IOError() = default;

    /**
     * @brief 创建 I/O 错误。
     * @param message 错误说明。
     * @param path 关联路径；非空时 `Message()` 追加 `[path=...]`。
     * @param code 错误码；默认 `kIOError`。
     */
    explicit IOError(std::string message, std::string path = {},
                     ErrorCode code = ErrorCode::kIOError)
        : m_message(std::move(message)), m_path(std::move(path)), m_code(code) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_path.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [path=";
        result += m_path;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return m_code; }

    /// @brief 关联路径；未提供时为空。
    const std::string& Path() const noexcept { return m_path; }

 private:
    std::string m_message;                      ///< 错误说明。
    std::string m_path;                         ///< 关联路径。
    ErrorCode m_code = ErrorCode::kIOError;     ///< 错误码。
};


/// @brief 超时错误：`kTimeout`，是 I/O 错误的特化。
class TimeoutError final : public IOError {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.TimeoutError", IOError)

    TimeoutError() : IOError(std::string(), std::string(), ErrorCode::kTimeout) {}

    /**
     * @brief 创建超时错误。
     * @param message 错误说明。
     * @param path 关联路径。
     * @param timeout_ms 超时阈值（毫秒）；0 表示未记录。
     */
    explicit TimeoutError(std::string message, std::string path = {}, std::uint64_t timeout_ms = 0)
        : IOError(std::move(message), std::move(path), ErrorCode::kTimeout),
          m_timeout_ms(timeout_ms) {}

    /// @brief 超时阈值（毫秒）；0 表示未记录。
    std::uint64_t TimeoutMs() const noexcept { return m_timeout_ms; }

 private:
    std::uint64_t m_timeout_ms = 0; ///< 超时阈值。
};

/// @brief 资源不存在：`kNotFound`，是 I/O 错误的特化。
class NotFoundError : public IOError {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.NotFoundError", IOError)

    NotFoundError() : IOError(std::string(), std::string(), ErrorCode::kNotFound) {}

    /**
     * @brief 创建“不存在”错误。
     * @param message 错误说明。
     * @param path 关联的资源名/路径。
     */
    explicit NotFoundError(std::string message, std::string path = {})
        : IOError(std::move(message), std::move(path), ErrorCode::kNotFound) {}
};

/// @brief 文件不存在：`kNotFound`，是“不存在”错误的特化（深度 3）。
class FileNotFoundError final : public NotFoundError {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.FileNotFoundError", NotFoundError)

    FileNotFoundError() = default;

    /**
     * @brief 创建文件不存在错误。
     * @param message 错误说明。
     * @param path 文件路径。
     */
    explicit FileNotFoundError(std::string message, std::string path = {})
        : NotFoundError(std::move(message), std::move(path)) {}
};

/// @brief 权限不足：`kPermissionDenied`，是 I/O 错误的特化。
class PermissionError final : public IOError {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.PermissionError", IOError)

    PermissionError() : IOError(std::string(), std::string(), ErrorCode::kPermissionDenied) {}

    /**
     * @brief 创建权限错误。
     * @param message 错误说明。
     * @param path 关联路径。
     */
    explicit PermissionError(std::string message, std::string path = {})
        : IOError(std::move(message), std::move(path), ErrorCode::kPermissionDenied) {}
};

/// @brief 未认证：`kUnauthenticated`，缺少/无效/过期凭证。
class UnauthenticatedError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.UnauthenticatedError", Error)

    UnauthenticatedError() = default;

    /**
     * @brief 创建未认证错误。
     * @param message 错误说明。
     * @param principal 涉及的身份；非空时 `Message()` 追加 `[principal=...]`。
     */
    explicit UnauthenticatedError(std::string message, std::string principal = {})
        : m_message(std::move(message)), m_principal(std::move(principal)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_principal.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [principal=";
        result += m_principal;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kUnauthenticated; }

    /// @brief 涉及的身份；未提供时为空。
    const std::string& Principal() const noexcept { return m_principal; }

 private:
    std::string m_message;   ///< 错误说明。
    std::string m_principal; ///< 身份标识。
};

/// @brief 已取消：`kCancelled`，context 取消或主动中止。
class CancelledError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.CancelledError", Error)

    CancelledError() = default;

    /**
     * @brief 创建取消错误。
     * @param message 错误说明。
     * @param reason 取消原因；非空时 `Message()` 追加 `[reason=...]`。
     */
    explicit CancelledError(std::string message, std::string reason = {})
        : m_message(std::move(message)), m_reason(std::move(reason)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_reason.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [reason=";
        result += m_reason;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kCancelled; }

    /// @brief 取消原因；未提供时为空。
    const std::string& Reason() const noexcept { return m_reason; }

 private:
    std::string m_message; ///< 错误说明。
    std::string m_reason;  ///< 取消原因。
};

/// @brief 资源耗尽：`kResourceExhausted`，可携带资源名（fd/memory/...）。
class ResourceExhaustedError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.ResourceExhaustedError", Error)

    ResourceExhaustedError() = default;

    /**
     * @brief 创建资源耗尽错误。
     * @param message 错误说明。
     * @param resource 资源名；非空时 `Message()` 追加 `[resource=...]`。
     */
    explicit ResourceExhaustedError(std::string message, std::string resource = {})
        : m_message(std::move(message)), m_resource(std::move(resource)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_resource.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [resource=";
        result += m_resource;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kResourceExhausted; }

    /// @brief 资源名；未提供时为空。
    const std::string& Resource() const noexcept { return m_resource; }

 private:
    std::string m_message;  ///< 错误说明。
    std::string m_resource; ///< 资源名。
};

/// @brief 数据损坏：`kCorruption`，校验失败/截断/非法编码。
class CorruptionError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.CorruptionError", Error)

    CorruptionError() = default;

    /**
     * @brief 创建数据损坏错误。
     * @param message 错误说明。
     * @param source 数据来源；非空时 `Message()` 追加 `[source=...]`。
     */
    explicit CorruptionError(std::string message, std::string source = {})
        : m_message(std::move(message)), m_source(std::move(source)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        if (m_source.empty()) {
            return m_message;
        }
        std::string result = m_message;
        result += " [source=";
        result += m_source;
        result += ']';
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kCorruption; }

    /// @brief 数据来源；未提供时为空。
    const std::string& Source() const noexcept { return m_source; }

 private:
    std::string m_message; ///< 错误说明。
    std::string m_source;  ///< 数据来源。
};

/**
 * @brief 平台能力缺失：`kPlatformUnsupported`，该平台**根本没有**该机制。
 *
 * @details 与 `kUnimplemented` 的分工是本类型的核心契约：
 *
 * - `kUnimplemented`：功能未实现——补代码/换版本可以解决；
 * - `kPlatformUnsupported`：平台没有该机制——补代码也解决不了（Windows
 *   没有目录 fsync、没有 `LD_PRELOAD`、没有 `getloadavg`），调用方只能
 *   换策略或显式降级。平台差异清单见
 *   `important_docs/platform_diff/WindowsCantDo/`。
 *
 * ## 不静默
 * 错误一旦产生就表示「某条能力链在这个平台断了」。调用方**必须**记录或
 * 向上返回；只有业务明确允许降级时，才可用
 * `LogPlatformAbilityAndShouldContinue()` 显式决定继续，不得直接丢弃。
 */
class PlatformAbilityError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.PlatformAbilityError", Error)

    PlatformAbilityError() = default;

    /**
     * @brief 创建平台能力缺失错误。
     * @param ability 能力名（如 `"dir_fsync"`、`"ld_preload"`、`"getloadavg"`），
     *                应为非空；空名只用于注册表的默认构造探针。
     * @param detail 人读说明（如 `"Windows has no API to flush a directory entry"`），
     *               可空；非空时 `Message()` 追加 `": <detail>"`。
     */
    explicit PlatformAbilityError(std::string ability, std::string detail = {})
        : m_ability(std::move(ability)), m_detail(std::move(detail)) {}

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        std::string result = "platform ability '";
        result += m_ability;
        result += "' unsupported";
        if (!m_detail.empty()) {
            result += ": ";
            result += m_detail;
        }
        return result;
    }
    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kPlatformUnsupported; }

    /// @brief 能力名；构造时设置。
    const std::string& Ability() const noexcept { return m_ability; }
    /// @brief 人读说明；未提供时为空。
    const std::string& Detail() const noexcept { return m_detail; }

 private:
    std::string m_ability; ///< 能力名。
    std::string m_detail;  ///< 人读说明。
};

namespace detail {

/// @brief 工厂与类型同名会隐藏类型名；工厂/模板实现通过本别名引用类型。
using PlatformAbilityErrorValue = PlatformAbilityError;

} // namespace detail

namespace detail {

/**
 * @brief 深链析构工作表：每个执行上下文（Fiber 或线程）一份。
 *
 * @details 模式：第一个进入的析构函数开启 `draining`，之后重入的
 *          `WrappedError`/`JoinError` 析构只把子节点推进工作表就返回；
 *          外层循环逐个 `reset()`，每层释放都是常数栈深。
 *
 *          **为什么放在 `ErrorLocal` 里**：工作表必须跟随逻辑执行流。
 *          如果挂在 `thread_local` 上，Fiber 从 M1 迁到 M2 后表会对不上；
 *          更糟的是 Fiber 在 M1 结束、表里还有待释放节点时，回收发生在
 *          错误的线程上。`ErrorLocal` 在链接了 Fiber 的程序里绑定 G，
 *          普通线程仍退化为 `thread_local`，两种场景共用这一份代码。
 *
 *          析构函数不能抛异常：`push_back` 的 `bad_alloc` 被吞掉并直接
 *          释放当前节点（可能退回少量递归，但不会泄漏）。
 */
struct DestroyWorkTable {
    std::vector<ErrorPtr> pending; ///< 待释放节点（LIFO，顺序无关）。
    bool draining = false;         ///< 是否已有析构循环在处理。

    /**
     * @brief 上下文结束时的兜底排空。
     * @details 正常路径下析构循环会把表排空；只有 Fiber 在异常路径下被
     *          销毁时才可能残留节点。析构体直接排空，避免把 `shared_ptr`
     *          泄漏到上下文销毁之后。
     */
    ~DestroyWorkTable() {
        draining = true;
        while (!pending.empty()) {
            ErrorPtr node = std::move(pending.back());
            pending.pop_back();
            node.reset();
        }
    }
};

/// @brief 当前执行上下文的析构工作表。
///
/// @details **故意泄漏**：对象用 `new` 创建后永不析构。全局/静态 `ErrorPtr`
///          可能在静态析构阶段才释放，此时仍会调用 `EnqueueDestroy()` →
///          `DestroyTable()`；若哨兵本身是函数局部 `static`，它会先于这些
///          全局对象被析构（后构造先析构），访问即 UAF。对象只含一个
///          `ErrorLocal`（一个 slot id），泄漏它换取退出阶段的确定性，与
///          项目里 `bufio::ErrTooLong()` 等哨兵错误同口径。工作表里真正
///          存放的 `ErrorPtr` 仍由 `ThreadValues` / Fiber 上下文在结束时
///          排空，不因此泄漏错误对象。
inline ErrorLocal<DestroyWorkTable>& DestroyTable() noexcept {
    static auto* const table = new ErrorLocal<DestroyWorkTable>();
    return *table;
}

/// @brief 排空工作表；重入时直接返回，由外层循环负责。
inline void DrainDestroyQueue(DestroyWorkTable& table) noexcept {
    while (!table.pending.empty()) {
        ErrorPtr node = std::move(table.pending.back());
        table.pending.pop_back();
        node.reset();
    }
}

/**
 * @brief 把一个原因交给当前上下文的析构工作表，必要时开启迭代释放。
 * @param node 待释放节点；空指针直接返回。
 */
inline void EnqueueDestroy(ErrorPtr node) noexcept {
    if (!node) {
        return;
    }
    DestroyWorkTable* table = nullptr;
    try {
        table = &DestroyTable().GetOrCreate();
        if (table->draining) {
            table->pending.push_back(std::move(node));
            return;
        }
        table->pending.push_back(std::move(node));
    } catch (...) {
        // 分配失败：直接释放当前节点（析构函数不能抛）。
        node.reset();
        return;
    }
    table->draining = true;
    DrainDestroyQueue(*table);
    table->draining = false;
}

/**
 * @brief 把一批原因交给当前上下文的析构工作表。
 * @param causes 节点列表；非空项被移出并统一释放。
 */
inline void EnqueueDestroyAll(std::vector<ErrorPtr>& causes) noexcept {
    if (causes.empty()) {
        return;
    }
    DestroyWorkTable* table = nullptr;
    try {
        table = &DestroyTable().GetOrCreate();
    } catch (...) {
        for (auto& cause : causes) {
            cause.reset();
        }
        return;
    }
    const bool already_draining = table->draining;
    for (auto& cause : causes) {
        if (!cause) {
            continue;
        }
        try {
            table->pending.push_back(std::move(cause));
        } catch (...) {
            cause.reset();
        }
    }
    if (already_draining) {
        return;
    }
    table->draining = true;
    DrainDestroyQueue(*table);
    table->draining = false;
}

} // namespace detail


/**
 * @brief 单原因包装：`Message()` 展平连续包装为 `"a: b: c"`。
 *
 * @details 展平只沿 `WrappedError` 链进行，链尾若是普通错误则把它的
 *          `Message()` 作为最后一段追加；空片段被跳过，不会产生多余的
 *          `": "`。包装链由构造时给定，不可变，因此天然无环。
 */
class WrappedError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.WrappedError", Error)

    WrappedError() = default;

    /**
     * @brief 创建包装错误。
     * @param message 当前层描述。
     * @param cause 被包装的原因；为空的包装由 `Wrap()` 拒绝创建。
     */
    WrappedError(std::string message, ErrorPtr cause)
        : m_message(std::move(message)), m_cause(std::move(cause)) {}

    ~WrappedError() override { detail::EnqueueDestroy(std::move(m_cause)); }

    WrappedError(const WrappedError&) = delete;
    WrappedError& operator=(const WrappedError&) = delete;

    /// @brief 面向用户的错误文本。
    std::string Message() const override {
        std::string result;
        const auto append = [&result](std::string_view part) {
            if (part.empty()) {
                return;
            }
            if (!result.empty()) {
                result += ": ";
            }
            result += part;
        };
        append(m_message);
        const Error* node = m_cause.get();
        // 迭代展平整条 WrappedError 链：旧实现每 32 层递归调用一次
        // Message()，10 万层会产生 3,125 层原生递归（C-03）；这里用单层
        // 循环，栈深恒为 O(1)，输出与递归版本逐字节一致。
        while (node != nullptr) {
            const auto* wrapped = dynamic_cast<const WrappedError*>(node);
            if (wrapped == nullptr) {
                append(node->Message());
                break;
            }
            append(wrapped->m_message);
            node = wrapped->m_cause.get();
        }
        return result;
    }

    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kWrappedError; }
    /// @brief 判断 Wrapping 是否成立。
    bool IsWrapping() const noexcept override { return true; }
    /// @brief 解开并返回内层错误。
    ErrorPtr Unwrap() const override { return m_cause; }

    /// @brief 返回展开后的全部下层错误。
    std::vector<ErrorPtr> UnwrapAll(std::size_t level = 1) const override;

    /**
     * @brief 追加一个内层错误（挂到链尾，保持单链展平语义）。
     * @param cause 要追加的错误；空指针返回 false 且不改变链。
     * @return 追加成功 true；链深超过 kMaxErrorDepth 返回 false（不改变链）。
     * @note 链尾若是普通错误，先包一层空消息的 WrappedError 再挂；空消息在
     *       Message() 展平中被跳过，不影响用户文本。
     */
    bool AddError(ErrorPtr cause) override {
        if (!cause) {
            return false;
        }
        ErrorPtr* slot = &m_cause;
        for (std::size_t depth = 0; depth < kMaxErrorDepth; ++depth) {
            if (!*slot) {
                *slot = std::move(cause);
                return true;
            }
            auto* wrapped = dynamic_cast<WrappedError*>(const_cast<Error*>(slot->get()));
            if (wrapped == nullptr) {
                // 链尾是普通错误：无法在其后再挂原因，一次性包装成
                // WrappedError(该错误文本, cause) 替换链尾（旧实现会反复重包同一叶子）。
                const std::string leaf_text = (*slot)->Message();
                *slot = std::make_shared<WrappedError>(leaf_text, std::move(cause));
                return true;
            }
            slot = &wrapped->m_cause;
        }
        return false;
    }

 private:
    std::string m_message; ///< 当前层描述。
    ErrorPtr m_cause;      ///< 被包装的直接原因。
};

/**
 * @brief 多原因聚合：`Message()` 用换行连接各原因。
 *
 * @details 构造时过滤空指针；嵌套 `JoinError` 的文本本身已含换行，
 *          直接拼接即可，不额外做结构展平。
 */
class JoinError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.JoinError", Error)

    JoinError() = default;

    /// @brief 创建聚合错误；空指针原因被过滤。
    explicit JoinError(std::vector<ErrorPtr> causes) : m_causes(std::move(causes)) {
        m_causes.erase(std::remove(m_causes.begin(), m_causes.end(), nullptr), m_causes.end());
    }

    ~JoinError() override { detail::EnqueueDestroyAll(m_causes); }

    JoinError(const JoinError&) = delete;
    JoinError& operator=(const JoinError&) = delete;

    /// @brief 面向用户的错误文本。
    /// @details 用显式工作表（先序栈）展开嵌套 `JoinError`，避免深链在
    ///          `Message()` 里递归爆栈（C26：10 万层即 8 MiB 栈溢出）；
    ///          非 `JoinError` 子节点仍按其虚 `Message()` 取文本。展平顺序、
    ///          空文本跳过、`'\n'` 连接规则与原递归实现逐字节一致。
    std::string Message() const override {
        std::string result;
        std::vector<const Error*> pending;
        pending.reserve(m_causes.size());
        for (auto it = m_causes.rbegin(); it != m_causes.rend(); ++it) {
            if (*it) {
                pending.push_back(it->get());
            }
        }
        while (!pending.empty()) {
            const Error* node = pending.back();
            pending.pop_back();
            if (node == nullptr) {
                continue;
            }
            const auto* join = dynamic_cast<const JoinError*>(node);
            if (join != nullptr) {
                // 同类型节点直接展开到工作表，不进入虚函数递归。
                for (auto it = join->m_causes.rbegin(); it != join->m_causes.rend(); ++it) {
                    if (*it) {
                        pending.push_back(it->get());
                    }
                }
                continue;
            }
            const std::string text = node->Message();
            if (text.empty()) {
                continue;
            }
            if (!result.empty()) {
                result += '\n';
            }
            result += text;
        }
        return result;
    }

    /// @brief 返回错误码。
    ErrorCode Code() const noexcept override { return ErrorCode::kWrappedError; }
    /// @brief 判断 Wrapping 是否成立。
    bool IsWrapping() const noexcept override { return true; }
    /// @brief 解开并返回内层错误。
    ErrorPtr Unwrap() const override { return m_causes.empty() ? ErrorPtr{} : m_causes.front(); }
    /// @brief 返回展开后的全部下层错误。
    std::vector<ErrorPtr> UnwrapAll(std::size_t level = 1) const override;

    /// @brief 追加一个原因（多原因聚合；返回 false 表示 cause 为空）。
    bool AddError(ErrorPtr cause) override {
        if (!cause) {
            return false;
        }
        m_causes.push_back(std::move(cause));
        return true;
    }

 private:
    std::vector<ErrorPtr> m_causes; ///< 全部非空原因。
};

namespace detail {

/**
 * @brief 收集 `root` 的全部后代（不含 root 自身），地址去重、环安全。
 * @param root 起点；调用其 `UnwrapAll()`（直接原因）展开。
 * @return 先序（父在前、子在后）的后代列表。
 */
inline std::vector<ErrorPtr> CollectDescendants(const Error& root) {
    std::vector<ErrorPtr> result;
    std::vector<ErrorPtr> pending;
    const std::vector<ErrorPtr> causes = root.UnwrapAll();
    for (auto it = causes.rbegin(); it != causes.rend(); ++it) {
        if (*it) {
            pending.push_back(*it);
        }
    }
    std::unordered_set<const Error*> visited;
    while (!pending.empty()) {
        ErrorPtr node = std::move(pending.back());
        pending.pop_back();
        if (!node || !visited.insert(node.get()).second) {
            continue;
        }
        result.push_back(node);
        if (!node->IsWrapping()) {
            continue;
        }
        // 单链快路径：WrappedError 的 Unwrap() 只复制一个 shared_ptr，
        // 不像 UnwrapAll() 那样每层分配一个 vector（深链 O(n) 次分配）。
        if (const auto* wrapped = dynamic_cast<const WrappedError*>(node.get())) {
            ErrorPtr cause = wrapped->Unwrap();
            if (cause) {
                pending.push_back(std::move(cause));
            }
            continue;
        }
        const std::vector<ErrorPtr> children = node->UnwrapAll();
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            if (*it) {
                pending.push_back(*it);
            }
        }
    }
    return result;
}

} // namespace detail

inline std::vector<ErrorPtr> WrappedError::UnwrapAll(std::size_t level) const {
    if (level != 0) {
        if (!m_cause) {
            return {};
        }
        return {m_cause};
    }
    return detail::CollectDescendants(*this);
}

inline std::vector<ErrorPtr> JoinError::UnwrapAll(std::size_t level) const {
    if (level != 0) {
        return m_causes;
    }
    return detail::CollectDescendants(*this);
}

// ---------------------------------------------------------------------------
// 工厂
// ---------------------------------------------------------------------------

/// @brief 以 `const T` 分配错误对象；统一入口，保证错误值创建后不可变。
template <typename T, typename... Args>
std::shared_ptr<const T> MakeError(Args&&... args) {
    static_assert(std::is_base_of<Error, T>::value, "T 必须派生自 go2cpp::error::Error");
    return std::make_shared<const T>(std::forward<Args>(args)...);
}

/**
 * @brief 构造「平台能力缺失」错误。
 *
 * @param ability [in] 能力名（如 `"dir_fsync"`、`"ld_preload"`、`"getloadavg"`），
 *                **非空**；借用，函数内复制。
 * @param detail  [in] 人读说明（如 `"Windows has no API to flush a directory entry"`），
 *                可空；借用，函数内复制。
 * @return 非空 `ErrorPtr`，`Code() == ErrorCode::kPlatformUnsupported`；
 *         消息形如 `"platform ability 'dir_fsync' unsupported: <detail>"`。
 * @note **不静默**：调用方必须 log 或向上返回；若业务允许降级，用
 *       `PlatformAbilityError(...)` 后**显式**决定降级，不得丢弃。
 */
inline ErrorPtr PlatformAbilityError(std::string_view ability, std::string_view detail) {
    return MakeError<detail::PlatformAbilityErrorValue>(std::string(ability),
                                                        std::string(detail));
}

/**
 * @brief 创建叶子文本错误。
 * @param message 错误文本，可为空。
 * @param code 错误码。
 */
inline ErrorPtr NewError(std::string message, ErrorCode code = ErrorCode::kUnknown) {
    return MakeError<StringError>(std::move(message), code);
}

/**
 * @brief 在 `cause` 外包装一层描述。
 * @param cause 原因；为空时返回空指针（不静默丢弃上下文之外的语义）。
 * @param message 当前层描述，可为空（此时文本等价于原因文本）。
 */
inline ErrorPtr Wrap(ErrorPtr cause, std::string message) {
    if (!cause) {
        return nullptr;
    }
    return MakeError<WrappedError>(std::move(message), std::move(cause));
}

/// @brief 聚合多个原因；过滤空指针，全部为空时返回空指针。
inline ErrorPtr Join(std::vector<ErrorPtr> causes) {
    std::vector<ErrorPtr> filtered;
    filtered.reserve(causes.size());
    for (auto& cause : causes) {
        if (cause) {
            filtered.push_back(std::move(cause));
        }
    }
    if (filtered.empty()) {
        return nullptr;
    }
    return MakeError<JoinError>(std::move(filtered));
}

/// @brief 聚合多个原因（initializer_list 便捷重载）。
inline ErrorPtr Join(std::initializer_list<ErrorPtr> causes) {
    return Join(std::vector<ErrorPtr>(causes.begin(), causes.end()));
}

/// @brief 是否为非空包装节点。
inline bool IsWrappedError(const ErrorPtr& error) noexcept {
    return error != nullptr && error->IsWrapping();
}

// ---------------------------------------------------------------------------
// 查询
// ---------------------------------------------------------------------------

/// @brief 错误文本；空指针返回空串。
inline std::string ErrorMessage(const ErrorPtr& error) {
    return error ? error->Message() : std::string();
}

/// @brief 错误码；空指针返回 `kOk`（与“无错误”语义一致）。
inline ErrorCode ErrorCodeOf(const ErrorPtr& error) noexcept {
    return error ? error->Code() : ErrorCode::kOk;
}

/// @brief 类型名是否在 `error` 的类型链上；空指针返回 false。
inline bool IsA(const ErrorPtr& error, std::string_view type_name) noexcept {
    return error && error->IsA(type_name);
}

/// @brief `error` 是否为根类型（任何非空错误都满足）。
inline bool IsErrorRoot(const ErrorPtr& error) noexcept {
    return error && error->IsA(kErrorRootTypeName);
}

/// @brief 完整类型链匹配：`error` 是否属于 `ancestor` 或其后代。
inline bool Is(const ErrorPtr& error, const Error& ancestor) noexcept {
    return error && error->Is(ancestor);
}

/// @brief 便捷入口：`error ? error->UnwrapAll(level) : {}`。
inline std::vector<ErrorPtr> UnwrapAll(const ErrorPtr& error, std::size_t level = 1) {
    return error ? error->UnwrapAll(level) : std::vector<ErrorPtr>{};
}

namespace detail {

template <typename T>
std::shared_ptr<const T> FindFirstError(const ErrorPtr& root) noexcept {
    using Plain = std::remove_const_t<T>;
    static_assert(std::is_base_of<Error, Plain>::value, "T 必须派生自 go2cpp::error::Error");
    try {
        if (!root) {
            return {};
        }
        // 快路径：根命中时零堆分配（As<WrappedError>/Has<JoinError> 的常见形态）。
        if (const auto found = std::dynamic_pointer_cast<const Plain>(root)) {
            return found;
        }
        if (!root->IsWrapping()) {
            return {};
        }
        const std::vector<ErrorPtr> root_children = root->UnwrapAll();
        if (root_children.empty()) {
            return {};
        }
        std::vector<ErrorPtr> pending;
        pending.reserve(root_children.size());
        for (auto it = root_children.rbegin(); it != root_children.rend(); ++it) {
            if (*it) {
                pending.push_back(*it);
            }
        }
        std::unordered_set<const Error*> visited;
        visited.reserve(pending.size() * 2 + 1);
        visited.insert(root.get());
        while (!pending.empty()) {
            ErrorPtr node = std::move(pending.back());
            pending.pop_back();
            if (!node || !visited.insert(node.get()).second) {
                continue;
            }
            if (const auto found = std::dynamic_pointer_cast<const Plain>(node)) {
                return found;
            }
            if (!node->IsWrapping()) {
                continue;
            }
            const std::vector<ErrorPtr> children = node->UnwrapAll();
            for (auto it = children.rbegin(); it != children.rend(); ++it) {
                if (*it) {
                    pending.push_back(*it);
                }
            }
        }
    } catch (...) {
        // 查询接口是 noexcept：自定义错误抛出的异常统一转换为“未匹配”。
    }
    return {};
}

} // namespace detail

/// @brief 沿错误图找第一个动态类型为 `T` 的节点；未找到返回空。
template <typename T>
std::shared_ptr<const T> As(const ErrorPtr& error) noexcept {
    return detail::FindFirstError<T>(error);
}

/// @brief 错误图中是否存在动态类型为 `T` 的节点。
template <typename T>
bool Has(const ErrorPtr& error) noexcept {
    return static_cast<bool>(detail::FindFirstError<T>(error));
}

/// @brief 错误图中是否存在指定错误码的节点（含自身）；环安全、异常安全。
inline bool HasErrorCode(const ErrorPtr& error, ErrorCode code) noexcept {
    if (!error) {
        return false;
    }
    try {
        // 快路径：起点命中时零堆分配。
        if (error->Code() == code) {
            return true;
        }
        if (!error->IsWrapping()) {
            return false;
        }
        const std::vector<ErrorPtr> root_children = error->UnwrapAll();
        if (root_children.empty()) {
            return false;
        }
        std::vector<ErrorPtr> pending;
        pending.reserve(root_children.size());
        for (auto it = root_children.rbegin(); it != root_children.rend(); ++it) {
            if (*it) {
                pending.push_back(*it);
            }
        }
        std::unordered_set<const Error*> visited;
        visited.reserve(pending.size() * 2 + 1);
        visited.insert(error.get());
        while (!pending.empty()) {
            ErrorPtr node = std::move(pending.back());
            pending.pop_back();
            if (!node || !visited.insert(node.get()).second) {
                continue;
            }
            if (node->Code() == code) {
                return true;
            }
            if (!node->IsWrapping()) {
                continue;
            }
            const std::vector<ErrorPtr> children = node->UnwrapAll();
            for (auto it = children.rbegin(); it != children.rend(); ++it) {
                if (*it) {
                    pending.push_back(*it);
                }
            }
        }
    } catch (...) {
    }
    return false;
}

// ---------------------------------------------------------------------------
// 遍历
// ---------------------------------------------------------------------------

/// @brief 遍历错误图时访问者对“当前节点”的处理决定。
enum class ErrorVisitResult : std::uint8_t {
    kContinue = 0,     ///< 继续访问当前节点的子节点。
    kSkipChildren = 1, ///< 不展开当前节点，继续兄弟节点。
    kStop = 2,         ///< 立即结束遍历。
};

using ErrorVisitor = std::function<ErrorVisitResult(const ErrorPtr&)>;

/// @brief `WalkErrors` 的结果快照。
struct WalkResult {
    std::vector<ErrorPtr> errors;                          ///< 已访问节点（前序）。
    ErrorVisitResult status = ErrorVisitResult::kContinue; ///< 结束原因。
    bool ok = true;                                        ///< false = 访问器为空或抛异常。
};

/**
 * @brief 前序深度优先遍历错误图。
 * @param error 起点；空指针返回空结果（`ok == true`）。
 * @param visitor 访问器；为空时 `ok == false`。
 * @return 访问记录；visitor 抛异常时保留已访问部分并置 `ok = false`。
 * @note 每个对象最多访问一次，自指图不会死循环。
 */
inline WalkResult WalkErrors(const ErrorPtr& error, const ErrorVisitor& visitor) noexcept {
    WalkResult result;
    if (!visitor) {
        result.ok = false;
        return result;
    }
    if (!error) {
        return result;
    }
    try {
        std::vector<ErrorPtr> pending;
        pending.push_back(error);
        std::unordered_set<const Error*> visited;
        while (!pending.empty()) {
            ErrorPtr node = std::move(pending.back());
            pending.pop_back();
            if (!node || !visited.insert(node.get()).second) {
                continue;
            }
            result.errors.push_back(node);
            const ErrorVisitResult decision = visitor(node);
            if (decision == ErrorVisitResult::kStop) {
                result.status = ErrorVisitResult::kStop;
                return result;
            }
            if (decision == ErrorVisitResult::kSkipChildren || !node->IsWrapping()) {
                continue;
            }
            const std::vector<ErrorPtr> children = node->UnwrapAll();
            for (auto it = children.rbegin(); it != children.rend(); ++it) {
                if (*it) {
                    pending.push_back(*it);
                }
            }
        }
    } catch (...) {
        result.ok = false;
    }
    return result;
}

namespace detail {

/// @brief 树形文本的递归深度上限，防止异常深的错误链撑爆字符串。
inline constexpr std::size_t kMaxTreeDepth = 64;

inline void AppendTreeLine(std::string& out, const ErrorPtr& error, std::size_t depth,
                           std::unordered_set<const Error*>& visited) {
    if (!error || depth > kMaxTreeDepth) {
        return;
    }
    if (!visited.insert(error.get()).second) {
        return;
    }
    for (std::size_t index = 0; index < depth; ++index) {
        out += "  ";
    }
    if (depth != 0) {
        out += "- ";
    }
    out += error->TypeName();
    out += ": ";
    // 多行消息压平成 " / "，保证树形对齐。
    const std::string message = error->Message();
    for (const char ch : message) {
        if (ch == '\n') {
            out += " / ";
        } else {
            out += ch;
        }
    }
    out += '\n';
    if (!error->IsWrapping()) {
        return;
    }
    const std::vector<ErrorPtr> children = error->UnwrapAll();
    for (const auto& child : children) {
        AppendTreeLine(out, child, depth + 1, visited);
    }
}

} // namespace detail

/**
 * @brief 把错误图格式化成树形文本。
 * @param error 根节点；空指针返回 `"<null>"`。
 * @return 每行一个节点，子节点缩进两格；多行消息压平为 `" / "`。
 */
inline std::string ErrorTreeString(const ErrorPtr& error) {
    if (!error) {
        return "<null>";
    }
    std::string out;
    std::unordered_set<const Error*> visited;
    detail::AppendTreeLine(out, error, 0, visited);
    if (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}


// ---------------------------------------------------------------------------
// 当前执行上下文的最近错误
// ---------------------------------------------------------------------------

/**
 * @brief 当前执行上下文的「最近错误」槽。
 *
 * @details 这是错误体系的**工作状态**，不是返回值：调用方在跨挂起点
 *          （`co_await`/`Fiber::Suspend`/回调）保留最近一次失败时使用。
 *          在 Fiber 内绑定 G、随迁移走；普通线程退化为线程局部。
 *
 * @note 只保存一个共享指针，不参与错误图查询；需要完整上下文时仍应显式
 *       传递 `ErrorPtr`，不要用本槽替代参数。
 */
inline ErrorLocal<ErrorPtr>& CurrentErrorSlot() noexcept {
    // 与 DestroyTable() 同口径：故意泄漏哨兵，避免静态析构顺序让
    // 退出阶段的 SetCurrentError()/CurrentError() 访问已析构的槽。
    static auto* const slot = new ErrorLocal<ErrorPtr>();
    return *slot;
}

/// @brief 清除当前执行上下文的最近错误。
inline void ClearCurrentError() noexcept { CurrentErrorSlot().Reset(); }

/// @brief 记录当前执行上下文的最近错误；传空指针等价于清除。
inline void SetCurrentError(ErrorPtr error) {
    if (!error) {
        ClearCurrentError();
        return;
    }
    CurrentErrorSlot().GetOrCreate() = std::move(error);
}

/// @brief 读取当前执行上下文的最近错误；没有时返回空指针。
inline ErrorPtr CurrentError() noexcept {
    ErrorPtr* const slot = CurrentErrorSlot().TryGet();
    return slot != nullptr ? *slot : ErrorPtr();
}

// ---------------------------------------------------------------------------
// 平台能力缺失的降级策略
// ---------------------------------------------------------------------------

/**
 * @brief 记录「平台能力缺失」，并按开关决定调用方是否应继续。
 *
 * @details 这是「能降级就降级」场景的唯一决策点：错误本身不静默，是否
 *          继续由调用方在**读到这里**时显式决定，而不是在各调用点各写一套
 *          `#ifdef`。
 *
 * ## 开关来源
 * 读环境变量 `GO2CPP_PLATFORM_ABILITY_LOG_ONLY`：`1` / `true` / `yes` /
 * `on`（大小写不敏感）为 log-only 模式；未设置、空串或其他值为默认模式。
 *
 * 为什么不用 `Config`：本头是零链接依赖的底层错误体系（可被任意模块单独
 * include），不能反向链接 `go2cpp_config`；但读取仍走 `config/env.hpp`
 * 这个项目唯一环境变量入口，不直接调用 `getenv`。
 *
 * @param err [in] 待记录的错误；借用，不接管所有权，可为空。
 * @return
 * - `true`：log-only 模式，调用方**应继续**（已记录，降级由业务承担）；
 * - `false`：默认模式（或 `err` 为空/不是平台能力错误），调用方**应失败**，
 *   按错误链向上返回。
 *
 * @note 每次调用都重新读环境变量：本函数不在热路径，缓存会让测试与运行期
 *       的开关切换不可预测。日志写入 `stderr`（错误体系不链接 logging），
 *       需要结构化日志的调用方可再包一层。
 */
inline bool LogPlatformAbilityAndShouldContinue(const ErrorPtr& err) {
    // step1: 只处理平台能力缺失；其他错误交回调用方原有逻辑，避免误吞。
    if (!err || err->Code() != ErrorCode::kPlatformUnsupported) {
        return false;
    }
    // step2: 记录。错误一旦产生就要可观测，log-only 只是「不返回失败」，
    // 不是「不记录」。
    const std::string message = err->Message();
    std::fprintf(stderr, "[go2cpp][platform-ability] %s\n", message.c_str());

    // step3: 读开关。未设置/空串 = 默认模式（失败）。
    const auto flag = config::GetEnv("GO2CPP_PLATFORM_ABILITY_LOG_ONLY");
    if (!flag.has_value() || flag->empty()) {
        return false;
    }
    // step4: 解析布尔值；未知取值一律按 false（失败方向），不猜测。
    std::string lowered;
    lowered.reserve(flag->size());
    for (const char ch : *flag) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return lowered == "1" || lowered == "true" || lowered == "yes" || lowered == "on";
}


/**
 * @brief Go 风格错误函数命名空间。
 *
 * @details 与 `go2cpp::errors`（Go 风格错误值层）**同名对齐**的薄封装：只是
 *          现有 `NewError`/`Wrap`/`Join`/`Unwrap`/`Is`/`As` 的别名，不改变
 *          类型链语义。跨层调用时注意：本层的 `Is` 判「是不是某类错误」，
 *          而不是 `go2cpp::errors::Is` 的对象身份匹配。
 */
namespace errors {

/// @brief 创建一条文本错误，等价于 `NewError`。
inline ErrorPtr New(std::string message) {
    return NewError(std::move(message));
}

/// @brief 在 cause 外增加一层描述，等价于 `Wrap`。
inline ErrorPtr Wrap(ErrorPtr cause, std::string message) {
    return go2cpp::error::Wrap(std::move(cause), std::move(message));
}

/// @brief 聚合多条错误，等价于 `Join`。
inline ErrorPtr Join(std::vector<ErrorPtr> causes) {
    return go2cpp::error::Join(std::move(causes));
}

/// @brief 以初始化列表聚合多条错误。
inline ErrorPtr Join(std::initializer_list<ErrorPtr> causes) {
    return go2cpp::error::Join(causes);
}

/// @brief 读取直接包装原因，等价于 `Error::Unwrap()`。
inline ErrorPtr Unwrap(const ErrorPtr& error) noexcept {
    return error ? error->Unwrap() : ErrorPtr();
}

/// @brief 判断错误链是否属于某类型，等价于 `Is`。
inline bool Is(const ErrorPtr& error, const Error& ancestor) noexcept {
    return go2cpp::error::Is(error, ancestor);
}

/// @brief 按类型提取错误，等价于 `As<T>`。
template <typename T>
inline std::shared_ptr<const T> As(const ErrorPtr& error) noexcept {
    return go2cpp::error::As<T>(error);
}

}  // namespace errors

} // namespace go2cpp::error
