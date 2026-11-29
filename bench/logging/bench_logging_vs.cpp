// logging 三库五维对照基准：go2cpp / spdlog 1.12 / glog 0.6。
//
// 用法：bench_logging_vs <mode> <lines>
//   go2cpp        —— LogItemWorker::Submit（Filter + PatternFormatter("{message}\n") + 计数 Sink）
//   spdlog        —— spdlog::logger + pattern "%v" + 计数 Sink
//   glog          —— LOG(INFO) + 自定义 LogSink（glog 仍按默认写日志文件，语义差异见报告）
//   go2cpp_sync_slow —— BufferedSink(2 ms/写 的慢 Sink)，测同步阻塞
//   go2cpp_async_slow —— AsyncSink(2 ms/写 的慢 Sink)，测生产侧延迟
//
// 输出：mode lines ns_per_line cpu_ns_per_line rss_kib bytes
// 口径：单进程、单线程、固定消息、每轮 n 条；shell 侧 5 轮取中位 + CV。
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>

#include "go2cpp/logging/log.hpp"

#if __has_include(<spdlog/spdlog.h>)
#include <spdlog/spdlog.h>
#include <spdlog/sinks/base_sink.h>
#define HAVE_SPDLOG 1
#endif
#if __has_include(<glog/logging.h>)
#include <glog/logging.h>
#define HAVE_GLOG 1
#endif

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t PeakRssKiB() {
    std::FILE* file = std::fopen("/proc/self/status", "r");
    if (file == nullptr) return 0;
    char line[256];
    std::uint64_t value = 0;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            std::sscanf(line + 6, "%llu", reinterpret_cast<unsigned long long*>(&value));
            break;
        }
    }
    std::fclose(file);
    return value;
}

std::uint64_t CpuNs() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    const auto sec = static_cast<std::uint64_t>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec);
    const auto usec = static_cast<std::uint64_t>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec);
    return sec * 1000000000ull + usec * 1000ull;
}

class CountingSink final : public go2cpp::log::LogSink {
public:
    void Write(const go2cpp::log::LogRecord&, std::string_view formatted) override {
        m_lines.fetch_add(1, std::memory_order_relaxed);
        m_bytes.fetch_add(formatted.size(), std::memory_order_relaxed);
    }
    std::uint64_t Lines() const { return m_lines.load(std::memory_order_relaxed); }
    std::uint64_t Bytes() const { return m_bytes.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> m_lines{0};
    std::atomic<std::uint64_t> m_bytes{0};
};

class SlowSink final : public go2cpp::log::LogSink {
public:
    void Write(const go2cpp::log::LogRecord&, std::string_view formatted) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::size_t lines = 0;
        for (char c : formatted) lines += (c == 10) ? 1u : 0u;
        m_lines.fetch_add(lines, std::memory_order_relaxed);
        m_bytes.fetch_add(formatted.size(), std::memory_order_relaxed);
    }
    std::uint64_t Lines() const { return m_lines.load(std::memory_order_relaxed); }
    std::uint64_t Bytes() const { return m_bytes.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> m_lines{0};
    std::atomic<std::uint64_t> m_bytes{0};
};

#if HAVE_SPDLOG
class SpdCountingSink final : public spdlog::sinks::base_sink<std::mutex> {
public:
    std::uint64_t Lines() const { return m_lines.load(std::memory_order_relaxed); }

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        m_lines.fetch_add(1, std::memory_order_relaxed);
        (void)msg;
    }
    void flush_() override {}

private:
    std::atomic<std::uint64_t> m_lines{0};
};
#endif

#if HAVE_GLOG
class GlogCountingSink final : public google::LogSink {
public:
    void send(google::LogSeverity, const char*, const char*, int, const std::tm*,
              const char* message, size_t len) override {
        m_lines.fetch_add(1, std::memory_order_relaxed);
        m_bytes.fetch_add(len, std::memory_order_relaxed);
        (void)message;
    }
    std::uint64_t Lines() const { return m_lines.load(std::memory_order_relaxed); }
    std::uint64_t Bytes() const { return m_bytes.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> m_lines{0};
    std::atomic<std::uint64_t> m_bytes{0};
};
#endif

int RunGo2cpp(std::size_t n) {
    using namespace go2cpp::log;
    auto sink = std::make_shared<CountingSink>();
    auto worker = std::make_shared<LogItemWorker>(
        std::make_shared<MinimumLevelFilter>(Level::Info),
        std::make_shared<PatternFormatter>("{message}\n"), sink);
    LogRecord record;
    record.level = Level::Info;
    record.logger = "bench";
    record.message = "perf payload 0123456789";
    const std::uint64_t cpu0 = CpuNs();
    const auto start = Clock::now();
    std::size_t accepted = 0;
    for (std::size_t i = 0; i < n; ++i) accepted += worker->Submit(record) ? 1u : 0u;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    const std::uint64_t cpu = CpuNs() - cpu0;
    std::printf("%s lines=%llu ns_per_line=%.3f cpu_ns_per_line=%.3f rss_kib=%llu bytes=%llu accepted=%zu\n",
                "go2cpp", static_cast<unsigned long long>(n),
                static_cast<double>(elapsed) / static_cast<double>(n),
                static_cast<double>(cpu) / static_cast<double>(n),
                static_cast<unsigned long long>(PeakRssKiB()),
                static_cast<unsigned long long>(sink->Bytes()), accepted);
    return 0;
}

#if HAVE_SPDLOG
int RunSpdlog(std::size_t n) {
    auto sink = std::make_shared<SpdCountingSink>();
    auto logger = std::make_shared<spdlog::logger>("bench", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::info);
    logger->flush_on(spdlog::level::off);
    const std::uint64_t cpu0 = CpuNs();
    const auto start = Clock::now();
    for (std::size_t i = 0; i < n; ++i) {
        logger->log(spdlog::level::info, "perf payload 0123456789");
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    const std::uint64_t cpu = CpuNs() - cpu0;
    std::printf("%s lines=%llu ns_per_line=%.3f cpu_ns_per_line=%.3f rss_kib=%llu bytes=%llu accepted=%llu\n",
                "spdlog", static_cast<unsigned long long>(n),
                static_cast<double>(elapsed) / static_cast<double>(n),
                static_cast<double>(cpu) / static_cast<double>(n),
                static_cast<unsigned long long>(PeakRssKiB()),
                static_cast<unsigned long long>(sink->Lines() * 25),
                static_cast<unsigned long long>(sink->Lines()));
    return 0;
}
#endif

#if HAVE_GLOG
int RunGlog(std::size_t n) {
    google::InitGoogleLogging("bench_logging_vs");
    FLAGS_logtostderr = false;
    FLAGS_alsologtostderr = false;
    FLAGS_minloglevel = 0;
    FLAGS_log_dir = "/tmp/glog-bench";
    GlogCountingSink sink;
    google::AddLogSink(&sink);
    const std::uint64_t cpu0 = CpuNs();
    const auto start = Clock::now();
    for (std::size_t i = 0; i < n; ++i) {
        LOG(INFO) << "perf payload 0123456789";
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    const std::uint64_t cpu = CpuNs() - cpu0;
    google::RemoveLogSink(&sink);
    const std::uint64_t lines = sink.Lines();
    std::printf("%s lines=%llu ns_per_line=%.3f cpu_ns_per_line=%.3f rss_kib=%llu bytes=%llu accepted=%llu\n",
                "glog", static_cast<unsigned long long>(n),
                static_cast<double>(elapsed) / static_cast<double>(n),
                static_cast<double>(cpu) / static_cast<double>(n),
                static_cast<unsigned long long>(PeakRssKiB()),
                static_cast<unsigned long long>(sink.Bytes()),
                static_cast<unsigned long long>(lines));
    google::ShutdownGoogleLogging();
    return 0;
}
#endif

int RunSlow(bool async, std::size_t n) {
    using namespace go2cpp::log;
    auto inner = std::make_shared<SlowSink>();
    LogSink::ptr sink;
    if (async) {
        AsyncSink::Config config;
        config.batch_bytes = 4096;
        config.flush_interval = std::chrono::milliseconds(10);
        sink = std::make_shared<AsyncSink>(inner, config);
    } else {
        BufferedSink::Config config;
        config.capacity_bytes = 4096;
        config.policy = BufferedSink::FlushPolicy::kBySize;
        sink = std::make_shared<BufferedSink>(inner, config);
    }
    auto worker = std::make_shared<LogItemWorker>(
        std::make_shared<MinimumLevelFilter>(Level::Info),
        std::make_shared<PatternFormatter>("{message}\n"), sink);
    LogRecord record;
    record.level = Level::Info;
    record.logger = "bench";
    record.message = "slow sink payload";
    const auto start = Clock::now();
    for (std::size_t i = 0; i < n; ++i) worker->Submit(record);
    const auto produce = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    sink->Flush();
    const auto total = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    std::printf("%s lines=%llu produce_ns_per_line=%.3f total_ns_per_line=%.3f delivered=%llu rss_kib=%llu\n",
                async ? "go2cpp_async_slow" : "go2cpp_sync_slow",
                static_cast<unsigned long long>(n),
                static_cast<double>(produce) / static_cast<double>(n),
                static_cast<double>(total) / static_cast<double>(n),
                static_cast<unsigned long long>(inner->Lines()),
                static_cast<unsigned long long>(PeakRssKiB()));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <mode> <lines>\n", argv[0]);
        return 2;
    }
    const std::string mode = argv[1];
    const std::size_t n = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    if (mode == "go2cpp") return RunGo2cpp(n);
    if (mode == "go2cpp_sync_slow") return RunSlow(false, n);
    if (mode == "go2cpp_async_slow") return RunSlow(true, n);
#if HAVE_SPDLOG
    if (mode == "spdlog") return RunSpdlog(n);
#endif
#if HAVE_GLOG
    if (mode == "glog") {
        std::system("mkdir -p /tmp/glog-bench");
        return RunGlog(n);
    }
#endif
    std::fprintf(stderr, "unknown mode: %s\n", mode.c_str());
    return 2;
}
