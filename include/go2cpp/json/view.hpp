#pragma once

/**
 * @file view.hpp
 * @brief 只读解析入口：`go2cpp::ParseJsonView`（返回 `json::Document`，**不转 Json 树**）。
 *
 * ## 定位
 * `go2cpp/json/parser.hpp` 只提供「解析器 → Document」的底层 API；业务代码要的是
 * 「给一段文本，拿到可遍历的只读视图 + 可检查的错误」。本文件补上这层薄封装，
 * 同时保留 `JsonViewResult` 的结构化结果风格（不抛异常、`ok()`/`error()`）。
 *
 * ## 与旧 `ParseJson` 的区别
 * 旧实现（`tools/json.hpp`，已删除）把解析结果再递归转成一棵 `Json` DOM 树，
 * 每个节点一个堆分配。这里解析结果**直接留在 `Document` 的扁平池里**，
 * 只有 `Value`（16 B 句柄）供遍历，因此快得多，也不再存在「深嵌套析构递归」。
 *
 * ## 生命周期（最容易踩的坑）
 * `Document` 内的无转义字符串**借用入参 `text`**（`string_view`，零拷贝），
 * 因此 **输入缓冲必须比 `Document` 活得久**：
 * @code
 * JsonViewResult view = ParseJsonView(text);  // text 必须仍存活
 * const json::Value root = view.document().Root();
 * @endcode
 * 先销毁 `text` 再使用 `document()` 里的字符串是未定义行为（悬垂视图）。
 *
 * ## 边界与陷阱
 * - `Document` 不可拷贝、不可移动（`Value` 内含 `Document*`），因此本文件用
 *   `std::unique_ptr` 独占持有，只暴露常引用；
 * - `ok()` 为假时 `document()` 内容未定义，调用方**不要**遍历；
 * - 深度上限默认 `kDefaultJsonMaxDepth`（64），与旧 `ParseJson` 口径一致；
 *   `kJsonDepthUnlimited` 表示交给解析器按输入长度自动定上限。
 */

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "go2cpp/error/legacy.hpp"
#include "go2cpp/json/config.hpp"
#include "go2cpp/json/document.hpp"
#include "go2cpp/json/error.hpp"
#include "go2cpp/json/parser.hpp"

namespace go2cpp {

/// @brief 旧 `ParseJson` 的默认深度上限（64）：与历史行为逐字节一致。
inline constexpr std::size_t kDefaultJsonMaxDepth = 64U;

/// @brief 「不限深度」哨兵：交给解析器按输入长度自动定上限。
inline constexpr std::size_t kJsonDepthUnlimited = static_cast<std::size_t>(-1);

/**
 * @brief 深度超限错误的身份锚点（单例、故意泄漏）。
 *
 * @details 用 `Is(error, JsonDepthExceededError())` 做身份比较判断「是不是深度
 *          超限」，**不要**比较错误文本——文本会带进具体上限，随参数变化。
 *
 * @return 静态存储的错误对象；调用方不得释放、不得改写。
 */
inline ErrorPtr JsonDepthExceededError() {
  // 与旧实现同口径：故意泄漏一个 ErrorPtr 对象，避免静态析构顺序问题。
  static const ErrorPtr* const kError = new ErrorPtr(
      NewError("json: nested depth exceeds the configured limit"));
  return *kError;
}

/**
 * @brief `ParseJsonView` 的结果：只读 `json::Document` + 可检查的错误。
 *
 * @details 与旧 `JsonParseResult` 同一种「结构化结果」风格（不抛异常）；区别是
 *          这里持有 `json::Document`（arena + 扁平池）而不是 `Json` 树。
 *          `Document` 不可拷贝、不可移动，因此用 `std::unique_ptr` 独占持有。
 */
class JsonViewResult {
 public:
  /// @brief 构造空结果：分配空 `Document`；`ok()` 为真但根是 null。
  JsonViewResult() : m_document(new json::Document()) {}

  /**
   * @brief 本次解析是否成功。
   * @return true 表示 `document().Root()` 可遍历；false 表示内容未定义。
   */
  bool ok() const noexcept { return !m_error; }

  /**
   * @brief 失败原因。
   * @return 深度超限为 `Wrap(JsonDepthExceededError(), ...)`（文本含「深度」）；
   *         语法/编码错误为 `NewError("JSON 解析失败: ...")`；成功时为空。
   */
  const ErrorPtr& error() const noexcept { return m_error; }

  /**
   * @brief 只读文档视图。
   * @return `Document` 的常引用；`ok()` 为假时内容未定义，调用方**不要**遍历。
   * @note 引用只在本结果对象存活期间有效；其中的字符串是 `string_view`，
   *       指向入参 `text`（见 `ParseJsonView` 的生命周期契约）。
   */
  const json::Document& document() const noexcept { return *m_document; }

 private:
  friend JsonViewResult ParseJsonView(std::string_view text, std::size_t max_depth);

  json::Document& MutableDocument() noexcept { return *m_document; }

  std::unique_ptr<json::Document> m_document;
  ErrorPtr m_error;
};

/**
 * @brief 只读解析：返回 `json::Document`（arena + 扁平池），**不转树**。
 *
 * @param text [in] JSON 文本；不要求以 '\0' 结尾。生命周期须覆盖调用期与返回的
 *        `Document` 使用期（`Document` 内的 `string_view` 指向 `text`）。
 * @param max_depth [in] 嵌套深度上限；`kDefaultJsonMaxDepth`（64）为默认；
 *        `kJsonDepthUnlimited` 表示不限（由解析器按输入长度自动定上限）。
 *
 * @return
 * - `ok()` 为真：`document()` 可直接遍历（`Root()` / `Size()` / `At()` /
 *   `Find()` / `MemberName()`）；
 * - `ok()` 为假：`error()` 给出原因（深度超限 / 语法错误），`document()`
 *   内容未定义——调用方**不要**遍历，按 `error()` 处理。
 *
 * ## 并发/失败语义
 * - 调用约束：不共享状态，可在任意线程并发调用；每次调用独占一个 `Document`；
 * - 失败语义：不抛异常；失败时 `document()` 内容未定义、`error()` 非空。
 */
inline JsonViewResult ParseJsonView(std::string_view text,
                                    std::size_t max_depth = kDefaultJsonMaxDepth) {
  JsonViewResult result;
  // step1: 深度上限语义与旧 ParseJson 对齐：哨兵值 0 = 解析器按输入长度自动。
  json::ParserConfig config;
  config.max_depth = max_depth == kJsonDepthUnlimited ? 0 : max_depth;
  // step2: 唯一一次解析；结果直接留在 arena 里，不做树转换。
  json::Parser parser;
  ErrorPtr parse_error;
  if (!parser.Parse(text, result.MutableDocument(), parse_error, config)) {
    // step3: 深度超限用身份锚点包装，便于 Is(error, JsonDepthExceededError())。
    const auto json_error = As<json::JsonError>(parse_error);
    if (json_error != nullptr &&
        json_error->Failure() == json::JsonFailure::kDepthExceeded) {
      const std::string limit_text = max_depth == kJsonDepthUnlimited
                                         ? std::string("（按输入长度自动）")
                                         : std::to_string(max_depth);
      result.m_error = Wrap(JsonDepthExceededError(),
                            "JSON 嵌套深度超过上限 " + limit_text +
                                "（解析器在压入下一层容器时早退）");
    } else {
      result.m_error =
          NewError(std::string("JSON 解析失败: ") + ErrorMessage(parse_error));
    }
  }
  return result;
}

/**
 * @brief 解析失败后取可读错误文本（成功时为空串）。
 * @param result [in] `ParseJsonView` 的结果；借用，调用期间有效。
 * @return `error()` 的文本；`ok()` 为真时返回空串。
 */
inline std::string JsonViewErrorText(const JsonViewResult& result) {
  return result.ok() ? std::string() : ErrorMessage(result.error());
}

}  // namespace go2cpp
