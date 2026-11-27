/**
 * @file test_cross_check.cpp
 * @brief S3a-5：10 万随机文档 × go2cpp/nlohmann/RapidJSON 对拍。两库 parse 结果
 * 各自 dump 后由 go2cpp 回读并重写为规范文本，与原文规范文本逐字节比较（最短
 * 往返浮点 + `.0` 类型保持使字节相等等价于数值 bit/字符串字节/结构语义一致），
 * 另做三方 dump 互读；差异分类并记录前 20 条，附 11 条非法输入行为矩阵。
 * 覆盖 null/bool/int64 极值/double 极值/转义+UTF-8+控制字符+代理对+1–64 KiB
 * 大字符串/array/object/空容器/嵌套 1–10 层。种子 20261128，默认 100000 篇。
 */
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/writer.hpp"
namespace {
using go2cpp::ErrorPtr;
using go2cpp::json::Document;
using go2cpp::json::Parser;
long g_checks, g_failures, g_docs, g_dumps, g_parses, g_all_err, g_doc_index = -1;
std::vector<std::string> g_log;
enum Category { kReal, kFloat, kRepr, kKeyOrder, kDupKey, kOther, kCatCount };
const char* const kCatNames[] = {"真差异", "浮点格式", "表示差异", "键顺序", "重复键", "其它"};
long g_cat[kCatCount] = {};
void AddDiff(Category c, std::string detail) {
  ++g_cat[c];
  ++g_failures;
  if (g_log.size() >= 20) return;
  char head[64];
  std::snprintf(head, sizeof head, "doc=%ld ", g_doc_index);
  g_log.push_back(std::string(head) + kCatNames[c] + " | " + std::move(detail));
}
/// @brief 把数字 token 全替换为 '#'，骨架相同即差异只在数值字形（浮点/整数格式）。
std::string Skeleton(const std::string& s) {
  std::string r;
  for (std::size_t i = 0; i < s.size();) {
    if (s[i] == '"') {
      r.push_back(s[i++]);
      while (i < s.size()) {
        r.push_back(s[i]);
        if (s[i] == '\\' && i + 1 < s.size()) { r.push_back(s[++i]); ++i; continue; }
        if (s[i++] == '"') break;
      }
    } else if (s[i] == '-' || (s[i] >= '0' && s[i] <= '9')) {
      r.push_back('#');
      while (i < s.size() && (s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'e' ||
                              s[i] == 'E' || (s[i] >= '0' && s[i] <= '9'))) ++i;
    } else {
      r.push_back(s[i++]);
    }
  }
  return r;
}
void CompareText(const std::string& ref, const std::string& got, long doc) {
  ++g_checks;
  if (ref == got) return;
  std::size_t i = 0;
  while (i < ref.size() && i < got.size() && ref[i] == got[i]) ++i;
  char buf[220];
  std::snprintf(buf, sizeof buf, "规范化文本不一致 @%zu（doc=%ld）：ref=%.60s got=%.60s", i, doc,
                ref.c_str() + (i < 60 ? 0 : i - 60), got.c_str() + (i < 60 ? 0 : i - 60));
  AddDiff(Skeleton(ref) == Skeleton(got) ? kFloat : kReal, buf);
}
struct Gen {
  std::mt19937_64 rng{20261128};
  std::string out;
  void Str(std::size_t lo, std::size_t hi) {
    out.push_back('"');
    const std::size_t begin = out.size(), target = lo + rng() % (hi - lo + 1);
    while (out.size() - begin < target) {
      switch (rng() % 12) {
        case 0: out += "\\\""; break;
        case 1: out += "\\\\"; break;
        case 2: { static const char* const s[] = {"\\n", "\\t", "\\r", "\\b", "\\f"}; out += s[rng() % 5]; break; }
        case 3: { char b[8]; std::snprintf(b, sizeof b, "\\u%04X", static_cast<unsigned>(rng() % 0x20)); out += b; break; }
        case 4: out += "\xE4\xB8\xAD"; break;     // 中（3 B UTF-8）
        case 5: out += "\\u4E2D"; break;           // 中（\u 转义）
        case 6: out += "\xF0\x9F\x98\x80"; break;  // 😀（4 B UTF-8）
        case 7: out += "\\uD83D\\uDE00"; break;    // 😀（代理对）
        case 8: out += "\\/"; break;
        case 9: { char c = static_cast<char>(0x20 + rng() % 0x5F); out.push_back(c == '"' || c == '\\' ? 'x' : c); break; }
        case 10: out.push_back(' '); break;
        default: out += "\\u00E9"; break;          // é
      }
    }
    out.push_back('"');
  }
  void Int() {
    const std::uint64_t r = rng();
    if (r % 13 == 0) { out += "9223372036854775807"; return; }
    if (r % 17 == 0) { out += "-9223372036854775808"; return; }
    out += std::to_string(static_cast<std::int64_t>(rng()));
  }
  void Dbl() {
    static const double sp[] = {0.0, -0.0, 1.7976931348623157e308, -1.7976931348623157e308,
                                2.2250738585072014e-308, 4.9406564584124654e-324, 1e308,
                                -1e-308, 1e-300, 1.5};
    double d = 0;
    if (rng() % 8 == 0) d = sp[rng() % (sizeof(sp) / sizeof(sp[0]))];
    else {
      std::uint64_t bits = rng();
      std::memcpy(&d, &bits, sizeof d);
      if (!std::isfinite(d)) d = 1.5;
    }
    char b[64];
    std::snprintf(b, sizeof b, "%.17g", d);
    out += b;
    if (std::strpbrk(b, ".eE") == nullptr) out += ".0";  // 保持 double 词法
  }
  void Val(int depth, int target, int& budget) {
    --budget;
    const int pick = (depth >= target || budget <= 0) ? static_cast<int>(rng() % 5)
                                                      : static_cast<int>(rng() % 7);
    switch (pick) {
      case 0: out += "null"; return;
      case 1: out += (rng() % 2) ? "true" : "false"; return;
      case 2: Int(); return;
      case 3: Dbl(); return;
      case 4: Str(0, 24); return;
      case 5: {
        out.push_back('[');
        const std::size_t n = (rng() % 8 == 0) ? 0 : 1 + rng() % 5;
        for (std::size_t i = 0; i < n; ++i) { if (i) out.push_back(','); Val(depth + 1, target, budget); }
        out.push_back(']');
        return;
      }
      default: {
        out.push_back('{');
        const std::size_t n = (rng() % 8 == 0) ? 0 : 1 + rng() % 4;
        for (std::size_t i = 0; i < n; ++i) {
          if (i) out.push_back(',');
          char key[16];
          std::snprintf(key, sizeof key, "\"k%04zu\":", i);
          out += key;
          Val(depth + 1, target, budget);
        }
        out.push_back('}');
        return;
      }
    }
  }
  std::string Doc(long i) {
    out.clear();
    int budget = 20 + static_cast<int>(rng() % 40);
    if (i % 1000 == 999) {  // 每 1000 篇 1 篇带 1–64 KiB 大字符串
      out += "{\"big\":";
      Str(1024, 65536);
      char b[48];
      std::snprintf(b, sizeof b, ",\"id\":%ld}", i);
      out += b;
      return out;
    }
    Val(0, 1 + static_cast<int>(rng() % 10), budget);
    return out;
  }
};
bool ParseG(const std::string& t, Document& d, ErrorPtr& e) { return Parser{}.Parse(t, d, e); }
bool ParseN(const std::string& t, nlohmann::json& j) {
  try {
    j = nlohmann::json::parse(t, nullptr, false);
    return !j.is_discarded();
  } catch (...) {
    return false;
  }
}
bool ParseR(const std::string& t, rapidjson::Document& d) {
  d.Parse<rapidjson::kParseFullPrecisionFlag>(t.data(), t.size());
  return !d.HasParseError();
}
std::string RapidDump(const rapidjson::Document& d) {
  rapidjson::StringBuffer sb;
  rapidjson::Writer<rapidjson::StringBuffer> w(sb);
  d.Accept(w);
  return std::string(sb.GetString(), sb.GetSize());
}
std::string Canon(const std::string& dump) {
  Document d;
  ErrorPtr e;
  if (!Parser{}.Parse(dump, d, e)) return {};
  ++g_parses;
  return go2cpp::json::Write(d);
}
void DumpCheck(const std::string& dump, const std::string& ref, const char* src) {
  ++g_dumps;
  nlohmann::json nj;
  rapidjson::Document rd;
  const std::string canon = Canon(dump);
  const bool okn = ParseN(dump, nj), okr = ParseR(dump, rd);
  ++g_parses;
  if (canon.empty() || !okn || !okr) {
    char b[128];
    std::snprintf(b, sizeof b, "dump(%s) 回读失败：go2cpp=%d nlohmann=%d rapidjson=%d", src,
                  canon.empty() ? 0 : 1, okn ? 1 : 0, okr ? 1 : 0);
    AddDiff(kReal, b);
    return;
  }
  CompareText(ref, canon, g_doc_index);
}
void InvalidMatrix() {
  struct Bad { const char* name; std::string text; };
  const Bad cases[] = {{"truncated_obj", "{\"a\":1"}, {"truncated_arr", "[1,2,"},
                       {"bad_escape", "\"a\\q\""}, {"trailing", "{\"a\":1}x"},
                       {"empty", ""}, {"nan", "[NaN]"}, {"inf", "[Infinity]"},
                       {"overflow_1e999", "[1e999]"}, {"bare_minus", "[-]"},
                       {"raw_ctrl", "\"a\nb\""}, {"bom", "\xEF\xBB\xBF{}"}};
  std::printf("\n[invalid] 1=接受 0=报错\n");
  for (const Bad& c : cases) {
    Document d;
    ErrorPtr e;
    nlohmann::json nj;
    rapidjson::Document rd;
    const bool g = ParseG(c.text, d, e), n = ParseN(c.text, nj), r = ParseR(c.text, rd);
    if (!g && !n && !r) ++g_all_err;
    std::printf("  %-15s go2cpp=%d nlohmann=%d rapidjson=%d\n", c.name, g ? 1 : 0, n ? 1 : 0,
                r ? 1 : 0);
  }
}
void FixedProbes() {
  const std::string dup = "{\"b\":1,\"a\":2,\"b\":3}", big = "123456789012345678901234567890";
  Document d, bd;
  ErrorPtr e;
  const bool ok = ParseG(dup, d, e), bok = ParseG(big, bd, e);
  auto nj = nlohmann::json::parse(dup), bj = nlohmann::json::parse(big);
  rapidjson::Document rd, br;
  ParseR(dup, rd);
  ParseR(big, br);
  std::printf("\n[probe] dup-key ok=%d go2cpp size=%zu Find(b)=%lld | nlohmann size=%zu b=%lld"
              " | rapidjson size=%zu b=%lld\n",
              ok ? 1 : 0, d.Root().Size(), (long long)d.Root().Find("b").As<long long>(), nj.size(),
              (long long)nj["b"].get<long long>(), (std::size_t)rd.MemberCount(),
              (long long)rd["b"].GetInt64());
  std::printf("[probe] big-int ok=%d go2cpp=%s | nlohmann float=%d %.17g | rapidjson double=%d %.17g\n",
              bok ? 1 : 0, go2cpp::json::Write(bd).c_str(), bj.is_number_float() ? 1 : 0,
              bj.get<double>(), br.IsDouble() ? 1 : 0, br.GetDouble());
}
}  // namespace
int main() {
  const auto start = std::chrono::steady_clock::now();
  long n = 100000;
  if (const char* env = std::getenv("GO2CPP_CROSS_DOCS")) n = std::atol(env);
  std::printf("[cross-check] seed=20261128 docs=%ld go2cpp=DOM vs nlohmann vs RapidJSON\n", n);
  Gen gen;
  for (long i = 0; i < n; ++i) {
    g_doc_index = i;
    const std::string text = gen.Doc(i);
    Document doc;
    ErrorPtr e;
    nlohmann::json nj;
    rapidjson::Document rd;
    const bool okg = ParseG(text, doc, e), okn = ParseN(text, nj), okr = ParseR(text, rd);
    if (!okg || !okn || !okr) {
      char b[128];
      std::snprintf(b, sizeof b, "合法文档解析失败：go2cpp=%d nlohmann=%d rapidjson=%d", okg ? 1 : 0,
                    okn ? 1 : 0, okr ? 1 : 0);
      AddDiff(kReal, b);
      continue;
    }
    ++g_docs;
    const std::string ref = go2cpp::json::Write(doc);
    const std::string cn = Canon(nj.dump()), cr = Canon(RapidDump(rd));
    if (cn.empty() || cr.empty()) {
      AddDiff(kReal, "两库 dump 无法被 go2cpp 回读");
      continue;
    }
    CompareText(ref, cn, i);
    CompareText(ref, cr, i);
    if (i % 10 == 0) {  // 每 10 篇：三方 dump 互读（约 1 万篇 × 3 份 dump）
      DumpCheck(ref, ref, "go2cpp");
      DumpCheck(nj.dump(), ref, "nlohmann");
      DumpCheck(RapidDump(rd), ref, "rapidjson");
    }
  }
  InvalidMatrix();
  FixedProbes();
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  std::printf("\n[summary] docs=%ld parsed_ok=%ld checks=%ld diffs=%ld 真差异=%ld 浮点=%ld"
              " 表示=%ld 键序=%ld 重复键=%ld 其它=%ld\n",
              n, g_docs, g_checks, g_failures, g_cat[kReal], g_cat[kFloat], g_cat[kRepr],
              g_cat[kKeyOrder], g_cat[kDupKey], g_cat[kOther]);
  std::printf("[summary] dump=%ld 回读=%ld 非法输入全报错=%ld/11 rapidjson=full-precision 耗时=%.0fms\n", g_dumps, g_parses,
              g_all_err, ms);
  for (std::size_t i = 0; i < g_log.size(); ++i)
    std::printf("[diff %02zu] %s\n", i + 1, g_log[i].c_str());
  if (g_failures == 0) {
    std::printf("[result] PASS（三方语义一致）\n");
    return 0;
  }
  std::printf("[result] FAIL（%ld 条差异）\n", g_failures);
  return 1;
}
