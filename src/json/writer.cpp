/**
 * @file writer.cpp
 * @brief `writer.hpp` 的实现：迭代式 JSON 序列化（无递归）。
 *
 * 为什么用显式栈而不是递归：解析器支持 10 万层嵌套（`test_json_stream` 与
 * 场景测试里就有深嵌套），writer 若递归，第一次对深文档做 golden 输出就会
 * 爆栈。显式栈把深度成本放到堆上，栈帧只有 16 B。
 *
 * ## 为什么直接读池（dump 1.296× → 达标的关键改动）
 * 旧实现每写一个值都要经 `Value` 句柄走 `IsNull/IsBool/IsNumber/IsString`
 * 一串判定，每次判定里的 `NodePtr()` 都重复「空指针 + 下标越界 + 节点 kind」
 * 三件事；对象成员还要 `MemberName(i)` 与 `At(i)` 各查一次节点头。1 MB 文档
 * ≈ 12 万节点，等于多做了 60 万次冗余检查——这是 2.06 ms（2.06 ns/B）的主因。
 *
 * 现在 writer 通过 `detail::SerializeAccess` 直接取节点池 / 成员池 / 元素池的
 * 基址：**每个值只读一次节点头，按 `NodeKind` 一次 switch**，成员与元素直接
 * 按下标取。写入也不再逐字节 `push_back`：8 KiB 分块缓冲 + 整段 `memcpy`，
 * 字符串转义走 256 B 查表、连续普通字节一次拷完，数字用 `std::to_chars` 直接
 * 写进块内（不再经临时 `char[32]` 二次拷贝）。
 */

#include "go2cpp/json/writer.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "go2cpp/json/core/decimal.hpp"
#include "go2cpp/json/escape.hpp"
#include "go2cpp/json/plugins.hpp"
#include "go2cpp/json/value.hpp"

namespace go2cpp::json {

namespace {

using detail::NodeKind;

constexpr char kHexDigits[] = "0123456789ABCDEF";

// ---------------------------------------------------------------------------
// 转义查表：0 = 可直接整段拷贝，其余为转义类别
// ---------------------------------------------------------------------------

constexpr std::uint8_t kPlain = 0;       ///< 普通字节（原样输出）。
constexpr std::uint8_t kQuote = 1;       ///< `"`
constexpr std::uint8_t kBackslash = 2;   ///< `\`
constexpr std::uint8_t kShortForm = 3;   ///< `\b` `\f` `\n` `\r` `\t`
constexpr std::uint8_t kControlByte = 4; ///< 其余 `< 0x20` → `\u00XX`
constexpr std::uint8_t kNonAscii = 5;    ///< `>= 0x80`（仅 escape_non_ascii 表）

/**
 * @brief 一张 256 B 转义分类表。
 *
 * @param escape_non_ascii [in] true 时 `>= 0x80` 的字节标记为 `kNonAscii`
 *        （交给 UTF-8 解码写成 `\uXXXX`）；false 时高位字节按普通字节处理。
 * @note 两张表都是 `constexpr`，编译期生成，运行时只做一次 1 B 查表。
 */
struct EscapeTable {
  std::uint8_t class_[256] = {};

  constexpr EscapeTable() noexcept = default;

  constexpr explicit EscapeTable(bool escape_non_ascii) noexcept {
    for (int byte = 0; byte < 0x20; ++byte) {
      class_[byte] = kControlByte;
    }
    class_['"'] = kQuote;
    class_['\\'] = kBackslash;
    class_['\b'] = kShortForm;
    class_['\f'] = kShortForm;
    class_['\n'] = kShortForm;
    class_['\r'] = kShortForm;
    class_['\t'] = kShortForm;
    if (escape_non_ascii) {
      for (int byte = 0x80; byte < 0x100; ++byte) {
        class_[byte] = kNonAscii;
      }
    }
  }
};

constexpr EscapeTable kEscapePlain{false};  ///< 默认：非 ASCII 原样 UTF-8。
constexpr EscapeTable kEscapeAll{true};     ///< 非 ASCII 写 `\uXXXX`。

// ---------------------------------------------------------------------------
// 分块输出缓冲
// ---------------------------------------------------------------------------

/**
 * @brief 8 KiB 栈缓冲，满块才 `append` 到目标 `std::string`。
 *
 * 为什么不用 `std::string::push_back`：每次 push 都要判一次容量，1 MB 输出
 * 就是 100 万次检查；这里连续字节整段 `memcpy`，1 MB 只需 128 次 append。
 * 为什么用栈缓冲而不是先 `resize` 大字符串：`std::string::resize` 会把新区域
 * 全部置 0，等于把输出写两遍；分块缓冲只写一遍。
 */
class ChunkSink {
 public:
  /// @brief 目标字符串；必须比本对象活得久。
  explicit ChunkSink(std::string* out) noexcept : m_out(out) {}

  /// @brief 追加 `size` 字节；超过一整块时直接追加到目标字符串（大字符串）。
  void Put(const char* data, std::size_t size) {
    if (size <= kChunkSize - m_used) {
      std::memcpy(m_buffer + m_used, data, size);
      m_used += size;
      return;
    }
    Flush();
    if (size >= kChunkSize) {
      m_out->append(data, size);
      return;
    }
    std::memcpy(m_buffer, data, size);
    m_used = size;
  }

  void PutChar(char byte) {
    if (m_used == kChunkSize) {
      Flush();
    }
    m_buffer[m_used++] = byte;
  }

  /// @brief 预留 `size`（必须 ≤ kChunkSize）连续可写字节并返回起点。
  char* Grab(std::size_t size) {
    if (kChunkSize - m_used < size) {
      Flush();
    }
    return m_buffer + m_used;
  }

  /// @brief 确认 `Grab` 返回区里实际写入了 `size` 字节。
  void Commit(std::size_t size) noexcept { m_used += size; }

  /// @brief 写 `count` 个空格（缩进；只有 pretty 路径调用）。
  void PutSpaces(std::size_t count) {
    if (m_used == kChunkSize) {
      Flush();
    }
    while (count != 0) {
      const std::size_t room = kChunkSize - m_used;
      const std::size_t chunk = count < room ? count : room;
      std::memset(m_buffer + m_used, ' ', chunk);
      m_used += chunk;
      count -= chunk;
      if (m_used == kChunkSize) {
        Flush();
      }
    }
  }

  /// @brief 把缓冲里剩余字节全部追加到目标字符串。
  void Finish() {
    if (m_used != 0) {
      Flush();
    }
  }

 private:
  static constexpr std::size_t kChunkSize = 8 * 1024;

  void Flush() {
    m_out->append(m_buffer, m_used);
    m_used = 0;
  }

  std::string* m_out;                 ///< 目标字符串（借用）。
  std::size_t m_used = 0;             ///< 当前块内已用字节。
  char m_buffer[kChunkSize];          ///< 栈缓冲。
};

// ---------------------------------------------------------------------------
// UTF-8 解码（与旧实现一致：严格拒绝 overlong / 代理区 / > U+10FFFF）
// ---------------------------------------------------------------------------

/**
 * @brief 解码一个 UTF-8 码点。
 *
 * @param data [in] 指向序列首字节；调用方保证 `size > 0`。
 * @param size [in] 剩余可读字节数。
 * @param code_point [out] 成功时写码点；失败时不改动。
 * @return 消耗字节数 `1..4`；非法序列返回 `0`（调用方按单字节原文处理）。
 */
std::size_t DecodeUtf8(const unsigned char* data, std::size_t size, std::uint32_t* code_point) {
  const unsigned char lead = data[0];
  if (lead < 0x80u) {
    *code_point = lead;
    return 1;
  }
  std::size_t length = 0;
  std::uint32_t code = 0;
  std::uint32_t minimum = 0;
  if ((lead & 0xE0u) == 0xC0u) {
    length = 2;
    code = lead & 0x1Fu;
    minimum = 0x80u;
  } else if ((lead & 0xF0u) == 0xE0u) {
    length = 3;
    code = lead & 0x0Fu;
    minimum = 0x800u;
  } else if ((lead & 0xF8u) == 0xF0u) {
    length = 4;
    code = lead & 0x07u;
    minimum = 0x10000u;
  } else {
    return 0;  // 0x80..0xBF 续字节或 0xF8..0xFF 非法首字节。
  }
  if (size < length) {
    return 0;
  }
  for (std::size_t index = 1; index < length; ++index) {
    if ((data[index] & 0xC0u) != 0x80u) {
      return 0;
    }
    code = (code << 6) | (data[index] & 0x3Fu);
  }
  if (code < minimum || code > 0x10FFFFu || (code >= 0xD800u && code <= 0xDFFFu)) {
    return 0;  // overlong / 越界 / 编码了代理项：不是合法 UTF-8。
  }
  *code_point = code;
  return length;
}

// ---------------------------------------------------------------------------
// 字符串
// ---------------------------------------------------------------------------

/// @brief 写一个带引号的 JSON 字符串（转义查表 + 整段 memcpy）。
/// @param text [in] 原始字节。
/// @param table [in] 转义分类表（默认 / escape_non_ascii）。
/// @param sink [in,out] 输出缓冲。
void AppendJsonString(std::string_view text, const EscapeTable& table, ChunkSink* sink) {
  sink->PutChar('"');
  const auto* const data = reinterpret_cast<const unsigned char*>(text.data());
  const unsigned char* const end = data + text.size();
  const unsigned char* run = data;
  const unsigned char* cursor = data;
  while (cursor != end) {
    const unsigned char byte = *cursor;
    const std::uint8_t category = table.class_[byte];
    if (category == kPlain) {
      ++cursor;
      continue;
    }
    if (cursor != run) {
      sink->Put(reinterpret_cast<const char*>(run), static_cast<std::size_t>(cursor - run));
    }
    switch (category) {
      case kQuote:
        sink->Put("\\\"", 2);
        ++cursor;
        break;
      case kBackslash:
        sink->Put("\\\\", 2);
        ++cursor;
        break;
      case kShortForm: {
        char form[2] = {'\\', 't'};
        switch (byte) {
          case '\b':
            form[1] = 'b';
            break;
          case '\f':
            form[1] = 'f';
            break;
          case '\n':
            form[1] = 'n';
            break;
          case '\r':
            form[1] = 'r';
            break;
          default:
            form[1] = 't';
            break;
        }
        sink->Put(form, 2);
        ++cursor;
        break;
      }
      case kControlByte: {
        const char form[6] = {'\\', 'u', '0', '0', kHexDigits[byte >> 4],
                              kHexDigits[byte & 0x0Fu]};
        sink->Put(form, 6);
        ++cursor;
        break;
      }
      default: {  // kNonAscii：合法 UTF-8 写 \uXXXX（含代理对），非法字节原样保留。
        std::uint32_t code_point = 0;
        const std::size_t consumed =
            DecodeUtf8(cursor, static_cast<std::size_t>(end - cursor), &code_point);
        if (consumed == 0) {
          sink->PutChar(static_cast<char>(byte));
          ++cursor;
          break;
        }
        const std::string escaped = EncodeUnicodeEscape(code_point);
        sink->Put(escaped.data(), escaped.size());
        cursor += consumed;
        break;
      }
    }
    run = cursor;
  }
  if (cursor != run) {
    sink->Put(reinterpret_cast<const char*>(run), static_cast<std::size_t>(cursor - run));
  }
  sink->PutChar('"');
}

/// @brief 写字符串字面量：插件 codec 优先，否则内建转义。
void AppendString(std::string_view text, const IJsonCodec* codec, const EscapeTable& table,
                  ChunkSink* sink) {
  if (codec != nullptr) {
    const std::string encoded = codec->EncodeString(text);
    sink->Put(encoded.data(), encoded.size());
    return;
  }
  AppendJsonString(text, table, sink);
}

// ---------------------------------------------------------------------------
// 数字
// ---------------------------------------------------------------------------

/// @brief 写整数；返回 false 表示 `to_chars` 失败（实际不会发生）。
bool AppendInteger(std::int64_t number, ChunkSink* sink) {
  char* const buffer = sink->Grab(24);
  const std::to_chars_result result = std::to_chars(buffer, buffer + 24, number);
  if (result.ec != std::errc{}) {
    return false;
  }
  sink->Commit(static_cast<std::size_t>(result.ptr - buffer));
  return true;
}

/// @brief 写浮点；返回 false 表示非有限值（JSON 无法表示，且**不写任何字节**）。
bool AppendDouble(double number, ChunkSink* sink) {
  if (!std::isfinite(number)) {
    return false;
  }
  char* const buffer = sink->Grab(32);
  const std::to_chars_result result =
      std::to_chars(buffer, buffer + 32, number, std::chars_format::general);
  if (result.ec != std::errc{}) {
    return false;
  }
  bool has_point_or_exponent = false;
  for (const char* cursor = buffer; cursor != result.ptr; ++cursor) {
    if (*cursor == '.' || *cursor == 'e' || *cursor == 'E') {
      has_point_or_exponent = true;
      break;
    }
  }
  sink->Commit(static_cast<std::size_t>(result.ptr - buffer));
  // 最短往返把 1.0 写成 "1"；补 ".0" 保证重新解析仍是浮点节点。
  if (!has_point_or_exponent) {
    sink->Put(".0", 2);
  }
  return true;
}

// ---------------------------------------------------------------------------
// 迭代序列化
// ---------------------------------------------------------------------------

/// @brief 显式栈帧：容器子表区间 + 下一个待写成员/元素下标。
struct Frame {
  std::uint32_t begin = 0;  ///< `elements_` / `members_` 起始下标。
  std::uint32_t count = 0;  ///< 子表长度。
  std::uint32_t next = 0;   ///< 下一个待写下标。
  bool object = false;      ///< true = 对象（写 key），false = 数组。
};

/**
 * @brief 小对象内联、深嵌套转堆的帧栈。
 *
 * @details 典型文档深度 < 32，内联数组避免每次 `Write` 一次堆分配（77 B
 *          小文档里这是 ~30 ns 的固定成本）；超过 32 层才退到 `std::vector`，
 *          10 万层嵌套依然可用（与旧实现的 `reserve(16)` 语义一致）。
 */
class FrameStack {
 public:
  std::size_t size() const noexcept { return m_depth; }
  bool empty() const noexcept { return m_depth == 0; }

  Frame& back() noexcept {
    return m_depth <= kInline ? m_local[m_depth - 1] : m_heap[m_depth - kInline - 1];
  }

  void push_back(const Frame& frame) {
    if (m_depth < kInline) {
      m_local[m_depth] = frame;
    } else {
      m_heap.push_back(frame);
    }
    ++m_depth;
  }

  void pop_back() noexcept {
    if (m_depth > kInline) {
      m_heap.pop_back();
    }
    --m_depth;
  }

 private:
  static constexpr std::size_t kInline = 32;
  Frame m_local[kInline];
  std::vector<Frame> m_heap;
  std::size_t m_depth = 0;
};

/// @brief 换行 + `depth` 层缩进（pretty 路径）。
void AppendNewlineIndent(int indent, std::size_t depth, ChunkSink* sink) {
  sink->PutChar('\n');
  sink->PutSpaces(static_cast<std::size_t>(indent) * depth);
}

/**
 * @brief 把 `[root_index]` 为根的子树写成 JSON。
 *
 * @param doc [in] 文档（池基址在这里取一次）。
 * @param root_index [in] 根节点下标；调用方保证 `< ValueCount()`。
 * @param options [in] 序列化选项。
 * @param codec [in] 非空时接管字符串字面量输出。
 * @param out [in,out] 目标字符串（入口不清空，由调用方 `clear()`）。
 * @return false 仅表示遇到非有限浮点（该值不写出）。
 */
bool Serialize(const Document& doc, std::uint32_t root_index, const WriterOptions& options,
               const IJsonCodec* codec, std::string* out) {
  const int indent = options.indent > 0 ? options.indent : 0;
  const bool pretty = indent > 0;
  const EscapeTable& table = options.escape_non_ascii ? kEscapeAll : kEscapePlain;
  const detail::Node* const nodes = detail::SerializeAccess::NodeBase(doc);
  const Member* const members = detail::SerializeAccess::MemberBase(doc);
  const std::uint32_t* const elements = detail::SerializeAccess::ElementBase(doc);
  ChunkSink sink(out);
  FrameStack stack;
  bool ok = true;
  std::uint32_t index = root_index;

  for (;;) {
    // 一个值只取一次节点头，按 kind 一次 switch（旧实现是 5~6 次 Is* 判定）。
    const detail::Node& node = nodes[index];
    switch (node.kind) {
      case NodeKind::kNull:
        sink.Put("null", 4);
        break;
      case NodeKind::kBool:
        if (node.payload.boolean) {
          sink.Put("true", 4);
        } else {
          sink.Put("false", 5);
        }
        break;
      case NodeKind::kInt:
        ok = AppendInteger(node.payload.integer, &sink) && ok;
        break;
      case NodeKind::kDouble:
        ok = AppendDouble(node.payload.real, &sink) && ok;
        break;
      case NodeKind::kDecimal: {
        const core::Decimal& decimal =
            detail::SerializeAccess::DecimalAt(doc, node.payload.decimal_index);
        const std::string text = decimal.ToString();
        sink.Put(text.data(), text.size());
        break;
      }
      case NodeKind::kString:
        AppendString(node.payload.text.view(), codec, table, &sink);
        break;
      case NodeKind::kArray: {
        const detail::Node::Span span = node.payload.span;
        if (span.count == 0) {
          sink.Put("[]", 2);
          break;
        }
        sink.PutChar('[');
        stack.push_back(Frame{span.begin, span.count, 0, false});
        if (pretty) {
          AppendNewlineIndent(indent, stack.size(), &sink);
        }
        index = elements[span.begin];
        continue;
      }
      case NodeKind::kObject: {
        const detail::Node::Span span = node.payload.span;
        if (span.count == 0) {
          sink.Put("{}", 2);
          break;
        }
        sink.PutChar('{');
        stack.push_back(Frame{span.begin, span.count, 0, true});
        if (pretty) {
          AppendNewlineIndent(indent, stack.size(), &sink);
        }
        const Member& member = members[span.begin];
        AppendString(member.key, codec, table, &sink);
        sink.PutChar(':');
        if (pretty) {
          sink.PutChar(' ');
        }
        index = member.value_index;
        continue;
      }
      default:  // 未知 kind：按 null 处理，保持输出仍是合法 JSON。
        sink.Put("null", 4);
        break;
    }

    // 一个值写完：推进到下一个兄弟；容器写满就闭合，直到找到下一个值或收尾。
    for (;;) {
      if (stack.empty()) {
        sink.Finish();
        return ok;
      }
      Frame& frame = stack.back();
      ++frame.next;
      if (frame.next >= frame.count) {
        if (pretty) {
          AppendNewlineIndent(indent, stack.size() - 1, &sink);
        }
        sink.PutChar(frame.object ? '}' : ']');
        stack.pop_back();
        continue;
      }
      sink.PutChar(',');
      if (pretty) {
        AppendNewlineIndent(indent, stack.size(), &sink);
      }
      if (frame.object) {
        const Member& member = members[frame.begin + frame.next];
        AppendString(member.key, codec, table, &sink);
        sink.PutChar(':');
        if (pretty) {
          sink.PutChar(' ');
        }
        index = member.value_index;
      } else {
        index = elements[frame.begin + frame.next];
      }
      break;
    }
  }
}

}  // namespace

bool Write(const Value& value, std::string* out, const WriterOptions& options) {
  out->clear();
  const Document* const doc = value.Owner();
  if (doc == nullptr || value.Index() >= doc->ValueCount()) {
    out->append("null");
    return true;
  }
  // 插件点：显式传入优先；否则退回 PluginRegistry 默认值（nullptr = 内建行为）。
  const IJsonCodec* const codec =
      options.codec != nullptr ? options.codec : PluginRegistry::Instance().DefaultCodec();
  // 大文档按「每节点约 10 B」预留，避免 1 MB 输出反复扩容（小文档交给 append
  // 精确分配，避免为 77 B 预留一大块）。上限 16 MiB：节点极小的文档（如
  // `[1,1,...]` 每个节点只写 2 B）不该按 10 B/节点超量预留。
  const std::size_t node_count = doc->ValueCount();
  if (node_count >= 2048) {
    constexpr std::size_t kReserveCap = 16u * 1024u * 1024u;
    const std::size_t estimate = node_count * 10 + 1024;
    out->reserve(estimate < kReserveCap ? estimate : kReserveCap);
  }
  return Serialize(*doc, value.Index(), options, codec, out);
}

std::string Write(const Document& doc, const WriterOptions& options) {
  std::string text;
  (void)Write(doc.Root(), &text, options);
  return text;
}

}  // namespace go2cpp::json
