/**
 * @file common.cpp
 * @brief demo01 公共工具实现。
 */
#include "common.hpp"

#include "go2cpp/scheduler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

#if !defined(_WIN32)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace demo01 {
namespace {

/// @brief 进程启动基准（第一次调用 UptimeMs/NowMs 的时刻）。
const Clock::time_point kStart = Clock::now();

/// @brief 从 /proc/self/status 里取一个整数字段（KB 或线程数）。
std::uint64_t ReadProcStatusField(const char* key) {
#if defined(_WIN32)
    (void)key;
    return 0;
#else
    std::ifstream status("/proc/self/status");
    if (!status) {
        return 0;
    }
    std::string line;
    const std::size_t key_len = std::strlen(key);
    while (std::getline(status, line)) {
        if (line.size() > key_len && line.compare(0, key_len, key) == 0) {
            const char* digits = line.c_str() + key_len;
            while (*digits == ' ' || *digits == '\t' || *digits == ':') {
                ++digits;
            }
            return std::strtoull(digits, nullptr, 10);
        }
    }
    return 0;
#endif
}

/// @brief QueryValues 版本的参数解析（两个公开重载共享）。
std::uint64_t QueryU64Impl(const go2cpp::http::QueryValues& params,
                           const std::string& key, std::uint64_t fallback,
                           std::uint64_t lo, std::uint64_t hi) {
    const auto clamp = [lo, hi](std::uint64_t value) {
        return std::min(std::max(value, lo), hi);
    };
    const auto found = params.find(key);
    if (found == params.end() || found->second.empty()) {
        return clamp(fallback);
    }
    const std::string& text = found->second.front();
    if (text.empty()) {
        return clamp(fallback);
    }
    std::uint64_t value = 0;
    bool has_digit = false;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') {
            return clamp(fallback);
        }
        if (value > (UINT64_MAX - 9ULL) / 10ULL) {
            return clamp(hi);
        }
        value = value * 10ULL + static_cast<std::uint64_t>(ch - '0');
        has_digit = true;
    }
    return has_digit ? clamp(value) : clamp(fallback);
}

/// @brief QueryValues 版本的 token 解析。
std::string QueryTokenImpl(const go2cpp::http::QueryValues& params,
                           const std::string& key) {
    const auto found = params.find(key);
    if (found == params.end() || found->second.empty()) {
        return {};
    }
    const std::string& text = found->second.front();
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) {
            return {};
        }
        out.push_back(ch);
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// 时间与格式化
// ---------------------------------------------------------------------------

std::uint64_t NowNs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

std::uint64_t NowMs() noexcept { return NowNs() / 1'000'000ULL; }

std::string NowStamp() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch())
                        .count() %
                    1000;
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d.%03d", local.tm_hour,
                  local.tm_min, local.tm_sec, static_cast<int>(ms));
    return buffer;
}

std::string Fmt(double value, int precision) {
    if (!std::isfinite(value)) {
        return "0";
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

std::string Thousands(std::uint64_t value) {
    std::string digits = std::to_string(value);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    const std::size_t head = digits.size() % 3 == 0 ? 3 : digits.size() % 3;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i == head || (i > head && (i - head) % 3 == 0)) {
            out.push_back(',');
        }
        out.push_back(digits[i]);
    }
    return out;
}

std::string JsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 16);
    for (const char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20U) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned>(
                                      static_cast<unsigned char>(ch)));
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string Quote(std::string_view text) { return "\"" + JsonEscape(text) + "\""; }

// ---------------------------------------------------------------------------
// 查询参数
// ---------------------------------------------------------------------------

std::uint64_t QueryU64(const go2cpp::http::QueryValues& params,
                       const std::string& key, std::uint64_t fallback,
                       std::uint64_t lo, std::uint64_t hi) {
    return QueryU64Impl(params, key, fallback, lo, hi);
}

std::uint64_t QueryU64(std::string_view raw_query, const std::string& key,
                       std::uint64_t fallback, std::uint64_t lo,
                       std::uint64_t hi) {
    go2cpp::http::QueryValues params;
    go2cpp::http::decode_query(raw_query, params);
    return QueryU64Impl(params, key, fallback, lo, hi);
}

std::string QueryToken(const go2cpp::http::QueryValues& params,
                       const std::string& key) {
    return QueryTokenImpl(params, key);
}

std::string QueryToken(std::string_view raw_query, const std::string& key) {
    go2cpp::http::QueryValues params;
    go2cpp::http::decode_query(raw_query, params);
    return QueryTokenImpl(params, key);
}

// ---------------------------------------------------------------------------
// HTTP 响应
// ---------------------------------------------------------------------------

go2cpp::http::Response HttpJson(std::string body, go2cpp::http::Status status) {
    go2cpp::http::Response response;
    response.status = status;
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.header.set("Access-Control-Allow-Origin", "*");
    response.body = std::move(body);
    return response;
}

go2cpp::http::Response HttpHtml(std::string body) {
    go2cpp::http::Response response;
    response.status = go2cpp::http::Status::OK;
    response.header.set("Content-Type", "text/html; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

go2cpp::http::Response HttpText(std::string body, go2cpp::http::Status status) {
    go2cpp::http::Response response;
    response.status = status;
    response.header.set("Content-Type", "text/plain; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

go2cpp::http::Response HttpError(go2cpp::http::Status status,
                                 std::string_view error,
                                 std::string_view detail) {
    std::string body = "{\"ok\":false,\"error\":" + Quote(error);
    if (!detail.empty()) {
        body += ",\"detail\":" + Quote(detail);
    }
    body += "}";
    return HttpJson(std::move(body), status);
}

// ---------------------------------------------------------------------------
// 统计
// ---------------------------------------------------------------------------

LatencyStats Summarize(std::vector<double> samples) {
    LatencyStats stats;
    stats.count = samples.size();
    if (samples.empty()) {
        return stats;
    }
    std::sort(samples.begin(), samples.end());
    const auto at = [&samples](double ratio) {
        const double position = ratio * static_cast<double>(samples.size());
        std::size_t index = static_cast<std::size_t>(std::ceil(position));
        if (index > 0) {
            --index;
        }
        index = std::min(index, samples.size() - 1);
        return samples[index];
    };
    double sum = 0.0;
    for (const double value : samples) {
        sum += value;
    }
    stats.min = samples.front();
    stats.max = samples.back();
    stats.mean = sum / static_cast<double>(samples.size());
    stats.p50 = at(0.50);
    stats.p90 = at(0.90);
    stats.p99 = at(0.99);
    stats.p999 = at(0.999);
    return stats;
}

std::string LatencyJson(const LatencyStats& stats) {
    std::ostringstream out;
    out << "\"count\":" << stats.count << ",\"min_ms\":" << Fmt(stats.min, 3)
        << ",\"mean_ms\":" << Fmt(stats.mean, 3)
        << ",\"p50_ms\":" << Fmt(stats.p50, 3)
        << ",\"p90_ms\":" << Fmt(stats.p90, 3)
        << ",\"p99_ms\":" << Fmt(stats.p99, 3)
        << ",\"p999_ms\":" << Fmt(stats.p999, 3)
        << ",\"max_ms\":" << Fmt(stats.max, 3);
    return out.str();
}

// ---------------------------------------------------------------------------
// 进程/线程环境
// ---------------------------------------------------------------------------

std::uint64_t CurrentGId() {
    const auto task = go2cpp::Scheduler::current_task();
    return task ? static_cast<std::uint64_t>(task->id()) : 0ULL;
}

long CurrentOsTid() {
#if defined(_WIN32)
    return 0;
#else
    return static_cast<long>(::syscall(SYS_gettid));
#endif
}

std::uint64_t ProcessRssKb() { return ReadProcStatusField("VmRSS:"); }

std::size_t CpuCount() {
    const unsigned count = std::thread::hardware_concurrency();
    return count == 0 ? 1U : static_cast<std::size_t>(count);
}

std::uint64_t ThreadCount() { return ReadProcStatusField("Threads:"); }

std::uint64_t UptimeMs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - kStart)
            .count());
}

// ---------------------------------------------------------------------------
// 环形缓冲
// ---------------------------------------------------------------------------

RingBuffer::RingBuffer(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity) {
    values_.reserve(capacity_);
}

void RingBuffer::Push(double value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (values_.size() >= capacity_) {
        values_.erase(values_.begin());
    }
    values_.push_back(value);
}

void RingBuffer::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    values_.clear();
}

std::size_t RingBuffer::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return values_.size();
}

std::vector<double> RingBuffer::Values() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return values_;
}

}  // namespace demo01
