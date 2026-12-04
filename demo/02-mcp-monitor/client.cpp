/**
 * @file client.cpp
 * @brief agent 客户端实现：fork/exec + 双向管道 + 逐条 JSON-RPC 往返。
 */

#include "client.hpp"

#include "common.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace demo02 {
namespace {

/// 客户端读管道：按行切分，带 deadline。
class LineChannel {
public:
    LineChannel(int read_fd, int write_fd) : read_fd_(read_fd), write_fd_(write_fd) {}
    ~LineChannel() {
        if (read_fd_ >= 0) {
            ::close(read_fd_);
        }
        if (write_fd_ >= 0) {
            ::close(write_fd_);
        }
    }

    LineChannel(const LineChannel&) = delete;
    LineChannel& operator=(const LineChannel&) = delete;

    bool WriteLine(const std::string& line) {
        std::string payload = line;
        payload.push_back('\n');
        std::size_t offset = 0;
        while (offset < payload.size()) {
            const ssize_t count =
                ::write(write_fd_, payload.data() + offset, payload.size() - offset);
            if (count > 0) {
                offset += static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
                continue;
            }
            return false;
        }
        return true;
    }

    /// @brief 关闭写端：子进程读到 EOF 后退出。
    void CloseWrite() {
        if (write_fd_ >= 0) {
            ::close(write_fd_);
            write_fd_ = -1;
        }
    }

    /// @brief 读一行；超时/EOF 返回 false。
    bool ReadLine(std::string& line, int timeout_ms) {
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const std::size_t newline = buffer_.find('\n');
            if (newline != std::string::npos) {
                line = buffer_.substr(0, newline);
                buffer_.erase(0, newline + 1U);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (line.empty()) {
                    continue;
                }
                return true;
            }
            const int remaining = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                     Clock::now())
                    .count());
            if (remaining <= 0) {
                return false;
            }
            struct pollfd fd {
                read_fd_, POLLIN, 0
            };
            const int ready = ::poll(&fd, 1, std::min(remaining, 500));
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (ready == 0) {
                continue;
            }
            char chunk[4096];
            const ssize_t count = ::read(read_fd_, chunk, sizeof(chunk));
            if (count > 0) {
                buffer_.append(chunk, static_cast<std::size_t>(count));
                continue;
            }
            if (count == 0) {
                return false;
            }
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            return false;
        }
    }

private:
    int read_fd_{-1};
    int write_fd_{-1};
    std::string buffer_;
};

/// 一次 JSON-RPC 往返。
struct RpcExchange {
    bool transport_ok{false};
    json response;
    std::string error;
    std::int64_t elapsed_ms{0};
};

/// 发送请求并读取响应；请求里自动补 jsonrpc/id。
RpcExchange Call(LineChannel& channel, std::uint64_t id, const std::string& method,
                 json params, int timeout_ms) {
    RpcExchange result;
    json request = json::object();
    request["jsonrpc"] = "2.0";
    request["id"] = id;
    request["method"] = method;
    request["params"] = std::move(params);
    const auto started = Clock::now();
    if (!channel.WriteLine(
            request.dump(-1, ' ', false, json::error_handler_t::replace))) {
        result.error = "写管道失败";
        return result;
    }
    std::string line;
    if (!channel.ReadLine(line, timeout_ms)) {
        result.error = "等待响应超时（" + std::to_string(timeout_ms) + "ms）";
        return result;
    }
    result.elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started)
            .count();
    result.response = json::parse(line, nullptr, false);
    if (result.response.is_discarded() || !result.response.is_object()) {
        result.error = "响应不是合法 JSON: " + OneLine(line, 160);
        return result;
    }
    result.transport_ok = true;
    return result;
}

/// 从 tools/call 响应中取摘要文本。
std::string ResultText(const json& response) {
    if (!response.is_object()) {
        return {};
    }
    if (response.contains("error") && response["error"].is_object()) {
        return "error " + std::to_string(response["error"].value("code", 0)) + ": " +
               response["error"].value("message", "");
    }
    if (!response.contains("result") || !response["result"].is_object()) {
        return "（无 result）";
    }
    const json& result = response["result"];
    const bool is_error = result.value("isError", false);
    std::string text;
    if (result.contains("content") && result["content"].is_array() &&
        !result["content"].empty() && result["content"][0].is_object()) {
        text = result["content"][0].value("text", "");
    }
    return (is_error ? "[isError] " : "") + OneLine(text, 220);
}

/// 打印步骤标题。
void Step(int index, int total, const std::string& title) {
    std::printf("[client %d/%d] %s\n", index, total, title.c_str());
    std::fflush(stdout);
}

}  // namespace

int RunClient(const ClientOptions& options) {
    if (options.api_key.empty()) {
        std::fprintf(stderr, "[client] 缺少 API key（--api-key 或 MCP_API_KEY）\n");
        return 2;
    }
    std::string self_path = options.self_path.empty() ? ExecutablePath() : options.self_path;
    if (self_path.empty() || ::access(self_path.c_str(), X_OK) != 0) {
        std::fprintf(stderr, "[client] 无法执行自身二进制: %s\n",
                     self_path.empty() ? "(empty)" : self_path.c_str());
        return 2;
    }

    int to_child[2] = {-1, -1};
    int from_child[2] = {-1, -1};
    if (::pipe(to_child) != 0 || ::pipe(from_child) != 0) {
        std::fprintf(stderr, "[client] pipe() 失败: %s\n", std::strerror(errno));
        return 2;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        std::fprintf(stderr, "[client] fork() 失败: %s\n", std::strerror(errno));
        return 2;
    }

    if (pid == 0) {
        // 子进程：stdin/stdout 接管道；stderr 丢掉（客户端只显示自己的输出）。
        ::dup2(to_child[0], STDIN_FILENO);
        ::dup2(from_child[1], STDOUT_FILENO);
        const int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDERR_FILENO);
        }
        ::close(to_child[0]);
        ::close(to_child[1]);
        ::close(from_child[0]);
        ::close(from_child[1]);

        // key 只走环境变量，不出现在 argv（/proc/<pid>/cmdline 看不到）。
        ::setenv("MCP_API_KEY", options.api_key.c_str(), 1);
        const char* argv[] = {self_path.c_str(), "--stdio", nullptr};
        ::execv(self_path.c_str(), const_cast<char* const*>(argv));
        ::_exit(127);
    }

    ::close(to_child[0]);
    ::close(from_child[1]);
    LineChannel channel(from_child[0], to_child[1]);

    constexpr int kTotal = 6;
    int index = 0;
    int failures = 0;
    std::uint64_t next_id = 1;

    // 1) initialize：key 放在 params._meta.apiKey（MCP 扩展点）。
    {
        Step(++index, kTotal, "initialize（params._meta.apiKey）");
        json params = json::object();
        params["protocolVersion"] = std::string(kProtocolVersion);
        params["capabilities"] = json::object();
        params["clientInfo"] = json{{"name", "demo02-cpp-agent"},
                                    {"version", DEMO02_VERSION}};
        params["_meta"] = json{{"apiKey", options.api_key}};
        RpcExchange exchange = Call(channel, next_id++, "initialize", std::move(params), 8000);
        if (!exchange.transport_ok) {
            std::fprintf(stderr, "[client] initialize 失败: %s\n", exchange.error.c_str());
            return 1;
        }
        if (exchange.response.contains("error")) {
            const json& error = exchange.response["error"];
            std::fprintf(stderr, "[client] initialize 被拒绝: code=%d message=%s\n",
                         error.value("code", 0), error.value("message", "").c_str());
            return 1;
        }
        const json result = exchange.response.value("result", json::object());
        std::printf("  -> protocolVersion=%s server=%s\n",
                    result.value("protocolVersion", "?").c_str(),
                    result.contains("serverInfo")
                        ? result["serverInfo"].value("name", "?").c_str()
                        : "?");
        std::printf("  -> key 指纹: %s（客户端不回显明文）\n",
                    Fingerprint(options.api_key).c_str());
    }

    // 2) notifications/initialized（通知，无 id，不等响应）
    {
        json notification = json::object();
        notification["jsonrpc"] = "2.0";
        notification["method"] = "notifications/initialized";
        notification["params"] = json::object();
        channel.WriteLine(
            notification.dump(-1, ' ', false, json::error_handler_t::replace));
    }

    // 3) tools/list
    {
        Step(++index, kTotal, "tools/list");
        RpcExchange exchange = Call(channel, next_id++, "tools/list", json::object(), 5000);
        if (!exchange.transport_ok || exchange.response.contains("error")) {
            std::fprintf(stderr, "[client] tools/list 失败: %s\n",
                         exchange.transport_ok
                             ? exchange.response["error"].value("message", "").c_str()
                             : exchange.error.c_str());
            return 1;
        }
        const json tools = exchange.response["result"].value("tools", json::array());
        std::string names;
        for (const auto& tool : tools) {
            if (!names.empty()) {
                names += ", ";
            }
            names += tool.value("name", "?");
        }
        std::printf("  -> %zu 个工具: %s\n", tools.size(), names.c_str());
        if (tools.size() < 5) {
            std::printf("  -> 警告：期望 5 个工具，实际 %zu\n", tools.size());
        }
    }

    // 4) gmp_status（30201 不可用时是 isError，但协议层成功）
    {
        Step(++index, kTotal, "tools/call gmp_status {endpoint:/debug/scheduler}");
        RpcExchange exchange = Call(
            channel, next_id++, "tools/call",
            json{{"name", "gmp_status"},
                 {"arguments", json{{"endpoint", "/debug/scheduler"}}}},
            12000);
        if (!exchange.transport_ok) {
            std::fprintf(stderr, "[client] gmp_status 传输失败: %s\n",
                         exchange.error.c_str());
            ++failures;
        } else if (exchange.response.contains("error")) {
            std::fprintf(stderr, "[client] gmp_status 协议错误: %s\n",
                         exchange.response["error"].value("message", "").c_str());
            ++failures;
        } else {
            std::printf("  -> %s\n", ResultText(exchange.response).c_str());
        }
    }

    // 5) run_command
    {
        Step(++index, kTotal, "tools/call run_command {command:ls demo}");
        RpcExchange exchange = Call(
            channel, next_id++, "tools/call",
            json{{"name", "run_command"},
                 {"arguments", json{{"command", "ls demo"}}}},
            15000);
        if (!exchange.transport_ok || exchange.response.contains("error")) {
            std::fprintf(stderr, "[client] run_command 失败: %s\n",
                         exchange.transport_ok
                             ? exchange.response["error"].value("message", "").c_str()
                             : exchange.error.c_str());
            ++failures;
        } else {
            std::printf("  -> %s\n", ResultText(exchange.response).c_str());
        }
    }

    // 6) system_info
    {
        Step(++index, kTotal, "tools/call system_info");
        RpcExchange exchange = Call(
            channel, next_id++, "tools/call",
            json{{"name", "system_info"}, {"arguments", json::object()}}, 8000);
        if (!exchange.transport_ok || exchange.response.contains("error")) {
            std::fprintf(stderr, "[client] system_info 失败: %s\n",
                         exchange.transport_ok
                             ? exchange.response["error"].value("message", "").c_str()
                             : exchange.error.c_str());
            ++failures;
        } else {
            std::printf("  -> %s\n", ResultText(exchange.response).c_str());
        }
    }

    // 7) file_read
    {
        Step(++index, kTotal, "tools/call file_read {path:docs/demos/mcp-gmp.md}");
        RpcExchange exchange = Call(
            channel, next_id++, "tools/call",
            json{{"name", "file_read"},
                 {"arguments", json{{"path", "docs/demos/mcp-gmp.md"}}}},
            8000);
        if (!exchange.transport_ok || exchange.response.contains("error")) {
            std::fprintf(stderr, "[client] file_read 失败: %s\n",
                         exchange.transport_ok
                             ? exchange.response["error"].value("message", "").c_str()
                             : exchange.error.c_str());
            ++failures;
        } else {
            std::printf("  -> %s\n", ResultText(exchange.response).c_str());
        }
    }

    // 收尾：关闭 stdin 让子进程读到 EOF，等待退出。
    channel.CloseWrite();
    int status = 0;
    const auto wait_deadline = Clock::now() + std::chrono::seconds(5);
    for (;;) {
        const pid_t wait_result = ::waitpid(pid, &status, WNOHANG);
        if (wait_result == pid) {
            break;
        }
        if (wait_result < 0 && errno != EINTR) {
            break;
        }
        if (Clock::now() >= wait_deadline) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            break;
        }
        ::usleep(20000);
    }

    std::printf("[client] 完成：%d/%d 步骤成功%s\n", index - failures, index,
                failures == 0 ? "" : "（有失败项，见上）");
    return failures == 0 ? 0 : 1;
}

}  // namespace demo02
