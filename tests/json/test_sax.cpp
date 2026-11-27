/**
 * @file test_sax.cpp
 * @brief S3a-4 json SAX/NDJSON 契约测试：回调序列、嵌套、错误路径、多行、
 *        单行上限、10 万行内存有界。
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "go2cpp/json/sax.hpp"

namespace {

int g_failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
      ++g_failures;                                                             \
    }                                                                           \
  } while (false)

/// @brief 事件记录器：`collect` 为 false 时只计数，避免 10 万行用例自身吃内存。
class Recorder final : public go2cpp::json::SaxHandler {
 public:
  explicit Recorder(bool collect = true) : collect_(collect) {}

  void on_start_object() override { Enter("{"); }
  void on_end_object() override { --depth; Push("}"); }
  void on_start_array() override { Enter("["); }
  void on_end_array() override { --depth; Push("]"); }
  void on_key(std::string_view key) override {
    ++keys;
    Push("k:" + std::string(key));
  }
  void on_string(std::string_view value) override {
    CountValue();
    Push("s:" + std::string(value));
  }
  void on_integer(std::int64_t value) override {
    ++integers;
    CountValue();
    Push("i:" + std::to_string(value));
  }
  void on_number(double value) override {
    ++numbers;
    CountValue();
    char text[32];
    std::snprintf(text, sizeof(text), "n:%g", value);
    Push(text);
  }
  void on_bool(bool value) override {
    CountValue();
    Push(value ? "b:1" : "b:0");
  }
  void on_null() override {
    CountValue();
    Push("null");
  }

  std::vector<std::string> events;
  std::size_t depth = 0;
  std::size_t max_depth = 0;
  std::size_t keys = 0;
  std::size_t records = 0;  ///< 根级值的个数（NDJSON 行数）。
  std::size_t integers = 0;
  std::size_t numbers = 0;

 private:
  void Push(std::string event) {
    if (collect_) events.push_back(std::move(event));
  }
  void Enter(const char* event) {
    if (depth == 0) ++records;
    ++depth;
    if (depth > max_depth) max_depth = depth;
    Push(event);
  }
  void CountValue() {
    if (depth == 0) ++records;
  }

  bool collect_;
};

using EventList = std::vector<std::string>;

void TestSmallObjectEvents() {
  Recorder recorder;
  std::string error = "stale";
  CHECK(go2cpp::json::ParseSax(R"({"a":1,"b":true,"c":null,"d":"x","e":1.5})", recorder, &error));
  CHECK(error.empty());
  const EventList expected = {"{", "k:a", "i:1", "k:b", "b:1", "k:c", "null",
                              "k:d", "s:x", "k:e", "n:1.5", "}"};
  CHECK(recorder.events == expected);
  CHECK(recorder.keys == 5);
  CHECK(recorder.integers == 1);
  CHECK(recorder.numbers == 1);
  CHECK(recorder.max_depth == 1);
  CHECK(recorder.records == 1);

  go2cpp::json::NullSaxHandler null_handler;
  CHECK(go2cpp::json::ParseSax("[1,2,3]", null_handler, nullptr));
}

void TestNestedAndEscapes() {
  Recorder recorder;
  std::string error;
  CHECK(go2cpp::json::ParseSax(R"({"a":[1,{"b":[2,3]}],"s":"\u4e2d\n"})", recorder, &error));
  CHECK(error.empty());
  CHECK(recorder.keys == 3);
  CHECK(recorder.max_depth == 4);  // object > array > object > array
  CHECK(recorder.events == (EventList{"{", "k:a", "[", "i:1", "{", "k:b", "[", "i:2", "i:3", "]",
                                       "}", "]", "k:s", "s:\xE4\xB8\xAD\n", "}"}));
}

void TestInvalidInputs() {
  const char* invalid[] = {
      R"({"a":1,})", R"([1)",      R"({"a" 1})", R"(tru)",       R"("\q")",
      R"(01)",       R"({"a":1}x)", R"([1,])",     R"("\uD800")",   R"([)",
  };
  for (const char* text : invalid) {
    Recorder recorder;
    std::string error;
    CHECK(!go2cpp::json::ParseSax(text, recorder, &error));
    CHECK(!error.empty());
    CHECK(error.find("line 1 column") == 0);
  }
  Recorder deep;
  std::string error;
  std::string deep_input(1025, '[');
  deep_input += "0";
  deep_input.append(1025, ']');
  CHECK(!go2cpp::json::ParseSax(deep_input, deep, &error));
  CHECK(error.find("maximum depth exceeded") != std::string::npos);
  CHECK(!go2cpp::json::ParseSax("[", deep, nullptr));
}

void TestNdjson() {
  std::istringstream input("{\"a\":1}\r\n\n{\"b\":2}\n{\"c\":[true,null]}\n");
  Recorder recorder;
  std::string error;
  CHECK(go2cpp::json::ParseNdjson(input, recorder, 1u << 20, &error));
  CHECK(error.empty());
  CHECK(recorder.records == 3);
  CHECK(recorder.keys == 3);
  CHECK(recorder.max_depth == 2);

  std::istringstream broken("{\"a\":1}\n{\"b\":}\n");
  Recorder bad;
  error.clear();
  CHECK(!go2cpp::json::ParseNdjson(broken, bad, 1u << 20, &error));
  CHECK(error.find("line 2:") == 0);
}

void TestLineLimit() {
  const std::string long_line = "{\"k\":\"" + std::string(64, 'x') + "\"}";
  std::istringstream input(long_line + "\n");
  Recorder recorder;
  std::string error;
  CHECK(!go2cpp::json::ParseNdjson(input, recorder, 16, &error));
  CHECK(error.find("max_line_bytes") != std::string::npos);
  CHECK(recorder.events.empty());

  std::istringstream exact("{\"a\":1}\n");
  Recorder ok;
  CHECK(go2cpp::json::ParseNdjson(exact, ok, 16, &error));
  CHECK(ok.records == 1);
}

#if defined(__linux__)
std::size_t ReadVmRssKb() {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmRSS:", 0) == 0) {
      return static_cast<std::size_t>(std::strtoull(line.c_str() + 6, nullptr, 10));
    }
  }
  return 0;
}
#endif

void TestHundredThousandLines() {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "go2cpp_sax_ndjson_100k.ndjson";
  {
    std::ofstream output(path, std::ios::binary);
    CHECK(output.good());
    for (int index = 0; index < 100000; ++index) {
      output << "{\"k\":" << index << ",\"s\":\"value-" << index << "\"}\n";
    }
  }
  std::size_t rss_before = 0;
#if defined(__linux__)
  rss_before = ReadVmRssKb();
#endif
  {
    std::ifstream input(path, std::ios::binary);
    Recorder recorder(false);
    std::string error;
    CHECK(go2cpp::json::ParseNdjson(input, recorder, go2cpp::json::kDefaultNdjsonLineBytes,
                                    &error));
    CHECK(error.empty());
    CHECK(recorder.records == 100000);
    CHECK(recorder.keys == 200000);
    CHECK(recorder.integers == 100000);
    CHECK(recorder.max_depth == 1);
  }
#if defined(__linux__)
  const std::size_t rss_after = ReadVmRssKb();
  CHECK(rss_before > 0);
  CHECK(rss_after >= rss_before);
  const std::size_t growth_kb = rss_after - rss_before;
  std::printf("100k ndjson: VmRSS %zu KiB -> %zu KiB (growth %zu KiB)\n", rss_before, rss_after,
              growth_kb);
  CHECK(growth_kb < 8192);  // 有界：远小于文件自身，且不随行数线性增长
#endif
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
}

}  // namespace

int main() {
  TestSmallObjectEvents();
  TestNestedAndEscapes();
  TestInvalidInputs();
  TestNdjson();
  TestLineLimit();
  TestHundredThousandLines();
  if (g_failures != 0) {
    std::fprintf(stderr, "test_sax: %d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("test_sax: all checks passed\n");
  return 0;
}
