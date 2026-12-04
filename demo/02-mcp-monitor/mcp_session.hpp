/**
 * @file mcp_session.hpp
 * @brief MCP 会话层：鉴权、协议分发、审计与调用历史。
 *
 * ## 分层
 * ```
 * stdio / HTTP 入口
 *   └─ McpSession::Process(raw, source)
 *        ├─ 鉴权（initialize 必须带正确 apiKey；错误 -> -32001）
 *        ├─ 分发（mcp_core::Server::HandleMessage，纯函数）
 *        ├─ 审计（stderr + 内存环，key 只留指纹）
 *        └─ 历史（History，Web UI 的调用历史表）
 * ```
 *
 * ## 为什么鉴权包在协议层外面
 * `mcp_core::Server` 的 `initialize` 是纯协议实现，不带认证；MCP 规范把认证
 * 留给传输层（HTTP 用 Authorization，stdio 用进程环境）。本 demo 选择在
 * 「消息进入协议层之前」校验 `params.apiKey`，既满足 MCP 2025-06-18 的
 * `_meta` 扩展点，也让错误 key 的响应码严格是 `-32001`（而不是 -32602）。
 *
 * ## 会话状态
 * - stdio 是长连接：第一次 initialize 成功后，后续 tools 系列方法复用授权；
 * - HTTP 是无状态：每个请求都要带 `X-MCP-Key`（或 query `key=`），
 *   由 `HandleHttpLine` 独立校验。
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common.hpp"
#include "history.hpp"
#include "tools.hpp"

#include "mcp/server/registry.hpp"
#include "mcp/server/server.hpp"

namespace demo02 {

/// 审计日志：同时写 stderr 与内存环（Web UI 的「审计日志」面板）。
class AuditLog {
public:
    explicit AuditLog(std::size_t capacity = 300);

    /// @brief 追加一条；level ∈ info/warn/error。
    void Add(std::string level, std::string message);

    /// @brief `{"entries":[{time,level,message}...],"total":N}`。
    json ToJson(std::size_t limit = 100) const;

    /// @brief 最近条目（旧→新）。
    std::vector<std::string> Snapshot(std::size_t limit = 0) const;

    std::size_t size() const;

private:
    struct Entry {
        std::string time;
        std::string level;
        std::string message;
    };
    mutable std::mutex mutex_;
    std::deque<Entry> entries_;
    std::size_t capacity_;
};

/// 会话构造参数。
struct SessionOptions {
    std::string api_key;    ///< 启动时读取的 API key（内存中明文，仅用于常量时间比较）
    std::string repo_root;  ///< 真树根（file_read 用）
    std::string gmp_base;   ///< GMP debug 面（默认 30201）
    std::uint16_t port{kDefaultPort};  ///< HTTP 端口（status 展示用）
};

/**
 * @brief 一个进程内唯一的 MCP 会话。
 *
 * 线程安全：stdio 线程与多个 HTTP worker 可以并发调用 `Process`；内部对
 * 历史、审计、GMP 缓存分别加锁，协议分发本身依赖 mcp_core 的线程安全契约。
 */
class McpSession {
public:
    explicit McpSession(SessionOptions options);

    /// @brief 注册工具并构造 mcp_core::Server；失败返回 false 并写 error。
    bool Initialize(std::string& error);

    /**
     * @brief 处理一条 JSON-RPC 消息（stdio 长连接语义）。
     * @param raw 一行 JSON
     * @param source 历史来源
     * @return 需要写回的响应；通知返回 nullopt
     */
    std::optional<std::string> HandleStdioLine(const std::string& raw,
                                               EntrySource source = EntrySource::kStdio);

    /**
     * @brief HTTP 无状态入口：先校验 key，再处理消息。
     * @param raw JSON-RPC 文本
     * @param presented_key 请求携带的 key（header/query/body）
     * @param source 历史来源
     * @return JSON-RPC 响应文本（鉴权失败也是合法 JSON-RPC error）
     */
    std::string HandleHttpLine(const std::string& raw, std::string_view presented_key,
                               EntrySource source = EntrySource::kHttp);

    /// @brief 校验 key（常量时间比较）。
    bool CheckKey(std::string_view key) const;

    /// @brief 工具列表（`{"tools":[...]}`）。
    json ToolsJson() const;

    /// @brief 调用历史。
    json HistoryJson(std::size_t limit = 0) const;

    /// @brief 审计日志。
    json AuditJson(std::size_t limit = 100) const;

    /// @brief 服务状态（不含任何密钥明文）。
    json StatusJson() const;

    /// @brief GMP 摘要（直连 ToolSet，带 800ms 缓存；不写调用历史）。
    json GmpSummary();

    /// @brief 最近一次工具调用的耗时统计（status 用）。
    json StatsJson() const;

    /// @brief 清空历史与审计（不影响工具）。
    void ResetHistory();

    /// @brief 本会话使用的 API key 指纹（`sha256:...`）。
    std::string KeyFingerprint() const;

    /// @brief 端口（HTTP 层生成 URL 用）。
    std::uint16_t port() const noexcept { return options_.port; }

    /// @brief 仓库根。
    const std::string& repo_root() const noexcept { return options_.repo_root; }

    /// @brief 工具集合（HTTP /api/gmp 等直接复用）。
    ToolSet& tools() { return tools_; }

    /// @brief 历史（HTTP /api/history）。
    History& history() { return history_; }

    /// @brief 审计（HTTP /api/logs）。
    AuditLog& audit() { return audit_; }

    /// @brief 构造一个带自增 id 的 JSON-RPC 请求（HTTP -> 协议层复用）。
    std::string BuildRequest(const std::string& method, json params);

    /// @brief 直接解析响应文本里的 result/error（HTTP 层返回结构用）。
    static json ParseRpcResponse(const std::string& response_text);

private:
    /// 内部处理：`authorized` 表示调用方已完成鉴权（HTTP）或会话已授权（stdio）。
    std::optional<std::string> Process(const std::string& raw, EntrySource source,
                                       bool authorized, bool allow_key_in_request);

    /// 从 initialize 参数里提取 key（兼容 params.apiKey / params.meta / params._meta）。
    static std::string ExtractKey(const json& document);

    /// 记录一次 tools/call 或 initialize 的历史。
    void RecordHistory(EntryKind kind, EntrySource source, std::string tool,
                       std::string arguments, bool ok, int rpc_code,
                       std::string error, std::int64_t elapsed_ms,
                       std::string preview);

    /// 提取响应里的错误码与错误文本（响应可能是 result 或 error）。
    static void InspectResponse(const json& response, bool& ok, int& rpc_code,
                                std::string& error, std::string& preview);

    SessionOptions options_;
    ToolSet tools_;
    go2cpp::mcp::Registry registry_;
    std::unique_ptr<go2cpp::mcp::Server> server_;
    History history_;
    AuditLog audit_;
    std::atomic<bool> stdio_authorized_{false};
    std::atomic<std::uint64_t> rpc_id_{1};
    std::int64_t started_ms_{0};
    mutable std::mutex stats_mutex_;
    std::uint64_t total_calls_{0};
    std::uint64_t failed_calls_{0};
    std::int64_t total_elapsed_ms_{0};
};

/// @brief 把 `mcp::ToolResult` 转成 HTTP 层友好的 JSON。
json ToolResultToJson(const go2cpp::mcp::ToolResult& result);

}  // namespace demo02
