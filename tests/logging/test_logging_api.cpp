/**
 * @file tests/logging/test_logging_api.cpp
 * @brief Public API coverage test for include/go2cpp/logging (log/rotate/redact).
 *
 * ## Purpose
 * The task requires 100% of the public surface of `go2cpp/logging headers` to be
 * exercised by a direct call from `tests/logging`. Existing tests cover the
 * behavioral paths (buffer/rotate/A2) but several small public entry points are
 * only reached indirectly. This file calls every one of them directly so the
 * coverage matrix in docs/reports/t3/module/logging.md has a real evidence line.
 *
 * ## Coverage groups
 * 1. LogFilter base pointer + MinimumLevelFilter (constructor, Accept, level);
 * 2. LogFormatter::Item defaults (FormatTo / FormatToRaw), registry queries;
 * 3. PatternFormatter (constructor, FormatTo, pattern, HasError);
 * 4. FileSink / RotatingFileSink (constructor, path, Write, Flush, Reopen);
 * 5. CallbackSink constructor, MemorySink diagnostics;
 * 6. LogItemWorker (constructor, Submit, SetFilter, SetMinimumLevel,
 *    SetFormatter, SetSink, Sink, Flush, reentrancy counters);
 * 7. Logger (constructor, ShouldLog, worker add/remove/clear, propagate, Log);
 * 8. LoggerManager (Instance, Get, Root, Configure, ConfigureLogger, Remove,
 *    List, Flush);
 * 9. LogStreamBuf / LogStream / LogLine (append, push, all built-in operators);
 * 10. rotate_detail::FileWriter and RotatingLogFile diagnostics;
 * 11. RotatingLogSink adaptor (constructor, Write, WriteRaw, Reopen, Flush);
 * 12. Redactable / RedactedField accessors.
 *
 * ## Run
 * ```sh
 * cmake --build .build-t3-logging --target go2cpp_log_api_test -j8
 * ctest --test-dir .build-t3-logging -R go2cpp_log_api_test --output-on-failure
 * ```
 *
 * Exit code: 0 all checks pass, 1 any CHECK failed.
 */
#include "go2cpp/logging/log.hpp"
#include "go2cpp/logging/redact.hpp"
#include "go2cpp/logging/rotate.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

/** @brief Record one failed check; never throws so the test always finishes. */
void Check(bool ok, const char* expr, int line, const char* file) {
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__, __FILE__)

namespace fs = std::filesystem;

/**
 * @brief Read a whole file as text; returns empty string on open failure.
 * @details 统一把 CRLF 归一成 LF：MinGW/UCRT 下 FileSink 以文本模式打开文件，
 *          写入的 '\n' 落盘为 "\r\n"（Linux 只写 "\n"）。断言比较的是日志内容，
 *          不是平台行尾，所以在读取侧归一，避免同一份输出在两个平台得到不同
 *          字符串。TestSamePathAtomicWrites 的逐行完整性检查同样依赖这一点
 *          （否则每行尾部多一个 '\r'，"-END" 匹配失败）。
 */
std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return std::string();
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    std::string normalized;
    normalized.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
            continue;
        }
        normalized.push_back(text[i]);
    }
    return normalized;
}

/**
 * @brief Derived Item that only overrides the ostream entry.
 * @details Proves the default `Item::FormatTo` falls back to `Format` and the
 *          default `Item::FormatToRaw` reports "unsupported" (false).
 */
class OstreamOnlyItem final : public go2cpp::log::LogFormatter::Item {
public:
    void Format(std::ostream& stream, const go2cpp::log::LogRecord&) const override {
        stream << "OSTREAM";
    }
};

/** @brief Derived Item that overrides the zero-stream entry only. */
class RawOnlyItem final : public go2cpp::log::LogFormatter::Item {
public:
    bool FormatToRaw(char* dst, std::size_t capacity, std::size_t* written,
                     const go2cpp::log::LogRecord&) const override {
        if (capacity < 3) return false;
        dst[0] = 'R';
        dst[1] = 'A';
        dst[2] = 'W';
        *written = 3;
        return true;
    }
    void Format(std::ostream& stream, const go2cpp::log::LogRecord&) const override {
        stream << "RAW";
    }
};

/** @brief Callback sink used to exercise the reentrancy counter. */
std::shared_ptr<go2cpp::log::MemorySink> MakeMemorySink() {
    return std::make_shared<go2cpp::log::MemorySink>();
}

// ---------------------------------------------------------------------------
// 1. Filter / formatter
// ---------------------------------------------------------------------------
void TestFilterAndFormatter() {
    using namespace go2cpp::log;
    MinimumLevelFilter filter(Level::Info);
    LogFilter* base = &filter;
    LogRecord record;
    record.level = Level::Info;
    CHECK(base->Accept(record));
    record.level = Level::Trace;
    CHECK(!base->Accept(record));
    CHECK(filter.level() == Level::Info);
    filter.SetLevel(Level::Warn);
    CHECK(filter.level() == Level::Warn);

    // Item defaults: FormatTo -> Format, FormatToRaw unsupported.
    OstreamOnlyItem ostream_item;
    std::string out;
    ostream_item.FormatTo(out, record);
    CHECK(out == "OSTREAM");
    char raw_buffer[8] = {0};
    std::size_t written = 0;
    CHECK(!ostream_item.FormatToRaw(raw_buffer, sizeof(raw_buffer), &written, record));

    RawOnlyItem raw_item;
    std::size_t raw_written = 0;
    CHECK(raw_item.FormatToRaw(raw_buffer, sizeof(raw_buffer), &raw_written, record));
    CHECK(raw_written == 3);
    CHECK(std::string(raw_buffer, 3) == "RAW");

    // Registry snapshot (built-ins are installed on first PatternFormatter).
    PatternFormatter pattern_formatter("{message}");
    const std::vector<std::string> formats = LogFormatter::Formats();
    CHECK(!formats.empty());
    CHECK(std::find(formats.begin(), formats.end(), "message") != formats.end());

    std::string formatted;
    record.message = "payload";
    pattern_formatter.FormatTo(formatted, record);
    CHECK(formatted == "payload");
    CHECK(pattern_formatter.pattern() == "{message}");
    CHECK(!pattern_formatter.HasError());
    CHECK(pattern_formatter.Format(record) == "payload");
}

// ---------------------------------------------------------------------------
// 2. File sinks
// ---------------------------------------------------------------------------
void TestFileSinks(const fs::path& dir) {
    using namespace go2cpp::log;
    LogRecord record;
    record.level = Level::Info;

    const std::string plain = (dir / "file.log").string();
    FileSink sink(plain);
    CHECK(sink.path() == plain);
    sink.Write(record, "one\n");
    sink.Flush();
    CHECK(sink.Reopen());
    sink.Write(record, "two\n");
    sink.Flush();
    CHECK(ReadAll(plain) == "one\ntwo\n");

    const std::string rolling = (dir / "rolling.log").string();
    RotatingFileSink rotating(rolling, 8, 2);
    for (int i = 0; i < 5; ++i) rotating.Write(record, "0123456789\n");
    CHECK(fs::exists(rolling));
    CHECK(fs::exists(rolling + ".1"));
}

// ---------------------------------------------------------------------------
// 3. Worker
// ---------------------------------------------------------------------------
void TestWorker() {
    using namespace go2cpp::log;
    auto memory = MakeMemorySink();
    auto filter = std::make_shared<MinimumLevelFilter>(Level::Info);
    auto formatter = std::make_shared<PatternFormatter>("{message}");
    LogItemWorker worker(filter, formatter, memory);

    LogRecord record;
    record.level = Level::Info;
    record.message = "first";
    CHECK(worker.Submit(record));
    CHECK(memory->Snapshot().size() == 1);
    CHECK(worker.Sink() == memory);

    worker.SetFilter(std::make_shared<MinimumLevelFilter>(Level::Error));
    record.level = Level::Info;
    CHECK(!worker.Submit(record));
    record.level = Level::Error;
    CHECK(worker.Submit(record));
    CHECK(memory->Snapshot().size() == 2);

    worker.SetMinimumLevel(Level::Trace);
    record.level = Level::Trace;
    CHECK(worker.Submit(record));

    worker.SetFormatter(std::make_shared<PatternFormatter>("[{message}]"));
    record.level = Level::Warn;
    record.message = "second";
    CHECK(worker.Submit(record));
    CHECK(memory->Snapshot().back() == "[second]");

    auto other = MakeMemorySink();
    worker.SetSink(other);
    CHECK(worker.Sink() == other);
    CHECK(worker.Submit(record));
    CHECK(other->Snapshot().size() == 1);
    worker.Flush();
    CHECK(other->Snapshot().size() == 1);

    LogItemWorker::ResetReentrantDropCount();
    CHECK(LogItemWorker::ReentrantDropCount() == 0);

    // CallbackSink: constructor + Write forward the text to the callback.
    int callback_calls = 0;
    std::string callback_text;
    CallbackSink callback([&callback_calls, &callback_text](
                              const LogRecord&, std::string_view text) {
        ++callback_calls;
        callback_text.assign(text.data(), text.size());
    });
    LogRecord callback_record;
    callback.Write(callback_record, "callback");
    CHECK(callback_calls == 1);
    CHECK(callback_text == "callback");

    // Default (null) components must be rejected without formatting.
    LogItemWorker empty(nullptr, nullptr, nullptr);
    CHECK(!empty.Submit(record));
    CHECK(empty.Sink() == nullptr);
    empty.Flush();
}

// ---------------------------------------------------------------------------
// 4. Logger
// ---------------------------------------------------------------------------
void TestLogger() {
    using namespace go2cpp::log;
    auto logger = std::make_shared<Logger>("direct");
    CHECK(logger->name() == "direct");
    logger->SetLevel(Level::Trace);
    CHECK(logger->level() == Level::Trace);
    CHECK(logger->ShouldLog(Level::Trace));
    CHECK(logger->ShouldLog(Level::Error));
    logger->SetLevel(Level::Warn);
    CHECK(!logger->ShouldLog(Level::Info));

    auto memory = MakeMemorySink();
    auto worker = std::make_shared<LogItemWorker>(
        std::make_shared<MinimumLevelFilter>(Level::Trace),
        std::make_shared<PatternFormatter>("{message}"), memory);
    logger->AddDefaultWorker(worker);
    logger->AddWorker(worker);
    logger->SetLevel(Level::Trace);
    LogRecord record;
    record.level = Level::Info;
    record.message = "hello";
    logger->Log(record);
    // The same worker is present twice (default + custom); both writes land.
    CHECK(memory->Snapshot().size() == 2);
    logger->Flush();

    logger->RemoveWorker(worker);
    memory->Clear();
    logger->Log(record);
    CHECK(memory->Snapshot().size() == 1);

    logger->ClearWorkers();
    memory->Clear();
    logger->Log(record);
    CHECK(memory->Snapshot().empty());

    logger->ConfigureDefaults({worker});
    logger->SetPropagate(false);
    CHECK(!logger->propagate());
    logger->SetPropagate(true);
    CHECK(logger->propagate());
    logger->SetPropagate(false);
    logger->Log(record);
    CHECK(memory->Snapshot().size() == 1);
    logger->SetParent(nullptr);
}

// ---------------------------------------------------------------------------
// 5. LoggerManager
// ---------------------------------------------------------------------------
void TestManager(const fs::path& dir) {
    using namespace go2cpp::log;
    LoggerManager& manager = LoggerManager::Instance();
    manager.Configure(Level::Debug, false, dir.string(), "manager.log", "{message}");

    Logger::ptr root = manager.Root();
    CHECK(root != nullptr);
    CHECK(root->name() == "root");

    Logger::ptr first = manager.Get("matrix.alpha");
    CHECK(first != nullptr);
    CHECK(manager.Get("matrix.alpha") == first);
    CHECK(first->level() == Level::Debug);
    CHECK(first->ShouldLog(Level::Info));
    CHECK(!first->ShouldLog(Level::Trace));

    manager.ConfigureLogger("matrix.beta", Level::Error, false);
    Logger::ptr beta = manager.Get("matrix.beta");
    CHECK(beta->level() == Level::Error);
    CHECK(!beta->ShouldLog(Level::Warn));
    CHECK(!beta->propagate());

    bool seen_alpha = false;
    bool seen_beta = false;
    for (const auto& logger : manager.List()) {
        if (logger && logger->name() == "matrix.alpha") seen_alpha = true;
        if (logger && logger->name() == "matrix.beta") seen_beta = true;
    }
    CHECK(seen_alpha);
    CHECK(seen_beta);

    manager.Remove("matrix.beta");
    bool still_beta = false;
    for (const auto& logger : manager.List()) {
        if (logger && logger->name() == "matrix.beta") still_beta = true;
    }
    CHECK(!still_beta);

    manager.Remove("root");
    CHECK(manager.Root()->name() == "root");
    manager.Flush();

    // Switch the global default back to quiet so the remaining tests are silent.
    manager.Configure(Level::Warn, false, dir.string(), "manager.log", "{message}");
}

// ---------------------------------------------------------------------------
// 6. LogStreamBuf / LogStream / LogLine
// ---------------------------------------------------------------------------
void TestStreamAndLine(const fs::path& dir) {
    using namespace go2cpp::log;

    char inline_buffer[8] = {0};
    LogStreamBuf buffer(inline_buffer, sizeof(inline_buffer));
    CHECK(buffer.size() == 0);
    buffer.Append("ab", 2);
    buffer.Push('c');
    CHECK(buffer.size() == 3);
    CHECK(std::string(buffer.data(), buffer.size()) == "abc");
    buffer.Append("0123456789", 10);  // forces the grow path
    CHECK(std::string(buffer.data(), buffer.size()) == "abc0123456789");

    char stream_buffer[16] = {0};
    LogStreamBuf stream_storage(stream_buffer, sizeof(stream_buffer));
    LogStream stream(&stream_storage);
    stream << 'A' << true << false << 42 << -7
           << static_cast<unsigned long long>(9) << std::hex << 255
           << std::dec << 10 << std::endl;
    CHECK(std::string(stream_storage.data(), stream_storage.size()) ==
          "A1042-79ff10\n");

    char text_buffer[16] = {0};
    LogStreamBuf text_storage(text_buffer, sizeof(text_buffer));
    LogStream text_stream(&text_storage);
    const char* c_string = "XY";
    const std::string std_string("z");
    const std::string_view view("w");
    text_stream << c_string << std_string << view << static_cast<signed char>('S')
                << static_cast<unsigned char>('U') << 1.5f;
    CHECK(std::string(text_storage.data(), text_storage.size()) == "XYzwSU1.5");

    // LogLine: construct, stream, submit on destruction.
    LoggerManager& manager = LoggerManager::Instance();
    Logger::ptr logger = manager.Get("matrix.line");
    auto memory = MakeMemorySink();
    logger->ClearWorkers();
    logger->SetLevel(Level::Trace);
    logger->SetPropagate(false);
    logger->AddWorker(std::make_shared<LogItemWorker>(
        std::make_shared<MinimumLevelFilter>(Level::Trace),
        std::make_shared<PatternFormatter>("{message}"), memory));
    {
        LogLine line(logger, Level::Info, __FILE__, __LINE__, __func__);
        line.stream() << "line " << 42;
    }
    CHECK(memory->Snapshot().size() == 1);
    CHECK(memory->Snapshot()[0] == "line 42");

    // Filtered line: stream is usable but nothing is submitted.
    logger->SetLevel(Level::Warn);
    {
        LogLine line(logger, Level::Info, __FILE__, __LINE__, __func__);
        line.stream() << "ignored";
    }
    CHECK(memory->Snapshot().size() == 1);
    logger->RemoveWorker(nullptr);
    logger->ClearWorkers();
    (void)dir;
}

// ---------------------------------------------------------------------------
// 7. Rotating file / sink / detail writer
// ---------------------------------------------------------------------------
void TestRotating(const fs::path& dir) {
    using namespace go2cpp::log;

    RotationOptions options;
    options.max_bytes = 64;
    options.max_files = 2;
    options.compress = false;
    options.fsync_on_rotate = false;
    options.write_buffer_bytes = 1;

    const std::string path = (dir / "rotate.log").string();
    RotatingLogFile file(path, options);
    CHECK(file.path() == path);
    CHECK(file.options().max_bytes == 64);
    CHECK(!file.closed());
    CHECK(file.last_error().empty());
    CHECK(file.Write("hello\n") == 6);
    CHECK(file.pending_bytes() == 0);
    CHECK(file.Sync());
    CHECK(file.current_file_bytes() == 6);
    CHECK(file.accepted_bytes() == 6);
    CHECK(file.compressed_files() == 0);
    CHECK(file.dropped_bytes() == 0);
    CHECK(file.flush_errors() == 0);
    CHECK(file.RotateNow());
    CHECK(file.rotations() >= 1);
    file.Close();
    CHECK(file.closed());
    CHECK(file.Write("x") == 0);
    CHECK(file.unflushed_bytes() == 0);

    RotationOptions sink_options;
    sink_options.compress = false;
    sink_options.fsync_on_rotate = false;
    sink_options.write_buffer_bytes = 1;
    RotatingLogSink sink((dir / "sink.log").string(), sink_options);
    LogRecord record;
    sink.Write(record, "line\n");
    CHECK(sink.file().accepted_bytes() == 5);
    CHECK(sink.Reopen());
    CHECK(sink.WriteRaw("raw\n"));
    sink.Flush();
    CHECK(sink.sink_errors() == 0);

    const std::string binary = (dir / "writer.bin").string();
    std::FILE* raw = std::fopen(binary.c_str(), "wb");
    CHECK(raw != nullptr);
    if (raw != nullptr) {
        rotate_detail::FileWriter writer(raw);
        const auto result = writer.Write("abc", 3);
        CHECK(result.ok());
        CHECK(result.count == 3);
        std::fclose(raw);
    }
    CHECK(ReadAll(binary) == "abc");
}

// ---------------------------------------------------------------------------
// 8. Redact
// ---------------------------------------------------------------------------
void TestRedact() {
    using namespace go2cpp::log;
    Redactable empty;
    CHECK(empty.empty());
    CHECK(empty.secret().empty());
    CHECK(empty.kind() == Redactable::Kind::kKey);
    // D-06 fixed: the default constructor now uses the documented placeholder.
    CHECK(empty.redacted() == "key_id=empty");

    Redactable token(std::string("abc"), Redactable::Kind::kToken);
    CHECK(!token.empty());
    CHECK(token.secret() == "abc");
    CHECK(token.kind() == Redactable::Kind::kToken);
    CHECK(token.redacted() == "tok_***");

    RedactedField field(std::string("api_key"), Redact("secret"));
    CHECK(field.field() == "api_key");
    CHECK(field.value().kind() == Redactable::Kind::kKey);
    CHECK(field.ToString().rfind("api_key=key_id=", 0) == 0);
    CHECK(field.ToString().size() == std::string("api_key=key_id=").size() + 8);

    RedactedField copied(std::string("f"), empty);
    CHECK(copied.value().redacted() == "key_id=empty");
}

}  // namespace

// ---------------------------------------------------------------------------
// P1 regression tests (D-02 / D-03 / D-04)
// ---------------------------------------------------------------------------

/** @brief Count open descriptors via /proc/self/fd; -1 when unavailable. */
int CountOpenFds() {
#if defined(__linux__)
    std::error_code error;
    int count = 0;
    for (fs::directory_iterator it("/proc/self/fd", error), end;
         !error && it != end; it.increment(error)) {
        ++count;
    }
    return error ? -1 : count;
#else
    return -1;
#endif
}

/**
 * @brief D-02: two FileSink instances on one path must not interleave records.
 *
 * Each record is a single 4 KiB line. Without the shared per-path write lock
 * and one write(2) per record, a reader observes a partial line spliced into
 * another thread's record. Mutation (split one record into two writes and drop
 * the path lock) turns the completeness check red.
 */
void TestSamePathAtomicWrites(const fs::path& dir) {
    using namespace go2cpp::log;
    const fs::path path = dir / "same-path.log";
    std::error_code ignored;
    fs::remove(path, ignored);
    FileSink first(path.string());
    FileSink second(path.string());

    constexpr int kThreads = 4;
    constexpr int kRecordsPerThread = 40;
    constexpr std::size_t kPayload = 4096;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            FileSink& sink = (t % 2 == 0) ? first : second;
            LogRecord record;
            record.level = Level::Info;
            for (int i = 0; i < kRecordsPerThread; ++i) {
                std::string line = "T" + std::to_string(t) + "-" +
                                   std::to_string(i) + "-";
                line.append(kPayload, 'x');
                line += "-END\n";
                sink.Write(record, line);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    first.Flush();
    second.Flush();

    std::string content = ReadAll(path);
    // Windows 文本模式把写入的 "\n" 落盘为 "\r\n"（与 7c66537 的 ReadAll 归一
    // 同源）：按行解析前统一去掉 '\r'，否则 "-END" 比较拿到 "\r-EN" 恒失败。
    {
        std::string normalized;
        normalized.reserve(content.size());
        for (const char ch : content) {
            if (ch != '\r') {
                normalized.push_back(ch);
            }
        }
        content.swap(normalized);
    }
    std::size_t lines = 0;
    std::size_t offset = 0;
    bool complete = true;
    while (offset < content.size()) {
        const std::size_t newline = content.find('\n', offset);
        if (newline == std::string::npos) {
            complete = false;
            break;
        }
        const std::string line = content.substr(offset, newline - offset);
        if (line.size() < kPayload + 7 ||
            line.compare(line.size() - 4, 4, "-END") != 0) {
            complete = false;
        }
        ++lines;
        offset = newline + 1;
    }
    CHECK(complete);
    CHECK(lines == static_cast<std::size_t>(kThreads * kRecordsPerThread));
}

/**
 * @brief D-03: a failed post-rotation reopen must not lose logs forever.
 *
 * The log path is replaced by a directory so rotation's recreate step fails;
 * after the obstacle is removed, the next Write must reopen and land the line.
 * Mutation (drop the Write-entry reopen, i.e. the old behavior) turns the
 * final content check red: write_errors() stays zero and the line is dropped.
 */
void TestRotationReopenRecovery(const fs::path& dir) {
    using namespace go2cpp::log;
    const fs::path path = dir / "recover.log";
    std::error_code ignored;
    fs::remove_all(path, ignored);
    RotatingFileSink sink(path.string(), 200, 3);
    LogRecord record;
    record.level = Level::Info;
    sink.Write(record, std::string(150, 'a'));

    // Replace the current log with a directory and block the archive chain
    // with non-empty directories: rename(current -> .1) then fails, so the
    // rotation path cannot move the obstacle away and must report an error.
    fs::remove(path, ignored);
    fs::create_directories(path, ignored);
    if (!fs::is_directory(path)) {
        // Windows: sink 仍持有该文件句柄（无 FILE_SHARE_DELETE），unlink 失败，
        // 无法用目录替换文件来构造「rotation 重组失败」场景；POSIX 的
        // unlink-on-open 语义让本场景成立。这是平台文件锁语义差异，跳过而不是
        // 放宽断言（理由记录在 docs/reports/t3/mingw-common-failures.md #9）。
        std::printf("[logging] rotation-reopen: 平台不支持替换打开中的文件，跳过\n");
        return;
    }
    for (const char* slot : {".2", ".3"}) {
        const std::string archive = path.string() + slot;
        fs::create_directories(archive, ignored);
        std::ofstream block(archive + "/block", std::ios::binary);
        block << "x";
    }
    sink.Write(record, std::string(100, 'b'));  // rotation fails, reopen fails
    CHECK(sink.write_errors() > 0);
    CHECK(!sink.last_error().empty());

    fs::remove_all(path, ignored);
    for (const char* slot : {".1", ".2", ".3"}) {
        fs::remove_all(path.string() + slot, ignored);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    sink.Write(record, std::string(10, 'c'));
    sink.Flush();
    const std::string content = ReadAll(path);
    CHECK(content.find(std::string(10, 'c')) != std::string::npos);
}

/**
 * @brief D-06: default-constructed Redactable uses the documented placeholder.
 *        Mutation: `Redactable() = default;` -> empty redacted string -> red.
 */
void TestRedactableDefault() {
    using namespace go2cpp::log;
    const Redactable empty;
    CHECK(empty.empty());
    CHECK(empty.kind() == Redactable::Kind::kKey);
    CHECK(empty.redacted() == "key_id=empty");
    std::ostringstream out;
    out << empty;
    CHECK(out.str() == "key_id=empty");
    const Redactable token("", Redactable::Kind::kToken);
    CHECK(token.redacted() == "tok_empty");
}

/**
 * @brief D-14: Level::Off never passes a filter, even at minimum Trace.
 *        Mutation: drop the `!= Level::Off` term -> red.
 */
void TestOffLevelFiltering() {
    using namespace go2cpp::log;
    Logger logger("off-filter");
    logger.SetLevel(Level::Trace);
    CHECK(!logger.ShouldLog(Level::Off));
    CHECK(logger.ShouldLog(Level::Trace));
    MinimumLevelFilter filter(Level::Trace);
    LogRecord record;
    record.level = Level::Off;
    CHECK(!filter.Accept(record));
    record.level = Level::Trace;
    CHECK(filter.Accept(record));
}

/**
 * @brief D-07: bypass/immediate paths append the same trailing newline as
 *        the buffered path. Mutation: write `formatted` raw -> red.
 */
void TestBufferedSinkNewlineNormalization() {
    using namespace go2cpp::log;
    auto memory = std::make_shared<MemorySink>();
    BufferedSink::Config config;
    config.policy = BufferedSink::FlushPolicy::kBySize;
    config.bypass_threshold = 4;
    BufferedSink bypass(memory, config);
    LogRecord record;
    record.level = Level::Info;
    bypass.Write(record, "BIG!");
    auto lines = memory->Snapshot();
    CHECK(lines.size() == 1);
    CHECK(!lines.empty() && lines.back() == "BIG!\n");

    memory->Clear();
    BufferedSink::Config immediate_config;
    immediate_config.policy = BufferedSink::FlushPolicy::kImmediate;
    BufferedSink immediate(memory, immediate_config);
    immediate.Write(record, "NOW");
    lines = memory->Snapshot();
    CHECK(lines.size() == 1);
    CHECK(!lines.empty() && lines.back() == "NOW\n");
}

/**
 * @brief D-04: repeated Configure on the same path must not leak descriptors.
 *
 * Each Configure used to build a fresh FileSink per logger (new open(2)). The
 * manager now reuses one FileSink per normalized path, so 40 reloads must not
 * grow the /proc/self/fd count. Mutation (revert to per-call FileSink) is red.
 */
void TestConfigureFdReuse(const fs::path& dir) {
    using namespace go2cpp::log;
    if (CountOpenFds() < 0) {
        std::printf("skip fd leak count (no /proc/self/fd)\n");
        return;
    }
    LoggerManager& manager = LoggerManager::Instance();
    manager.Get("fd-logger-a");
    manager.Get("fd-logger-b");
    manager.Configure(Level::Info, false, dir.string(), "hot.log");
    const int baseline = CountOpenFds();
    for (int i = 0; i < 40; ++i) {
        manager.Configure(Level::Info, false, dir.string(), "hot.log");
    }
    const int after = CountOpenFds();
    CHECK(after - baseline <= 2);
}

int main() {
    const fs::path dir = fs::temp_directory_path() / "go2cpp_log_api_test";
    std::error_code error;
    fs::remove_all(dir, error);
    fs::create_directories(dir, error);
    if (error) {
        std::fprintf(stderr, "FAIL cannot create temp dir: %s\n",
                     error.message().c_str());
        return 1;
    }

    TestFilterAndFormatter();
    TestFileSinks(dir);
    TestSamePathAtomicWrites(dir);
    TestRotationReopenRecovery(dir);
    TestWorker();
    TestLogger();
    TestManager(dir);
    TestStreamAndLine(dir);
    TestRotating(dir);
    TestRedact();
    TestRedactableDefault();
    TestOffLevelFiltering();
    TestBufferedSinkNewlineNormalization();
    TestConfigureFdReuse(dir);

    fs::remove_all(dir, error);
    if (g_failures != 0) {
        std::fprintf(stderr, "logging api: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("logging api: all checks passed\n");
    return 0;
}
