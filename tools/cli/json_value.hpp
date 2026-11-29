/**
 * @file json_value.hpp
 * @brief CLI 内部 JSON 值容器：解析走 `go2cpp::json::Document`，序列化走本文件。
 *
 * ## 为什么存在
 * `tools/cli` 的 `graph.cpp` / `commands.cpp` 需要一棵**可读可写**的 JSON 值树
 * （`json j = json::object(); j["k"] = v;`、`push_back`、按 key 查找、迭代）。
 * 新 JSON 引擎（`include/go2cpp/json/`）的解析产物是只读的 `Document` + 16 B
 * `Value` 句柄，不提供写入 API；`JsonBuilder` 只能顺序流式写。
 *
 * 本文件因此提供 CLI 私有的最小值容器：
 * - **解析**：`Json::parse()` 调 `go2cpp::ParseJsonView`（新引擎），把 `Document`
 *   递归复制成一棵独立的值树（CLI 需要跨语句持有它，不能依赖 Document 生命周期）；
 * - **序列化**：`dump()` 按 nlohmann 风格输出紧凑或 pretty 文本（与旧 CLI 输出
 *   逐字节兼容：`dump(2)` 用 `": "` 与两空格缩进）；
 * - **写入**：`object()` / `array()` / `operator[]` / `push_back`。
 *
 * ## 边界与陷阱
 * - 数字分 `int64` / `uint64` / `double` 三种节点（与旧 DOM 一致）：解析时非负整数
 *   落 `uint64`，负数落 `int64`，带小数点/指数的落 `double`。
 * - 真值类型不做隐式跨类型转换：`get<T>()` 类型不符时返回 `T{}`，不抛异常
 *   （CLI 的 dump 字段可能来自旧版本，缺字段/类型变化必须降级而不是崩溃）。
 * - 对象用 `std::map`（按 key 有序），数组用 `std::vector`；两者都保持插入后
 *   的稳定地址，`find()` 返回的指针在容器不再被修改前有效。
 */

#pragma once

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "go2cpp/json.hpp"

namespace go2cpp::cli {

/**
 * @brief CLI 私有 JSON 值：null / bool / int64 / uint64 / double / string / array / object。
 *
 * @details 拷贝/移动都是深拷贝（对象是 `std::map`、数组是 `std::vector`）。
 *          默认构造为 `null`，与旧 DOM 的 `json()` 一致。
 */
class Json {
 public:
  using array_t = std::vector<Json>;
  using object_t = std::map<std::string, Json>;

  /// @brief 构造 `null`。
  Json() noexcept = default;
  /// @brief 构造 `null`。
  Json(std::nullptr_t) noexcept {}  // NOLINT(google-explicit-constructor)
  /// @brief 构造布尔值。
  Json(bool value) : m_kind(Kind::kBool), m_bool(value) {}  // NOLINT
  /// @brief 构造有符号整数。
  template <typename T, std::enable_if_t<std::is_integral_v<T> && std::is_signed_v<T> &&
                                             !std::is_same_v<T, bool>,
                                         int> = 0>
  Json(T value) : m_kind(Kind::kInt), m_int(static_cast<std::int64_t>(value)) {}  // NOLINT
  /// @brief 构造无符号整数。
  template <typename T, std::enable_if_t<std::is_integral_v<T> && std::is_unsigned_v<T> &&
                                             !std::is_same_v<T, bool>,
                                         int> = 0>
  Json(T value) : m_kind(Kind::kUint), m_uint(static_cast<std::uint64_t>(value)) {}  // NOLINT
  /// @brief 构造浮点数。
  Json(double value) : m_kind(Kind::kDouble), m_double(value) {}  // NOLINT
  /// @brief 构造字符串。
  Json(const char* value) : m_kind(Kind::kString), m_string(value == nullptr ? "" : value) {}  // NOLINT
  /// @brief 构造字符串。
  Json(std::string value) : m_kind(Kind::kString), m_string(std::move(value)) {}  // NOLINT
  /// @brief 构造字符串。
  Json(std::string_view value) : m_kind(Kind::kString), m_string(value) {}  // NOLINT

  /// @brief 用 `{{"k", v}, ...}` 构造对象。
  Json(std::initializer_list<std::pair<std::string, Json>> members) : m_kind(Kind::kObject) {
    for (const auto& member : members) {
      m_object[member.first] = member.second;
    }
  }

  /// @brief 用 `std::vector<std::string>` 构造字符串数组。
  Json(const std::vector<std::string>& values) : m_kind(Kind::kArray) {
    m_array.reserve(values.size());
    for (const auto& value : values) {
      m_array.emplace_back(value);
    }
  }

  /// @brief 用 `std::vector<std::vector<std::string>>` 构造二维字符串数组。
  Json(const std::vector<std::vector<std::string>>& values) : m_kind(Kind::kArray) {
    m_array.reserve(values.size());
    for (const auto& value : values) {
      m_array.emplace_back(value);
    }
  }

  /// @brief 用 `std::map<std::string, std::string>` 构造字符串对象。
  Json(const std::map<std::string, std::string>& values) : m_kind(Kind::kObject) {
    for (const auto& [key, value] : values) {
      m_object[key] = Json(value);
    }
  }

  /// @brief 用键值对构造对象（`json::object()` 的等价物）。
  static Json object() {
    Json value;
    value.m_kind = Kind::kObject;
    return value;
  }

  /// @brief 构造空数组（`json::array()` 的等价物）。
  static Json array() {
    Json value;
    value.m_kind = Kind::kArray;
    return value;
  }

  /**
   * @brief 解析 JSON 文本。
   *
   * @param text [in] JSON 文本。
   * @param callback [in] 兼容旧签名的占位参数，忽略。
   * @param allow_exceptions [in] true 时解析失败抛 `std::runtime_error`；
   *        false 时返回 `is_discarded() == true` 的对象。
   * @return 解析出的值；输入为空或失败时按 `allow_exceptions` 处理。
   */
  static Json parse(std::string_view text, std::nullptr_t callback = nullptr,
                    bool allow_exceptions = true);

  /// @brief 解析失败标记（`parse(..., false)` 失败时为 true）。
  bool is_discarded() const noexcept { return m_kind == Kind::kDiscarded; }

  // ---- 类型判定 ------------------------------------------------------------

  bool is_null() const noexcept { return m_kind == Kind::kNull; }
  bool is_boolean() const noexcept { return m_kind == Kind::kBool; }
  bool is_number_integer() const noexcept {
    return m_kind == Kind::kInt || m_kind == Kind::kUint;
  }
  bool is_number_unsigned() const noexcept { return m_kind == Kind::kUint; }
  bool is_number() const noexcept {
    return m_kind == Kind::kInt || m_kind == Kind::kUint || m_kind == Kind::kDouble;
  }
  bool is_string() const noexcept { return m_kind == Kind::kString; }
  bool is_array() const noexcept { return m_kind == Kind::kArray; }
  bool is_object() const noexcept { return m_kind == Kind::kObject; }

  /// @brief 元素个数（数组/对象）；标量返回 0。
  std::size_t size() const noexcept {
    if (m_kind == Kind::kArray) {
      return m_array.size();
    }
    if (m_kind == Kind::kObject) {
      return m_object.size();
    }
    return 0;
  }

  /// @brief 是否为空容器（数组/对象元素数为 0）；标量返回 true。
  bool empty() const noexcept { return size() == 0; }

  /// @brief 对象是否含 key；非对象恒 false。
  bool contains(std::string_view key) const {
    return m_kind == Kind::kObject && m_object.find(std::string(key)) != m_object.end();
  }

  /// @brief 按 key 查对象成员；找不到或非对象返回 nullptr。
  const Json* find(std::string_view key) const {
    if (m_kind != Kind::kObject) {
      return nullptr;
    }
    const auto it = m_object.find(std::string(key));
    return it == m_object.end() ? nullptr : &it->second;
  }

  /// @brief 取值；类型不符返回 `T{}`。供 CLI 在旧 dump 字段缺失时降级。
  template <typename T>
  T get() const {
    if constexpr (std::is_same_v<T, bool>) {
      if (m_kind == Kind::kBool) {
        return m_bool;
      }
      if (m_kind == Kind::kInt) {
        return m_int != 0;
      }
      if (m_kind == Kind::kUint) {
        return m_uint != 0;
      }
      return false;
    } else if constexpr (std::is_same_v<T, std::string>) {
      return m_kind == Kind::kString ? m_string : std::string();
    } else if constexpr (std::is_floating_point_v<T>) {
      if (m_kind == Kind::kDouble) {
        return static_cast<T>(m_double);
      }
      if (m_kind == Kind::kInt) {
        return static_cast<T>(m_int);
      }
      if (m_kind == Kind::kUint) {
        return static_cast<T>(m_uint);
      }
      return T{};
    } else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
      if (m_kind == Kind::kInt) {
        return static_cast<T>(m_int);
      }
      if (m_kind == Kind::kUint) {
        return static_cast<T>(m_uint);
      }
      if (m_kind == Kind::kDouble) {
        return static_cast<T>(m_double);
      }
      return T{};
    } else if constexpr (std::is_integral_v<T> && std::is_unsigned_v<T>) {
      if (m_kind == Kind::kUint) {
        return static_cast<T>(m_uint);
      }
      if (m_kind == Kind::kInt) {
        return m_int < 0 ? T{} : static_cast<T>(m_int);
      }
      if (m_kind == Kind::kDouble) {
        return static_cast<T>(m_double);
      }
      return T{};
    } else {
      return T{};
    }
  }

  /// @brief 按 key 取成员值；缺失或类型不符返回 `fallback`。
  template <typename T>
  T value(std::string_view key, const T& fallback) const {
    const Json* found = find(key);
    return found == nullptr ? fallback : found->get<T>();
  }

  // ---- 读写访问 ------------------------------------------------------------

  /// @brief 只读下标：缺失时返回静态 null（旧 DOM 语义）。
  const Json& operator[](std::string_view key) const {
    const Json* found = find(key);
    return found == nullptr ? Null() : *found;
  }

  /// @brief 可写下标：null 自动变对象，返回成员引用。
  Json& operator[](const std::string& key) {
    if (m_kind == Kind::kNull || m_kind == Kind::kDiscarded) {
      m_kind = Kind::kObject;
    }
    return m_object[key];
  }

  /// @brief 只读数组下标：越界返回静态 null。
  const Json& operator[](std::size_t index) const {
    if (m_kind != Kind::kArray || index >= m_array.size()) {
      return Null();
    }
    return m_array[index];
  }

  /// @brief 数组追加。
  void push_back(Json value) {
    if (m_kind == Kind::kNull || m_kind == Kind::kDiscarded) {
      m_kind = Kind::kArray;
    }
    m_array.push_back(std::move(value));
  }

  /// @brief 迭代器：对象按 key 序、数组按位置；`*it` 是值，`it.key()` 是键。
  class iterator {
   public:
    iterator() = default;

    const Json& operator*() const { return m_owner->ValueAt(m_index); }
    const Json* operator->() const { return &m_owner->ValueAt(m_index); }

    iterator& operator++() {
      ++m_index;
      return *this;
    }
    bool operator==(const iterator& other) const {
      return m_owner == other.m_owner && m_index == other.m_index;
    }
    bool operator!=(const iterator& other) const { return !(*this == other); }

    /// @brief 当前成员的 key；数组迭代返回下标字符串。
    std::string key() const { return m_owner->KeyAt(m_index); }
    /// @brief 当前成员的值。
    const Json& value() const { return m_owner->ValueAt(m_index); }

   private:
    friend class Json;
    iterator(const Json* owner, std::size_t index) : m_owner(owner), m_index(index) {}
    const Json* m_owner{nullptr};
    std::size_t m_index{0};
  };

  iterator begin() const { return iterator(this, 0); }
  iterator end() const { return iterator(this, size()); }

  /// @brief 对象成员只读视图（供 range-for；`entry.second` 是值）。
  const object_t& items() const { return m_object; }

  // ---- 序列化 --------------------------------------------------------------

  /**
   * @brief 序列化成 JSON 文本。
   * @param indent [in] `>0` 按层缩进（pretty）；其他值输出紧凑单行。
   * @return JSON 文本；字符串按 nlohmann 规则转义（非 ASCII 原样）。
   */
  std::string dump(int indent = -1) const {
    std::string out;
    Dump(&out, indent, 0);
    return out;
  }

 private:
  friend class JsonParser;

  enum class Kind : std::uint8_t {
    kNull = 0,
    kBool,
    kInt,
    kUint,
    kDouble,
    kString,
    kArray,
    kObject,
    kDiscarded,
  };

  static const Json& Null() {
    static const Json value;
    return value;
  }

  const Json& ValueAt(std::size_t index) const {
    if (m_kind == Kind::kArray) {
      return index < m_array.size() ? m_array[index] : Null();
    }
    if (m_kind == Kind::kObject) {
      if (index >= m_object.size()) {
        return Null();
      }
      auto it = m_object.begin();
      std::advance(it, static_cast<std::ptrdiff_t>(index));
      return it->second;
    }
    return Null();
  }

  std::string KeyAt(std::size_t index) const {
    if (m_kind != Kind::kObject || index >= m_object.size()) {
      return {};
    }
    auto it = m_object.begin();
    std::advance(it, static_cast<std::ptrdiff_t>(index));
    return it->first;
  }

  void Dump(std::string* out, int indent, int depth) const;

  Kind m_kind{Kind::kNull};
  bool m_bool{false};
  std::int64_t m_int{0};
  std::uint64_t m_uint{0};
  double m_double{0.0};
  std::string m_string;
  array_t m_array;
  object_t m_object;
};

namespace detail {

/// @brief 把 Document 树复制成 CLI 私有值树（Document 生命周期不跨调用）。
inline Json FromDocument(const json::Value& value);

inline Json FromDocumentArray(const json::Value& value) {
  Json result = Json::array();
  for (std::size_t index = 0; index < value.Size(); ++index) {
    result.push_back(FromDocument(value.At(index)));
  }
  return result;
}

inline Json FromDocumentObject(const json::Value& value) {
  Json result = Json::object();
  for (std::size_t index = 0; index < value.Size(); ++index) {
    result[std::string(value.MemberName(index))] = FromDocument(value.At(index));
  }
  return result;
}

inline Json FromDocument(const json::Value& value) {
  if (value.IsNull()) {
    return Json();
  }
  if (value.IsBool()) {
    return Json(value.As<bool>());
  }
  if (value.IsInt()) {
    std::int64_t number = 0;
    if (value.As(number)) {
      return Json(number);
    }
  }
  if (value.IsDouble()) {
    double number = 0.0;
    if (value.As(number)) {
      return Json(number);
    }
  }
  if (value.IsString()) {
    return Json(std::string(value.AsText()));
  }
  if (value.IsArray()) {
    return FromDocumentArray(value);
  }
  if (value.IsObject()) {
    return FromDocumentObject(value);
  }
  // Decimal 等无法无损失进 double 的节点：按文本字符串保留。
  return Json(std::string(value.AsText()));
}

inline void AppendEscaped(std::string* out, std::string_view text) {
  out->push_back('"');
  for (const unsigned char ch : text) {
    switch (ch) {
      case '"': out->append("\\\""); break;
      case '\\': out->append("\\\\"); break;
      case '\b': out->append("\\b"); break;
      case '\f': out->append("\\f"); break;
      case '\n': out->append("\\n"); break;
      case '\r': out->append("\\r"); break;
      case '\t': out->append("\\t"); break;
      default:
        if (ch < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
          out->append(buffer);
        } else {
          out->push_back(static_cast<char>(ch));
        }
    }
  }
  out->push_back('"');
}

inline void AppendNumber(std::string* out, double value) {
  char buffer[64];
  const auto [pointer, error] =
      std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
  if (error != std::errc{}) {
    out->append("null");
    return;
  }
  out->append(buffer, static_cast<std::size_t>(pointer - buffer));
  bool has_point = false;
  for (const char* cursor = buffer; cursor != pointer; ++cursor) {
    if (*cursor == '.' || *cursor == 'e' || *cursor == 'E') {
      has_point = true;
      break;
    }
  }
  if (!has_point) {
    out->append(".0");  // nlohmann 与 JsonBuilder 都把整值 double 写成 "1.0"。
  }
}

}  // namespace detail

inline void Json::Dump(std::string* out, int indent, int depth) const {
  switch (m_kind) {
    case Kind::kNull:
      out->append("null");
      return;
    case Kind::kDiscarded:
      out->append("null");
      return;
    case Kind::kBool:
      out->append(m_bool ? "true" : "false");
      return;
    case Kind::kInt: {
      char buffer[32];
      const auto [pointer, error] = std::to_chars(buffer, buffer + sizeof(buffer), m_int);
      if (error == std::errc{}) {
        out->append(buffer, static_cast<std::size_t>(pointer - buffer));
      } else {
        out->append("0");
      }
      return;
    }
    case Kind::kUint: {
      char buffer[32];
      const auto [pointer, error] = std::to_chars(buffer, buffer + sizeof(buffer), m_uint);
      if (error == std::errc{}) {
        out->append(buffer, static_cast<std::size_t>(pointer - buffer));
      } else {
        out->append("0");
      }
      return;
    }
    case Kind::kDouble:
      detail::AppendNumber(out, m_double);
      return;
    case Kind::kString:
      detail::AppendEscaped(out, m_string);
      return;
    case Kind::kArray: {
      if (m_array.empty()) {
        out->append("[]");
        return;
      }
      if (indent <= 0) {
        out->push_back('[');
        for (std::size_t index = 0; index < m_array.size(); ++index) {
          if (index != 0) {
            out->push_back(',');
          }
          m_array[index].Dump(out, indent, depth + 1);
        }
        out->push_back(']');
        return;
      }
      out->append("[\n");
      for (std::size_t index = 0; index < m_array.size(); ++index) {
        out->append(static_cast<std::size_t>((depth + 1) * indent), ' ');
        m_array[index].Dump(out, indent, depth + 1);
        if (index + 1 != m_array.size()) {
          out->push_back(',');
        }
        out->push_back('\n');
      }
      out->append(static_cast<std::size_t>(depth * indent), ' ');
      out->push_back(']');
      return;
    }
    case Kind::kObject: {
      if (m_object.empty()) {
        out->append("{}");
        return;
      }
      if (indent <= 0) {
        out->push_back('{');
        bool first = true;
        for (const auto& [key, value] : m_object) {
          if (!first) {
            out->push_back(',');
          }
          first = false;
          detail::AppendEscaped(out, key);
          out->push_back(':');
          value.Dump(out, indent, depth + 1);
        }
        out->push_back('}');
        return;
      }
      out->append("{\n");
      bool first = true;
      for (const auto& [key, value] : m_object) {
        if (!first) {
          out->append(",\n");
        }
        first = false;
        out->append(static_cast<std::size_t>((depth + 1) * indent), ' ');
        detail::AppendEscaped(out, key);
        out->append(": ");
        value.Dump(out, indent, depth + 1);
      }
      out->push_back('\n');
      out->append(static_cast<std::size_t>(depth * indent), ' ');
      out->push_back('}');
      return;
    }
  }
}

inline Json Json::parse(std::string_view text, std::nullptr_t, bool allow_exceptions) {
  const go2cpp::JsonViewResult result = go2cpp::ParseJsonView(text);
  if (!result.ok()) {
    if (allow_exceptions) {
      throw std::runtime_error(go2cpp::JsonViewErrorText(result));
    }
    Json discarded;
    discarded.m_kind = Kind::kDiscarded;
    return discarded;
  }
  return detail::FromDocument(result.document().Root());
}

}  // namespace go2cpp::cli
