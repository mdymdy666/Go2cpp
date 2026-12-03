// Go2Cpp 抖音 —— 会话、限流与账号锁定（S2.1/S9.1/S9.4）。
//
// 设计取舍：
//   * token 是**无状态 HMAC 签名**（uid|exp|jti + HMAC-SHA256），服务端只保存
//     已吊销的 jti 集合——重启后签名仍有效（同一 auth_secret），但吊销记录丢失，
//     这是单机演示可接受的边界（README 已注明）。
//   * 限流是**固定窗口**（不是严格令牌桶）：实现简单、内存有界，超限返回
//     429 + Retry-After；窗口与阈值可配（config.ini 的 auth_* 项）。
//   * 账号锁定按 user_id 计：连续 5 次密码错 → 锁 15 分钟；成功登录清零。
//   * bento 请求 DTO 没有 peer 地址，IP 维度用 X-Forwarded-For 首值，
//     缺省回落 127.0.0.1（单机/本机演示；部署到反代后由反代写入 XFF）。
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "go2cpp/sync.hpp"

namespace douyin {

struct RateLimitResult {
    bool allowed = true;
    int retry_after = 0;  ///< 超限时建议的 Retry-After 秒数（至少 1）。
};

struct TokenView {
    std::int64_t user_id = 0;
    std::int64_t expires_at = 0;
    std::string nonce;
};

class AuthService final {
public:
    struct Options {
        std::string secret = "douyin-dev-secret-change-me";
        int token_ttl_seconds = 24 * 60 * 60;
        int login_limit_per_minute = 5;
        int register_limit_per_minute = 5;
        int upload_limit_per_hour = 10;
        int comment_limit_per_minute = 30;
        int max_login_failures = 5;
        int lock_seconds = 15 * 60;
    };

    AuthService() : AuthService(Options{}) {}
    explicit AuthService(Options options);

    /// @brief 签发 token（uid|exp|nonce 的 base64url + HMAC）。
    std::string IssueToken(std::int64_t user_id);

    /// @brief 校验签名/过期/吊销；失败返回 nullopt。
    std::optional<TokenView> VerifyToken(std::string_view token) const;

    /// @brief 吊销 token（登出）。已过期/非法 token 也返回 false。
    bool RevokeToken(std::string_view token);

    /// @brief 吊销该用户的**全部** token（改密/全端登出/注销，需求 1.4）。
    /// @details token 的 nonce 带「用户 token 版本」前缀，递增版本后旧 token
    ///          在 VerifyToken 里被判定为过期；版本表在内存中（与现有吊销记录
    ///          同一边界：重启后失效，README 已注明）。
    void RevokeUserTokens(std::int64_t user_id);

    /// @brief 从 Authorization: Bearer 中提取并校验 token。
    std::optional<TokenView> Authenticate(std::string_view authorization) const;

    /// @brief 固定窗口限流；key 建议带命名空间（如 "login:127.0.0.1"）。
    RateLimitResult Allow(std::string_view key, int limit, int window_seconds);

    /// @brief 记录一次密码错误；返回 >0 表示本次触发锁定，值为锁定剩余秒。
    int RecordLoginFailure(std::int64_t user_id);

    /// @brief 查询是否锁定；锁定返回 true 并写 retry_after。
    bool IsLocked(std::int64_t user_id, int* retry_after) const;

    /// @brief 登录成功清除失败计数与锁定。
    void ResetLoginFailures(std::int64_t user_id);

    /// @brief 便捷限流：登录/注册/上传/评论（命名空间由调用方拼）。
    RateLimitResult AllowLogin(std::string_view client);
    RateLimitResult AllowRegister(std::string_view client);
    RateLimitResult AllowUpload(std::int64_t user_id);
    RateLimitResult AllowComment(std::int64_t user_id);

    /// @brief 客户端键：X-Forwarded-For 首值，缺省 127.0.0.1。
    static std::string ClientKey(const std::string& forwarded_for);

private:
    struct Bucket {
        std::int64_t window_start = 0;
        int count = 0;
    };
    struct LockState {
        int failures = 0;
        std::int64_t locked_until = 0;
    };

    void SweepLocked(std::int64_t now) const;

    Options m_options;
    mutable go2cpp::sync::Mutex m_mutex;
    mutable std::unordered_map<std::string, Bucket> m_buckets;
    mutable std::unordered_map<std::string, std::int64_t> m_revoked;  // nonce → exp
    mutable std::unordered_map<std::int64_t, std::int64_t> m_token_epoch;  // uid → 版本
    mutable std::unordered_map<std::int64_t, LockState> m_locks;
    mutable std::int64_t m_last_sweep = 0;
};

}  // namespace douyin
