/**
 * @file tools.hpp
 * @brief demo02 的五个 MCP 工具：gmp_status / run_command / system_info /
 *        file_read / http_get。
 *
 * ## 设计
 * - 工具只做「取数 + 校验 + 结构化」；协议分发、鉴权、历史记录都在
 *   `mcp_session.cpp`，因此这里的函数可以被 HTTP `/api/gmp` 直接复用；
 * - 每个工具返回 `ToolResult`：文本给 agent 读，`structured` 给 UI/断言读；
 * - 所有失败都是 `isError=true` 且 `structured.error_code` 带 JSON-RPC 语义码
 *   （-32602 参数/安全拒绝，-32000 依赖不可用），由 session 映射到协议层。
 *
 * ## 安全边界
 * | 工具 | 边界 |
 * |---|---|
 * | gmp_status | 只 GET 30201 的五个只读端点，超时 1.5s，正文 8 KiB 截断 |
 * | run_command | 前缀白名单 + shell 元字符禁用 + 10s 超时 + 64 KiB 截断 |
 * | system_info | 只读 `/proc/self` 与系统只读文件，不接受参数 |
 * | file_read | 只读 `docs/demos/` 下的文件，realpath + 前缀校验防穿越 |
 * | http_get | 只允许 http://，禁 userinfo/云元数据地址，超时 5s |
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

#include "common.hpp"

#include "mcp/protocol/types.hpp"
#include "mcp/server/registry.hpp"

namespace demo02 {

/// 工具集合的构造参数。
struct ToolOptions {
    std::string repo_root;                      ///< 真树根（file_read 用）
    std::string gmp_base{"http://127.0.0.1:30201"};  ///< GMP debug 面
    std::size_t max_text_bytes{kMaxToolTextBytes};   ///< 工具文本上限
};

/**
 * @brief 五个工具的集合。
 *
 * 线程安全：gmp_status 有 800ms 缓存（mutex 保护），其余工具无共享可变状态，
 * 可被多个 HTTP worker / stdio 线程并发调用。
 */
class ToolSet {
public:
    explicit ToolSet(ToolOptions options);

    /// @brief 把五个工具注册进 MCP 注册表（名字、描述、inputSchema、handler）。
    void RegisterAll(go2cpp::mcp::Registry& registry);

    /// @brief 工具名列表（固定顺序，UI 卡片用）。
    static std::vector<std::string> Names();

    // ---- 直接调用入口（session 的 handler 与 HTTP /api/gmp 共用） ----

    /// @brief `gmp_status`：聚合 30201 的五个只读 debug 端点。
    go2cpp::mcp::ToolResult GmpStatus(const go2cpp::mcp::ToolContext& context);

    /// @brief `run_command`：白名单前缀命令执行。
    go2cpp::mcp::ToolResult RunCommand(const go2cpp::mcp::ToolContext& context);

    /// @brief `system_info`：/proc/self 与系统概况。
    go2cpp::mcp::ToolResult SystemInfo(const go2cpp::mcp::ToolContext& context);

    /// @brief `file_read`：读 docs/demos/** 下的文本文件。
    go2cpp::mcp::ToolResult FileRead(const go2cpp::mcp::ToolContext& context);

    /// @brief `http_get`：只读 GET 任意 http URL。
    go2cpp::mcp::ToolResult HttpGet(const go2cpp::mcp::ToolContext& context);

private:
    /// gmp_status 的实现：`only_endpoint` 为空表示五个全取。
    json GmpStatusJson(const std::string& only_endpoint, int timeout_ms, bool use_cache);

    /// 构造失败结果（文本 + structured.error_code）。
    static go2cpp::mcp::ToolResult Error(int error_code, std::string message);

    /// 构造成功结果（JSON 文本 + structured）。
    go2cpp::mcp::ToolResult Success(json payload) const;

    ToolOptions options_;

    /// gmp_status 的短缓存：500ms 的 UI 轮询不应把 30201 打成风扇。
    mutable std::mutex gmp_mutex_;
    json gmp_cache_;
    Clock::time_point gmp_cached_at_{};
};

/// @brief 把 `http://host:port/path` 摘要成 `host:port`（日志用）。
std::string EndpointHost(const std::string& url);

}  // namespace demo02
