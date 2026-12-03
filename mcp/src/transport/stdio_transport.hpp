/**
 * @file stdio_transport.hpp
 * @brief stdin/stdout 传输：最常用的 MCP 传输方式（客户端把服务端当子进程）。
 *
 * @details
 * 消息分隔符是换行（MCP stdio 规范：一条 JSON-RPC 消息一行，内容里不得出现
 * 裸换行——JSON 编码器保证这一点）。**stdout 只写协议帧**，日志一律走 stderr，
 * 否则客户端解析会被日志污染。
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "mcp/transport/transport.hpp"

namespace go2cpp::mcp {

class StdioTransport final : public ITransport {
public:
    StdioTransport() = default;
    ~StdioTransport() override;

    bool Start() override;
    void Stop() override;
    std::optional<std::string> ReadMessage() override;
    bool WriteMessage(std::string_view message) override;
    std::string Name() const override { return "stdio"; }

private:
    /// 唯一的 native 写线程：G 只把帧放进队列，fwrite/fflush 全部由它完成。
    /// stdio 进程没有 IOManager 驱动 epoll，G 直接写 FIFO 会被 hook park 后
    /// 无法唤醒（写者永久挂起）；native 线程走 BlockingRegion，不会 park。
    void WriterLoop();

    std::atomic<bool> m_stopped{false};
    std::atomic<bool> m_write_failed{false};
    /// 与条件变量绑定（等待只接受标准 mutex，基座无对应原语），保留并注明；
    /// 锁内只操作队列（纯内存），IO 已在 WriterLoop 锁外完成。
    std::mutex m_write_mutex;
    std::condition_variable m_write_cv;
    std::deque<std::string> m_write_queue;
    std::thread m_writer;
};

}  // namespace go2cpp::mcp
