#pragma once

/**
 * @file plugins.hpp
 * @brief json 可选插件点（S3a-2）：字符串编解码 / 压缩 / 分配器 / 类型注册。
 *
 * 默认实现保持现有行为，只依赖标准库与 `escape.hpp`，不引入新依赖；线程安全见下。
 */

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "go2cpp/json/escape.hpp"

namespace go2cpp::json {

namespace plugins_detail {

/// @brief 写一个必须转义的字节（`"` `\` 与 `< 0x20` 控制字符）。
inline void AppendEscapedByte(unsigned char byte, std::string* out) {
  switch (byte) {
    case '"': out->append("\\\"", 2); return;
    case '\\': out->append("\\\\", 2); return;
    case '\b': out->append("\\b", 2); return;
    case '\f': out->append("\\f", 2); return;
    case '\n': out->append("\\n", 2); return;
    case '\r': out->append("\\r", 2); return;
    case '\t': out->append("\\t", 2); return;
    default: {
      constexpr char kHexDigits[] = "0123456789ABCDEF";
      out->append("\\u00", 4);
      out->push_back(kHexDigits[byte >> 4]);
      out->push_back(kHexDigits[byte & 0x0Fu]);
      return;
    }
  }
}
/// @brief 严格解码一个 UTF-8 码点；非法返回 0（调用方按单字节原文保留）。
inline std::size_t DecodeUtf8(const char* data, std::size_t size,
                              std::uint32_t* code_point) noexcept {
  const auto lead = static_cast<unsigned char>(data[0]);
  if (lead < 0x80u) { *code_point = lead; return 1; }
  std::size_t length = 0; std::uint32_t code = 0; std::uint32_t minimum = 0;
  if ((lead & 0xE0u) == 0xC0u) { length = 2; code = lead & 0x1Fu; minimum = 0x80u; }
  else if ((lead & 0xF0u) == 0xE0u) { length = 3; code = lead & 0x0Fu; minimum = 0x800u; }
  else if ((lead & 0xF8u) == 0xF0u) { length = 4; code = lead & 0x07u; minimum = 0x10000u; }
  else return 0;
  if (size < length) return 0;
  for (std::size_t index = 1; index < length; ++index) {
    if ((static_cast<unsigned char>(data[index]) & 0xC0u) != 0x80u) return 0;
    code = (code << 6) | (static_cast<unsigned char>(data[index]) & 0x3Fu);
  }
  if (code < minimum || code > 0x10FFFFu || (code >= 0xD800u && code <= 0xDFFFu)) return 0;
  *code_point = code;
  return length;
}
}  // namespace plugins_detail

/// @brief 字符串编码/转义策略：Encode 输出含引号字面量，Decode 输入不含引号内容。
class IJsonCodec {
 public:
  virtual ~IJsonCodec() = default;
  virtual std::string EncodeString(std::string_view text) const = 0;
  virtual bool DecodeString(std::string_view encoded, std::string* out) const = 0;
  virtual const char* Name() const noexcept { return "custom"; }
};
/// @brief 标准转义实现：与 `writer.cpp` 既有输出逐字节一致。
/// @note `escape_non_ascii = true` 时非 ASCII 写成 `\uXXXX`（代理对、大写 hex），
///       与 `WriterOptions::escape_non_ascii` 同口径；非法 UTF-8 原样保留。
class StandardJsonCodec final : public IJsonCodec {
 public:
  explicit StandardJsonCodec(bool escape_non_ascii = false) noexcept
      : m_escape_non_ascii(escape_non_ascii) {}
  std::string EncodeString(std::string_view text) const override {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    const auto* data = reinterpret_cast<const unsigned char*>(text.data());
    for (std::size_t index = 0; index < text.size();) {
      const unsigned char byte = data[index];
      if (byte < 0x20u || byte == '"' || byte == '\\') {
        plugins_detail::AppendEscapedByte(byte, &out);
        ++index;
        continue;
      }
      if (byte < 0x80u || !m_escape_non_ascii) { out.push_back(static_cast<char>(byte)); ++index; continue; }
      std::uint32_t code_point = 0;
      const std::size_t consumed =
          plugins_detail::DecodeUtf8(text.data() + index, text.size() - index, &code_point);
      if (consumed == 0) { out.push_back(static_cast<char>(byte)); ++index; continue; }
      out.append(EncodeUnicodeEscape(code_point));
      index += consumed;
    }
    out.push_back('"');
    return out;
  }
  bool DecodeString(std::string_view encoded, std::string* out) const override {
    if (out == nullptr) return false;
    out->clear();
    for (std::size_t index = 0; index < encoded.size(); ++index) {
      if (encoded[index] != '\\') { out->push_back(encoded[index]); continue; }
      if (++index >= encoded.size()) return false;
      switch (encoded[index]) {
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        case '/': out->push_back('/'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case 'n': out->push_back('\n'); break;
        case 'r': out->push_back('\r'); break;
        case 't': out->push_back('\t'); break;
        case 'u': {
          std::uint32_t first_unit = 0;
          EscapeError error;
          if (!DecodeUnicodeEscape(encoded.substr(index + 1, 4), &first_unit, &error)) return false;
          std::uint32_t code_point = first_unit;
          if (IsHighSurrogate(first_unit)) {
            if (index + 10 >= encoded.size() || encoded[index + 5] != '\\' ||
                encoded[index + 6] != 'u') {
              return false;
            }
            std::uint32_t low_unit = 0;
            if (!DecodeUnicodeEscape(encoded.substr(index + 7, 4), &low_unit, &error)) return false;
            if (!CombineSurrogates(first_unit, low_unit, &code_point, &error)) return false;
            index += 10;
          } else {
            if (IsLowSurrogate(first_unit)) return false;
            index += 4;
          }
          char buffer[kMaxUtf8Length];
          const std::size_t written = EncodeUtf8(code_point, buffer);
          if (written == 0) return false;
          out->append(buffer, written);
          break;
        }
        default: return false;
      }
    }
    return true;
  }
  const char* Name() const noexcept override {
    return m_escape_non_ascii ? "standard-unicode" : "standard";
  }
  bool escape_non_ascii() const noexcept { return m_escape_non_ascii; }
 private:
  bool m_escape_non_ascii = false;
};
/// @brief 可选压缩策略；默认 `NoCompression` 直通。
/// @note zlib/zstd 适配器需额外链接，按需实现本接口注入；json 不引入压缩依赖。
class ICompressor {
 public:
  virtual ~ICompressor() = default;
  virtual bool Compress(std::string_view input, std::string* out) const = 0;
  virtual bool Decompress(std::string_view input, std::string* out) const = 0;
  virtual const char* Name() const noexcept { return "custom"; }
};
/// @brief 默认压缩器：原样复制，零开销（压缩关闭）。
class NoCompression final : public ICompressor {
 public:
  bool Compress(std::string_view input, std::string* out) const override {
    if (out == nullptr) return false;
    out->assign(input.data(), input.size());
    return true;
  }
  bool Decompress(std::string_view input, std::string* out) const override {
    return Compress(input, out);
  }
  const char* Name() const noexcept override { return "none"; }
};
/// @brief 分配器接口；`Allocate` 返回 nullptr 表示空间不足。
class IAllocator {
 public:
  virtual ~IAllocator() = default;
  virtual void* Allocate(std::size_t bytes) = 0;
  virtual void Deallocate(void* pointer) = 0;
  virtual const char* Name() const noexcept { return "custom"; }
};
/// @brief 默认分配器：`operator new/delete`，不抛异常。
class MallocAllocator final : public IAllocator {
 public:
  void* Allocate(std::size_t bytes) override { return ::operator new(bytes, std::nothrow); }
  void Deallocate(void* pointer) override { ::operator delete(pointer); }
  const char* Name() const noexcept override { return "malloc"; }
  static MallocAllocator& Instance() noexcept {
    static MallocAllocator allocator;
    return allocator;
  }
};
/// @brief 单块 bump allocator 示例：`Deallocate` 不回收，`Reset()` 整体复用。
/// @note 容量不足返回 nullptr；线程安全由调用方保证。
class ArenaAllocator final : public IAllocator {
 public:
  explicit ArenaAllocator(std::size_t capacity = 64 * 1024)
      : m_buffer(static_cast<unsigned char*>(::operator new(capacity, std::nothrow))),
        m_capacity(capacity) {}
  ~ArenaAllocator() override { ::operator delete(m_buffer); }
  ArenaAllocator(const ArenaAllocator&) = delete;
  ArenaAllocator& operator=(const ArenaAllocator&) = delete;
  void* Allocate(std::size_t bytes) override {
    const std::size_t aligned = (bytes + kAlignment - 1) & ~(kAlignment - 1);
    if (aligned < bytes || aligned > m_capacity - m_offset) return nullptr;
    void* pointer = m_buffer + m_offset;
    m_offset += aligned;
    ++m_allocations;
    return pointer;
  }
  void Deallocate(void*) override { ++m_deallocations; }
  void Reset() noexcept { m_offset = 0; m_allocations = 0; m_deallocations = 0; }
  std::size_t Capacity() const noexcept { return m_capacity; }
  std::size_t UsedBytes() const noexcept { return m_offset; }
  std::size_t AllocationCount() const noexcept { return m_allocations; }
  std::size_t DeallocationCount() const noexcept { return m_deallocations; }
  const char* Name() const noexcept override { return "arena"; }
 private:
  static constexpr std::size_t kAlignment = alignof(std::max_align_t);
  unsigned char* m_buffer = nullptr;
  std::size_t m_capacity = 0;
  std::size_t m_offset = 0;
  std::size_t m_allocations = 0;
  std::size_t m_deallocations = 0;
};
/// @brief 一类自定义类型的编解码函数对（类型擦除后）。
struct TypeCodec {
  std::string name;                                     ///< 注册名（查找键）。
  std::function<std::string(const void*)> encode;       ///< 值指针 → JSON 文本。
  std::function<bool(std::string_view, void*)> decode;  ///< JSON 文本 → 值指针。
};
/// @brief 自定义类型注册表：Register<T> 把强类型函数包成 void* 版本（支持捕获
/// lambda），同名覆盖；Find 返回 shared_ptr<const>，注销不会让句柄悬垂。
class TypeRegistry {
 public:
  template <typename T>
  bool Register(std::string name, std::function<std::string(const T&)> encode,
                std::function<bool(std::string_view, T*)> decode) {
    if (name.empty() || !encode || !decode) return false;
    auto codec = std::make_shared<TypeCodec>();
    codec->name = std::move(name);
    codec->encode = [encoder = std::move(encode)](const void* value) {
      return value != nullptr ? encoder(*static_cast<const T*>(value)) : std::string();
    };
    codec->decode = [decoder = std::move(decode)](std::string_view text, void* value) {
      return value != nullptr && decoder(text, static_cast<T*>(value));
    };
    std::unique_lock<std::shared_mutex> lock(m_mutex);
    m_codecs[codec->name] = std::move(codec);
    return true;
  }
  std::shared_ptr<const TypeCodec> Find(std::string_view name) const {
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    const auto it = m_codecs.find(std::string(name));
    return it == m_codecs.end() ? nullptr : it->second;
  }
  bool Contains(std::string_view name) const { return Find(name) != nullptr; }
  bool Unregister(std::string_view name) {
    std::unique_lock<std::shared_mutex> lock(m_mutex);
    return m_codecs.erase(std::string(name)) != 0;
  }
  std::size_t Size() const {
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    return m_codecs.size();
  }
 private:
  mutable std::shared_mutex m_mutex;
  std::unordered_map<std::string, std::shared_ptr<const TypeCodec>> m_codecs;
};
/// @brief 进程级插件注册表：默认编解码器 / 压缩器 / 分配器 + 类型表。默认指针为
/// nullptr 表示内建行为；显式传入（WriterOptions::codec / Document::SetAllocator()）优先。
class PluginRegistry {
 public:
  static PluginRegistry& Instance() {
    static PluginRegistry instance;
    return instance;
  }
  void SetDefaultCodec(const IJsonCodec* c) noexcept { m_codec.store(c, std::memory_order_release); }
  const IJsonCodec* DefaultCodec() const noexcept { return m_codec.load(std::memory_order_acquire); }
  void SetDefaultCompressor(const ICompressor* c) noexcept {
    m_compressor.store(c, std::memory_order_release);
  }
  const ICompressor* DefaultCompressor() const noexcept {
    return m_compressor.load(std::memory_order_acquire);
  }
  void SetDefaultAllocator(IAllocator* a) noexcept { m_allocator.store(a, std::memory_order_release); }
  IAllocator* DefaultAllocator() const noexcept { return m_allocator.load(std::memory_order_acquire); }
  TypeRegistry& Types() noexcept { return m_types; }
  const TypeRegistry& Types() const noexcept { return m_types; }
  /// @brief 恢复默认（类型表保留）。
  void Reset() noexcept {
    SetDefaultCodec(nullptr);
    SetDefaultCompressor(nullptr);
    SetDefaultAllocator(nullptr);
  }
 private:
  PluginRegistry() = default;
  PluginRegistry(const PluginRegistry&) = delete;
  PluginRegistry& operator=(const PluginRegistry&) = delete;
  std::atomic<const IJsonCodec*> m_codec{nullptr};
  std::atomic<const ICompressor*> m_compressor{nullptr};
  std::atomic<IAllocator*> m_allocator{nullptr};
  TypeRegistry m_types;
};
}  // namespace go2cpp::json
