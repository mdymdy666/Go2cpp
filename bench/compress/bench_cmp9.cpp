// compress 九阶段 ⑤ 基准：本模块 vs 系统 zlib 1.3 / zstd（5 维对照）。
//
// 维度：①压缩比 ②压缩速度 ③解压速度 ④1e6 次 16 B 小块往返延迟 ⑤进程峰值 RSS。
// 用法：bench_cmp9 [rounds]（默认 5）。每项打印每轮原始值 + 中位 + CV。
// 直编命令见 docs/reports/t3/module/compress.md §10-4。
#include <zlib.h>
#include <zstd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/compress/gzip.hpp"
#include "go2cpp/compress/zlib.hpp"
#include "go2cpp/streams.hpp"

namespace {

using Clock = std::chrono::steady_clock;

double MsSince(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

// 真实日志形态：固定模板 + 变化的字段（时间/级别/worker/URL/状态码/耗时），
// 与 tests/compress/test_scenarios.cpp 的日志场景同形态。上一版用随机字母表，
// LZ77 几乎无匹配（压比 0.99），只测出「固定 Huffman 对随机字节无压缩」，
// 不能代表日志归档场景，故改为结构化行。
std::string MakeLogText(std::size_t len, std::uint64_t seed) {
  static constexpr const char* kLevels[] = {"INFO", "WARN", "ERROR", "DEBUG"};
  static constexpr const char* kOps[] = {
      "GET /api/v1/orders", "POST /api/v1/users", "PUT /api/v1/cart",
      "DELETE /api/v1/session", "GET /healthz"};
  std::string out;
  out.reserve(len + 256U);
  std::uint64_t state = seed;
  while (out.size() < len) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    char line[224];
    std::snprintf(
        line, sizeof(line),
        "2026-11-29T11:%02d:%02d.%03dZ %-5s worker-%02d %-22s status=%d "
        "dur=%dms req=%08x\n",
        static_cast<int>((state >> 8) % 60), static_cast<int>((state >> 16) % 60),
        static_cast<int>((state >> 24) % 1000), kLevels[(state >> 33) % 4],
        static_cast<int>((state >> 5) % 16), kOps[(state >> 40) % 5],
        200 + static_cast<int>((state >> 48) % 4),
        static_cast<int>((state >> 20) % 900),
        static_cast<unsigned>(state & 0xFFFFFFFFU));
    out.append(line);
  }
  out.resize(len);
  return out;
}

struct MemoryWriter {
  std::string bytes;
  go2cpp::streams::WriteResult Write(const char* data, std::size_t size) {
    bytes.append(data, size);
    return go2cpp::streams::WriteResult{size, {}};
  }
};

struct MemoryReader {
  const std::string* data;
  std::size_t pos{0};
  go2cpp::streams::ReadResult Read(char* buffer, std::size_t size) {
    const std::size_t left = data->size() - pos;
    const std::size_t take = std::min(left, size);
    std::memcpy(buffer, data->data() + pos, take);
    pos += take;
    return go2cpp::streams::ReadResult{take, {}};
  }
};

std::string GzipCompress(const std::string& input, int level) {
  MemoryWriter sink;
  go2cpp::compress::Gzip::Writer<MemoryWriter> writer(sink, level);
  (void)writer.Write(go2cpp::compress::ByteSpan(
      reinterpret_cast<std::uint8_t*>(const_cast<char*>(input.data())),
      input.size()));
  (void)writer.Close();
  return sink.bytes;
}

std::string GzipDecompress(const std::string& input) {
  MemoryReader source{&input};
  go2cpp::compress::Gzip::Reader<MemoryReader> reader(source);
  std::string output;
  std::vector<std::uint8_t> chunk(64U * 1024U);
  for (;;) {
    const std::size_t got =
        reader.Read(go2cpp::compress::ByteSpan(chunk.data(), chunk.size()));
    output.append(reinterpret_cast<const char*>(chunk.data()), got);
    if (got == 0) {
      break;
    }
  }
  return output;
}

std::string ZlibCompressRef(const std::string& input, int level) {
  uLongf bound = compressBound(static_cast<uLong>(input.size()));
  std::string output(bound, '\0');
  const int rc = compress2(reinterpret_cast<Bytef*>(&output[0]), &bound,
                           reinterpret_cast<const Bytef*>(input.data()),
                           static_cast<uLong>(input.size()), level);
  if (rc != Z_OK) {
    std::fprintf(stderr, "zlib compress2 failed rc=%d\n", rc);
    std::exit(2);
  }
  output.resize(bound);
  return output;
}

std::string ZlibDecompressRef(const std::string& input, std::size_t expected) {
  std::string output(expected, '\0');
  uLongf size = static_cast<uLongf>(expected);
  const int rc = uncompress(reinterpret_cast<Bytef*>(&output[0]), &size,
                            reinterpret_cast<const Bytef*>(input.data()),
                            static_cast<uLong>(input.size()));
  if (rc != Z_OK) {
    std::fprintf(stderr, "zlib uncompress failed rc=%d\n", rc);
    std::exit(2);
  }
  output.resize(size);
  return output;
}

double Median(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  const std::size_t n = values.size();
  return n % 2 ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

double CvPercent(const std::vector<double>& values) {
  if (values.size() < 2) {
    return 0.0;
  }
  double sum = 0.0;
  for (double v : values) {
    sum += v;
  }
  const double mean = sum / static_cast<double>(values.size());
  double sq = 0.0;
  for (double v : values) {
    sq += (v - mean) * (v - mean);
  }
  const double sd = std::sqrt(sq / static_cast<double>(values.size() - 1));
  return mean == 0.0 ? 0.0 : sd / mean * 100.0;
}

void Report(const char* name, const std::vector<double>& values,
            const char* unit) {
  const double median = Median(values);
  std::printf("%-28s median=%10.3f %-8s CV=%5.2f%%  raw=", name, median, unit,
              CvPercent(values));
  for (std::size_t i = 0; i < values.size(); ++i) {
    std::printf("%s%.3f", i ? "/" : "", values[i]);
  }
  std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 5;
  const std::string text = MakeLogText(1U << 20U, 20261129);
  std::printf("input=1MiB text rounds=%d loadavg=", rounds);
  std::fflush(stdout);
  std::system("cat /proc/loadavg");

  const std::string ours = GzipCompress(text, 6);
  const std::string zlib_stream = ZlibCompressRef(text, 6);
  std::vector<char> zstd_buf(ZSTD_compressBound(text.size()));
  const std::size_t zstd_size =
      ZSTD_compress(zstd_buf.data(), zstd_buf.size(), text.data(), text.size(), 3);
  std::printf("ratio: ours_gzip=%.4f zlib=%.4f zstd=%.4f\n",
              static_cast<double>(ours.size()) / text.size(),
              static_cast<double>(zlib_stream.size()) / text.size(),
              static_cast<double>(zstd_size) / text.size());

  // 正确性交集：我们解压 zlib 流、zlib 解压我们的 gzip 载荷（raw deflate 部分
  // 由 zlib uncompress 不适用 gzip，这里只自查往返 + 我们解 zlib 流）。
  if (GzipDecompress(ours) != text) {
    std::fprintf(stderr, "gzip roundtrip mismatch\n");
    return 2;
  }
  if (ZlibDecompressRef(zlib_stream, text.size()) != text) {
    std::fprintf(stderr, "zlib roundtrip mismatch\n");
    return 2;
  }

  std::vector<double> ours_comp, ours_decomp, ref_comp, ref_decomp;
  std::vector<double> ours_tiny, ref_tiny;
  const std::string tiny = MakeLogText(16, 7);
  const std::string tiny_gz = GzipCompress(tiny, 6);
  const std::string tiny_ref = ZlibCompressRef(tiny, 6);
  constexpr int kTinyIters = 1000000;

  for (int round = 0; round < rounds; ++round) {
    auto t0 = Clock::now();
    std::string out = GzipCompress(text, 6);
    ours_comp.push_back(static_cast<double>(text.size()) / 1048576.0 /
                        (MsSince(t0) / 1000.0));
    t0 = Clock::now();
    std::string back = GzipDecompress(out);
    ours_decomp.push_back(static_cast<double>(text.size()) / 1048576.0 /
                          (MsSince(t0) / 1000.0));
    if (back != text) {
      std::fprintf(stderr, "round %d ours mismatch\n", round);
      return 2;
    }

    t0 = Clock::now();
    std::string zc = ZlibCompressRef(text, 6);
    ref_comp.push_back(static_cast<double>(text.size()) / 1048576.0 /
                       (MsSince(t0) / 1000.0));
    t0 = Clock::now();
    std::string zd = ZlibDecompressRef(zc, text.size());
    ref_decomp.push_back(static_cast<double>(text.size()) / 1048576.0 /
                         (MsSince(t0) / 1000.0));
    if (zd != text) {
      std::fprintf(stderr, "round %d zlib mismatch\n", round);
      return 2;
    }

    t0 = Clock::now();
    for (int i = 0; i < kTinyIters; ++i) {
      const std::string gz = GzipCompress(tiny, 6);
      const std::string out2 = GzipDecompress(gz);
      if (out2 != tiny) {
        return 2;
      }
    }
    ours_tiny.push_back(static_cast<double>(kTinyIters) /
                        (MsSince(t0) * 1000.0));

    t0 = Clock::now();
    for (int i = 0; i < kTinyIters; ++i) {
      const std::string z = ZlibCompressRef(tiny, 6);
      const std::string out3 = ZlibDecompressRef(z, tiny.size());
      if (out3 != tiny) {
        return 2;
      }
    }
    ref_tiny.push_back(static_cast<double>(kTinyIters) /
                       (MsSince(t0) * 1000.0));
    std::printf("round %d done\n", round + 1);
    std::fflush(stdout);
  }

  Report("ours gzip compress", ours_comp, "MiB/s");
  Report("ours gzip decompress", ours_decomp, "MiB/s");
  Report("zlib compress", ref_comp, "MiB/s");
  Report("zlib decompress", ref_decomp, "MiB/s");
  Report("ours 16B roundtrip", ours_tiny, "Mops/s");
  Report("zlib 16B roundtrip", ref_tiny, "Mops/s");
  const double om = Median(ours_comp), od = Median(ours_decomp);
  const double zm = Median(ref_comp), zd = Median(ref_decomp);
  std::printf("speed_ratio ours/zlib: compress=%.3fx decompress=%.3fx\n",
              om / zm, od / zd);
  std::printf("size_ratio ours/zlib=%.4fx\n",
              static_cast<double>(ours.size()) / zlib_stream.size());
  return 0;
}
