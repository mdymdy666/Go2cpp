// Go API A 类别名第一批的编译 + 行为测试。
//
// 覆盖：fmt / strings / bytes / strconv / sort / errors / time / os / io 共 168 个别名，
// 每个别名至少一条调用或取值断言；任何一条失败都会在输出里给出行号。
//
// 运行：./go_api_aliases；期望输出 "checks=168 failures=0"（check 数只增不减）。

#include "go2cpp/go/aliases.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        ++checks;                                                                         \
        if (!(condition)) {                                                               \
            ++failures;                                                                   \
            std::cout << "FAIL line " << __LINE__ << ": " #condition << std::endl;        \
        }                                                                                 \
    } while (false)

bool IsComma(char32_t rune) { return rune == U','; }
char32_t ToUpperRune(char32_t rune) {
    return (rune >= U'a' && rune <= U'z') ? static_cast<char32_t>(rune - 32) : rune;
}
bool IsX(char32_t rune) { return rune == U'x'; }
bool IsC(char32_t rune) { return rune == U'c'; }
bool IsB(char32_t rune) { return rune == U'b'; }

/// 测试 errors.AsType 用的自定义错误类型。
struct AliasCustomError : go2cpp::Error {
    std::string Message() const override { return "alias custom error"; }
};

void TestFmt() {
    go2cpp::bytes::Buffer sink;
    const auto printed = go2cpp::Fprintf(sink, "%d-%s", 42, "x");
    CHECK(printed.first == 4);
    CHECK(!printed.second);
    CHECK(sink.String() == "42-x");

    go2cpp::bytes::Buffer line_sink;
    const auto line = go2cpp::Fprintln(line_sink, "go");
    CHECK(line.first == 3);
    CHECK(line_sink.String() == "go\n");

    go2cpp::bytes::Buffer pair_sink;
    const auto pair = go2cpp::Fprint(pair_sink, "a", 1);
    CHECK(pair.first >= 2);
    CHECK(pair_sink.String().find("a") == 0);

    CHECK(go2cpp::Append(std::string("pre-"), "x") == "pre-x");
    CHECK(go2cpp::Appendf(std::string("n="), "%d", 7) == "n=7");
    CHECK(go2cpp::Appendln(std::string(), "z") == "z\n");
}

void TestStrings() {
    // strings.Builder（type + 9 个方法）
    go2cpp::strings::Builder builder;
    builder.Grow(32);
    builder.WriteString("ab");
    builder.WriteByte('c');
    builder.WriteRune(U'中');
    builder.Write("de", 2);
    CHECK(builder.Len() == 8);
    CHECK(builder.Cap() >= 8);
    CHECK(builder.String() == std::string("abc\xE4\xB8\xAD" "de"));
    go2cpp::strings::Builder resetter;
    resetter.WriteString("x");
    resetter.Reset();
    CHECK(resetter.Len() == 0);

    CHECK(go2cpp::strings::ContainsFunc("abc", IsB));
    CHECK(!go2cpp::strings::ContainsFunc("abc", IsX));
    const auto fields = go2cpp::strings::FieldsFunc("a,bb,ccc", IsComma);
    CHECK(fields.size() == 3);
    CHECK(fields[1] == "bb");
    CHECK(go2cpp::strings::Map(ToUpperRune, "ab") == "AB");
    CHECK(go2cpp::strings::ToTitle("ab") == "AB");
    CHECK(go2cpp::strings::Title("hello world") == "Hello World");
    CHECK(go2cpp::strings::ToValidUTF8(std::string_view("\xFF", 1), "?") == "?");
    CHECK(go2cpp::strings::TrimFunc("xxaxx", IsX) == "a");
    CHECK(go2cpp::strings::TrimLeftFunc("xxax", IsX) == "ax");
    CHECK(go2cpp::strings::TrimRightFunc("axx", IsX) == "a");
    CHECK(go2cpp::strings::IndexFunc("abc", IsC) == 2);
    CHECK(go2cpp::strings::LastIndexFunc("abcb", IsB) == 3);
    CHECK(go2cpp::strings::LastIndexAny("abc", "bc") == 2);
    const auto cut = go2cpp::strings::CutLast("a.b.c", ".");
    CHECK(std::get<0>(cut) == "a.b");
    CHECK(std::get<1>(cut) == "c");
    CHECK(std::get<2>(cut));
}

void TestBytes() {
    go2cpp::bytes::Buffer buffer = go2cpp::bytes::NewBuffer("abc");
    CHECK(buffer.Len() == 3);
    go2cpp::bytes::Buffer text_buffer = go2cpp::bytes::NewBufferString("xyz");
    CHECK(text_buffer.String() == "xyz");

    go2cpp::bytes::Reader reader = go2cpp::bytes::NewReader("abc");
    char raw[8] = {0};
    const auto read = reader.Read(raw, sizeof(raw));
    CHECK(read.count == 3);
    CHECK(std::string(raw, 3) == "abc");

    CHECK(go2cpp::bytes::Clone("abc") == "abc");

    const auto cut = go2cpp::bytes::Cut("a:b", ":");
    CHECK(std::get<0>(cut) == "a");
    CHECK(std::get<1>(cut) == "b");
    CHECK(std::get<2>(cut));
    const auto prefix = go2cpp::bytes::CutPrefix("abc", "ab");
    CHECK(prefix.first == "c");
    CHECK(prefix.second);
    const auto suffix = go2cpp::bytes::CutSuffix("abc", "bc");
    CHECK(suffix.first == "a");
    CHECK(suffix.second);
    const auto cut_last = go2cpp::bytes::CutLast("a.b.c", ".");
    CHECK(std::get<0>(cut_last) == "a.b");
    CHECK(std::get<2>(cut_last));

    const auto runes = go2cpp::bytes::Runes("a\xE4\xB8\xAD");
    CHECK(runes.size() == 2);
    CHECK(runes[1] == U'中');
    CHECK(go2cpp::bytes::ContainsFunc("abc", IsB));
    CHECK(go2cpp::bytes::FieldsFunc("a,bb", IsComma).size() == 2);
    CHECK(go2cpp::bytes::Map(ToUpperRune, "ab") == "AB");
    CHECK(go2cpp::bytes::ToTitle("ab") == "AB");
    CHECK(go2cpp::bytes::Title("hello world") == "Hello World");
    CHECK(go2cpp::bytes::ToValidUTF8(std::string_view("\xFF", 1), "?") == "?");
    CHECK(go2cpp::bytes::TrimFunc("xxaxx", IsX) == "a");
    CHECK(go2cpp::bytes::TrimLeftFunc("xxax", IsX) == "ax");
    CHECK(go2cpp::bytes::TrimRightFunc("axx", IsX) == "a");
    CHECK(go2cpp::bytes::IndexFunc("abc", IsC) == 2);
    CHECK(go2cpp::bytes::LastIndexFunc("abcb", IsB) == 3);
    CHECK(go2cpp::bytes::MinRead == 512);
    CHECK(static_cast<bool>(go2cpp::bytes::ErrTooLarge));
}

void TestStrconv() {
    CHECK(go2cpp::IntSize == 32);
    CHECK(static_cast<bool>(go2cpp::ErrRange));
    CHECK(static_cast<bool>(go2cpp::ErrSyntax));
    CHECK(go2cpp::AppendBool("x", true) == "xtrue");
    CHECK(go2cpp::AppendUint("x", 10, 10) == "x10");
    CHECK(go2cpp::AppendFloat("x", 1.5, 'f', 1, 64) == "x1.5");
    CHECK(go2cpp::AppendQuote("x", "a") == "x\"a\"");
    CHECK(go2cpp::QuoteRune(U'a') == "'a'");
    CHECK(go2cpp::QuoteToASCII(std::string_view("\xE4\xB8\xAD", 3)) == "\"\\u4e2d\"");
    CHECK(go2cpp::QuoteRuneToASCII(U'中') == "'\\u4e2d'");
    CHECK(go2cpp::AppendQuoteRune("x", U'a') == "x'a'");
    CHECK(go2cpp::AppendQuoteRuneToASCII("x", U'中') == "x'\\u4e2d'");
    CHECK(go2cpp::CanBackquote("abc"));
    CHECK(!go2cpp::CanBackquote("a`b"));
    CHECK(!go2cpp::CanBackquote("a\rb"));
}

void TestSort() {
    go2cpp::sort::IntSlice ints{3, 1, 2};
    go2cpp::sort::Interface& view = ints;
    CHECK(view.Len() == 3);
    CHECK(ints.Less(1, 0));
    CHECK(!ints.Less(0, 1));
    ints.Swap(0, 1);
    CHECK(ints.values[0] == 1);
    ints.Sort();
    CHECK(ints.values[0] == 1 && ints.values[2] == 3);
    CHECK(ints.Search(2) == 1);

    go2cpp::sort::Float64Slice doubles{2.0, 1.0};
    CHECK(doubles.Len() == 2);
    CHECK(doubles.Less(1, 0));
    doubles.Swap(0, 1);
    CHECK(doubles.values[0] == 1.0);
    doubles.Sort();
    CHECK(doubles.Search(2.0) == 1);

    go2cpp::sort::StringSlice words{std::string("b"), std::string("a")};
    CHECK(words.Len() == 2);
    CHECK(words.Less(1, 0));
    words.Swap(0, 1);
    CHECK(words.values[0] == "a");
    words.Sort();
    CHECK(words.Search("b") == 1);
}

void TestErrors() {
    go2cpp::ErrorPtr error = std::make_shared<AliasCustomError>();
    auto [typed, found] = go2cpp::go::AsType<AliasCustomError>(error);
    CHECK(found);
    CHECK(typed != nullptr);
    CHECK(typed->Message() == "alias custom error");
    auto [missing, missing_found] = go2cpp::go::AsType<AliasCustomError>(go2cpp::ErrorPtr{});
    CHECK(!missing_found);
    CHECK(missing == nullptr);
    CHECK(static_cast<bool>(go2cpp::go::ErrUnsupported));
}

void TestTime() {
    CHECK(go2cpp::time::January == go2cpp::time::Month{1});
    CHECK(go2cpp::time::February == go2cpp::time::Month{2});
    CHECK(go2cpp::time::March == go2cpp::time::Month{3});
    CHECK(go2cpp::time::April == go2cpp::time::Month{4});
    CHECK(go2cpp::time::May == go2cpp::time::Month{5});
    CHECK(go2cpp::time::June == go2cpp::time::Month{6});
    CHECK(go2cpp::time::July == go2cpp::time::Month{7});
    CHECK(go2cpp::time::August == go2cpp::time::Month{8});
    CHECK(go2cpp::time::September == go2cpp::time::Month{9});
    CHECK(go2cpp::time::October == go2cpp::time::Month{10});
    CHECK(go2cpp::time::November == go2cpp::time::Month{11});
    CHECK(go2cpp::time::December == go2cpp::time::Month{12});
    CHECK(go2cpp::time::January.String() == "January");
    CHECK(go2cpp::time::December.String() == "December");
    CHECK(go2cpp::time::Sunday == go2cpp::time::Weekday{0});
    CHECK(go2cpp::time::Monday == go2cpp::time::Weekday{1});
    CHECK(go2cpp::time::Tuesday == go2cpp::time::Weekday{2});
    CHECK(go2cpp::time::Wednesday == go2cpp::time::Weekday{3});
    CHECK(go2cpp::time::Thursday == go2cpp::time::Weekday{4});
    CHECK(go2cpp::time::Friday == go2cpp::time::Weekday{5});
    CHECK(go2cpp::time::Saturday == go2cpp::time::Weekday{6});
    CHECK(go2cpp::time::Sunday.String() == "Sunday");
    CHECK(go2cpp::time::Saturday.String() == "Saturday");

    CHECK(go2cpp::time::Layout == "01/02 03:04:05PM '06 -0700");
    CHECK(go2cpp::time::ANSIC == "Mon Jan _2 15:04:05 2006");
    CHECK(go2cpp::time::UnixDate == "Mon Jan _2 15:04:05 MST 2006");
    CHECK(go2cpp::time::RubyDate == "Mon Jan 02 15:04:05 -0700 2006");
    CHECK(go2cpp::time::RFC822 == "02 Jan 06 15:04 MST");
    CHECK(go2cpp::time::RFC822Z == "02 Jan 06 15:04 -0700");
    CHECK(go2cpp::time::RFC850 == "Monday, 02-Jan-06 15:04:05 MST");
    CHECK(go2cpp::time::RFC1123 == "Mon, 02 Jan 2006 15:04:05 MST");
    CHECK(go2cpp::time::RFC1123Z == "Mon, 02 Jan 2006 15:04:05 -0700");
    CHECK(go2cpp::time::RFC3339 == "2006-01-02T15:04:05Z07:00");
    CHECK(go2cpp::time::RFC3339Nano == "2006-01-02T15:04:05.999999999Z07:00");
    CHECK(go2cpp::time::Kitchen == "3:04PM");
    CHECK(go2cpp::time::Stamp == "Jan _2 15:04:05");
    CHECK(go2cpp::time::StampMilli == "Jan _2 15:04:05.000");
    CHECK(go2cpp::time::StampMicro == "Jan _2 15:04:05.000000");
    CHECK(go2cpp::time::StampNano == "Jan _2 15:04:05.000000000");
    CHECK(go2cpp::time::DateTime == "2006-01-02 15:04:05");
    CHECK(go2cpp::time::DateOnly == "2006-01-02");
    CHECK(go2cpp::time::TimeOnly == "15:04:05");
}

void TestOs() {
    CHECK(go2cpp::os::ModeDir == (go2cpp::os::FileMode{1} << 31));
    CHECK(go2cpp::os::ModeAppend == (go2cpp::os::FileMode{1} << 30));
    CHECK(go2cpp::os::ModeExclusive == (go2cpp::os::FileMode{1} << 29));
    CHECK(go2cpp::os::ModeTemporary == (go2cpp::os::FileMode{1} << 28));
    CHECK(go2cpp::os::ModeSymlink == (go2cpp::os::FileMode{1} << 27));
    CHECK(go2cpp::os::ModeDevice == (go2cpp::os::FileMode{1} << 26));
    CHECK(go2cpp::os::ModeNamedPipe == (go2cpp::os::FileMode{1} << 25));
    CHECK(go2cpp::os::ModeSocket == (go2cpp::os::FileMode{1} << 24));
    CHECK(go2cpp::os::ModeSetuid == (go2cpp::os::FileMode{1} << 23));
    CHECK(go2cpp::os::ModeSetgid == (go2cpp::os::FileMode{1} << 22));
    CHECK(go2cpp::os::ModeCharDevice == (go2cpp::os::FileMode{1} << 21));
    CHECK(go2cpp::os::ModeSticky == (go2cpp::os::FileMode{1} << 20));
    CHECK(go2cpp::os::ModeIrregular == (go2cpp::os::FileMode{1} << 19));
    CHECK((go2cpp::os::ModeType & go2cpp::os::ModeDir) != 0);
    CHECK(go2cpp::os::ModePerm == 0777);
    CHECK(!std::string_view(go2cpp::os::DevNull).empty());
#if defined(_WIN32)
    CHECK(go2cpp::os::PathSeparator == '\\');
    CHECK(go2cpp::os::PathListSeparator == ';');
#else
    CHECK(go2cpp::os::DevNull == "/dev/null");
    CHECK(go2cpp::os::PathSeparator == '/');
    CHECK(go2cpp::os::PathListSeparator == ':');
#endif
    CHECK(go2cpp::os::IsPathSeparator('/'));
    CHECK(!go2cpp::os::IsPathSeparator('a'));
    CHECK(!go2cpp::os::TempDir().empty());
    CHECK(go2cpp::os::LookupEnv("PATH").second);
    CHECK(!go2cpp::os::LookupEnv("GO2CPP_ALIAS_NOT_SET").second);
    CHECK(go2cpp::os::Expand("$A-${B}", [](std::string_view name) {
              return name == "A" ? std::string("1") : std::string("2");
          }) == "1-2");
#if !defined(_WIN32)
    ::setenv("GO2CPP_ALIAS_X", "7", 1);
    CHECK(go2cpp::os::ExpandEnv("$GO2CPP_ALIAS_X") == "7");
#endif

#if !defined(_WIN32)
    CHECK(go2cpp::os::Getpid() > 0);
    CHECK(go2cpp::os::Getppid() > 0);
    CHECK(go2cpp::os::Getuid() >= 0);
    CHECK(go2cpp::os::Geteuid() >= 0);
    CHECK(go2cpp::os::Getgid() >= 0);
    CHECK(go2cpp::os::Getegid() >= 0);
    CHECK(go2cpp::os::Getpagesize() > 0);
    CHECK(!go2cpp::os::Hostname().second);
    CHECK(!go2cpp::os::Getwd().second);
#endif
}

void TestIo() {
    CHECK(go2cpp::go::io::SeekStart == 0);
    CHECK(go2cpp::go::io::SeekCurrent == 1);
    CHECK(go2cpp::go::io::SeekEnd == 2);
    CHECK(static_cast<bool>(go2cpp::go::io::ErrShortWrite));
    CHECK(static_cast<bool>(go2cpp::go::io::ErrShortBuffer));
    CHECK(static_cast<bool>(go2cpp::go::io::ErrUnexpectedEOF));
    CHECK(static_cast<bool>(go2cpp::go::io::ErrNoProgress));

    go2cpp::streams::StringReader source("hi");
    go2cpp::go::io::NopCloserReader wrapped = go2cpp::go::io::NopCloser(source);
    char buffer[4] = {0};
    const auto read = wrapped.Read(buffer, 2);
    CHECK(read.count == 2);
    CHECK(std::string(buffer, 2) == "hi");
    CHECK(!wrapped.Close());

    go2cpp::bytes::Reader section_source("abcdef");
    // Go `io.NewSectionReader(r, off, n)` 的第三个参数是长度（SectionReader 的 limit）。
    auto section = go2cpp::go::io::NewSectionReader(section_source, 1, 3);
    char section_buffer[8] = {0};
    const auto section_read = section.Read(section_buffer, sizeof(section_buffer));
    CHECK(section_read.count == 3);
    CHECK(std::string(section_buffer, 3) == "bcd");
}

void TestOsClearenv() {
#if !defined(_WIN32)
    go2cpp::os::Clearenv();
    CHECK(std::getenv("PATH") == nullptr);
#endif
}

}  // namespace

int main() {
    TestFmt();
    TestStrings();
    TestBytes();
    TestStrconv();
    TestSort();
    TestErrors();
    TestTime();
    TestOs();
    TestIo();
    TestOsClearenv();
    std::cout << "checks=" << checks << " failures=" << failures << std::endl;
    return failures == 0 ? 0 : 1;
}
