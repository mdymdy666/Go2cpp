/**
 * @file stdio_transport.hpp
 * @brief MCP stdio 传输：stdin 按行读、stdout 按行写（一行一条 JSON-RPC）。
 *
 * ## 为什么不用框架自带的 StdioTransport
 * 框架的 `StdioTransport` 在 `mcp/src/transport/stdio_transport.hpp`（私有头），
 * 且它的读循环被 `Server::Serve` 独占，demo 需要在「读一行」的粒度上做鉴权
 * 拦截与审计（错误 key 在进入协议层之前就要回 `-32001`），因此这里实现一个
 * 满足 `ITransport` 契约的轻量版本：
 * - 读侧用 `poll(2)` 200ms 轮询，`Stop()` 后最多 200ms 退出，不会卡死在 Ctrl+C；
 * - 写侧加锁并 `fflush`，保证多线程（HTTP 会话也能写）不交叉；
 * - 单条消息上限 1 MiB，超限返回 nullopt 并记录错误（防止内存被撑爆）。
 *
 * ## 边界
 * - `stdout` **只写协议帧**，日志一律走 `stderr`；
 * - 空行被忽略（某些客户端会在帧之间插空行）；
 * - 行尾 `\r` 会被去掉，兼容 Windows 客户端。
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>

#include "mcp/transport/transport.hpp"

namespace demo02 {

/// @brief 满足 MCP `ITransport` 契约的 stdio 实现。
class StdioTransport final : public go2cpp::mcp::ITransport {
public:
    StdioTransport() = default;
    ~StdioTransport() override = default;

    StdioTransport(const StdioTransport&) = delete;
    StdioTransport& operator=(const StdioTransport&) = delete;

    /// @brief 准备传输；stdio 无需额外资源，直接返回 true。
    bool Start() override;

    /// @brief 请求停止：置位标记并唤醒读循环。
    void Stop() override;

    /// @brief 阻塞读一条消息（不含换行）；EOF/停止返回 nullopt。
    std::optional<std::string> ReadMessage() override;

    /// @brief 写一条消息并追加换行；写失败返回 false。
    bool WriteMessage(std::string_view message) override;

    /// @brief 传输名（initialize 诊断 / 日志用）。
    std::string Name() const override { return "stdio"; }

    /// @brief 单条消息上限，默认 1 MiB。
    void set_max_message_bytes(std::size_t bytes) noexcept { max_message_bytes_ = bytes; }

    /// @brief 是否已观察到 EOF。
    bool eof() const noexcept { return eof_.load(std::memory_order_relaxed); }

private:
    std::atomic<bool> stopped_{false};
    std::atomic<bool> eof_{false};
    std::mutex write_mutex_;
    std::string read_buffer_;
    std::size_t max_message_bytes_{1024U * 1024U};
};

}  // namespace demo02
