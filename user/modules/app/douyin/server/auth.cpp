#include "server/auth.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "server/security.h"

namespace douyin {

namespace {

/// @brief payload = "uid|exp|nonce"，用 '|' 分隔；uid/exp 必须是纯数字。
std::vector<std::string> Split(std::string_view text, char separator) {
    std::vector<std::string> parts;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = text.find(separator, begin);
        const std::size_t stop = end == std::string_view::npos ? text.size() : end;
        parts.emplace_back(text.substr(begin, stop - begin));
        if (end == std::string_view::npos) {
            break;
        }
        begin = end + 1;
    }
    return parts;
}

bool ParseInt64(std::string_view text, std::int64_t* value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const std::string copy(text);
    const long long parsed = std::strtoll(copy.c_str(), &end, 10);
    if (end == copy.c_str() || *end != '\0') {
        return false;
    }
    *value = static_cast<std::int64_t>(parsed);
    return true;
}

}  // namespace

AuthService::AuthService(Options options) : m_options(std::move(options)) {
    if (m_options.secret.empty()) {
        m_options.secret = "douyin-dev-secret-change-me";
    }
    if (m_options.token_ttl_seconds <= 0) {
        m_options.token_ttl_seconds = 24 * 60 * 60;
    }
    m_last_sweep = NowSeconds();
}

std::string AuthService::IssueToken(std::int64_t user_id) {
    const std::int64_t expires = NowSeconds() + m_options.token_ttl_seconds;
    std::int64_t epoch = 0;
    {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        epoch = m_token_epoch[user_id];
    }
    // nonce = "<epoch>-<随机>"：改密后 epoch 递增，旧 token 的版本落后即失效。
    const std::string nonce = std::to_string(epoch) + "-" + RandomHex(12);
    const std::string payload =
        std::to_string(user_id) + "|" + std::to_string(expires) + "|" + nonce;
    const std::string encoded = Base64UrlEncode(payload);
    return encoded + "." + HmacSha256Hex(m_options.secret, encoded);
}

std::optional<TokenView> AuthService::VerifyToken(std::string_view token) const {
    const auto dot = token.rfind('.');
    if (dot == std::string_view::npos || dot == 0) {
        return std::nullopt;
    }
    const std::string_view encoded = token.substr(0, dot);
    const std::string_view signature = token.substr(dot + 1);
    const std::string expected = HmacSha256Hex(m_options.secret, encoded);
    if (!ConstantTimeEquals(expected, signature)) {
        return std::nullopt;
    }
    const std::string payload = Base64UrlDecode(encoded);
    if (payload.empty()) {
        return std::nullopt;
    }
    const auto parts = Split(payload, '|');
    if (parts.size() != 3) {
        return std::nullopt;
    }
    TokenView view;
    if (!ParseInt64(parts[0], &view.user_id) || view.user_id <= 0 ||
        !ParseInt64(parts[1], &view.expires_at)) {
        return std::nullopt;
    }
    if (view.expires_at <= NowSeconds()) {
        return std::nullopt;
    }
    view.nonce = parts[2];
    if (view.nonce.empty()) {
        return std::nullopt;
    }
    // 账号安全（1.4）：改密/全端登出/注销后 token 版本递增，旧 token 全部失效。
    std::int64_t token_epoch = 0;
    const auto dash = view.nonce.find('-');
    if (dash != std::string::npos) {
        (void)ParseInt64(std::string_view(view.nonce).substr(0, dash), &token_epoch);
    }
    {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        const auto revoked = m_revoked.find(view.nonce);
        if (revoked != m_revoked.end() && revoked->second > NowSeconds()) {
            return std::nullopt;
        }
        const auto current = m_token_epoch.find(view.user_id);
        if (current != m_token_epoch.end() && current->second > token_epoch) {
            return std::nullopt;
        }
    }
    return view;
}

void AuthService::RevokeUserTokens(std::int64_t user_id) {
    std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
    ++m_token_epoch[user_id];
}

bool AuthService::RevokeToken(std::string_view token) {
    const auto view = VerifyToken(token);
    if (!view) {
        return false;
    }
    {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        m_revoked[view->nonce] = view->expires_at;
    }
    return true;
}

std::optional<TokenView> AuthService::Authenticate(std::string_view authorization) const {
    constexpr std::string_view kPrefix = "Bearer ";
    if (authorization.size() <= kPrefix.size() ||
        authorization.substr(0, kPrefix.size()) != kPrefix) {
        return std::nullopt;
    }
    std::string_view token = authorization.substr(kPrefix.size());
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) {
        token.remove_prefix(1);
    }
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) {
        token.remove_suffix(1);
    }
    if (token.empty()) {
        return std::nullopt;
    }
    return VerifyToken(token);
}

RateLimitResult AuthService::Allow(std::string_view key, int limit, int window_seconds) {
    // 压测模式：DOUYIN_RATE_LIMIT=0 时全部放行（默认不设置，生产行为不变）。
    static const bool kRateLimitDisabled = [] {
        const char* env = std::getenv("DOUYIN_RATE_LIMIT");
        return env != nullptr && std::string(env) == "0";
    }();
    if (kRateLimitDisabled) {
        return RateLimitResult{true, 0};
    }
    if (limit <= 0 || window_seconds <= 0) {
        return {};
    }
    const std::int64_t now = NowSeconds();
    std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
    SweepLocked(now);
    Bucket& bucket = m_buckets[std::string(key)];
    if (bucket.window_start == 0 || now - bucket.window_start >= window_seconds) {
        bucket.window_start = now;
        bucket.count = 0;
    }
    if (bucket.count >= limit) {
        RateLimitResult result;
        result.allowed = false;
        result.retry_after = static_cast<int>(
            std::max<std::int64_t>(1, bucket.window_start + window_seconds - now));
        return result;
    }
    ++bucket.count;
    return {};
}

int AuthService::RecordLoginFailure(std::int64_t user_id) {
    const std::int64_t now = NowSeconds();
    std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
    LockState& state = m_locks[user_id];
    ++state.failures;
    if (state.failures >= m_options.max_login_failures) {
        state.locked_until = now + m_options.lock_seconds;
        return m_options.lock_seconds;
    }
    return 0;
}

bool AuthService::IsLocked(std::int64_t user_id, int* retry_after) const {
    const std::int64_t now = NowSeconds();
    std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
    const auto found = m_locks.find(user_id);
    if (found == m_locks.end()) {
        return false;
    }
    if (found->second.locked_until > now) {
        if (retry_after != nullptr) {
            *retry_after = static_cast<int>(found->second.locked_until - now);
        }
        return true;
    }
    return false;
}

void AuthService::ResetLoginFailures(std::int64_t user_id) {
    std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
    m_locks.erase(user_id);
}

RateLimitResult AuthService::AllowLogin(std::string_view client) {
    return Allow("login:" + std::string(client), m_options.login_limit_per_minute, 60);
}

RateLimitResult AuthService::AllowRegister(std::string_view client) {
    return Allow("register:" + std::string(client),
                 m_options.register_limit_per_minute, 60);
}

RateLimitResult AuthService::AllowUpload(std::int64_t user_id) {
    return Allow("upload:" + std::to_string(user_id), m_options.upload_limit_per_hour,
                 60 * 60);
}

RateLimitResult AuthService::AllowComment(std::int64_t user_id) {
    return Allow("comment:" + std::to_string(user_id),
                 m_options.comment_limit_per_minute, 60);
}

std::string AuthService::ClientKey(const std::string& forwarded_for) {
    std::size_t comma = forwarded_for.find(',');
    std::string value = forwarded_for.substr(0, comma);
    const auto begin = value.find_first_not_of(" \t");
    if (begin == std::string::npos) {
        return "127.0.0.1";
    }
    const auto end = value.find_last_not_of(" \t");
    return value.substr(begin, end - begin + 1);
}

void AuthService::SweepLocked(std::int64_t now) const {
    if (now - m_last_sweep < 300) {
        return;
    }
    m_last_sweep = now;
    for (auto it = m_revoked.begin(); it != m_revoked.end();) {
        it = it->second <= now ? m_revoked.erase(it) : std::next(it);
    }
    for (auto it = m_locks.begin(); it != m_locks.end();) {
        if (it->second.locked_until != 0 && it->second.locked_until <= now) {
            it = m_locks.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_buckets.begin(); it != m_buckets.end();) {
        if (now - it->second.window_start > 3600) {
            it = m_buckets.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace douyin
