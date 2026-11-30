// Go2Cpp 抖音 —— 无第三方依赖的密码学小工具（S9.1/S9.5）。
//
// 只实现本项目需要的三件事：
//   1. SHA-256（密码哈希：sha256$<salt>$<hex>，与 scripts/seed_data.py 一致）；
//   2. HMAC-SHA256（会话 token 签名，防篡改）；
//   3. base64url 编解码（token 载荷，不含 '='，可放 HTTP 头）。
// 不追求通用性：没有流式 API，也没有性能优化目标；正确性由 E2E 与已知向量
// 测试覆盖（见 scripts/smoke_http.sh 的 token 篡改用例）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace douyin {

/// @brief SHA-256 十六进制小写摘要（64 字符）。
std::string Sha256Hex(std::string_view data);

/// @brief HMAC-SHA256 十六进制小写摘要（64 字符）。
std::string HmacSha256Hex(std::string_view key, std::string_view data);

/// @brief 生成 n 字节随机数的十六进制串（2n 字符）。
std::string RandomHex(std::size_t bytes);

/// @brief 常量时间比较，避免签名/哈希比较被计时侧信道。
bool ConstantTimeEquals(std::string_view left, std::string_view right);

/// @brief base64url（无填充）编码。
std::string Base64UrlEncode(std::string_view data);

/// @brief base64url 解码；非法输入返回空串（调用方按失败处理）。
std::string Base64UrlDecode(std::string_view text);

/// @brief 生成密码哈希 `sha256$<salt>$<hex>`，salt 为 16 字节随机 hex。
std::string MakePasswordHash(std::string_view password);

/// @brief 校验密码；兼容 seed_data.py 生成的 `sha256$salt$hex`。
bool VerifyPassword(std::string_view password, std::string_view stored);

/// @brief 当前 Unix 秒。
std::int64_t NowSeconds();

/// @brief 管理员用户名白名单：环境变量 DOUYIN_ADMIN_USERS（逗号分隔），
///        默认 user01；空项/空白项被忽略，全空时回退 user01。
std::vector<std::string> AdminUsernames();

/// @brief username 是否在管理员白名单内。
bool IsAdminUsername(std::string_view username);

}  // namespace douyin
