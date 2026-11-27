#pragma once

/**
 * @file sax.hpp
 * @brief json 的 SAX 单遍解析与 NDJSON 流式解析（S3a-4）。
 *
 * 不建 DOM、不持有输入，内存只与深度、单串长度有关；NDJSON 单行上限默认 1 MiB。
 * 回调 view 仅在回调内有效；失败时可能已收到前缀事件；错误文本口径同 `JsonError`。
 */

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <istream>
#include <string>
#include <string_view>

namespace go2cpp::json {
class SaxHandler {
 public:
  virtual ~SaxHandler() = default;
  virtual void on_start_object() {}
  virtual void on_end_object() {}
  virtual void on_start_array() {}
  virtual void on_end_array() {}
  virtual void on_key(std::string_view) {}
  virtual void on_string(std::string_view) {}
  virtual void on_integer(std::int64_t) {}
  virtual void on_number(double) {}
  virtual void on_bool(bool) {}
  virtual void on_null() {}
};
class NullSaxHandler final : public SaxHandler {};
inline constexpr std::size_t kSaxMaxDepth = 1024;  ///< 与 ParserConfig::max_depth 默认值一致。
inline constexpr std::size_t kDefaultNdjsonLineBytes = std::size_t{1} << 20;  ///< NDJSON 单行默认上限。
bool ParseSax(std::string_view input, SaxHandler& handler, std::string* error);
bool ParseNdjson(std::istream& in, SaxHandler& handler,
                 std::size_t max_line_bytes = kDefaultNdjsonLineBytes,
                 std::string* error = nullptr);
namespace sax_detail {
inline void ComputePosition(const char* begin, const char* position, std::size_t& line,
                            std::size_t& column) noexcept {
  line = 1; column = 1;
  for (const char* cursor = begin; cursor < position; ++cursor) {
    if (*cursor == '\n' || (*cursor == '\r' && (cursor + 1 >= position || cursor[1] != '\n'))) { ++line; column = 1; }
    else if (*cursor != '\r') ++column;
  }
}
enum class LineStatus { kOk, kEof, kTooLong, kIoError };
inline LineStatus ReadLineBounded(std::istream& in, std::string& line, std::size_t max_bytes) {
  line.clear(); char value = '\0'; bool any = false;
  while (in.get(value)) {
    any = true;
    if (value == '\n') return LineStatus::kOk;
    if (max_bytes != 0 && line.size() >= max_bytes) { while (in.get(value)) if (value == '\n') break; return LineStatus::kTooLong; }
    line.push_back(value);
  }
  if (in.bad()) return LineStatus::kIoError;
  return any ? LineStatus::kOk : LineStatus::kEof;
}
class SaxParser {
 public:
  SaxParser(std::string_view input, SaxHandler& handler, std::string* error)
      : begin_(input.data()), cursor_(begin_), end_(begin_ + input.size()), handler_(handler), error_(error) {}
  bool Run() { if (!ParseValue(0)) return false; SkipWs(); return cursor_ == end_ ? true : Fail("trailing garbage"); }
 private:
  bool Fail(const char* message) {
    if (error_ == nullptr) return false;
    std::size_t line = 1, column = 1;
    ComputePosition(begin_, cursor_, line, column);
    *error_ = "line " + std::to_string(line) + " column " + std::to_string(column) + ": " + message;
    return false;
  }
  void SkipWs() noexcept {
    while (cursor_ < end_ && (*cursor_ == ' ' || *cursor_ == '\t' || *cursor_ == '\n' || *cursor_ == '\r')) ++cursor_;
  }
  bool Match(std::string_view text) const noexcept {
    return std::string_view(cursor_, static_cast<std::size_t>(end_ - cursor_)).substr(0, text.size()) == text;
  }
  bool ParseValue(std::size_t depth) {
    if (depth > kSaxMaxDepth) return Fail("maximum depth exceeded");
    SkipWs();
    if (cursor_ == end_) return Fail("unexpected end of input");
    if (*cursor_ == '{') return ParseContainer('}', depth, true);
    if (*cursor_ == '[') return ParseContainer(']', depth, false);
    if (*cursor_ == '"') return ParseStringValue();
    if (*cursor_ == 't') return ParseLiteral("true", true);
    if (*cursor_ == 'f') return ParseLiteral("false", false);
    if (*cursor_ == 'n') return ParseNull();
    if (*cursor_ == '-' || (*cursor_ >= '0' && *cursor_ <= '9')) return ParseNumber();
    return Fail("unexpected character");
  }
  bool ParseLiteral(std::string_view text, bool value) {
    if (!Match(text)) return Fail("invalid literal");
    cursor_ += text.size(); handler_.on_bool(value); return true;
  }
  bool ParseNull() {
    if (!Match("null")) return Fail("invalid literal");
    cursor_ += 4; handler_.on_null(); return true;
  }
  /// @brief 对象/数组共用骨架；`close` 是右括号，`object` 决定 key/冒号分支与回调。
  bool ParseContainer(char close, std::size_t depth, bool object) {
    ++cursor_;
    if (object) handler_.on_start_object(); else handler_.on_start_array();
    SkipWs();
    if (cursor_ < end_ && *cursor_ == close) { ++cursor_; }
    else while (true) {
      if (object) {
        SkipWs();
        if (cursor_ == end_) return Fail("unexpected end of input");
        if (*cursor_ != '"') return Fail("expected object key");
        std::string_view key;
        if (!ParseStringToken(key)) return false;
        handler_.on_key(key);
        SkipWs();
        if (cursor_ == end_ || *cursor_ != ':') return Fail("expected ':'");
        ++cursor_;
      }
      if (!ParseValue(depth + 1)) return false;
      SkipWs();
      if (cursor_ == end_) return Fail("unexpected end of input");
      if (*cursor_ == ',') { ++cursor_; SkipWs(); if (cursor_ < end_ && *cursor_ == close) return Fail("trailing comma"); continue; }
      if (*cursor_ != close) return Fail(object ? "expected ',' or '}'" : "expected ',' or ']'");
      ++cursor_; break;
    }
    if (object) handler_.on_end_object(); else handler_.on_end_array();
    return true;
  }
  bool ParseStringValue() {
    std::string_view value;
    if (!ParseStringToken(value)) return false;
    handler_.on_string(value); return true;
  }
    bool ParseStringToken(std::string_view& out) {
    const char* begin = ++cursor_; const char* segment = begin;
    bool escaped = false;
    scratch_.clear();
    while (cursor_ < end_) {
      const unsigned char value = static_cast<unsigned char>(*cursor_);
      if (value == '"') {
        if (!escaped) out = std::string_view(begin, static_cast<std::size_t>(cursor_ - begin));
        else { scratch_.append(segment, static_cast<std::size_t>(cursor_ - segment)); out = scratch_; }
        ++cursor_; return true;
      }
      if (value < 0x20u) return Fail("unescaped control character");
      if (value != '\\') { ++cursor_; continue; }
      escaped = true;
      scratch_.append(segment, static_cast<std::size_t>(cursor_ - segment));
      ++cursor_;
      if (cursor_ == end_) break;
      const char escape = *cursor_++;
      if (escape == 'u') { --cursor_; if (!DecodeUnicode()) return false; }
      else {
        const char* found = static_cast<unsigned char>(escape) < 0x20u ? nullptr : std::strchr("\"\\/bfnrt", escape);
        if (found == nullptr) return Fail("invalid escape sequence");
        scratch_.push_back("\"\\/\b\f\n\r\t"[found - "\"\\/bfnrt"]);
      }
      segment = cursor_;
    }
    return Fail("unclosed string");
  }
    bool DecodeUnicode() {
    std::uint32_t code = 0; const char* next = cursor_ + 5;
    if (end_ - cursor_ < 5 || !ReadHex4(cursor_ + 1, code)) return Fail("invalid \\u escape");
    if (code >= 0xD800u && code <= 0xDBFFu) {
      std::uint32_t low = 0;
      if (end_ - next < 6 || next[0] != '\\' || next[1] != 'u' || !ReadHex4(next + 2, low) || low < 0xDC00u || low > 0xDFFFu) return Fail("unpaired surrogate");
      code = 0x10000u + ((code - 0xD800u) << 10) + (low - 0xDC00u); next += 6;
    } else if (code >= 0xDC00u && code <= 0xDFFFu) return Fail("unpaired surrogate");
    AppendUtf8(code); cursor_ = next; return true;
  }
  static int HexDigit(char value) noexcept {
    return value >= '0' && value <= '9' ? value - '0' : value >= 'a' && value <= 'f' ? value - 'a' + 10 : value >= 'A' && value <= 'F' ? value - 'A' + 10 : -1;
  }
  bool ReadHex4(const char* at, std::uint32_t& out) const noexcept {
    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
      const int digit = HexDigit(at[index]);
      if (digit < 0) return false;
      value = (value << 4) | static_cast<std::uint32_t>(digit);
    }
    out = value; return true;
  }
  void AppendUtf8(std::uint32_t code) {
    if (code < 0x80u) { scratch_.push_back(static_cast<char>(code)); return; }
    const std::size_t count = code < 0x800u ? 2 : (code < 0x10000u ? 3 : 4);
    char bytes[4];
    for (std::size_t index = count - 1; index > 0; --index) { bytes[index] = static_cast<char>(0x80u | (code & 0x3Fu)); code >>= 6; }
    bytes[0] = static_cast<char>((0x100u - (0x100u >> count)) | code);
    scratch_.append(bytes, count);
  }
  bool SkipDigits() noexcept {
    if (cursor_ == end_ || *cursor_ < '0' || *cursor_ > '9') return false;
    while (cursor_ < end_ && *cursor_ >= '0' && *cursor_ <= '9') ++cursor_;
    return true;
  }
  bool ParseNumber() {
    const char* begin = cursor_;
    if (*cursor_ == '-') ++cursor_;
    if (cursor_ == end_ || *cursor_ < '0' || *cursor_ > '9') return Fail("invalid number");
    if (*cursor_ == '0') ++cursor_; else while (cursor_ < end_ && *cursor_ >= '0' && *cursor_ <= '9') ++cursor_;
    if (cursor_ < end_ && *cursor_ == '.') { ++cursor_; if (!SkipDigits()) return Fail("invalid number"); }
    if (cursor_ < end_ && (*cursor_ == 'e' || *cursor_ == 'E')) {
      ++cursor_;
      if (cursor_ < end_ && (*cursor_ == '+' || *cursor_ == '-')) ++cursor_;
      if (!SkipDigits()) return Fail("invalid number");
    }
    if (cursor_ < end_ && *cursor_ != ' ' && *cursor_ != '\t' && *cursor_ != '\n' && *cursor_ != '\r' && *cursor_ != ',' && *cursor_ != ']' && *cursor_ != '}') return Fail("invalid number");
    const std::string_view token(begin, static_cast<std::size_t>(cursor_ - begin));
    std::int64_t integer = 0;
    const auto result = std::from_chars(token.data(), token.data() + token.size(), integer);
    if (token.find_first_of(".eE") == std::string_view::npos && result.ec == std::errc{} && result.ptr == token.data() + token.size()) {
      handler_.on_integer(integer); return true;
    }
    scratch_.assign(token.data(), token.size());
    char* parsed_end = nullptr;
    const double number = std::strtod(scratch_.c_str(), &parsed_end);
    if (parsed_end != scratch_.c_str() + scratch_.size() || !std::isfinite(number)) return Fail("number out of range");
    handler_.on_number(number); return true;
  }
  const char* begin_; const char* cursor_; const char* end_;
  SaxHandler& handler_; std::string* error_; std::string scratch_;
};
}  // namespace sax_detail
inline bool ParseSax(std::string_view input, SaxHandler& handler, std::string* error) {
  if (error != nullptr) error->clear();
  return sax_detail::SaxParser(input, handler, error).Run();
}
inline bool ParseNdjson(std::istream& in, SaxHandler& handler, std::size_t max_line_bytes,
                        std::string* error) {
  if (error != nullptr) error->clear();
  std::string line;
  for (std::size_t line_number = 1;; ++line_number) {
    const sax_detail::LineStatus status = sax_detail::ReadLineBounded(in, line, max_line_bytes);
    if (status == sax_detail::LineStatus::kEof) return true;
    if (status == sax_detail::LineStatus::kTooLong) {
      if (error != nullptr) *error = "line " + std::to_string(line_number) + ": line exceeds max_line_bytes (" + std::to_string(max_line_bytes) + ")";
      return false;
    }
    if (status == sax_detail::LineStatus::kIoError) { if (error != nullptr) *error = "line " + std::to_string(line_number) + ": i/o error"; return false; }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    std::string parse_error;
    if (!ParseSax(line, handler, &parse_error)) { if (error != nullptr) *error = "line " + std::to_string(line_number) + ": " + parse_error; return false; }
  }
}
}  // namespace go2cpp::json
