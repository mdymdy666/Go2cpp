/**
 * @file stdio_transport.cpp
 * @brief stdio 传输实现：poll 驱动的行读取 + 加锁行写入。
 */

#include "stdio_transport.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <unistd.h>

namespace demo02 {

bool StdioTransport::Start() {
    stopped_.store(false, std::memory_order_relaxed);
    eof_.store(false, std::memory_order_relaxed);
    read_buffer_.clear();
    return true;
}

void StdioTransport::Stop() {
    stopped_.store(true, std::memory_order_relaxed);
}

std::optional<std::string> StdioTransport::ReadMessage() {
    for (;;) {
        // 1) 缓冲区里已有完整一行：直接交付。
        const std::size_t newline = read_buffer_.find('\n');
        if (newline != std::string::npos) {
            std::string line = read_buffer_.substr(0, newline);
            read_buffer_.erase(0, newline + 1U);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;  // 跳过空行
            }
            return line;
        }

        // 2) 单条消息超限：丢弃已缓冲内容，返回 nullopt 让上层记录错误。
        if (read_buffer_.size() > max_message_bytes_) {
            read_buffer_.clear();
            std::fprintf(stderr, "[demo02][stdio] 单条消息超过 %zu 字节，已丢弃\n",
                         max_message_bytes_);
            return std::nullopt;
        }

        // 3) EOF 且缓冲还有残留（没有换行结尾的最后一行）：交付残留。
        if (eof_.load(std::memory_order_relaxed)) {
            if (!read_buffer_.empty()) {
                std::string line = std::move(read_buffer_);
                read_buffer_.clear();
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                return line;
            }
            return std::nullopt;
        }
        if (stopped_.load(std::memory_order_relaxed)) {
            return std::nullopt;
        }

        // 4) 等 stdin 可读（200ms 轮询，保证 Stop() 能及时生效）。
        struct pollfd fd {
            STDIN_FILENO, POLLIN, 0
        };
        const int ready = ::poll(&fd, 1, 200);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::fprintf(stderr, "[demo02][stdio] poll(stdin) 失败: %s\n",
                         std::strerror(errno));
            return std::nullopt;
        }
        if (ready == 0) {
            continue;  // 超时，回到循环顶部检查停止标记
        }
        if ((fd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 &&
            (fd.revents & POLLIN) == 0) {
            eof_.store(true, std::memory_order_relaxed);
            continue;
        }

        char buffer[4096];
        const ssize_t count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        if (count > 0) {
            read_buffer_.append(buffer, static_cast<std::size_t>(count));
            continue;
        }
        if (count == 0) {
            eof_.store(true, std::memory_order_relaxed);
            continue;
        }
        if (errno == EINTR || errno == EAGAIN) {
            continue;
        }
        std::fprintf(stderr, "[demo02][stdio] read(stdin) 失败: %s\n",
                     std::strerror(errno));
        return std::nullopt;
    }
}

bool StdioTransport::WriteMessage(std::string_view message) {
    std::lock_guard<std::mutex> lock(write_mutex_);
    const std::size_t written =
        std::fwrite(message.data(), 1, message.size(), stdout);
    const bool newline_ok = std::fputc('\n', stdout) != EOF;
    const bool flush_ok = std::fflush(stdout) == 0;
    return written == message.size() && newline_ok && flush_ok;
}

}  // namespace demo02
