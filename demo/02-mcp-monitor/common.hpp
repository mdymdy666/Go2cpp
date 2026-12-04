/**
 * @file common.hpp
 * @brief demo02 的公共基础设施：时间、字符串、摘要、HTTP GET、文件与进程工具。
 *
 * ## 这个模块为什么存在
 * demo02 同时有三种角色：stdio MCP server、30302 的 HTTP API/UI、以及
 * 通过管道驱动 server 的 C++ agent 客户端。三者都需要同一套「读文件、跑命令、
 * 发 HTTP 请求、做日志脱敏」的能力。如果各写一份，错误码、超时与截断策略就会
 * 分叉；集中到本文件后，工具层与 HTTP 层共享完全相同的行为。
 *
 * ## 边界
 * - 这里**不做 JSON-RPC 协议**（在 mcp_session.cpp）与**不做路由**（http_server.cpp）；
 * - 所有函数都不抛异常（除 `std::bad_alloc`），失败通过返回值/错误串表达；
 * - 所有会输出到日志的 key 都必须先经过 `MaskKey` / `Fingerprint`。
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace demo02 {

/// 全 demo 统一使用的 JSON 类型：与 mcp_core 的协议层保持同一实现。
using json = nlohmann::json;
/// 单调时钟：所有耗时统计都用它，避免系统时间被调整时出现负数。
using Clock = std::chrono::steady_clock;

/// demo 标识（写进 healthz / 进程标题 / 审计日志）。
inline constexpr std::string_view kDemoName = "02-mcp-monitor";
/// 业务端口：只占 30302，绝不碰 30080/39115/30200/30201/30301。
inline constexpr std::uint16_t kDefaultPort = 30302;
/// MCP 协议版本；与 docs/modules/mcp.md 和 docs/demos/mcp-gmp.md 一致。
inline constexpr std::string_view kProtocolVersion = "2025-06-18";
/// initialize 响应里的 serverInfo.name。
inline constexpr std::string_view kServerName = "go2cpp-mcp-monitor";
/// 被监控的 GMP 调试面地址（只读，30201 由 gmp_demo 提供）。
inline constexpr std::string_view kGmpBase = "http://127.0.0.1:30201";
/// 单次工具调用返回给 agent 的文本上限（防止把 UI/客户端撑爆）。
inline constexpr std::size_t kMaxToolTextBytes = 64 * 1024;
/// 工具输入参数里允许出现的 key 字段名（用于日志脱敏）。
inline constexpr std::string_view kApiKeyField = "apiKey";

// ---------------------------------------------------------------------------
// 时间与字符串
// ---------------------------------------------------------------------------

/// @brief 本地时间 `HH:MM:SS.mmm`（用于历史表与日志）。
std::string NowStamp();

/// @brief ISO-8601 本地时间（带毫秒与 +08:00 时区），用于 JSON 输出。
std::string IsoNow();

/// @brief Unix 毫秒时间戳。
std::int64_t NowUnixMs();

/// @brief 去掉首尾空白（空格、\t、\r、\n）。
std::string Trim(std::string_view input);

/// @brief ASCII 小写化（只处理 A-Z，避免 locale 依赖）。
std::string ToLower(std::string_view input);

/// @brief `input` 是否以 `prefix` 开头。
bool StartsWith(std::string_view input, std::string_view prefix);

/// @brief `input` 是否以 `suffix` 结尾。
bool EndsWith(std::string_view input, std::string_view suffix);

/// @brief `input` 是否包含子串 `needle`。
bool Contains(std::string_view input, std::string_view needle);

/// @brief 把字节数格式化为 `1.2 KiB` 这样的可读文本。
std::string FormatBytes(std::uint64_t bytes);

/// @brief 按 UTF-8 边界截断字符串（不产生半个字符）。
std::string TruncateUtf8(std::string_view input, std::size_t max_bytes);

/// @brief 把文本压成单行摘要（换行/制表替换为空格，最多 max_chars 字符）。
std::string OneLine(std::string_view input, std::size_t max_chars);

/// @brief 按 `\n` 切行，保留空行；去掉行尾 `\r`。
std::vector<std::string> SplitLines(std::string_view input);

// ---------------------------------------------------------------------------
// 密钥处理（安全边界：任何日志都不得出现明文 key）
// ---------------------------------------------------------------------------

/**
 * @brief SHA-256 十六进制摘要。
 *
 * 用自实现而不是 OpenSSL：demo 要能在只有 libstdc++ 的环境里编过，
 * 且这里只需要对短字符串做摘要，不需要流式/硬件加速。
 */
std::string Sha256Hex(std::string_view input);

/// @brief 日志友好的指纹：`sha256:` + 前 12 个十六进制字符。
std::string Fingerprint(std::string_view secret);

/**
 * @brief 掩码显示 key：保留首 2 位与末 2 位，中间固定 `****`。
 * @details 空串返回 `<empty>`；长度 <= 6 时只显示 `****`，避免短 key 被还原。
 */
std::string MaskKey(std::string_view key);

/**
 * @brief 常量时间字符串比较（避免按字节提前返回泄露长度信息）。
 * @return 完全相等返回 true。
 */
bool ConstantTimeEqual(std::string_view lhs, std::string_view rhs);

/**
 * @brief 递归脱敏 JSON 中的所有 `apiKey` / `key` 字段。
 * @param value 待脱敏的 JSON（就地修改）
 * @param secret 真实 key；提供时用掩码替换，空时统一替换为 `****`
 */
void RedactJson(json& value, std::string_view secret = {});

/// @brief 把参数 JSON 转成单行文本并脱敏（历史表/日志用）。
std::string RedactJsonDump(const json& value, std::string_view secret = {});

// ---------------------------------------------------------------------------
// URL / HTTP
// ---------------------------------------------------------------------------

/// @brief 一次 HTTP GET 的结果。
struct HttpResult {
    bool ok{false};                          ///< 传输成功且拿到响应
    int status{0};                           ///< HTTP 状态码；传输失败为 0
    std::string body;                        ///< 响应体（已按 max_bytes 截断）
    std::string content_type;                ///< Content-Type 头
    std::string error;                       ///< 失败原因（连接/解析/超时）
    std::int64_t elapsed_ms{0};              ///< 总耗时
    bool truncated{false};                   ///< body 是否被截断
};

/**
 * @brief 用基座 `go2cpp::http::Client` 发一次 GET。
 * @param url 形如 `http://127.0.0.1:30201/debug/scheduler`
 * @param timeout 连接/发送/接收的总 deadline
 * @param max_bytes 响应体上限（超出截断并置 truncated）
 * @return 结果；只要拿到响应，`ok` 即 true（4xx/5xx 仍算拿到响应）
 */
HttpResult HttpGet(const std::string& url,
                   std::chrono::milliseconds timeout = std::chrono::milliseconds(1500),
                   std::size_t max_bytes = 256 * 1024);

/// @brief 解析 `http://host[:port]/path`；失败返回 false 并写 error。
bool ParseHttpUrl(const std::string& url, std::string& host, std::uint16_t& port,
                  std::string& path, std::string& error);

// ---------------------------------------------------------------------------
// 文件 / 进程
// ---------------------------------------------------------------------------

/**
 * @brief 读取普通文件，最多 max_bytes 字节。
 * @param path 绝对路径
 * @param max_bytes 上限；文件更大时截断并置 truncated
 * @param[out] error 失败原因（打开/读取/不是普通文件）
 * @param[out] truncated 是否截断
 */
std::string ReadFileLimited(const std::string& path, std::size_t max_bytes,
                            std::string& error, bool& truncated);

/// @brief 读取 `/proc` 下的文本文件（失败返回空串，不报错）。
std::string ReadProcFile(const std::string& path);

/// @brief 当前进程的可执行文件绝对路径（读 `/proc/self/exe`）。
std::string ExecutablePath();

/// @brief 编译期注入的仓库根（`DEMO02_REPO_ROOT`），运行期做一次 realpath。
std::string RepoRoot();

/// @brief 把相对仓库根的路径规范化成绝对路径；越界/不存在返回空串并写 error。
std::string ResolveRepoPath(const std::string& repo_root, std::string_view relative,
                            std::string& error);

/// @brief 一次 shell 命令执行结果（白名单工具 run_command 用）。
struct ProcessResult {
    bool ok{false};               ///< fork/exec 成功（不含退出码非 0）
    int exit_code{-1};            ///< 子进程退出码；被信号杀死时为 128+signo
    bool timed_out{false};        ///< 是否因超时被 SIGKILL
    std::string out;              ///< stdout（最多 max_out 字节）
    std::string err;              ///< stderr（最多 max_out 字节）
    bool out_truncated{false};    ///< stdout 是否被截断
    bool err_truncated{false};    ///< stderr 是否被截断
    std::int64_t duration_ms{0};  ///< 总耗时
};

/**
 * @brief 用 `/bin/sh -c` 执行命令，带超时与输出上限。
 * @param command 完整命令行（调用方负责白名单/元字符校验）
 * @param timeout 超时；超时后 SIGKILL
 * @param max_out 单个流的最大捕获字节数
 * @return 结果；`ok` 仅表示进程成功创建
 */
ProcessResult RunShell(const std::string& command,
                       std::chrono::milliseconds timeout = std::chrono::milliseconds(10000),
                       std::size_t max_out = 32 * 1024);

/// @brief 当前进程的线程数（读 `/proc/self/status` 的 Threads）。
int CurrentThreadCount();

/// @brief 当前进程常驻内存 KiB（读 `/proc/self/status` 的 VmRSS）。
std::uint64_t CurrentRssKib();

}  // namespace demo02
