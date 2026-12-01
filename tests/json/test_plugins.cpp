/**
 * @file test_plugins.cpp
 * @brief S3a-2 json 插件点契约测试：IJsonCodec / ICompressor / IAllocator /
 *        TypeRegistry，以及 writer 的 codec 接入点与 Document 的 allocator 接入点。
 */

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>

#include "go2cpp/json/document.hpp"
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/plugins.hpp"
#include "go2cpp/json/writer.hpp"

namespace {

int g_failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
      ++g_failures;                                                             \
    }                                                                           \
  } while (false)

using go2cpp::json::Document;
using go2cpp::json::IJsonCodec;
using go2cpp::json::ParseJsonView;
using go2cpp::json::PluginRegistry;
using go2cpp::json::StandardJsonCodec;
using go2cpp::json::TypeRegistry;
using go2cpp::json::Write;
using go2cpp::json::WriterOptions;

/// @brief 自定义 codec：字符串写成 `[text]`，验证 writer 真的走了插件。
class BracketCodec final : public IJsonCodec {
 public:
  std::string EncodeString(std::string_view text) const override {
    return "[" + std::string(text) + "]";
  }
  bool DecodeString(std::string_view encoded, std::string* out) const override {
    if (encoded.size() < 2 || encoded.front() != '[' || encoded.back() != ']') return false;
    out->assign(encoded.substr(1, encoded.size() - 2));
    return true;
  }
  const char* Name() const noexcept override { return "bracket"; }
};

/// @brief 统计型 allocator：验证 Document 真的通过注入分配器申请/归还 arena。
class CountingAllocator final : public go2cpp::json::IAllocator {
 public:
  void* Allocate(std::size_t bytes) override {
    ++allocations;
    ++live;
    return ::operator new(bytes, std::nothrow);
  }
  void Deallocate(void* pointer) override {
    ++deallocations;
    --live;
    ::operator delete(pointer);
  }
  std::size_t allocations = 0;
  std::size_t deallocations = 0;
  int live = 0;
};

/// @brief 自定义压缩器：字节级 RLE（纯标准库，作为「可替换实现」示例）。
class RepeatCompressor final : public go2cpp::json::ICompressor {
 public:
  bool Compress(std::string_view input, std::string* out) const override {
    if (out == nullptr) return false;
    out->clear();
    for (std::size_t index = 0; index < input.size();) {
      std::size_t run = 1;
      while (index + run < input.size() && input[index + run] == input[index] && run < 255) {
        ++run;
      }
      out->push_back(static_cast<char>(run));
      out->push_back(input[index]);
      index += run;
    }
    return true;
  }
  bool Decompress(std::string_view input, std::string* out) const override {
    if (out == nullptr) return false;
    out->clear();
    for (std::size_t index = 0; index < input.size(); index += 2) {
      if (index + 1 >= input.size() || input[index] == '\0') return false;
      out->append(static_cast<std::size_t>(static_cast<unsigned char>(input[index])),
                  input[index + 1]);
    }
    return true;
  }
  const char* Name() const noexcept override { return "repeat"; }
};

/// @brief 1. 标准 codec：转义 / 反转义 / 非 ASCII / 非法输入。
void TestStandardCodec() {
  std::printf("[1] StandardJsonCodec\n");
  const StandardJsonCodec codec;
  // NB: expected JSON is spelled as an escaped literal, not R"(...)". MSVC's
  // #-stringizing of raw strings containing `\"`/`\u` emits an unescaped
  // sequence (C2017/C3850) when CHECK() expands. Escaped literals stringize
  // correctly on both MSVC and GCC/Clang.
  CHECK(codec.EncodeString("a\"b\\c\n\t") == "\"a\\\"b\\\\c\\n\\t\"");
  CHECK(codec.EncodeString(std::string("x\x01")) == "\"x\\u0001\"");
  CHECK(codec.EncodeString(std::string("\xC3\xA9")) == "\"\xC3\xA9\"");
  const StandardJsonCodec escaped(true);
  CHECK(escaped.EncodeString(std::string("\xC3\xA9")) == "\"\\u00E9\"");
  CHECK(escaped.EncodeString(std::string("\xF0\x9F\x98\x80")) == "\"\\uD83D\\uDE00\"");
  CHECK(std::strcmp(codec.Name(), "standard") == 0);
  CHECK(std::strcmp(escaped.Name(), "standard-unicode") == 0);

  std::string decoded;
  CHECK(codec.DecodeString("a\\\"b\\\\c\\n\\t\\u00E9\\uD83D\\uDE00", &decoded));
  CHECK(decoded == std::string("a\"b\\c\n\t\xC3\xA9\xF0\x9F\x98\x80"));
  CHECK(!codec.DecodeString("\\u12", &decoded));   // 位数不足
  CHECK(!codec.DecodeString("\\x", &decoded));     // 未知转义
  CHECK(!codec.DecodeString("tail\\", &decoded));  // 尾部孤立反斜杠
  CHECK(!codec.DecodeString("\\uD83D", &decoded)); // 孤立高代理
}

/// @brief 2. 自定义 codec 注入：显式 WriterOptions 与 PluginRegistry 默认值。
void TestCustomCodecInjection() {
  std::printf("[2] writer codec 接入点\n");
  Document doc;
  go2cpp::ErrorPtr error;
  CHECK(ParseJsonView(R"({"k":"v"})", doc, error));
  BracketCodec bracket;
  WriterOptions options;
  options.codec = &bracket;
  CHECK(Write(doc, options) == "{[k]:[v]}");

  PluginRegistry& registry = PluginRegistry::Instance();
  registry.SetDefaultCodec(&bracket);
  CHECK(Write(doc) == "{[k]:[v]}");
  registry.Reset();
  CHECK(Write(doc) == R"({"k":"v"})");
  CHECK(registry.DefaultCodec() == nullptr);
}

/// @brief 3. 压缩器：默认直通 + 自定义实现往返 + 损坏输入。
void TestCompressor() {
  std::printf("[3] ICompressor\n");
  const go2cpp::json::NoCompression none;
  std::string out;
  CHECK(none.Compress("abc", &out) && out == "abc");
  CHECK(none.Decompress(out, &out) && out == "abc");
  CHECK(std::strcmp(none.Name(), "none") == 0);

  const RepeatCompressor repeat;
  std::string packed;
  CHECK(repeat.Compress("aaab", &packed));
  CHECK(repeat.Decompress(packed, &out) && out == "aaab");
  CHECK(!repeat.Decompress(std::string("\x03"), &out));           // 残缺
  CHECK(!repeat.Decompress(std::string("\x00x", 2), &out));       // count 0
  CHECK(std::strcmp(repeat.Name(), "repeat") == 0);
}

/// @brief 4. 分配器：Malloc / Arena 容量与复用。
void TestAllocator() {
  std::printf("[4] IAllocator\n");
  go2cpp::json::MallocAllocator malloc_allocator;
  void* block = malloc_allocator.Allocate(64);
  CHECK(block != nullptr);
  malloc_allocator.Deallocate(block);

  go2cpp::json::ArenaAllocator arena(32);
  void* first = arena.Allocate(8);
  void* second = arena.Allocate(16);
  CHECK(first != nullptr && second != nullptr && first != second);
  CHECK(arena.Allocate(16) == nullptr);  // 32 B 已用尽
  CHECK(arena.AllocationCount() == 2);
  // ArenaAllocator rounds requests up to alignof(std::max_align_t): 16 on
  // Linux x86_64 but 8 on MSVC x64, so 8 + 16 consumes 32 or 24 bytes.
  constexpr std::size_t kArenaAlign = alignof(std::max_align_t);
  const std::size_t expected_used =
      ((8 + kArenaAlign - 1) & ~(kArenaAlign - 1)) +
      ((16 + kArenaAlign - 1) & ~(kArenaAlign - 1));
  CHECK(arena.UsedBytes() == expected_used);
  arena.Deallocate(first);
  CHECK(arena.DeallocationCount() == 1);
  arena.Reset();
  CHECK(arena.UsedBytes() == 0 && arena.Allocate(8) != nullptr);
}

/// @brief 5. Document::SetAllocator 接入点：小输入内联、大输入注入、析构归还。
void TestDocumentAllocator() {
  std::printf("[5] Document allocator 接入点\n");
  CountingAllocator allocator;
  {
    Document small;
    CHECK(small.SetAllocator(&allocator));
    go2cpp::ErrorPtr error;
    CHECK(ParseJsonView(R"({"a":1})", small, error));
    CHECK(allocator.allocations == 0);  // ≤4 KiB 走内联 arena
    CHECK(small.Allocator() == &allocator);
    CHECK(small.SetAllocator(&allocator));  // 未持有堆块，可重复设置

    Document large;
    CHECK(large.SetAllocator(&allocator));
    std::string json = "{";
    for (int index = 0; index < 400; ++index) {
      if (index != 0) json.push_back(',');
      json += "\"k" + std::to_string(index) + "\":" + std::to_string(index);
    }
    json.push_back('}');
    CHECK(ParseJsonView(json, large, error));
    CHECK(large.Root().Size() == 400);
    CHECK(allocator.allocations >= 1);
    CHECK(!large.SetAllocator(nullptr));  // 已持有堆 arena，拒绝切换
  }
  CHECK(allocator.live == 0);
  CHECK(allocator.deallocations == allocator.allocations);
}

/// @brief 6. TypeRegistry：注册 / 查找 / 覆盖 / 注销 / 参数校验。
void TestTypeRegistry() {
  std::printf("[6] TypeRegistry\n");
  TypeRegistry registry;
  CHECK(registry.Size() == 0);
  CHECK(registry.Register<int>(
      "int", [](const int& value) { return std::to_string(value); },
      [](std::string_view text, int* out) {
        if (text.empty()) return false;
        *out = std::stoi(std::string(text));
        return true;
      }));
  CHECK(registry.Size() == 1);
  CHECK(registry.Contains("int"));
  auto codec = registry.Find("int");
  CHECK(codec != nullptr);
  const int value = 42;
  CHECK(codec->encode(&value) == "42");
  int decoded = 0;
  CHECK(codec->decode("7", &decoded) && decoded == 7);
  CHECK(!codec->decode("", &decoded));
  CHECK(registry.Find("missing") == nullptr);

  // 同名覆盖：旧 shared_ptr 仍有效，新查找拿到新实现。
  auto old = registry.Find("int");
  CHECK(registry.Register<int>(
      "int", [](const int& v) { return "v" + std::to_string(v); },
      [](std::string_view, int*) { return true; }));
  CHECK(old->encode(&value) == "42");
  CHECK(registry.Find("int")->encode(&value) == "v42");

  CHECK(!registry.Register<int>("", std::function<std::string(const int&)>{},
                                std::function<bool(std::string_view, int*)>{}));
  CHECK(!registry.Register<int>("bad", std::function<std::string(const int&)>{},
                                std::function<bool(std::string_view, int*)>{}));
  CHECK(registry.Unregister("int"));
  CHECK(registry.Size() == 0);
  CHECK(!registry.Unregister("int"));
}

}  // namespace

int main() {
  TestStandardCodec();
  TestCustomCodecInjection();
  TestCompressor();
  TestAllocator();
  TestDocumentAllocator();
  TestTypeRegistry();
  if (g_failures != 0) {
    std::fprintf(stderr, "\ntest_plugins: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("\ntest_plugins: all checks passed\n");
  return 0;
}
