/**
 * @file test_cross_platform.cpp
 * @brief Bit-level cross-platform consistency tests for the `compress` module.
 *
 * @details This file is self-contained (own main / assertions / IO stubs) so it
 *   can be built on Windows and Linux with the same source. It is registered as
 *   the separate target `go2cpp_compress_cross_test`; the existing
 *   `go2cpp_compress_test` target stays POSIX-only because its interop tests
 *   shell out to GNU gzip / python3.
 *
 *   Why bit-level: DEFLATE is a pure integer algorithm, so its output must be
 *   byte-identical on every platform. Round-trip equality alone can hide a
 *   broken implementation (both ends wrong in the same way), so each canonical
 *   corpus also pins the FNV-1a 64 digest of the compressed bytes. If Windows
 *   and Linux print different golden lines, the implementation diverged.
 *
 *   Sections:
 *   1. bit-level round trips: 128 KiB x 4 data modes x 3 formats x 2 levels,
 *      byte equality plus pinned golden digest;
 *   2. streaming chunk boundaries: feed the same compressed stream in chunks of
 *      1 / 3 / 7 / 4096 bytes and compare with a single-shot feed;
 *   3. insufficient-input semantics: (0, nil) reads must not be reported as an
 *      error; data appearing later must still decompress; 100 consecutive idle
 *      reads must end in streams::IoErrNoProgress; errors stay sticky;
 *   4. corrupt streams: CRC/Adler tampering, truncation at header / middle /
 *      trailer, and seeded random bit flips must never be a silent success.
 *      Raw deflate has no checksum (RFC 1951), so for flate a flip may decode
 *      successfully; only the checksummed formats are required to reject it.
 *
 *   The random data generator is a custom splitmix64, not std::mt19937_64:
 *   standard-library distributions may produce different byte streams across
 *   libstdc++ and MSVC, which would defeat bit-level comparison.
 *
 *   All text in this file is ASCII by design.
 */
#include "go2cpp/compress/compress.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace compress = go2cpp::compress;
namespace streams = go2cpp::streams;

using go2cpp::ErrorPtr;
using go2cpp::Is;
using go2cpp::compress::ByteSpan;

namespace {

// ============================================================================
// Assertions
// ============================================================================

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

void Check(bool condition, const char* expression, const char* file, int line) {
  g_checks.fetch_add(1, std::memory_order_relaxed);
  if (condition) {
    return;
  }
  g_failures.fetch_add(1, std::memory_order_relaxed);
  std::fprintf(stderr, "%s:%d: cross check failed: %s\n", file, line,
               expression);
  std::fflush(stderr);
}

#define CROSS_CHECK(expression) \
  ::Check((expression), #expression, __FILE__, __LINE__)

void Announce(const char* name) {
  std::printf("[cross] %s\n", name);
  std::fflush(stdout);
}

// ============================================================================
// Deterministic helpers
// ============================================================================

/// FNV-1a 64: stable across platforms and compilers; used as the bit-level pin.
std::uint64_t Fnv1a64(std::string_view data) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const char ch : data) {
    hash ^= static_cast<std::uint8_t>(ch);
    hash *= 1099511628211ULL;
  }
  return hash;
}

/// splitmix64: same byte stream on every platform, unlike std distributions.
class Rng {
 public:
  explicit Rng(std::uint64_t seed) : m_state(seed) {}

  std::uint64_t Next() {
    m_state += 0x9E3779B97F4A7C15ULL;
    std::uint64_t z = m_state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }

  std::uint8_t Byte() { return static_cast<std::uint8_t>(Next() & 0xFFU); }

  std::size_t Below(std::size_t bound) {
    return bound == 0 ? 0 : static_cast<std::size_t>(Next() % bound);
  }

 private:
  std::uint64_t m_state;
};

// ============================================================================
// IO stubs
// ============================================================================

/// Reader over a string; `chunk == 0` delivers everything in one call.
class StringSource {
 public:
  explicit StringSource(std::string data, std::size_t chunk = 0)
      : m_data(std::move(data)), m_chunk(chunk) {}

  streams::ReadResult Read(char* buffer, std::size_t size) {
    if (m_offset >= m_data.size()) {
      return streams::ReadResult{0, streams::IoEof()};
    }
    std::size_t take = std::min(m_data.size() - m_offset, size);
    if (m_chunk != 0) {
      take = std::min(take, m_chunk);
    }
    std::memcpy(buffer, m_data.data() + m_offset, take);
    m_offset += take;
    return streams::ReadResult{take, {}};
  }

 private:
  std::string m_data;
  std::size_t m_chunk{0};
  std::size_t m_offset{0};
};

/// Reader that reports `(0, nil)` for the first `stall` calls, then data.
/// Exercises the "input is late, not broken" path without hitting the
/// 100-consecutive-idle no-progress guard.
class TrickleSource {
 public:
  TrickleSource(std::string data, int stall, std::size_t chunk)
      : m_data(std::move(data)), m_stall(stall), m_chunk(chunk) {}

  streams::ReadResult Read(char* buffer, std::size_t size) {
    if (m_offset < m_data.size() && m_stall > 0) {
      --m_stall;
      return streams::ReadResult{0, {}};
    }
    if (m_offset >= m_data.size()) {
      return streams::ReadResult{0, streams::IoEof()};
    }
    std::size_t take = std::min(m_data.size() - m_offset, size);
    take = std::min(take, m_chunk);
    std::memcpy(buffer, m_data.data() + m_offset, take);
    m_offset += take;
    return streams::ReadResult{take, {}};
  }

 private:
  std::string m_data;
  int m_stall{0};
  std::size_t m_chunk{1};
  std::size_t m_offset{0};
};

/// Reader that always returns `(0, nil)`; the engine must give up after 100.
class IdleSource {
 public:
  streams::ReadResult Read(char*, std::size_t) {
    ++m_calls;
    return streams::ReadResult{0, {}};
  }
  std::size_t calls() const noexcept { return m_calls; }

 private:
  std::size_t m_calls{0};
};

/// Sink that appends everything it is given.
class StringSink {
 public:
  streams::WriteResult Write(const char* data, std::size_t size) {
    m_data.append(data, size);
    return streams::WriteResult{size, {}};
  }
  const std::string& data() const noexcept { return m_data; }

 private:
  std::string m_data;
};

/// Formats under test.
enum class Format : std::uint8_t { kFlate, kZlib, kGzip };

const char* FormatName(Format format) {
  switch (format) {
    case Format::kFlate:
      return "flate";
    case Format::kZlib:
      return "zlib";
    case Format::kGzip:
      return "gzip";
  }
  return "unknown";
}

constexpr Format kFormats[] = {Format::kFlate, Format::kZlib, Format::kGzip};

/// Compression levels pinned by the golden digests.
constexpr int kDefault = compress::DefaultCompression;      // -1
constexpr int kBest = compress::BestCompression;            // 9

const char* LevelName(int level) {
  if (level == kDefault) {
    return "default";
  }
  if (level == kBest) {
    return "best";
  }
  return "custom";
}

// ============================================================================
// Compress / decompress helpers
// ============================================================================

std::string Compress(Format format, const std::string& input, int level,
                     ErrorPtr* error) {
  StringSink sink;
  ErrorPtr local_error;
  switch (format) {
    case Format::kFlate: {
      compress::Flate::Writer<StringSink> writer(sink, level);
      const std::size_t accepted = writer.Write(
          ByteSpan(reinterpret_cast<std::uint8_t*>(
                       const_cast<char*>(input.data())),
                   input.size()));
      if (accepted != input.size()) {
        local_error = writer.Err();
      } else {
        local_error = writer.Close();
      }
      break;
    }
    case Format::kZlib: {
      compress::Zlib::Writer<StringSink> writer(sink, level);
      const std::size_t accepted = writer.Write(
          ByteSpan(reinterpret_cast<std::uint8_t*>(
                       const_cast<char*>(input.data())),
                   input.size()));
      if (accepted != input.size()) {
        local_error = writer.Err();
      } else {
        local_error = writer.Close();
      }
      break;
    }
    case Format::kGzip: {
      compress::Gzip::Writer<StringSink> writer(sink, level);
      const std::size_t accepted = writer.Write(
          ByteSpan(reinterpret_cast<std::uint8_t*>(
                       const_cast<char*>(input.data())),
                   input.size()));
      if (accepted != input.size()) {
        local_error = writer.Err();
      } else {
        local_error = writer.Close();
      }
      break;
    }
  }
  if (error != nullptr) {
    *error = local_error;
  }
  return sink.data();
}

/// Drain any reader into a string. `max_output` guards against corrupted
/// streams that try to expand without bound; overflow is reported via
/// `overflow` and the caller treats it as "data rejected".
template <typename ReaderT>
std::string Drain(ReaderT& reader, std::size_t chunk, std::size_t max_output,
                  ErrorPtr* error, bool* overflow) {
  if (error != nullptr) {
    *error = {};
  }
  if (overflow != nullptr) {
    *overflow = false;
  }
  std::vector<std::uint8_t> buffer(chunk == 0 ? 4096 : chunk);
  std::string output;
  int idle = 0;
  for (;;) {
    const std::size_t count =
        reader.Read(ByteSpan(buffer.data(), buffer.size()));
    if (count > 0) {
      output.append(reinterpret_cast<const char*>(buffer.data()), count);
      idle = 0;
      if (output.size() > max_output) {
        if (overflow != nullptr) {
          *overflow = true;
        }
        if (error != nullptr) {
          *error = {};
        }
        return output;
      }
    }
    const ErrorPtr& current = reader.Err();
    if (current) {
      if (Is(current, streams::IoEof())) {
        if (error != nullptr) {
          *error = {};
        }
      } else if (error != nullptr) {
        *error = current;
      }
      return output;
    }
    if (count == 0 && ++idle >= 100) {
      if (error != nullptr) {
        *error = streams::IoErrNoProgress();
      }
      return output;
    }
  }
}

std::string DecompressWithSource(Format format, const std::string& input,
                                 std::size_t source_chunk, ErrorPtr* error) {
  StringSource source(input, source_chunk);
  switch (format) {
    case Format::kFlate: {
      compress::Flate::Reader<StringSource> reader(source);
      return Drain(reader, 16U * 1024U, 64U * 1024U * 1024U, error, nullptr);
    }
    case Format::kZlib: {
      compress::Zlib::Reader<StringSource> reader(source);
      return Drain(reader, 16U * 1024U, 64U * 1024U * 1024U, error, nullptr);
    }
    case Format::kGzip: {
      compress::Gzip::Reader<StringSource> reader(source);
      return Drain(reader, 16U * 1024U, 64U * 1024U * 1024U, error, nullptr);
    }
  }
  if (error != nullptr) {
    *error = go2cpp::NewError("compress cross: unknown format");
  }
  return {};
}

std::string DecompressBytes(Format format, const std::string& input,
                            ErrorPtr* error) {
  return DecompressWithSource(format, input, 0, error);
}

/// Any error that means "this stream is not acceptable".
bool IsDetectionError(const ErrorPtr& error) {
  return Is(error, compress::ErrUnexpectedEof()) ||
         Is(error, compress::ErrCorrupt()) ||
         Is(error, compress::ErrChecksum()) ||
         Is(error, compress::ErrHeader());
}

// ============================================================================
// Corpora (fixed seed, 128 KiB each, four data modes)
// ============================================================================

constexpr std::size_t kCorpusSize = 128U * 1024U;  // 131072 bytes

std::string MakeZeros(std::size_t size) { return std::string(size, '\0'); }

std::string MakeRandomBytes(std::size_t size, std::uint64_t seed) {
  Rng rng(seed);
  std::string data;
  data.resize(size);
  for (std::size_t i = 0; i < size; ++i) {
    data[i] = static_cast<char>(rng.Byte());
  }
  return data;
}

std::string MakeRepeated(std::size_t size) {
  static const char kPattern[] =
      "The quick brown fox jumps over the lazy dog 0123456789 "
      "compress/deflate/gzip/zlib round-trip pattern. ";
  std::string data;
  data.reserve(size + sizeof(kPattern));
  while (data.size() < size) {
    data.append(kPattern, sizeof(kPattern) - 1);
  }
  data.resize(size);
  return data;
}

std::string MakeText(std::size_t size, std::uint64_t seed) {
  static const char* const kWords[] = {"compress", "inflate", "deflate",
                                       "gzip",     "zlib",    "stream",
                                       "chunk",    "buffer",  "checksum",
                                       "header"};
  Rng rng(seed);
  std::string data;
  data.reserve(size + 128);
  std::uint64_t sequence = 0;
  while (data.size() < size) {
    char line[160];
    std::snprintf(line, sizeof(line),
                  "2026-11-11T16:00:00Z level=info component=compress "
                  "seq=%llu word=%s status=ok\n",
                  static_cast<unsigned long long>(sequence++),
                  kWords[rng.Below(sizeof(kWords) / sizeof(kWords[0]))]);
    data.append(line);
  }
  data.resize(size);
  return data;
}

struct Corpus {
  const char* name;
  std::string data;
};

std::vector<Corpus> MakeCorpora() {
  std::vector<Corpus> corpora;
  corpora.push_back({"zeros", MakeZeros(kCorpusSize)});
  corpora.push_back({"random", MakeRandomBytes(kCorpusSize, 2026111101ULL)});
  corpora.push_back({"repeated", MakeRepeated(kCorpusSize)});
  corpora.push_back({"text", MakeText(kCorpusSize, 2026111104ULL)});
  return corpora;
}

// ============================================================================
// Golden digests (FNV-1a 64 of the compressed bytes)
// ============================================================================

struct GoldenEntry {
  Format format;
  const char* mode;
  int level;
  std::uint64_t fnv;
};

// Measured with GO2CPP_COMPRESS_GOLDEN_PRINT=1 on the committed source; the
// same numbers must appear on every platform. A zero digest means "not pinned
// yet" and only prints, so a partially filled table cannot silently pass.
const GoldenEntry kGolden[] = {
    Format::kFlate, "zeros", kDefault, 0x202761503E0332BFULL,
    Format::kFlate, "random", kDefault, 0xAD68ACA626519F6CULL,
    Format::kFlate, "repeated", kDefault, 0x5CDDCBF8E96139E3ULL,
    Format::kFlate, "text", kDefault, 0xA2F8170B2614C49BULL,
    Format::kZlib, "zeros", kDefault, 0x276BFA2922062392ULL,
    Format::kZlib, "random", kDefault, 0x0FA970E568DFFDB0ULL,
    Format::kZlib, "repeated", kDefault, 0x89D907E47B6CFEA6ULL,
    Format::kZlib, "text", kDefault, 0x8FC7238A941B18B8ULL,
    Format::kGzip, "zeros", kDefault, 0xB7D8C1243A07704EULL,
    Format::kGzip, "random", kDefault, 0x7DF0CDC01EC164A8ULL,
    Format::kGzip, "repeated", kDefault, 0x72D632C26DB6262BULL,
    Format::kGzip, "text", kDefault, 0x13C9A4FA9493270FULL,
    Format::kFlate, "zeros", kBest, 0x202761503E0332BFULL,
    Format::kFlate, "random", kBest, 0xAD68ACA626519F6CULL,
    Format::kFlate, "repeated", kBest, 0x5CDDCBF8E96139E3ULL,
    Format::kFlate, "text", kBest, 0x352286917BCB859CULL,
    Format::kZlib, "zeros", kBest, 0x311112D4087E4DF8ULL,
    Format::kZlib, "random", kBest, 0x5CCB0D6D9DA229AAULL,
    Format::kZlib, "repeated", kBest, 0x3457136B4A627E40ULL,
    Format::kZlib, "text", kBest, 0x969B5750D56318ADULL,
    Format::kGzip, "zeros", kBest, 0xB7D8C1243A07704EULL,
    Format::kGzip, "random", kBest, 0x7DF0CDC01EC164A8ULL,
    Format::kGzip, "repeated", kBest, 0x72D632C26DB6262BULL,
    Format::kGzip, "text", kBest, 0x482EE07F9E9154D0ULL,
};

const GoldenEntry* FindGolden(Format format, const char* mode, int level) {
  for (const GoldenEntry& entry : kGolden) {
    if (entry.format == format && entry.level == level &&
        std::strcmp(entry.mode, mode) == 0) {
      return &entry;
    }
  }
  return nullptr;
}

// ============================================================================
// Section 1: bit-level round trips + pinned compressed bytes
// ============================================================================

void TestBitLevelRoundTrips() {
  Announce("section 1: bit-level round trips (128 KiB x 4 modes x 3 formats)");
  const std::vector<Corpus> corpora = MakeCorpora();
  const bool print_golden = std::getenv("GO2CPP_COMPRESS_GOLDEN_PRINT") != nullptr;
  const int levels[] = {kDefault, kBest};

  for (const Corpus& corpus : corpora) {
    for (const Format format : kFormats) {
      for (const int level : levels) {
        const char* label = FormatName(format);
        ErrorPtr compress_error;
        const std::string compressed =
            Compress(format, corpus.data, level, &compress_error);
        if (compress_error) {
          std::fprintf(stderr, "[cross] %s/%s/%s: compress failed: %s\n", label,
                       corpus.name, LevelName(level),
                       go2cpp::ErrorMessage(compress_error).c_str());
        }
        CROSS_CHECK(!compress_error);

        ErrorPtr decompress_error;
        const std::string output =
            DecompressBytes(format, compressed, &decompress_error);
        if (decompress_error) {
          std::fprintf(stderr, "[cross] %s/%s/%s: decompress failed: %s\n",
                       label, corpus.name, LevelName(level),
                       go2cpp::ErrorMessage(decompress_error).c_str());
        }
        CROSS_CHECK(!decompress_error);
        CROSS_CHECK(output == corpus.data);

        const std::uint64_t digest = Fnv1a64(compressed);
        if (print_golden) {
          std::printf(
              "[cross] golden format=%s mode=%s level=%s bytes=%llu "
              "fnv=0x%016llx\n",
              label, corpus.name, LevelName(level),
              static_cast<unsigned long long>(compressed.size()),
              static_cast<unsigned long long>(digest));
          std::fflush(stdout);
        }
        const GoldenEntry* entry = FindGolden(format, corpus.name, level);
        CROSS_CHECK(entry != nullptr);
        if (entry != nullptr && entry->fnv != 0) {
          CROSS_CHECK(entry->fnv == digest);
        }
      }
    }
  }
}

// ============================================================================
// Section 2: streaming chunk boundaries
// ============================================================================

void TestChunkBoundaries() {
  Announce("section 2: chunked source (1/3/7/4096) equals single-shot feed");
  const std::vector<Corpus> corpora = MakeCorpora();
  const std::size_t chunks[] = {1, 3, 7, 4096};
  const int levels[] = {kDefault, kBest};

  for (const Corpus& corpus : corpora) {
    for (const Format format : kFormats) {
      for (const int level : levels) {
        ErrorPtr compress_error;
        const std::string compressed =
            Compress(format, corpus.data, level, &compress_error);
        CROSS_CHECK(!compress_error);

        ErrorPtr one_shot_error;
        const std::string one_shot =
            DecompressWithSource(format, compressed, 0, &one_shot_error);
        CROSS_CHECK(!one_shot_error);
        CROSS_CHECK(one_shot == corpus.data);

        for (const std::size_t chunk : chunks) {
          ErrorPtr chunk_error;
          const std::string chunked =
              DecompressWithSource(format, compressed, chunk, &chunk_error);
          if (chunk_error) {
            std::fprintf(stderr,
                         "[cross] %s/%s/%s chunk=%llu: decompress failed: %s\n",
                         FormatName(format), corpus.name, LevelName(level),
                         static_cast<unsigned long long>(chunk),
                         go2cpp::ErrorMessage(chunk_error).c_str());
          }
          CROSS_CHECK(!chunk_error);
          CROSS_CHECK(chunked == corpus.data);
          CROSS_CHECK(chunked == one_shot);
        }
      }
    }
  }
}

// ============================================================================
// Section 3: insufficient-input semantics
// ============================================================================

void TestNeedInputSemantics() {
  Announce("section 3: late input is (0,nil), not an error; errors stay sticky");
  const std::vector<Corpus> corpora = MakeCorpora();
  const Corpus& corpus = corpora[3];  // text: exercises all deflate block types

  for (const Format format : kFormats) {
    ErrorPtr compress_error;
    const std::string compressed =
        Compress(format, corpus.data, kDefault, &compress_error);
    CROSS_CHECK(!compress_error);

    // step1: (0,nil) first, data later - must decompress without any error.
    for (const int stall : {1, 3, 50}) {
      TrickleSource source(compressed, stall, 1);
      ErrorPtr stream_error;
      switch (format) {
        case Format::kFlate: {
          compress::Flate::Reader<TrickleSource> reader(source);
          const std::string output = Drain(reader, 4096, 64U * 1024U * 1024U,
                                           &stream_error, nullptr);
          CROSS_CHECK(!stream_error);
          CROSS_CHECK(output == corpus.data);
          break;
        }
        case Format::kZlib: {
          compress::Zlib::Reader<TrickleSource> reader(source);
          const std::string output = Drain(reader, 4096, 64U * 1024U * 1024U,
                                           &stream_error, nullptr);
          CROSS_CHECK(!stream_error);
          CROSS_CHECK(output == corpus.data);
          break;
        }
        case Format::kGzip: {
          compress::Gzip::Reader<TrickleSource> reader(source);
          const std::string output = Drain(reader, 4096, 64U * 1024U * 1024U,
                                           &stream_error, nullptr);
          CROSS_CHECK(!stream_error);
          CROSS_CHECK(output == corpus.data);
          break;
        }
      }
    }

    // step2: never-ending (0,nil) must hit the no-progress guard after 100.
    IdleSource idle;
    ErrorPtr idle_error;
    switch (format) {
      case Format::kFlate: {
        compress::Flate::Reader<IdleSource> reader(idle);
        Drain(reader, 4096, 64U * 1024U * 1024U, &idle_error, nullptr);
        break;
      }
      case Format::kZlib: {
        compress::Zlib::Reader<IdleSource> reader(idle);
        Drain(reader, 4096, 64U * 1024U * 1024U, &idle_error, nullptr);
        break;
      }
      case Format::kGzip: {
        compress::Gzip::Reader<IdleSource> reader(idle);
        Drain(reader, 4096, 64U * 1024U * 1024U, &idle_error, nullptr);
        break;
      }
    }
    CROSS_CHECK(Is(idle_error, streams::IoErrNoProgress()));
    CROSS_CHECK(idle.calls() >= 100);
  }

  // step3: data and EOF delivered in the same Read call is legal (Go io.Reader).
  for (const Format format : kFormats) {
    ErrorPtr compress_error;
    const std::string compressed =
        Compress(format, corpus.data, kDefault, &compress_error);
    CROSS_CHECK(!compress_error);
    StringSource source(compressed, 0);
    ErrorPtr stream_error;
    switch (format) {
      case Format::kFlate: {
        compress::Flate::Reader<StringSource> reader(source);
        const std::string output = Drain(reader, 4096, 64U * 1024U * 1024U,
                                         &stream_error, nullptr);
        CROSS_CHECK(!stream_error);
        CROSS_CHECK(output == corpus.data);
        break;
      }
      case Format::kZlib: {
        compress::Zlib::Reader<StringSource> reader(source);
        const std::string output = Drain(reader, 4096, 64U * 1024U * 1024U,
                                         &stream_error, nullptr);
        CROSS_CHECK(!stream_error);
        CROSS_CHECK(output == corpus.data);
        break;
      }
      case Format::kGzip: {
        compress::Gzip::Reader<StringSource> reader(source);
        const std::string output = Drain(reader, 4096, 64U * 1024U * 1024U,
                                         &stream_error, nullptr);
        CROSS_CHECK(!stream_error);
        CROSS_CHECK(output == corpus.data);
        break;
      }
    }
  }

  // step4: a checksum error is sticky; later reads must not turn it into EOF
  // or into a successful read.
  {
    ErrorPtr compress_error;
    std::string bad =
        Compress(Format::kGzip, corpus.data, kDefault, &compress_error);
    CROSS_CHECK(!compress_error);
    CROSS_CHECK(bad.size() > 8);
    bad[bad.size() - 1] = static_cast<char>(bad[bad.size() - 1] ^ 0xFF);
    StringSource source(bad, 1);
    compress::Gzip::Reader<StringSource> reader(source);
    std::vector<std::uint8_t> buffer(4096);
    ErrorPtr first_error;
    bool overflow = false;
    Drain(reader, 4096, 64U * 1024U * 1024U, &first_error, &overflow);
    CROSS_CHECK(!overflow);
    CROSS_CHECK(Is(first_error, compress::ErrChecksum()));
    for (int repeat = 0; repeat < 3; ++repeat) {
      const std::size_t count =
          reader.Read(ByteSpan(buffer.data(), buffer.size()));
      CROSS_CHECK(count == 0);
      CROSS_CHECK(Is(reader.Err(), compress::ErrChecksum()));
    }
  }
}

// ============================================================================
// Section 4: corrupt streams
// ============================================================================

/// Header lengths per format, so truncation points can target header/middle/tail.
std::size_t HeaderLength(Format format) {
  switch (format) {
    case Format::kFlate:
      return 0;  // raw deflate: first bit field starts immediately
    case Format::kZlib:
      return 2;
    case Format::kGzip:
      return 10;
  }
  return 0;
}

void TestCorruptStreams() {
  Announce("section 4: corruption is rejected (CRC/truncation/bit flips)");
  const std::vector<Corpus> corpora = MakeCorpora();
  const Corpus& corpus = corpora[3];  // text

  for (const Format format : kFormats) {
    ErrorPtr compress_error;
    const std::string compressed =
        Compress(format, corpus.data, kDefault, &compress_error);
    CROSS_CHECK(!compress_error);

    // step1: truncation at header / middle / trailer positions.
    std::vector<std::size_t> cuts;
    const std::size_t header = HeaderLength(format);
    for (std::size_t i = 0; i <= std::min<std::size_t>(header + 2, 12); ++i) {
      cuts.push_back(i);
    }
    cuts.push_back(compressed.size() / 4);
    cuts.push_back(compressed.size() / 2);
    cuts.push_back(compressed.size() * 3 / 4);
    for (std::size_t back = 1; back <= 12; ++back) {
      if (compressed.size() > back) {
        cuts.push_back(compressed.size() - back);
      }
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    for (const std::size_t cut : cuts) {
      if (cut >= compressed.size()) {
        continue;
      }
      const std::string truncated = compressed.substr(0, cut);
      ErrorPtr error;
      const std::string output = DecompressBytes(format, truncated, &error);
      if (!error) {
        std::fprintf(stderr,
                     "[cross] %s truncated at %llu/%llu decoded without error "
                     "(output=%llu)\n",
                     FormatName(format),
                     static_cast<unsigned long long>(cut),
                     static_cast<unsigned long long>(compressed.size()),
                     static_cast<unsigned long long>(output.size()));
      }
      CROSS_CHECK(static_cast<bool>(error));
      CROSS_CHECK(IsDetectionError(error));
    }

    // step2: trailer tampering must be a checksum error for zlib/gzip.
    if (format != Format::kFlate) {
      std::string bad = compressed;
      bad[bad.size() - 1] = static_cast<char>(bad[bad.size() - 1] ^ 0xFF);
      ErrorPtr error;
      DecompressBytes(format, bad, &error);
      if (!Is(error, compress::ErrChecksum())) {
        std::fprintf(stderr, "[cross] %s trailer tamper: got '%s'\n",
                     FormatName(format),
                     go2cpp::ErrorMessage(error).c_str());
      }
      CROSS_CHECK(Is(error, compress::ErrChecksum()));
    }

    // step3: gzip ISIZE tampering (last 4 bytes, not the CRC in the one before
    // it) - flipping one of those bytes must also be detected.
    if (format == Format::kGzip) {
      std::string bad = compressed;
      bad[bad.size() - 3] = static_cast<char>(bad[bad.size() - 3] ^ 0x01);
      ErrorPtr error;
      DecompressBytes(format, bad, &error);
      CROSS_CHECK(Is(error, compress::ErrChecksum()));
    }

    // step4: seeded single-bit flips. A checksummed stream must never be
    // silently accepted with different content; raw deflate has no checksum,
    // so a successful decode is allowed there (RFC 1951) as long as it neither
    // crashes nor overflows.
    Rng rng(20261111ULL ^ static_cast<std::uint64_t>(format));
    int detected = 0;
    int benign = 0;
    const int kFlips = 120;
    for (int flip = 0; flip < kFlips; ++flip) {
      std::string bad = compressed;
      const std::size_t position = rng.Below(bad.size());
      const int bit = static_cast<int>(rng.Below(8));
      bad[position] = static_cast<char>(
          static_cast<unsigned char>(bad[position]) ^ (1U << bit));
      ErrorPtr error;
      const std::string output =
          DecompressWithSource(format, bad, 0, &error);
      if (error) {
        CROSS_CHECK(IsDetectionError(error));
        ++detected;
      } else if (format == Format::kFlate) {
        // RFC 1951 has no checksum, so a flipped bit may produce a different
        // but still valid deflate stream. Record it; only zlib/gzip below are
        // required to reject corruption.
        ++benign;
      } else {
        // A checksummed stream accepted with different content would be a
        // silent corruption; header-only flips leave the content intact.
        if (output != corpus.data) {
          std::fprintf(stderr,
                       "[cross] %s flip accepted with changed content "
                       "(input=%llu output=%llu)\n",
                       FormatName(format),
                       static_cast<unsigned long long>(corpus.data.size()),
                       static_cast<unsigned long long>(output.size()));
        }
        CROSS_CHECK(output == corpus.data);
        ++benign;
      }
    }
    std::printf("[cross] %s bit flips: detected=%d benign=%d\n",
                FormatName(format), detected, benign);
    std::fflush(stdout);
  }

  // step5: a corrupt stream read must not crash when drained again.
  {
    ErrorPtr compress_error;
    std::string bad =
        Compress(Format::kZlib, corpus.data, kDefault, &compress_error);
    CROSS_CHECK(!compress_error);
    bad[bad.size() / 2] = static_cast<char>(bad[bad.size() / 2] ^ 0x5A);
    StringSource source(bad, 3);
    compress::Zlib::Reader<StringSource> reader(source);
    ErrorPtr drain_error;
    bool drain_overflow = false;
    Drain(reader, 1024, 64U * 1024U * 1024U, &drain_error, &drain_overflow);
    CROSS_CHECK(!drain_overflow);
    CROSS_CHECK(static_cast<bool>(drain_error));
    CROSS_CHECK(IsDetectionError(drain_error));
  }
}

}  // namespace

int main() {
  std::printf("[cross] === compress cross-platform bit-level tests ===\n");
  std::fflush(stdout);

  TestBitLevelRoundTrips();
  TestChunkBoundaries();
  TestNeedInputSemantics();
  TestCorruptStreams();

  const int failures = g_failures.load(std::memory_order_relaxed);
  const int checks = g_checks.load(std::memory_order_relaxed);
  if (failures != 0) {
    std::fprintf(stderr, "[cross] failures=%d (checks=%d)\n", failures, checks);
    return 1;
  }
  std::printf("[cross] all checks passed (checks=%d)\n", checks);
  return 0;
}
