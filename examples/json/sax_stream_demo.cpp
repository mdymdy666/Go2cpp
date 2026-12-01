/**
 * @file sax_stream_demo.cpp
 * @brief S3a-4 示例：SAX + NDJSON 流式统计（记录数 / key 数 / 最大深度）。
 *
 * 用法：`sax_stream_demo [file]`（省略或 `-` 读 stdin）。输入按 NDJSON 处理，
 * 每行一个 JSON 值；单行上限 1 MiB，超限报错。内存只与单行最长值有关，与
 * 文件大小 / 行数无关。
 *
 * 编译（header-only，无需链接 go2cpp_json）：
 *   g++ -std=c++17 -O2 -Iinclude examples/json/sax_stream_demo.cpp \
 *     -o .build-example-json/sax_stream_demo
 * 运行（stdin 或文件）：./.build-example-json/sax_stream_demo < input.ndjson
 * 示例输入（每行一个对象）：{"id":1,"tags":["a","b"]}
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

#include "go2cpp/json/sax.hpp"

namespace {

/// @brief 统计 handler：只保留计数、不保存字符串，因此常驻内存恒定。
class Stats final : public go2cpp::json::SaxHandler {
 public:
  void on_start_object() override { Enter(); }
  void on_end_object() override { --depth_; }
  void on_start_array() override { Enter(); }
  void on_end_array() override { --depth_; }
  void on_key(std::string_view) override { ++keys; }
  void on_string(std::string_view) override { CountValue(); }
  void on_integer(std::int64_t) override { CountValue(); }
  void on_number(double) override { CountValue(); }
  void on_bool(bool) override { CountValue(); }
  void on_null() override { CountValue(); }

  std::size_t records = 0;
  std::size_t keys = 0;
  std::size_t values = 0;
  std::size_t max_depth = 0;

 private:
  void Enter() {
    if (depth_ == 0) ++records;
    ++depth_;
    if (depth_ > max_depth) max_depth = depth_;
  }
  void CountValue() {
    ++values;
    if (depth_ == 0) ++records;
  }

  std::size_t depth_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
  std::ifstream file;
  std::istream* input = &std::cin;
  if (argc > 1 && std::string_view(argv[1]) != "-") {
    file.open(argv[1], std::ios::binary);
    if (!file) {
      std::fprintf(stderr, "cannot open %s\n", argv[1]);
      return 2;
    }
    input = &file;
  }

  Stats stats;
  std::string error;
  if (!go2cpp::json::ParseNdjson(*input, stats, go2cpp::json::kDefaultNdjsonLineBytes, &error)) {
    std::fprintf(stderr, "parse error: %s\n", error.c_str());
    return 1;
  }
  std::printf("records=%zu keys=%zu values=%zu max_depth=%zu\n", stats.records, stats.keys,
              stats.values, stats.max_depth);
  return 0;
}
