/**
 * @file bench_json_vs_industry.cpp
 * @brief json 模块 vs RapidJSON 的同输入同口径基准（S3a-3）。
 *
 * 口径：
 * - 输入两套：`small` 77 B；`large` 顶层 `{meta, records}`，循环追加记录直到
 *   ≥1,000,000 B（纯 ASCII，含 `\"` `\\` `\t` 转义、4 层嵌套、数组）。
 * - parse = 整份文本 → DOM；一次计时 = 构造 Document + Parse + 析构。
 * - dump = 已解析 DOM → 紧凑文本；DOM 在计时外 parse 一次、轮内复用，
 *   一次计时 = 构造目标缓冲 + Write/Accept（含缓冲分配）。
 * - 每轮自适应迭代数使总时长 ≥ target_ms；输出单次 op 的 ns。
 */

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/writer.hpp"

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

namespace {

volatile std::size_t g_sink = 0;

inline void Keep(std::size_t value) { g_sink = g_sink + value; }

void AppendInt(std::string& out, long long value) {
  char buffer[32];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
}

void AppendDouble(std::string& out, double value) {
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
}

std::string GenSmall() {
  return R"({"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5,"tags":["a","b","c"]})";
}

std::string GenLarge() {
  std::string out;
  out.reserve(1100000);
  out += R"({"meta":{"version":3,"name":"go2cpp-industry-bench","generated":"2026-11-28","ok":true},"records":[)";
  long long index = 0;
  while (out.size() < 1000000) {
    if (index != 0) {
      out.push_back(',');
    }
    out += R"({"id":)";
    AppendInt(out, index * 37 + 1);
    out += R"(,"name":"item-)";
    AppendInt(out, index);
    out += R"(","score":)";
    AppendDouble(out, 3.5 + static_cast<double>(index % 997) * 0.125);
    out += R"(,"ok":true,"tags":["alpha","beta","gamma"],"nested":{"level1":{"level2":{"level3":[1,2,3,"end"]}},"note":"a\"b\\c\td"}})";
    ++index;
  }
  out += "]}";
  return out;
}

struct Stats {
  double median_ns = 0.0;
  double cv_pct = 0.0;
  std::vector<double> samples;
};

Stats Summarize(std::vector<double> samples) {
  Stats stats;
  stats.samples = std::move(samples);
  std::sort(stats.samples.begin(), stats.samples.end());
  const std::size_t n = stats.samples.size();
  stats.median_ns = (n % 2 == 1) ? stats.samples[n / 2]
                                 : (stats.samples[n / 2 - 1] + stats.samples[n / 2]) / 2.0;
  double sum = 0.0;
  for (const double value : stats.samples) sum += value;
  const double mean = n == 0 ? 0.0 : sum / static_cast<double>(n);
  if (n > 1 && mean != 0.0) {
    double square = 0.0;
    for (const double value : stats.samples) {
      const double diff = value - mean;
      square += diff * diff;
    }
    stats.cv_pct = std::sqrt(square / static_cast<double>(n - 1)) / mean * 100.0;
  }
  return stats;
}

template <typename Fn>
double MeasureOnce(Fn&& fn, double target_ms) {
  using Clock = std::chrono::steady_clock;
  const auto warm_start = Clock::now();
  fn();
  const auto warm_end = Clock::now();
  const double warm_ns =
      std::chrono::duration<double, std::nano>(warm_end - warm_start).count();
  std::size_t iterations =
      static_cast<std::size_t>(target_ms * 1e6 / std::max(warm_ns, 1.0));
  iterations = std::max<std::size_t>(iterations, 1);
  const auto start = Clock::now();
  for (std::size_t i = 0; i < iterations; ++i) {
    fn();
  }
  const auto end = Clock::now();
  const double total_ns = std::chrono::duration<double, std::nano>(end - start).count();
  return total_ns / static_cast<double>(iterations);
}

void VerifyGo(const char* label, const std::string& text) {
  go2cpp::json::Document doc;
  go2cpp::ErrorPtr error;
  const bool ok = go2cpp::json::Parser{}.Parse(text, doc, error);
  const std::string dumped = ok ? go2cpp::json::Write(doc) : std::string();
  std::printf("verify impl=go2cpp input=%s ok=%d root_size=%zu dump_bytes=%zu "
              "roundtrip_equal=%d\n",
              label, ok ? 1 : 0, ok ? doc.Root().Size() : 0, dumped.size(),
              dumped == text ? 1 : 0);
  if (!ok) {
    std::printf("verify go2cpp error=present\n");
  }
}

void VerifyRapid(const char* label, const std::string& text) {
  rapidjson::Document doc;
  doc.Parse(text.data(), text.size());
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  doc.Accept(writer);
  std::printf("verify impl=rapidjson input=%s ok=%d root_size=%zu dump_bytes=%zu "
              "roundtrip_equal=%d\n",
              label, doc.HasParseError() ? 0 : 1,
              doc.IsObject() ? static_cast<std::size_t>(doc.Size()) : 0,
              static_cast<std::size_t>(buffer.GetSize()),
              std::string_view(buffer.GetString(), buffer.GetSize()) == text ? 1 : 0);
}

double GoParse(const std::string& text) {
  go2cpp::json::Document doc;
  go2cpp::ErrorPtr error;
  const bool ok = go2cpp::json::Parser{}.Parse(text, doc, error);
  Keep(ok ? doc.Root().Size() : 0);
  return 0.0;
}

double RapidParse(const std::string& text) {
  rapidjson::Document doc;
  doc.Parse(text.data(), text.size());
  Keep(doc.IsObject() ? doc.Size() : 0);
  return 0.0;
}

double GoDump(const go2cpp::json::Document& doc) {
  const std::string out = go2cpp::json::Write(doc);
  Keep(out.size());
  return 0.0;
}

double RapidDump(const rapidjson::Document& doc) {
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  doc.Accept(writer);
  Keep(buffer.GetSize());
  return 0.0;
}

template <typename Fn>
Stats RunRounds(const char* impl, const char* op, const char* input, Fn&& fn, int rounds,
                double target_ms) {
  std::vector<double> samples;
  samples.reserve(static_cast<std::size_t>(rounds));
  for (int round = 0; round < rounds; ++round) {
    const double ns = MeasureOnce(fn, target_ms);
    samples.push_back(ns);
    std::printf("impl=%s op=%s input=%s round=%d ns=%.3f\n", impl, op, input, round + 1, ns);
    std::fflush(stdout);
  }
  const Stats stats = Summarize(std::move(samples));
  std::printf("summary impl=%s op=%s input=%s median_ns=%.3f cv_pct=%.3f\n", impl, op, input,
              stats.median_ns, stats.cv_pct);
  std::fflush(stdout);
  return stats;
}

template <typename Doc, typename Make, typename Dump>
Stats RunDumpRounds(const char* impl, const char* input, Make&& make, Dump&& dump, int rounds,
                    double target_ms) {
  std::vector<double> samples;
  samples.reserve(static_cast<std::size_t>(rounds));
  for (int round = 0; round < rounds; ++round) {
    Doc doc;
    make(doc);
    const double ns = MeasureOnce([&] { dump(doc); }, target_ms);
    samples.push_back(ns);
    std::printf("impl=%s op=dump input=%s round=%d ns=%.3f\n", impl, input, round + 1, ns);
    std::fflush(stdout);
  }
  const Stats stats = Summarize(std::move(samples));
  std::printf("summary impl=%s op=dump input=%s median_ns=%.3f cv_pct=%.3f\n", impl, input,
              stats.median_ns, stats.cv_pct);
  std::fflush(stdout);
  return stats;
}

}  // namespace

int main(int argc, char** argv) {
  int rounds = 5;
  double small_target_ms = 300.0;
  double large_target_ms = 900.0;
  bool verify = false;
  std::string only_op = "all";
  std::string only_input = "all";
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
      rounds = std::atoi(argv[++i]);
    } else if (std::strcmp(argv[i], "--small-ms") == 0 && i + 1 < argc) {
      small_target_ms = std::atof(argv[++i]);
    } else if (std::strcmp(argv[i], "--large-ms") == 0 && i + 1 < argc) {
      large_target_ms = std::atof(argv[++i]);
    } else if (std::strcmp(argv[i], "--verify") == 0) {
      verify = true;
    } else if (std::strcmp(argv[i], "--op") == 0 && i + 1 < argc) {
      only_op = argv[++i];
    } else if (std::strcmp(argv[i], "--input") == 0 && i + 1 < argc) {
      only_input = argv[++i];
    }
  }

  const std::string small = GenSmall();
  const std::string large = GenLarge();
  std::printf("input small_bytes=%zu large_bytes=%zu rounds=%d\n", small.size(), large.size(),
              rounds);
  if (verify) {
    VerifyGo("small", small);
    VerifyRapid("small", small);
    VerifyGo("large", large);
    VerifyRapid("large", large);
  }

  const bool do_parse = only_op == "all" || only_op == "parse";
  const bool do_dump = only_op == "all" || only_op == "dump";
  const bool do_small = only_input == "all" || only_input == "small";
  const bool do_large = only_input == "all" || only_input == "large";

  Stats go_small_parse;
  Stats rapid_small_parse;
  Stats go_small_dump;
  Stats rapid_small_dump;
  Stats go_large_parse;
  Stats rapid_large_parse;
  Stats go_large_dump;
  Stats rapid_large_dump;

  if (do_small) {
    std::printf("# small\n");
    if (do_parse) {
      go_small_parse = RunRounds("go2cpp", "parse", "small", [&] { GoParse(small); }, rounds,
                                 small_target_ms);
      rapid_small_parse = RunRounds("rapidjson", "parse", "small", [&] { RapidParse(small); },
                                    rounds, small_target_ms);
    }
    if (do_dump) {
      go_small_dump = RunDumpRounds<go2cpp::json::Document>(
          "go2cpp", "small",
          [&](go2cpp::json::Document& doc) {
            go2cpp::ErrorPtr error;
            (void)go2cpp::json::Parser{}.Parse(small, doc, error);
          },
          [](const go2cpp::json::Document& doc) { GoDump(doc); }, rounds, small_target_ms);
      rapid_small_dump = RunDumpRounds<rapidjson::Document>(
          "rapidjson", "small",
          [&](rapidjson::Document& doc) { doc.Parse(small.data(), small.size()); },
          [](const rapidjson::Document& doc) { RapidDump(doc); }, rounds, small_target_ms);
    }
  }

  if (do_large) {
    std::printf("# large\n");
    if (do_parse) {
      go_large_parse = RunRounds("go2cpp", "parse", "large", [&] { GoParse(large); }, rounds,
                                 large_target_ms);
      rapid_large_parse = RunRounds("rapidjson", "parse", "large", [&] { RapidParse(large); },
                                    rounds, large_target_ms);
    }
    if (do_dump) {
      go_large_dump = RunDumpRounds<go2cpp::json::Document>(
          "go2cpp", "large",
          [&](go2cpp::json::Document& doc) {
            go2cpp::ErrorPtr error;
            (void)go2cpp::json::Parser{}.Parse(large, doc, error);
          },
          [](const go2cpp::json::Document& doc) { GoDump(doc); }, rounds, large_target_ms);
      rapid_large_dump = RunDumpRounds<rapidjson::Document>(
          "rapidjson", "large",
          [&](rapidjson::Document& doc) { doc.Parse(large.data(), large.size()); },
          [](const rapidjson::Document& doc) { RapidDump(doc); }, rounds, large_target_ms);
    }
  }

  std::printf("# ratio ours/rapidjson (中位比)\n");
  const auto ratio = [](const Stats& ours, const Stats& ref) {
    return ref.median_ns == 0.0 ? 0.0 : ours.median_ns / ref.median_ns;
  };
  if (go_small_parse.median_ns != 0.0 && rapid_small_parse.median_ns != 0.0) {
    std::printf("ratio op=parse input=small ratio=%.4f\n",
                ratio(go_small_parse, rapid_small_parse));
  }
  if (go_small_dump.median_ns != 0.0 && rapid_small_dump.median_ns != 0.0) {
    std::printf("ratio op=dump  input=small ratio=%.4f\n",
                ratio(go_small_dump, rapid_small_dump));
  }
  if (go_large_parse.median_ns != 0.0 && rapid_large_parse.median_ns != 0.0) {
    std::printf("ratio op=parse input=large ratio=%.4f\n",
                ratio(go_large_parse, rapid_large_parse));
  }
  if (go_large_dump.median_ns != 0.0 && rapid_large_dump.median_ns != 0.0) {
    std::printf("ratio op=dump  input=large ratio=%.4f\n",
                ratio(go_large_dump, rapid_large_dump));
  }
  std::printf("sink=%zu\n", g_sink);
  return 0;
}
