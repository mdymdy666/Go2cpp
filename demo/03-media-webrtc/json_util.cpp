/**
 * @file json_util.cpp
 * @brief json_util.hpp 的实现：转义、格式化、JSON 写入器。
 */
#include "json_util.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>
#include <type_traits>

namespace demo03 {
namespace {

/// @brief 把整数安全地转成字符串（避免 locale 影响，不使用 to_string 的重载陷阱）。
template <typename T>
std::string IntToString(T value) {
    char buffer[32];
    if constexpr (std::is_signed_v<T>) {
        std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
    }
    return std::string(buffer);
}

}  // namespace

std::string JsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 12);
    for (const unsigned char ch : text) {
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
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(ch));
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string FormatDouble(double value, int precision) {
    if (!std::isfinite(value)) {
        return "0";
    }
    if (precision < 0) {
        precision = 0;
    }
    if (precision > 6) {
        precision = 6;
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f", precision, value);
    return std::string(buffer);
}

std::string FormatBytes(std::uint64_t bytes) {
    constexpr double kKiB = 1024.0;
    constexpr double kMiB = 1024.0 * 1024.0;
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    const double value = static_cast<double>(bytes);
    char buffer[64];
    if (value >= kGiB) {
        std::snprintf(buffer, sizeof(buffer), "%.2f GiB", value / kGiB);
    } else if (value >= kMiB) {
        std::snprintf(buffer, sizeof(buffer), "%.2f MiB", value / kMiB);
    } else if (value >= kKiB) {
        std::snprintf(buffer, sizeof(buffer), "%.1f KiB", value / kKiB);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return std::string(buffer);
}

std::string FormatRate(double bytes_per_sec) {
    if (!std::isfinite(bytes_per_sec) || bytes_per_sec < 0) {
        return "0 B/s";
    }
    return FormatBytes(static_cast<std::uint64_t>(bytes_per_sec)) + "/s";
}

std::string NowClockStamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t secs = system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &secs);
#else
    localtime_r(&secs, &tm);
#endif
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec,
                  static_cast<int>(ms.count()));
    return std::string(buffer);
}

std::int64_t NowUnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::uint64_t MonotonicNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::uint64_t MonotonicUs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// ---------------------------------------------------------------------------
// JsonWriter
// ---------------------------------------------------------------------------

void JsonWriter::BeforeValue() {
    if (failed_) {
        return;
    }
    if (key_pending_) {
        // key 已写、值还没写：补冒号并清标记。
        out_.push_back(':');
        key_pending_ = false;
        return;
    }
    if (first_.empty()) {
        // 顶层只能有一个值；多余的连接值会让 JSON 非法。
        if (!out_.empty()) {
            failed_ = true;
        }
        return;
    }
    if (!first_.back()) {
        out_.push_back(',');
    }
    first_.back() = false;
}

void JsonWriter::Raw(std::string_view raw) {
    out_.append(raw.data(), raw.size());
}

void JsonWriter::BeginObject() {
    BeforeValue();
    if (failed_) {
        return;
    }
    out_.push_back('{');
    first_.push_back(true);
    object_stack_.push_back(true);
}

void JsonWriter::EndObject() {
    if (failed_ || first_.empty() || !object_stack_.back()) {
        failed_ = true;
        return;
    }
    out_.push_back('}');
    first_.pop_back();
    object_stack_.pop_back();
}

void JsonWriter::BeginArray() {
    BeforeValue();
    if (failed_) {
        return;
    }
    out_.push_back('[');
    first_.push_back(true);
    object_stack_.push_back(false);
}

void JsonWriter::EndArray() {
    if (failed_ || first_.empty() || object_stack_.back()) {
        failed_ = true;
        return;
    }
    out_.push_back(']');
    first_.pop_back();
    object_stack_.pop_back();
}

void JsonWriter::Key(std::string_view key) {
    if (failed_ || object_stack_.empty() || !object_stack_.back()) {
        failed_ = true;
        return;
    }
    if (key_pending_) {
        // 上一个 key 没有对应值，属于调用方错误。
        failed_ = true;
        return;
    }
    if (!first_.back()) {
        out_.push_back(',');
    }
    first_.back() = false;
    out_.push_back('"');
    Raw(JsonEscape(key));
    out_.push_back('"');
    key_pending_ = true;
}

void JsonWriter::String(std::string_view value) {
    BeforeValue();
    if (failed_) {
        return;
    }
    out_.push_back('"');
    Raw(JsonEscape(value));
    out_.push_back('"');
}

void JsonWriter::Number(std::int64_t value) {
    BeforeValue();
    if (failed_) {
        return;
    }
    Raw(IntToString(value));
}

void JsonWriter::Number(std::uint64_t value) {
    BeforeValue();
    if (failed_) {
        return;
    }
    Raw(IntToString(value));
}

void JsonWriter::Double(double value, int precision) {
    BeforeValue();
    if (failed_) {
        return;
    }
    Raw(FormatDouble(value, precision));
}

void JsonWriter::Bool(bool value) {
    BeforeValue();
    if (failed_) {
        return;
    }
    Raw(value ? "true" : "false");
}

void JsonWriter::Null() {
    BeforeValue();
    if (failed_) {
        return;
    }
    Raw("null");
}

}  // namespace demo03
