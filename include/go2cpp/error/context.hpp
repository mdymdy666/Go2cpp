#pragma once

/**
 * @file context.hpp
 * @brief 结构化错误上下文（context/span）：把「哪一步、哪个对象、哪个 trace」
 *        作为 key/value 挂在错误链上，而不是拼进错误文本。
 *
 * @details 本文件是 `error.hpp` 的**扩展层**：不修改 `Error` 基类接口，
 *          只新增一个 `ContextError` 节点类型与四个自由函数。错误链因此
 *          保持「不可变节点 + 图查询」的既有语义，新增能力对旧代码零影响。
 *
 * ## 为什么不把上下文拼进 Message()
 *
 * 工业实现（anyhow `ContextError`、absl `Status::SetPayload`）都把上下文
 * 当作**结构化数据**，只在展示时格式化：
 *
 * - 机器可用：`ErrorContexts()` 返回 key/value，监控/重试策略可按
 *   `retry_after`、`span_id` 决策，不必解析人类文本；
 * - 不污染用户文本：`Message()` 仍是原因链的原文，日志可读性不退化；
 * - 可合并：连续 `WithContext` 合并进同一个节点（同 key 覆盖），链深不增长。
 *
 * ## 语义（与 anyhow / absl 的差异）
 *
 * | 能力 | 本实现 | anyhow | absl::Status |
 * |---|---|---|---|
 * | 是否改变错误文本 | 否 | 否（Display 追加 context） | 否 |
 * | 类型判定是否穿透 | `As<T>` 穿透；`IsA` 不穿透 | `downcast` 穿透 | 不适用 |
 * | 同 key 重复 | 后者覆盖（absl 语义） | 允许多层 | 覆盖 |
 * | 可变性 | 不可变 | 不可变 | ok 状态可变 |
 *
 * **`IsA` 不穿透**是刻意的：`ContextError` 的祖先链是
 * `go2cpp.ContextError -> go2cpp.Error`，`IsA("go2cpp.IOError")` 返回 false；
 * 需要「内层是不是 IO 错误」时用 `As<IOError>`（它沿图遍历，天然穿透）。
 * 这与 anyhow 的 context 类型参与 `downcast` 不同，但避免了类型链语义被
 * 包装层污染（类型链只描述「错误种类」，不描述「包装了几层」）。
 *
 * ## 并发与生命周期
 *
 * `ContextError` 构造后不可变，`ErrorPtr` 可跨线程/Fiber 传递；上下文
 * 字符串按值持有，不引用调用方内存。`ContextString` 等查询只读。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include "go2cpp/error/error.hpp"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace go2cpp::error {

/**
 * @brief 一条结构化错误上下文。
 *
 * @details `key` 命名空间建议用点号分层（`"http.status"`、
 *          `"retry.after_ms"`），与 absl payload 的 type_url 同一思路；
 *          `value` 是已序列化的文本，本层不做类型解释。
 */
struct ErrorContext {
    std::string key;   ///< 键；空 key 的上下文被 `WithContext` 拒绝（返回原错误）。
    std::string value; ///< 值；可为空串（表示「键存在但无值」，与缺失不同）。

    ErrorContext() = default;

    /**
     * @brief 构造一条上下文。
     * @param k [in] 键，**复制**；调用方保留所有权。
     * @param v [in] 值，**复制**；可为空。
     */
    ErrorContext(std::string k, std::string v) : key(std::move(k)), value(std::move(v)) {}
};

/**
 * @brief 携带结构化上下文的错误节点：单原因包装 + 若干 key/value。
 *
 * @details `Message()` / `Code()` **透传内层原因**；上下文只通过
 *          `Contexts()` / `ContextString()` 暴露。`Unwrap()` 返回内层原因，
 *          因此 `As<T>` / `Has<T>` / `WalkErrors` 等图查询会自然穿透本节点。
 *
 *          连续 `WithContext` 在**最外层是 ContextError** 时合并到同一节点
 *          （同 key 覆盖），链深不随上下文条数增长；这是与 `Wrap` 的关键
 *          区别——`Wrap` 每层都产生新的文本层，context 不产生文本层。
 */
class ContextError final : public Error {
 public:
    GO2CPP_ERROR_TYPE("go2cpp.ContextError", Error)

    ContextError() = default;

    /**
     * @brief 创建上下文节点。
     * @param cause [in] 内层原因；所有权移交本对象，可为空（空节点等价叶子）。
     * @param contexts [in] 上下文列表；所有权移交，空列表允许。
     */
    ContextError(ErrorPtr cause, std::vector<ErrorContext> contexts)
        : m_cause(std::move(cause)), m_contexts(std::move(contexts)) {}

    ~ContextError() override { detail::EnqueueDestroy(std::move(m_cause)); }

    ContextError(const ContextError&) = delete;
    ContextError& operator=(const ContextError&) = delete;

    /// @brief 面向用户的错误文本：**内层原文**，不追加 key/value。
    std::string Message() const override {
        return m_cause ? m_cause->Message() : std::string();
    }

    /// @brief 错误码：透传内层；空原因返回 `kUnknown`。
    ErrorCode Code() const noexcept override {
        return m_cause ? m_cause->Code() : ErrorCode::kUnknown;
    }

    /// @brief 有内层原因时为 true（`WalkErrors` 会继续展开）。
    bool IsWrapping() const noexcept override { return m_cause != nullptr; }

    /// @brief 内层原因；无原因返回空指针。
    ErrorPtr Unwrap() const override { return m_cause; }

    /// @brief 直接原因（`level != 0`）或全部后代（`level == 0`）。
    std::vector<ErrorPtr> UnwrapAll(std::size_t level = 1) const override;

    /**
     * @brief 追加原因：**不支持**，返回 false 且不改变链。
     * @param cause [in] 忽略。
     * @return 恒 false。
     * @note 上下文节点的职责是「标注」而非「续接文本链」；要追加原因请对
     *       `Unwrap()` 得到的错误调用 `AddError`，或用 `Wrap` 重新包装。
     */
    bool AddError(ErrorPtr cause) override {
        (void)cause;
        return false;
    }

    /// @brief 当前节点携带的上下文（从外到内、按添加顺序；同 key 已覆盖）。
    const std::vector<ErrorContext>& Contexts() const noexcept { return m_contexts; }

 private:
    ErrorPtr m_cause;                  ///< 内层原因；可为空。
    std::vector<ErrorContext> m_contexts; ///< 结构化上下文；空列表合法。
};

inline std::vector<ErrorPtr> ContextError::UnwrapAll(std::size_t level) const {
    if (level != 0) {
        if (!m_cause) {
            return {};
        }
        return {m_cause};
    }
    return detail::CollectDescendants(*this);
}

/**
 * @brief 给错误挂一条结构化上下文。
 *
 * @param cause [in] 被标注的错误；所有权移交（`shared_ptr` 移动）。空指针
 *              返回空指针（与 `Wrap` 一致：不静默吞掉空原因）。
 * @param key [in] 上下文键；**空 key 直接返回原错误**（不复制、不建节点）。
 * @param value [in] 上下文值；可空，空值表示「键存在但无值」。
 * @return 新的 `ContextError`；若 `cause` 最外层已是 `ContextError`，则与其
 *         合并（同 key 覆盖、其余追加），链深不增长。
 *
 * ## 定位
 * 错误传播的唯一上下文入口；调用点只需一行，不改变错误类型判断与错误码，
 * 也不改变 `Message()` 文本。遗漏上下文会让线上日志只能看到「失败」而
 * 看不到「哪一步失败」，排障成本最高。
 *
 * ## 步骤
 * step1. 空原因/空 key 直接返回（不做任何分配）。
 * step2. 最外层是 ContextError 时，取它的上下文列表与内层原因，准备合并。
 * step3. 同 key 覆盖（absl 语义），不同 key 追加。
 * step4. 用合并后的列表构造新的不可变节点，所有权移交。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；`cause` 必须是调用方独占的 `shared_ptr`（按值移动，
 *   不与其他线程共享同一 `shared_ptr` 对象）。
 * - 原子性：构造成功返回新节点；失败（`bad_alloc`）抛异常，`cause` 由
 *   传入的副本析构，调用方原对象不受影响（按值传参）。
 * - 不变量：返回非空；返回节点的 `Message()` 与 `cause` 的 `Message()` 逐字节相等。
 */
inline ErrorPtr WithContext(ErrorPtr cause, std::string key, std::string value) {
    // step1: 空原因/空 key 不做任何分配。
    if (!cause) {
        return nullptr;
    }
    if (key.empty()) {
        return cause;
    }
    // step2: 合并已有上下文（只合并最外层；内层 ContextError 罕见，保持链）。
    std::vector<ErrorContext> contexts;
    ErrorPtr inner = std::move(cause);
    if (const auto* existing = dynamic_cast<const ContextError*>(inner.get())) {
        contexts = existing->Contexts();
        inner = existing->Unwrap();
    }
    // step3: 同 key 覆盖，不同 key 追加。
    bool replaced = false;
    for (auto& context : contexts) {
        if (context.key == key) {
            context.value = std::move(value);
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        contexts.push_back(ErrorContext{std::move(key), std::move(value)});
    }
    // step4: 构造不可变节点；inner 为空时节点退化为带上下文的叶子。
    return MakeError<ContextError>(std::move(inner), std::move(contexts));
}

/**
 * @brief 批量挂上下文（按列表顺序应用，同 key 后者覆盖）。
 * @param cause [in] 被标注的错误；所有权移交，空指针返回空指针。
 * @param contexts [in] 上下文列表；借用，函数内复制。
 * @return 合并后的新错误；空列表返回原错误。
 */
inline ErrorPtr WithContext(ErrorPtr cause, std::initializer_list<ErrorContext> contexts) {
    ErrorPtr result = std::move(cause);
    for (const auto& context : contexts) {
        result = WithContext(std::move(result), context.key, context.value);
    }
    return result;
}

/**
 * @brief 收集错误图中全部结构化上下文（前序：外层节点在前）。
 *
 * @param error [in] 起点；空指针返回空列表。
 * @return 上下文列表；同一节点内的顺序即添加顺序，跨节点按图遍历顺序。
 * @note 不去重；环安全的遍历由 `WalkErrors` 保证。
 */
inline std::vector<ErrorContext> ErrorContexts(const ErrorPtr& error) {
    std::vector<ErrorContext> result;
    if (!error) {
        return result;
    }
    const WalkResult walk = WalkErrors(error, [&result](const ErrorPtr& node) {
        const auto* context = dynamic_cast<const ContextError*>(node.get());
        if (context != nullptr) {
            result.insert(result.end(), context->Contexts().begin(), context->Contexts().end());
        }
        return ErrorVisitResult::kContinue;
    });
    (void)walk;
    return result;
}

/**
 * @brief 判断错误图中是否存在指定 key 的上下文。
 * @param error [in] 起点；空指针返回 false。
 * @param key [in] 要查找的键。
 * @return 存在返回 true。
 */
inline bool HasContext(const ErrorPtr& error, std::string_view key) {
    const std::vector<ErrorContext> contexts = ErrorContexts(error);
    for (const auto& context : contexts) {
        if (context.key == key) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 把上下文格式化为一行诊断文本。
 *
 * @param error [in] 起点；空指针或无线索返回空串。
 * @param pair_separator [in] 条与条之间的分隔符；默认 `", "`。
 * @param key_value_separator [in] 键值分隔符；默认 `"="`。
 * @return 形如 `"http.status=503, retry.after_ms=200"` 的文本。
 * @note **不转义**：key/value 中若含分隔符会产生歧义；上下文值应是短标签，
 *       长文本请用 `Message()`。需要机器可读时用 `ErrorContexts()`。
 */
inline std::string ContextString(const ErrorPtr& error, std::string_view pair_separator = ", ",
                                 std::string_view key_value_separator = "=") {
    const std::vector<ErrorContext> contexts = ErrorContexts(error);
    std::string result;
    for (const auto& context : contexts) {
        if (!result.empty()) {
            result += pair_separator;
        }
        result += context.key;
        result += key_value_separator;
        result += context.value;
    }
    return result;
}

} // namespace go2cpp::error
