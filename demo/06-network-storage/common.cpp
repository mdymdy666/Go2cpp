/**
 * @file common.cpp
 * @brief demo 06 公共工具与全局状态实现。
 *
 * 这里只放「与基座无关的胶水」：JSON 转义、时间戳、分位数、查询串解析、
 * URL 护栏、延迟统计与全局状态。真正的网络/存储调用在 net_bench.cpp 与
 * storage_bench.cpp，避免把演示逻辑和工具混在一起。
 */

#include "common.hpp"

#include "go2cpp/network/http.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <system_error>

namespace demo06 {

namespace http = go2cpp::http;

std::atomic<bool> g_stop{false};
std::atomic<bool> g_busy{false};

namespace {

/// 写端只读护栏里出现的写语义片段（小写匹配）。
constexpr const char* kWriteWords[] = {"admin", "publish", "upload", "delete",
                                       "write",  "comment", "follow", "like"};

}  // namespace

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

std::string JsonEscape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (const unsigned char ch : in) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (ch < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(ch));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string NowStamp() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    const std::time_t secs = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &secs);
#else
    localtime_r(&secs, &tm);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min,
                  tm.tm_sec, static_cast<int>(ms.count()));
    return buf;
}

std::string NowDateTime() {
    const std::time_t secs = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &secs);
#else
    localtime_r(&secs, &tm);
#endif
    // 64 字节给编译器留余量：-Wformat-truncation 对 %04d 的展开区间很保守。
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min, tm.tm_sec);
    return buf;
}

double MsSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::int64_t UnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string FormatBytes(std::uint64_t bytes) {
    char buf[64];
    if (bytes < 1024) {
        std::snprintf(buf, sizeof(buf), "%llu B",
                      static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ull * 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB",
                      static_cast<double>(bytes) / 1024.0);
    } else if (bytes < 1024ull * 1024 * 1024) {
        std::snprintf(buf, sizeof(buf), "%.2f MiB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f GiB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

std::string Fixed(double value, int precision) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", std::clamp(precision, 0, 6), value);
    return buf;
}

double PercentileSorted(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) {
        return 0.0;
    }
    const double clamped = std::clamp(p, 0.0, 1.0);
    // 最近邻：ceil(p*n)-1，p=0 时落到第 0 个。
    const std::size_t idx = static_cast<std::size_t>(
        std::ceil(clamped * static_cast<double>(sorted.size()))) -
                             (clamped > 0.0 ? 1U : 0U);
    return sorted[std::min(idx, sorted.size() - 1)];
}

double Percentile(std::vector<double> values, double p) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    return PercentileSorted(values, p);
}

std::unordered_map<std::string, std::string> ParseQuery(std::string raw) {
    std::unordered_map<std::string, std::string> out;
    if (!raw.empty() && raw.front() == '?') {
        raw.erase(raw.begin());
    }
    std::size_t pos = 0;
    while (pos <= raw.size()) {
        const std::size_t amp = raw.find('&', pos);
        const std::string_view pair(
            raw.data() + pos,
            (amp == std::string::npos ? raw.size() : amp) - pos);
        if (!pair.empty()) {
            const std::size_t eq = pair.find('=');
            std::string key(pair.substr(0, eq));
            std::string value = eq == std::string_view::npos
                                    ? std::string()
                                    : std::string(pair.substr(eq + 1));
            std::string decoded;
            if (http::query_unescape(key, decoded)) {
                key = std::move(decoded);
            }
            decoded.clear();
            if (http::query_unescape(value, decoded)) {
                value = std::move(decoded);
            }
            out.emplace(std::move(key), std::move(value));
        }
        if (amp == std::string::npos) {
            break;
        }
        pos = amp + 1;
    }
    return out;
}

int QueryInt(const std::unordered_map<std::string, std::string>& query,
             const char* key, int fallback, int lo, int hi) {
    const auto it = query.find(key);
    if (it == query.end() || it->second.empty()) {
        return std::clamp(fallback, lo, hi);
    }
    char* end = nullptr;
    const long value = std::strtol(it->second.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        return std::clamp(fallback, lo, hi);
    }
    return std::clamp(static_cast<int>(value), lo, hi);
}

std::vector<int> ParseIntList(const std::string& text, int max_items) {
    std::vector<int> out;
    std::size_t pos = 0;
    while (pos <= text.size() && static_cast<int>(out.size()) < max_items) {
        const std::size_t comma = text.find(',', pos);
        const std::string item =
            text.substr(pos, comma == std::string::npos ? std::string::npos
                                                        : comma - pos);
        if (!item.empty()) {
            char* end = nullptr;
            const long value = std::strtol(item.c_str(), &end, 10);
            if (end != nullptr && *end == '\0' && value >= 1 && value <= 1000) {
                out.push_back(static_cast<int>(value));
            }
        }
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    if (out.empty()) {
        return {1, 10, 50, 100};
    }
    return out;
}

// ---------------------------------------------------------------------------
// URL 解析与只读护栏
// ---------------------------------------------------------------------------

ParsedUrl ParseUrl(const std::string& url) {
    ParsedUrl out;
    constexpr std::string_view kScheme = "http://";
    if (url.size() <= kScheme.size() ||
        url.compare(0, kScheme.size(), kScheme) != 0) {
        out.error = "只支持 http:// 开头的目标 URL（基座 Client 无 TLS 入口）";
        return out;
    }
    std::string rest = url.substr(kScheme.size());
    const std::size_t slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    out.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (authority.empty()) {
        out.error = "URL 缺少 host";
        return out;
    }
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        out.host = authority.substr(0, colon);
        const std::string port_text = authority.substr(colon + 1);
        char* end = nullptr;
        const long value = std::strtol(port_text.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || value <= 0 || value > 65535) {
            out.error = "URL 端口非法: " + port_text;
            return out;
        }
        out.port = static_cast<std::uint16_t>(value);
    } else {
        out.host = authority;
    }
    if (out.host.empty()) {
        out.error = "URL 缺少 host";
        return out;
    }
    out.ok = true;
    return out;
}

bool IsReadOnlyTarget(const ParsedUrl& url, std::string* reason) {
    if (!url.ok) {
        *reason = url.error;
        return false;
    }
    if (url.port == kPort) {
        *reason = "拒绝对本 demo 自身（30306）压测，请换目标";
        return false;
    }
    std::string path = url.path;
    std::transform(path.begin(), path.end(), path.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (url.port == 30080) {
        const bool allowed_prefix =
            path.rfind("/healthz", 0) == 0 || path.rfind("/api/", 0) == 0;
        if (!allowed_prefix) {
            *reason = "30080 只允许 GET /healthz 或 /api/ 前缀（只读护栏）";
            return false;
        }
        for (const char* word : kWriteWords) {
            if (path.find(word) != std::string::npos) {
                *reason = std::string("30080 路径含写语义片段 '") + word + "'，已拒绝";
                return false;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 延迟统计
// ---------------------------------------------------------------------------

void LatencySeries::Reset(std::size_t planned) {
    total = planned;
    done = 0;
    ok = 0;
    fail = 0;
    sum_ms = 0.0;
    elapsed_ms = 0.0;
    bytes = 0;
    active = false;
    finished = false;
    last_error.clear();
    samples.clear();
    samples.reserve(std::min(planned, kMaxSamples));
}

void LatencySeries::Add(double ms, bool good) {
    done += 1;
    sum_ms += ms;
    if (samples.size() < kMaxSamples) {
        samples.push_back(ms);
    }
    if (good) {
        ok += 1;
    } else {
        fail += 1;
    }
}

double LatencySeries::Avg() const {
    if (done == 0) {
        return 0.0;
    }
    return sum_ms / static_cast<double>(done);
}

double LatencySeries::Throughput() const {
    const double seconds = std::max(elapsed_ms / 1000.0, 1e-9);
    return static_cast<double>(done) / seconds;
}

double LatencySeries::P(double p) const {
    return Percentile(samples, p);
}

std::vector<int> LatencySeries::Histogram(int bins, double bin_ms) const {
    const int safe_bins = std::clamp(bins, 1, 64);
    const double safe_width = std::max(bin_ms, 0.001);
    std::vector<int> counts(static_cast<std::size_t>(safe_bins) + 1, 0);
    for (const double ms : samples) {
        const int idx = static_cast<int>(ms / safe_width);
        counts[static_cast<std::size_t>(std::clamp(idx, 0, safe_bins))] += 1;
    }
    return counts;
}

std::string LatencySeries::Summary() const {
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "done=%zu ok=%zu fail=%zu p50=%.2fms p99=%.2fms avg=%.2fms",
                  done, ok, fail, P(0.50), P(0.99), Avg());
    return buf;
}

// ---------------------------------------------------------------------------
// 日志与全局状态
// ---------------------------------------------------------------------------

void PushLogLocked(std::deque<RequestLog>& logs, RequestLog entry) {
    logs.push_front(std::move(entry));
    while (logs.size() > kMaxLogs) {
        logs.pop_back();
    }
}

AppState& State() {
    static AppState state;
    return state;
}

bool TryBeginBench(const std::string& stage) {
    bool expected = false;
    if (!g_busy.compare_exchange_strong(expected, true,
                                        std::memory_order_acq_rel)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(State().mu);
    State().stage = stage;
    State().last_error.clear();
    State().started_at = UnixMs();
    State().run_generation += 1;
    return true;
}

void EndBench(const std::string& stage, const std::string& error) {
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = stage;
        if (!error.empty()) {
            State().last_error = error;
        }
    }
    g_busy.store(false, std::memory_order_release);
}

void AddStep(const std::string& step, bool ok, double ms,
             const std::string& detail) {
    std::lock_guard<std::mutex> lock(State().mu);
    StepLog entry;
    entry.at = NowStamp();
    entry.step = step;
    entry.ok = ok;
    entry.ms = ms;
    entry.detail = detail;
    State().steps.push_back(std::move(entry));
    while (State().steps.size() > 40) {
        State().steps.erase(State().steps.begin());
    }
}

// ---------------------------------------------------------------------------
// 文件工具（存储基准用）
// ---------------------------------------------------------------------------

std::uint64_t FileSize(const std::string& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return 0;
    }
    return static_cast<std::uint64_t>(size);
}

bool EnsureDir(const std::string& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return std::filesystem::is_directory(path, ec);
    }
    return std::filesystem::create_directories(path, ec) || !ec;
}

}  // namespace demo06
