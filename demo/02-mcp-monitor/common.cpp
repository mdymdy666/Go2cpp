/**
 * @file common.cpp
 * @brief `common.hpp` 的实现：SHA-256、HTTP GET、/proc 读取、受限 shell 执行。
 *
 * ## 设计取舍
 * 1. **SHA-256 自实现**：demo 的构建目标是「只链接项目自己的库 + libstdc++」，
 *    不想因为一个日志指纹就把 OpenSSL 拖进链接闭包。这里的实现只处理短字符串，
 *    但仍按 FIPS 180-4 的完整 padding 流程写，输入超过 55 字节也正确。
 * 2. **HttpGet 走基座 `http::Client`**：不自己写 socket 解析，避免绕过基座的
 *    超时/解析器；30201 没起时 Client 会返回 Connect 错误，我们原样转成中文诊断。
 * 3. **RunShell 用 fork/exec + pipe + poll**：`popen()` 无法设置超时，一旦子进程
 *    挂住会把 MCP server 永久卡死；这里用 deadline + SIGKILL 兜底，并限制输出量。
 */

#include "common.hpp"

#include "go2cpp/network/http.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <sstream>
#include <string>
#include <system_error>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace demo02 {
namespace {

// ---------------------------------------------------------------------------
// SHA-256（FIPS 180-4）
// ---------------------------------------------------------------------------

/// 初始哈希常量：前 8 个素数平方根小数部分的前 32 位。
constexpr std::array<std::uint32_t, 8> kSha256Init{
    0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
    0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

/// 轮常量：前 64 个素数立方根小数部分的前 32 位。
constexpr std::array<std::uint32_t, 64> kSha256K{
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
    0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
    0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
    0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
    0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
    0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
    0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
    0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

/// 32 位循环右移。
inline std::uint32_t Rotr(std::uint32_t value, int bits) noexcept {
    return (value >> bits) | (value << (32 - bits));
}

/**
 * @brief 对一段内存做 SHA-256。
 * @param data 输入字节
 * @return 32 字节原始摘要
 *
 * 步骤：填充 0x80 + 若干 0x00 使长度 ≡ 56 (mod 64)，末尾 8 字节写原始比特长度
 * （大端），然后逐 64 字节块展开 16→64 字调度并做 64 轮压缩。
 */
std::array<std::uint8_t, 32> Sha256Raw(std::string_view data) {
    std::array<std::uint32_t, 8> state = kSha256Init;
    std::vector<std::uint8_t> buffer(data.begin(), data.end());
    const std::uint64_t bit_length = static_cast<std::uint64_t>(data.size()) * 8U;
    buffer.push_back(0x80U);
    while (buffer.size() % 64U != 56U) {
        buffer.push_back(0x00U);
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        buffer.push_back(static_cast<std::uint8_t>((bit_length >> shift) & 0xffU));
    }

    std::array<std::uint32_t, 64> schedule{};
    for (std::size_t offset = 0; offset < buffer.size(); offset += 64U) {
        for (std::size_t i = 0; i < 16U; ++i) {
            const std::size_t base = offset + i * 4U;
            schedule[i] = (static_cast<std::uint32_t>(buffer[base]) << 24U) |
                          (static_cast<std::uint32_t>(buffer[base + 1]) << 16U) |
                          (static_cast<std::uint32_t>(buffer[base + 2]) << 8U) |
                          static_cast<std::uint32_t>(buffer[base + 3]);
        }
        for (std::size_t i = 16U; i < 64U; ++i) {
            const std::uint32_t s0 = Rotr(schedule[i - 15U], 7) ^
                                     Rotr(schedule[i - 15U], 18) ^
                                     (schedule[i - 15U] >> 3U);
            const std::uint32_t s1 = Rotr(schedule[i - 2U], 17) ^
                                     Rotr(schedule[i - 2U], 19) ^
                                     (schedule[i - 2U] >> 10U);
            schedule[i] = schedule[i - 16U] + s0 + schedule[i - 7U] + s1;
        }

        std::uint32_t a = state[0];
        std::uint32_t b = state[1];
        std::uint32_t c = state[2];
        std::uint32_t d = state[3];
        std::uint32_t e = state[4];
        std::uint32_t f = state[5];
        std::uint32_t g = state[6];
        std::uint32_t h = state[7];
        for (std::size_t i = 0; i < 64U; ++i) {
            const std::uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + s1 + ch + kSha256K[i] + schedule[i];
            const std::uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t i = 0; i < 8U; ++i) {
        digest[i * 4U] = static_cast<std::uint8_t>((state[i] >> 24U) & 0xffU);
        digest[i * 4U + 1U] = static_cast<std::uint8_t>((state[i] >> 16U) & 0xffU);
        digest[i * 4U + 2U] = static_cast<std::uint8_t>((state[i] >> 8U) & 0xffU);
        digest[i * 4U + 3U] = static_cast<std::uint8_t>(state[i] & 0xffU);
    }
    return digest;
}

/// 十六进制小写编码。
std::string ToHex(const std::uint8_t* data, std::size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(size * 2U);
    for (std::size_t i = 0; i < size; ++i) {
        out[i * 2U] = kHex[(data[i] >> 4U) & 0x0fU];
        out[i * 2U + 1U] = kHex[data[i] & 0x0fU];
    }
    return out;
}

// ---------------------------------------------------------------------------
// /proc 解析辅助
// ---------------------------------------------------------------------------

/// 去掉字符串末尾不完整的 UTF-8 序列（按字节截断后可能留下半个汉字）。
std::string TrimIncompleteUtf8(std::string_view input) {
    std::size_t end = input.size();
    while (end > 0U) {
        const unsigned char last = static_cast<unsigned char>(input[end - 1U]);
        if ((last & 0x80U) == 0U) {
            return std::string(input.substr(0, end));
        }
        std::size_t start = end - 1U;
        while (start > 0U &&
               (static_cast<unsigned char>(input[start]) & 0xc0U) == 0x80U) {
            --start;
        }
        const unsigned char lead = static_cast<unsigned char>(input[start]);
        std::size_t expected = 1U;
        if ((lead & 0xe0U) == 0xc0U) {
            expected = 2U;
        } else if ((lead & 0xf0U) == 0xe0U) {
            expected = 3U;
        } else if ((lead & 0xf8U) == 0xf0U) {
            expected = 4U;
        }
        if (end - start >= expected) {
            return std::string(input.substr(0, end));
        }
        // 尾部序列不完整：从起始字节前继续检查。
        end = start;
    }
    return {};
}

/// 从 `Key: value` 形式的 /proc/status 文本中取值。
std::string ProcStatusValue(const std::string& text, std::string_view key) {
    const std::string prefix = std::string(key) + ":";
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t end = text.find('\n', pos);
        const std::size_t line_end = end == std::string::npos ? text.size() : end;
        const std::string_view line(text.data() + pos, line_end - pos);
        if (line.substr(0, prefix.size()) == prefix) {
            return Trim(line.substr(prefix.size()));
        }
        if (end == std::string::npos) {
            break;
        }
        pos = end + 1U;
    }
    return {};
}

/// 取 `/proc/self/status` 里 `Key:   123 kB` 的数值部分。
std::uint64_t ProcStatusNumber(const std::string& text, std::string_view key) {
    const std::string value = ProcStatusValue(text, key);
    if (value.empty()) {
        return 0;
    }
    return static_cast<std::uint64_t>(std::strtoull(value.c_str(), nullptr, 10));
}

/// 把 poll 的毫秒剩余量算出来；已经过期返回 0。
int RemainingMs(Clock::time_point deadline) {
    const auto now = Clock::now();
    if (now >= deadline) {
        return 0;
    }
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
}

/// 设置 fd 非阻塞；失败返回 false。
bool SetNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

/// 从非阻塞 fd 读到缓冲；返回 false 表示 EOF 或读错误。
bool DrainFd(int fd, std::string& sink, std::size_t limit, bool& truncated) {
    std::array<char, 4096> chunk{};
    for (;;) {
        const ssize_t count = ::read(fd, chunk.data(), chunk.size());
        if (count > 0) {
            const std::size_t room = limit > sink.size() ? limit - sink.size() : 0;
            if (room == 0) {
                truncated = true;
            } else {
                const std::size_t take =
                    std::min<std::size_t>(room, static_cast<std::size_t>(count));
                sink.append(chunk.data(), take);
                if (take < static_cast<std::size_t>(count)) {
                    truncated = true;
                }
            }
            continue;
        }
        if (count == 0) {
            return false;  // EOF
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return true;  // 暂时没有更多数据
        }
        if (errno == EINTR) {
            continue;
        }
        return false;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 时间与字符串
// ---------------------------------------------------------------------------

std::string NowStamp() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_r(&seconds, &local);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d.%03lld",
                  local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<long long>(ms.count()));
    return buffer;
}

std::string IsoNow() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_r(&seconds, &local);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03lld",
                  local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                  local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<long long>(ms.count()));
    return buffer;
}

std::int64_t NowUnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string Trim(std::string_view input) {
    std::size_t begin = 0;
    std::size_t end = input.size();
    while (begin < end) {
        const char ch = input[begin];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            ++begin;
        } else {
            break;
        }
    }
    while (end > begin) {
        const char ch = input[end - 1U];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            --end;
        } else {
            break;
        }
    }
    return std::string(input.substr(begin, end - begin));
}

std::string ToLower(std::string_view input) {
    std::string out(input);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

bool StartsWith(std::string_view input, std::string_view prefix) {
    return input.size() >= prefix.size() && input.substr(0, prefix.size()) == prefix;
}

bool EndsWith(std::string_view input, std::string_view suffix) {
    return input.size() >= suffix.size() &&
           input.substr(input.size() - suffix.size()) == suffix;
}

bool Contains(std::string_view input, std::string_view needle) {
    return input.find(needle) != std::string_view::npos;
}

std::string FormatBytes(std::uint64_t bytes) {
    static constexpr const char* kUnits[] = {"B", "KiB", "MiB", "GiB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1U < std::size(kUnits)) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[64];
    if (unit == 0U) {
        std::snprintf(buffer, sizeof(buffer), "%llu B",
                      static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, kUnits[unit]);
    }
    return buffer;
}

std::string TruncateUtf8(std::string_view input, std::size_t max_bytes) {
    if (input.size() <= max_bytes) {
        return std::string(input);
    }
    std::size_t end = max_bytes;
    // 回退到 UTF-8 起始字节（0b0xxxxxxx 或 0b11xxxxxx）。
    while (end > 0U && (static_cast<unsigned char>(input[end]) & 0xc0U) == 0x80U) {
        --end;
    }
    return std::string(input.substr(0, end));
}

std::string OneLine(std::string_view input, std::size_t max_chars) {
    std::string out;
    out.reserve(std::min<std::size_t>(input.size(), max_chars));
    for (const char ch : input) {
        if (out.size() >= max_chars) {
            break;
        }
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    if (input.size() > max_chars) {
        out += "…";
    }
    // 按字节截断可能把汉字切成半个；json::dump 对非法 UTF-8 会抛异常，
    // 这里先回退到完整字符边界（历史表 500 的根因）。
    return TrimIncompleteUtf8(out);
}

std::vector<std::string> SplitLines(std::string_view input) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= input.size()) {
        const std::size_t end = input.find('\n', pos);
        const std::size_t line_end = end == std::string_view::npos ? input.size() : end;
        std::string line(input.substr(pos, line_end - pos));
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        if (end == std::string_view::npos) {
            break;
        }
        pos = end + 1U;
    }
    return lines;
}

// ---------------------------------------------------------------------------
// 密钥处理
// ---------------------------------------------------------------------------

std::string Sha256Hex(std::string_view input) {
    const auto digest = Sha256Raw(input);
    return ToHex(digest.data(), digest.size());
}

std::string Fingerprint(std::string_view secret) {
    const std::string hex = Sha256Hex(secret);
    return "sha256:" + hex.substr(0, 12);
}

std::string MaskKey(std::string_view key) {
    if (key.empty()) {
        return "<empty>";
    }
    if (key.size() <= 6U) {
        return "****";
    }
    return std::string(key.substr(0, 2U)) + "****" +
           std::string(key.substr(key.size() - 2U));
}

bool ConstantTimeEqual(std::string_view lhs, std::string_view rhs) {
    // 长度不同时仍走完整比较，避免时间差暴露长度。
    std::size_t diff = lhs.size() ^ rhs.size();
    const std::size_t length = std::max(lhs.size(), rhs.size());
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char left =
            i < lhs.size() ? static_cast<unsigned char>(lhs[i]) : 0U;
        const unsigned char right =
            i < rhs.size() ? static_cast<unsigned char>(rhs[i]) : 0U;
        diff |= static_cast<std::size_t>(left ^ right);
    }
    return diff == 0U;
}

void RedactJson(json& value, std::string_view secret) {
    if (value.is_object()) {
        for (auto& item : value.items()) {
            const std::string lowered = ToLower(item.key());
            if (lowered == "apikey" || lowered == "api_key" || lowered == "key" ||
                lowered == "token" || lowered == "authorization") {
                const std::string replacement =
                    secret.empty() ? "****" : MaskKey(secret);
                item.value() = replacement;
            } else {
                RedactJson(item.value(), secret);
            }
        }
    } else if (value.is_array()) {
        for (auto& item : value) {
            RedactJson(item, secret);
        }
    }
}

std::string RedactJsonDump(const json& value, std::string_view secret) {
    json copy = value;
    RedactJson(copy, secret);
    return copy.dump(-1, ' ', false, json::error_handler_t::replace);
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------

bool ParseHttpUrl(const std::string& url, std::string& host, std::uint16_t& port,
                  std::string& path, std::string& error) {
    const std::string lowered = ToLower(url);
    if (!StartsWith(lowered, "http://")) {
        error = "只支持 http:// URL（https 不在基座 http::Client 的能力范围内）";
        return false;
    }
    const std::size_t authority_begin = 7U;
    const std::size_t slash = url.find('/', authority_begin);
    const std::string authority =
        slash == std::string::npos ? url.substr(authority_begin)
                                   : url.substr(authority_begin, slash - authority_begin);
    if (authority.empty()) {
        error = "URL 缺少主机名";
        return false;
    }
    if (authority.find('@') != std::string::npos) {
        error = "URL 不允许携带 userinfo（user:pass@host）";
        return false;
    }
    std::string port_text;
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        host = authority.substr(0, colon);
        port_text = authority.substr(colon + 1U);
    } else {
        host = authority;
    }
    if (host.empty()) {
        error = "URL 主机名为空";
        return false;
    }
    if (!port_text.empty()) {
        char* end = nullptr;
        const long parsed = std::strtol(port_text.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || parsed <= 0 || parsed > 65535) {
            error = "URL 端口非法: " + port_text;
            return false;
        }
        port = static_cast<std::uint16_t>(parsed);
    } else {
        port = 80;
    }
    path = slash == std::string::npos ? "/" : url.substr(slash);
    return true;
}

HttpResult HttpGet(const std::string& url, std::chrono::milliseconds timeout,
                   std::size_t max_bytes) {
    HttpResult result;
    const auto started = Clock::now();

    std::string host;
    std::string path;
    std::uint16_t port = 80;
    std::string parse_error;
    if (!ParseHttpUrl(url, host, port, path, parse_error)) {
        result.error = parse_error;
        result.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                Clock::now() - started)
                                .count();
        return result;
    }

    // Client 的 timeout 同时覆盖 connect / send / recv；每个请求独占一个实例，
    // 避免 keep-alive 连接在 500ms 轮询里被跨线程复用。
    go2cpp::http::Client client(timeout);
    const go2cpp::http::Result response = client.get(url);
    result.elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started)
            .count();
    if (!response.ok() || !response.response) {
        result.error = response.message.empty()
                           ? ("HTTP 传输失败（error=" +
                              std::to_string(static_cast<int>(response.error)) + "）")
                           : response.message;
        return result;
    }
    result.ok = true;
    result.status = static_cast<int>(response.response->status);
    result.content_type = response.response->header.get("Content-Type");
    result.body = response.response->body;
    if (result.body.size() > max_bytes) {
        result.body = TruncateUtf8(result.body, max_bytes);
        result.truncated = true;
    }
    return result;
}

// ---------------------------------------------------------------------------
// 文件 / 进程
// ---------------------------------------------------------------------------

std::string ReadFileLimited(const std::string& path, std::size_t max_bytes,
                            std::string& error, bool& truncated) {
    truncated = false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        error = "文件不存在: " + path;
        return {};
    }
    if (!std::filesystem::is_regular_file(path, ec)) {
        error = "不是普通文件: " + path;
        return {};
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "打开失败: " + path;
        return {};
    }
    std::string content;
    content.resize(max_bytes);
    input.read(content.data(), static_cast<std::streamsize>(max_bytes));
    const std::streamsize got = input.gcount();
    content.resize(static_cast<std::size_t>(got));
    if (!input.eof()) {
        truncated = true;
    }
    return content;
}

std::string ReadProcFile(const std::string& path) {
    std::string error;
    bool truncated = false;
    return ReadFileLimited(path, 256 * 1024, error, truncated);
}

std::string ExecutablePath() {
    std::array<char, PATH_MAX> buffer{};
    const ssize_t count = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1U);
    if (count <= 0) {
        return {};
    }
    buffer[static_cast<std::size_t>(count)] = '\0';
    return buffer.data();
}

std::string RepoRoot() {
    std::string root = DEMO02_REPO_ROOT;
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(root, ec);
    if (!ec) {
        root = canonical.string();
    }
    return root;
}

std::string ResolveRepoPath(const std::string& repo_root, std::string_view relative,
                            std::string& error) {
    const std::string raw = Trim(relative);
    if (raw.empty()) {
        error = "path 不能为空";
        return {};
    }
    if (raw.find('\0') != std::string::npos) {
        error = "path 含 NUL 字节";
        return {};
    }
    std::error_code ec;
    const auto root = std::filesystem::weakly_canonical(repo_root, ec);
    if (ec) {
        error = "仓库根不可解析: " + repo_root;
        return {};
    }
    const auto candidate = std::filesystem::weakly_canonical(root / raw, ec);
    if (ec) {
        error = "路径不可解析: " + raw;
        return {};
    }
    const std::string root_text = root.string();
    const std::string candidate_text = candidate.string();
    if (candidate_text != root_text &&
        !StartsWith(candidate_text, root_text + "/")) {
        error = "路径越界（不在仓库根内）: " + raw;
        return {};
    }
    return candidate_text;
}

ProcessResult RunShell(const std::string& command, std::chrono::milliseconds timeout,
                       std::size_t max_out) {
    ProcessResult result;
    const auto started = Clock::now();

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        result.err = std::string("pipe() 失败: ") + std::strerror(errno);
        if (out_pipe[0] >= 0) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
        }
        return result;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        result.err = std::string("fork() 失败: ") + std::strerror(errno);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        return result;
    }

    if (pid == 0) {
        // 子进程：stdin 接 /dev/null（避免命令偷读 MCP 的 stdin），
        // stdout/stderr 各接一个管道。
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
        }
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        ::execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        std::fprintf(stderr, "exec /bin/sh 失败: %s\n", std::strerror(errno));
        ::_exit(127);
    }

    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    SetNonBlocking(out_pipe[0]);
    SetNonBlocking(err_pipe[0]);

    const auto deadline = started + timeout;
    bool out_eof = false;
    bool err_eof = false;
    int status = 0;
    bool reaped = false;

    while (!reaped) {
        if (!out_eof) {
            out_eof = !DrainFd(out_pipe[0], result.out, max_out, result.out_truncated);
        }
        if (!err_eof) {
            err_eof = !DrainFd(err_pipe[0], result.err, max_out, result.err_truncated);
        }

        const pid_t wait_result = ::waitpid(pid, &status, WNOHANG);
        if (wait_result == pid) {
            reaped = true;
            break;
        }
        if (wait_result < 0 && errno != EINTR) {
            result.err += "\nwaitpid() 失败: ";
            result.err += std::strerror(errno);
            break;
        }

        if (Clock::now() >= deadline) {
            result.timed_out = true;
            ::kill(pid, SIGKILL);
            // 等 SIGKILL 生效，避免僵尸进程。
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            reaped = true;
            break;
        }

        // 两个管道都 EOF 但子进程还没退出：说明进程已关标准流，仍要等退出。
        if (out_eof && err_eof) {
            const int remaining = RemainingMs(deadline);
            if (remaining <= 0) {
                result.timed_out = true;
                ::kill(pid, SIGKILL);
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
                }
                reaped = true;
                break;
            }
            // 阻塞式 waitpid 会阻塞整个 server，最多等 remaining 毫秒；
            // 这里用 sleep + 轮询保持对 Ctrl+C 的响应性。
            struct timespec sleep_time {
                0, std::min<long>(remaining, 20) * 1000000L
            };
            ::nanosleep(&sleep_time, nullptr);
            continue;
        }

        struct pollfd fds[2] = {{out_pipe[0], POLLIN, 0}, {err_pipe[0], POLLIN, 0}};
        const int wait_ms = std::min(RemainingMs(deadline), 50);
        ::poll(fds, 2, wait_ms);
    }

    // 收尾：把管道里剩余的数据读干净（子进程已退出，read 会返回 EOF）。
    if (!out_eof) {
        DrainFd(out_pipe[0], result.out, max_out, result.out_truncated);
    }
    if (!err_eof) {
        DrainFd(err_pipe[0], result.err, max_out, result.err_truncated);
    }
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);

    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_code = 128 + WTERMSIG(status);
    }
    result.ok = true;
    result.duration_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started)
            .count();
    return result;
}

int CurrentThreadCount() {
    const std::string status = ReadProcFile("/proc/self/status");
    return static_cast<int>(ProcStatusNumber(status, "Threads"));
}

std::uint64_t CurrentRssKib() {
    const std::string status = ReadProcFile("/proc/self/status");
    return ProcStatusNumber(status, "VmRSS");
}

}  // namespace demo02
