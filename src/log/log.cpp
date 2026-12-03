// 并发豁免（C 类，见 docs/reports/concurrency-full-audit-2026-12-03.md §C）：
// 依赖方向豁免：concurrency 反向依赖 log，改则循环依赖无法编译。
#include "go2cpp/log/log.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace go2cpp::clog {
namespace {

/// 运行期最低级别；冷路径写、热路径读。
std::atomic<Level> g_min_level{Level::Trace};

/// 默认 Sink 的裸指针（热路径原子读，无锁）。
std::atomic<Sink*> g_default_raw{nullptr};
/// 保护默认 Sink 的初始化/替换，并持有所有版本保活（不释放，避免悬垂）。
std::mutex g_default_mutex;
std::vector<Sink::ptr> g_default_held;

/// 线程局部格式化缓冲；首次 1024 B，超长按需扩容后复用。
thread_local std::vector<char> t_buffer(1024);

}  // namespace

const char* ToString(Level level) noexcept {
    switch (level) {
        case Level::Trace: return "TRACE";
        case Level::Debug: return "DEBUG";
        case Level::Info: return "INFO";
        case Level::Notice: return "NOTICE";
        case Level::Warn: return "WARN";
        case Level::Error: return "ERROR";
        case Level::Crit: return "CRIT";
        case Level::Alert: return "ALERT";
        case Level::Critical: return "CRITICAL";
        case Level::Off: return "OFF";
    }
    return "UNKNOWN";
}

void SetMinLevel(Level level) noexcept { g_min_level.store(level, std::memory_order_release); }

Level MinLevel() noexcept { return g_min_level.load(std::memory_order_acquire); }

bool ShouldLog(Level level) noexcept {
    if (!IsLoggable(level)) {
        return false;
    }
    return static_cast<unsigned>(level) >= static_cast<unsigned>(MinLevel());
}

void Log(Level level, const char* file, int line, const char* func, const char* fmt, ...) {
    if (!ShouldLog(level)) {
        return;
    }
    if (fmt == nullptr) {
        fmt = "";
    }

    va_list args;
    va_start(args, fmt);
    int needed = std::vsnprintf(t_buffer.data(), t_buffer.size(), fmt, args);
    va_end(args);

    if (needed < 0) {
        // 格式化失败（非法格式/编码）时也发一条空正文，保证级别/位置可观测。
        Record record;
        record.level = level;
        record.time = std::chrono::system_clock::now();
        record.file = file;
        record.line = line;
        record.func = func;
        Dispatch(record);
        return;
    }

    if (static_cast<std::size_t>(needed) >= t_buffer.size()) {
        t_buffer.resize(static_cast<std::size_t>(needed) + 1);
        va_start(args, fmt);
        std::vsnprintf(t_buffer.data(), t_buffer.size(), fmt, args);
        va_end(args);
    }

    Record record;
    record.level = level;
    record.time = std::chrono::system_clock::now();
    record.file = file;
    record.line = line;
    record.func = func;
    record.message = std::string_view(t_buffer.data(), static_cast<std::size_t>(needed));
    Dispatch(record);
}

void StderrSink::Write(const Record& record) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::time_t seconds = std::chrono::system_clock::to_time_t(record.time);
    std::tm broken{};
#if defined(_WIN32)
    gmtime_s(&broken, &seconds);
#else
    gmtime_r(&seconds, &broken);
#endif
    char clock[16] = {0};
    std::strftime(clock, sizeof(clock), "%H:%M:%S", &broken);
    std::fprintf(stderr, "[%s %s %s:%d] %.*s\n", clock, ToString(record.level),
                 record.file != nullptr ? record.file : "?", record.line,
                 static_cast<int>(record.message.size()),
                 record.message.data() != nullptr ? record.message.data() : "");
}

void StderrSink::Flush() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::fflush(stderr);
}

Sink::ptr DefaultSink() {
    std::lock_guard<std::mutex> lock(g_default_mutex);
    Sink* raw = g_default_raw.load(std::memory_order_acquire);
    if (raw == nullptr) {
        Sink::ptr sink = std::make_shared<StderrSink>();
        g_default_held.push_back(sink);
        g_default_raw.store(sink.get(), std::memory_order_release);
        return sink;
    }
    for (const auto& held : g_default_held) {
        if (held.get() == raw) {
            return held;
        }
    }
    return nullptr;
}

void SetDefaultSink(Sink::ptr sink) {
    std::lock_guard<std::mutex> lock(g_default_mutex);
    Sink::ptr next = sink != nullptr ? std::move(sink) : std::make_shared<StderrSink>();
    g_default_held.push_back(next);
    g_default_raw.store(next.get(), std::memory_order_release);
}

void Dispatch(const Record& record) {
    Sink* sink = g_default_raw.load(std::memory_order_acquire);
    if (sink == nullptr) {
        // 冷路径：首次使用时初始化默认 Sink；之后不再加锁。
        Sink::ptr created = DefaultSink();
        sink = created.get();
        if (sink == nullptr) {
            return;
        }
    }
    sink->Write(record);
}

SinkRegistry& SinkRegistry::Instance() {
    static SinkRegistry registry;
    return registry;
}

bool SinkRegistry::Register(std::string name, SinkFactory factory) {
    if (!factory) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto [it, inserted] = m_entries.try_emplace(std::move(name));
    if (!inserted) {
        return false;
    }
    it->second.factory = std::move(factory);
    return true;
}

Sink::ptr SinkRegistry::Create(std::string_view name) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_entries.find(std::string(name));
    if (it == m_entries.end()) {
        return nullptr;
    }
    if (it->second.instance) {
        return it->second.instance;
    }
    if (!it->second.factory) {
        return nullptr;
    }
    // 工厂在锁内调用；约定工厂不得回调本注册表（避免自锁）。
    return it->second.factory();
}

bool SinkRegistry::Replace(std::string name, Sink::ptr sink) {
    if (!sink) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Entry& entry = m_entries[std::move(name)];
    entry.instance = std::move(sink);
    return true;
}

Sink::ptr SinkRegistry::Get(std::string_view name) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_entries.find(std::string(name));
    if (it == m_entries.end()) {
        return nullptr;
    }
    return it->second.instance;
}

bool SinkRegistry::Contains(std::string_view name) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries.find(std::string(name)) != m_entries.end();
}

void SinkRegistry::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
}

std::size_t SinkRegistry::Size() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries.size();
}

}  // namespace go2cpp::clog
