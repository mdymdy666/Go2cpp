/**
 * @file client.hpp
 * @brief agent 侧 C++ 客户端：stdio 子进程 + JSON-RPC 2.0 真实交互。
 *
 * ## 链路
 * ```
 * ./demo02_mcp --client
 *   └─ fork/exec ./.build-gmp/demo02_mcp --stdio   （子进程，环境变量带 key）
 *        ├─ initialize（params._meta.apiKey）
 *        ├─ tools/list
 *        └─ tools/call × 4：gmp_status / run_command / system_info / file_read
 * ```
 * 客户端不直接调用 ToolSet，而是像真实 agent 一样走 stdio 协议，
 * 因此它能验证「鉴权 -> 工具发现 -> 调用 -> 结果」整条链路。
 *
 * ## 安全
 * key 只通过子进程环境变量 `MCP_API_KEY` 传递，**不出现在命令行**；
 * 子进程 stderr 重定向到 /dev/null，客户端自己的输出不含 key。
 */

#pragma once

#include <string>

namespace demo02 {

/// 客户端运行参数。
struct ClientOptions {
    std::string api_key;    ///< 与 server 一致的 key
    std::string self_path;  ///< 当前二进制路径（fork/exec 用）
    std::string repo_root;  ///< 真树根（子进程 file_read 用）
};

/**
 * @brief 运行 agent 客户端：启动 server 子进程、握手、列工具、调 4 个工具。
 * @return 0 全部步骤成功；1 有步骤失败；2 参数/进程创建失败
 */
int RunClient(const ClientOptions& options);

}  // namespace demo02
