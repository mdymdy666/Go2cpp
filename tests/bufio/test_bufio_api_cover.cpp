/**
 * @file test_bufio_api_cover.cpp
 * @brief bufio public API 覆盖补测（T3 验收，2026-11-18）。
 *
 * 补测目标：`tests/bufio` 现有 4246 行测试中**没有直接调用**的 public 符号。
 * 扫描结果（scripts 口径 + 手工核对 include/go2cpp/bufio 下各 .hpp 的 public 段）：
 *   - `Scanner::Split()`（scanner.hpp:320）getter 从未被读；
 *   - `Result<T>::ValueOr()`（result.hpp:78）与 `Result::operator bool`
 *     （result.hpp:63/121）从未被直接使用（测试都用 ok()）；
 *   - `bufio::ErrNegativeCount()`（errors.hpp:45 / bufio.cpp:76）从未被调用；
 *   - `ByteSpan::subspan()`（byte_span.hpp:132）越界钳制语义未被直接验证；
 *   - `ReadRuneResult::ok()` / `operator bool`（reader.hpp:106/108）未被断言；
 *   - `ByteSpan::begin()/end()/operator[]`（byte_span.hpp:119/121/110）未直接使用。
 *
 * 纯 ASCII，独立 main，风格与 test_bufio.cpp 一致（CHECK 计数）。
 */
#include "go2cpp/bufio/bufio.hpp"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace streams = go2cpp::streams;
using go2cpp::Is;
using go2cpp::bufio::AsBytes;
using go2cpp::bufio::AsStringView;
using go2cpp::bufio::ByteSpan;
using go2cpp::bufio::ErrNegativeCount;
using go2cpp::bufio::Reader;
using go2cpp::bufio::ReadRuneResult;
using go2cpp::bufio::Result;
using go2cpp::bufio::Scanner;
using go2cpp::bufio::SplitResult;
using go2cpp::bufio::ToString;
using go2cpp::bufio::Writer;

namespace {

int g_checks = 0;
int g_failures = 0;

void CheckImpl(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[bufio-api] FAILED %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(condition) CheckImpl((condition), #condition, __FILE__, __LINE__)

/// 内存 Reader：一次交付全部，EOF 后返回 (0, EOF)。
class MemorySource {
public:
    explicit MemorySource(std::string data) : m_data(std::move(data)) {}

    streams::ReadResult Read(char* buffer, std::size_t size) {
        if (m_pos >= m_data.size()) {
            return streams::ReadResult{0, streams::IoEof()};
        }
        const std::size_t count = std::min(size, m_data.size() - m_pos);
        std::memcpy(buffer, m_data.data() + m_pos, count);
        m_pos += count;
        return streams::ReadResult{count, {}};
    }

private:
    std::string m_data;
    std::size_t m_pos{0};
};

/// 内存 Writer：追加到字符串。
class MemorySink {
public:
    streams::WriteResult Write(const char* data, std::size_t size) {
        m_data.append(data, size);
        return streams::WriteResult{size, {}};
    }

    const std::string& data() const { return m_data; }

private:
    std::string m_data;
};

/// Scanner::Split()：默认是 ScanLines，SetSplit 后 getter 必须返回新目标。
void TestScannerSplitGetter() {
    MemorySource source("a\nb\n");
    Scanner<MemorySource> scanner(source);
    CHECK(scanner.Split() != nullptr);  // 默认构造为 ScanLines
    // 默认切分函数能切出行
    CHECK(scanner.Scan());
    CHECK(scanner.Text() == "a");

    // 换成 ScanBytes 后 getter 返回可调用对象，且行为随之改变。
    scanner.SetSplit(go2cpp::bufio::ScanBytes);
    CHECK(scanner.Split() != nullptr);
    CHECK(scanner.Scan());
    CHECK(scanner.Text() == "b");
    CHECK(scanner.Bytes().size() == 1);
    CHECK(scanner.Bytes().data()[0] == 'b');
}

/// Result<T>::ValueOr 与 operator bool（成功 / 带值失败两种形态）。
void TestResultValueOrAndBool() {
    Result<int> good(7);
    CHECK(static_cast<bool>(good));
    CHECK(good.ok());
    CHECK(good.Value() == 7);
    CHECK(good.ValueOr(42) == 7);

    // 带值失败：值保留，错误非空；ValueOr 返回兜底值。
    Result<int> partial(9, streams::IoEof());
    CHECK(!static_cast<bool>(partial));
    CHECK(!partial.ok());
    CHECK(partial.Value() == 9);
    CHECK(partial.ValueOr(42) == 42);
    CHECK(Is(partial.Err(), streams::IoEof()));

    // 纯失败：值默认构造，ValueOr 兜底。
    Result<int> failed(streams::IoEof());
    CHECK(!static_cast<bool>(failed));
    CHECK(failed.Value() == 0);
    CHECK(failed.ValueOr(5) == 5);

    // Result<void> 的 operator bool
    Result<void> ok_void;
    Result<void> bad_void(streams::IoEof());
    CHECK(static_cast<bool>(ok_void));
    CHECK(!static_cast<bool>(bad_void));
    CHECK(bad_void.Err() != nullptr);
}

/// ErrNegativeCount：哨兵身份必须稳定（同一指针每次调用）。
void TestErrorNegativeCountIdentity() {
    const go2cpp::ErrorPtr first = ErrNegativeCount();
    const go2cpp::ErrorPtr second = ErrNegativeCount();
    CHECK(first != nullptr);
    CHECK(first == second);
    CHECK(Is(first, ErrNegativeCount()));
    CHECK(!Is(first, go2cpp::bufio::ErrTooLong()));
    std::string tmp = "x"; CHECK(ToString(AsBytes(tmp)).size() == 1);
}

/// ByteSpan::subspan 的越界钳制 + begin/end + operator[] + AsStringView。
void TestByteSpanSurface() {
    std::string text = "abcdef";
    ByteSpan span = AsBytes(text);
    CHECK(span.size() == 6);
    CHECK(!span.empty());
    CHECK(span[0] == 'a');
    CHECK(span[5] == 'f');

    // begin/end 迭代
    std::string joined;
    for (auto it = span.begin(); it != span.end(); ++it) {
        joined.push_back(static_cast<char>(*it));
    }
    CHECK(joined == "abcdef");
    CHECK(static_cast<std::size_t>(span.end() - span.begin()) == 6);

    // 常规切片
    CHECK(ToString(span.subspan(2, 3)) == "cde");
    CHECK(ToString(span.subspan(4)) == "ef");
    // 越界钳制（文档 byte_span.hpp:132-141 的契约）
    CHECK(span.subspan(6).empty());
    CHECK(span.subspan(100).empty());
    CHECK(ToString(span.subspan(5, 100)) == "f");
    // count 传 0
    CHECK(span.subspan(0, 0).empty());

    // first / AsStringView
    CHECK(ToString(span.first(2)) == "ab");
    CHECK(AsStringView(span).size() == 6);
    CHECK(AsStringView(span).substr(1, 2) == "bc");

    // 空视图语义
    ByteSpan empty;
    CHECK(empty.empty());
    CHECK(empty.data() == nullptr);
    CHECK(empty.subspan(0).empty());
}

/// ReadRuneResult::ok() / operator bool：合法码位、非法字节、EOF 三种。
void TestReadRuneResultFlags() {
    // 合法 "A"
    {
        MemorySource source("A");
        Reader<MemorySource> reader(source);
        const ReadRuneResult result = reader.ReadRune();
        CHECK(result.ok());
        CHECK(static_cast<bool>(result));
        CHECK(result.rune == 'A');
        CHECK(result.size == 1);
        CHECK(result.error == nullptr);
    }
    // 非法 UTF-8 首字节 0xFF：RuneError + size 1，但**不是**错误
    {
        MemorySource source(std::string(1, static_cast<char>(0xFF)));
        Reader<MemorySource> reader(source);
        const ReadRuneResult result = reader.ReadRune();
        CHECK(result.ok());
        CHECK(result.rune == go2cpp::bufio::RuneError);
        CHECK(result.size == 1);
    }
    // 空输入：EOF 错误 + rune=0/size=0
    {
        MemorySource source("");
        Reader<MemorySource> reader(source);
        const ReadRuneResult result = reader.ReadRune();
        CHECK(!result.ok());
        CHECK(!static_cast<bool>(result));
        CHECK(Is(result.error, streams::IoEof()));
        CHECK(result.size == 0);
    }
}

/// Writer 的 (const char*, size_t) 契约重载 + Reader 的 ReadBytes 直接调用。
void TestWriterCharOverloadAndReadBytes() {
    MemorySink sink;
    Writer<MemorySink> writer(sink);
    const streams::WriteResult result = writer.Write("hello", 5);
    CHECK(result.count == 5);
    CHECK(result.error == nullptr);
    CHECK(writer.Buffered() == 5);
    CHECK(writer.Flush().ok());
    CHECK(sink.data() == "hello");

    MemorySource source("x;y;");
    Reader<MemorySource> reader(source);
    const Result<std::string> first = reader.ReadBytes(';');
    CHECK(first.ok());
    CHECK(first.Value() == "x;");
    const Result<std::string> second = reader.ReadBytes(';');
    CHECK(second.ok());
    CHECK(second.Value() == "y;");

    // Scanner::BufferSize 与 MaxTokenSize 的直接调用（补测语义）
    MemorySource scan_source("line\n");
    Scanner<MemorySource> scanner(scan_source);
    CHECK(scanner.BufferSize() == go2cpp::bufio::kDefaultBufferSize);
    CHECK(scanner.MaxTokenSize() == go2cpp::bufio::kMaxScanTokenSize);
    // Buffer(max) 的规范化：max 小于当前缓冲尺寸时提升到缓冲尺寸（scanner.hpp:309-311）
    scanner.Buffer(32);
    CHECK(scanner.MaxTokenSize() == go2cpp::bufio::kDefaultBufferSize);
    // 构造时就给小缓冲，则 Buffer(64) 生效为 64
    MemorySource small_source("ok\n");
    go2cpp::bufio::Scanner<MemorySource> small(small_source, 16);
    CHECK(small.BufferSize() == 16);
    small.Buffer(64);
    CHECK(small.MaxTokenSize() == 64);
    CHECK(small.Scan());
    CHECK(small.Text() == "ok");
    CHECK(scanner.Scan());
    CHECK(scanner.Text() == "line");
}

}  // namespace

int main() {
    std::printf("[bufio-api] ===== public API cover 补测开始 =====\n");
    TestScannerSplitGetter();
    TestResultValueOrAndBool();
    TestErrorNegativeCountIdentity();
    TestByteSpanSurface();
    TestReadRuneResultFlags();
    TestWriterCharOverloadAndReadBytes();
    std::printf("[bufio-api] ===== checks=%d failures=%d =====\n", g_checks, g_failures);
    if (g_failures != 0) {
        std::fprintf(stderr, "[bufio-api] FAILED: %d\n", g_failures);
        return 1;
    }
    std::printf("[bufio-api] all checks passed\n");
    return 0;
}
