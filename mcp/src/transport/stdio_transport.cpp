/**
 * @file stdio_transport.cpp
 * @brief stdin/stdout 传输实现。
 */

#include "stdio_transport.hpp"

#include <cstdio>
#include <iostream>

namespace go2cpp::mcp {

StdioTransport::~StdioTransport() {
    {
        std::lock_guard<std::mutex> lock(m_write_mutex);
        m_stopped.store(true, std::memory_order_release);
    }
    m_write_cv.notify_all();
    if (m_writer.joinable()) {
        m_writer.join();
    }
}

bool StdioTransport::Start() {
    if (m_writer.joinable()) {
        return false;  // 已经在运行，避免重复起线程
    }
    m_stopped.store(false, std::memory_order_release);
    m_write_failed.store(false, std::memory_order_release);
    m_writer = std::thread([this] { WriterLoop(); });
    return true;
}

void StdioTransport::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_write_mutex);
        m_stopped.store(true, std::memory_order_release);
        m_write_queue.clear();
    }
    m_write_cv.notify_all();
}

std::optional<std::string> StdioTransport::ReadMessage() {
    std::string line;
    while (!m_stopped.load()) {
        if (!std::getline(std::cin, line)) {
            return std::nullopt;  // EOF：客户端关闭了管道
        }
        // 容忍空行（部分客户端在握手前后会多发换行）。
        if (!line.empty()) {
            return line;
        }
    }
    return std::nullopt;
}

bool StdioTransport::WriteMessage(std::string_view message) {
    // G 只入队（纯内存），由 native 写线程在锁外完成 fwrite/fflush。
    // **绝不能**在 G 里直接写 stdout：stdio 进程没有 IOManager 驱动 epoll，
    // G 写 FIFO 被 hook park 后无人唤醒，会把写者 Fiber 永久挂起；原实现
    // 还在 std::mutex 内做这个 IO，等待的 G 会进一步钉死 M。
    // 返回值语义：已入队返回 true；Stop/写失败后返回 false。
    {
        std::lock_guard<std::mutex> lock(m_write_mutex);
        if (m_stopped.load(std::memory_order_acquire) ||
            m_write_failed.load(std::memory_order_acquire)) {
            return false;
        }
        m_write_queue.emplace_back(message);
    }
    m_write_cv.notify_one();
    return true;
}

void StdioTransport::WriterLoop() {
    for (;;) {
        std::string frame;
        {
            std::unique_lock<std::mutex> lock(m_write_mutex);
            m_write_cv.wait(lock, [this] {
                return m_stopped.load(std::memory_order_acquire) || !m_write_queue.empty();
            });
            if (m_write_queue.empty()) {
                if (m_stopped.load(std::memory_order_acquire)) {
                    return;
                }
                continue;
            }
            frame = std::move(m_write_queue.front());
            m_write_queue.pop_front();
        }
        if (m_stopped.load(std::memory_order_acquire)) {
            continue;  // Stop 之后丢弃剩余帧，不再写 stdout
        }
        const std::size_t written = std::fwrite(frame.data(), 1, frame.size(), stdout);
        const int newline = std::fputc('\n', stdout);
        const int flushed = std::fflush(stdout);
        if (written != frame.size() || newline == EOF || flushed != 0) {
            m_write_failed.store(true, std::memory_order_release);
            return;
        }
    }
}

}  // namespace go2cpp::mcp
