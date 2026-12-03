/**
 * @file logger.cpp
 * @brief logger.h 的实现。
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include "logger.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

namespace chat {
namespace {

std::mutex g_log_mutex;
std::ofstream g_log_file;
std::atomic<LogLevel> g_min_level{LogLevel::kInfo};
bool g_file_ready = false;
/// 待写队列：LogMessage 锁内只入队（纯内存），cout/文件写由唯一的写者
/// 在锁外完成。G 心跳（PingLoop→LogInfo）在 stdout 管道写满时不再持锁
/// 阻塞，等待日志的 G 也不会被钉死 M。
std::deque<std::string> g_pending;
bool g_writing = false;
bool g_shutdown = false;

/// 等待当前写者退出：Init/Shutdown 要独占 g_log_file，必须先确认没有
/// 锁外写者。只在启动/退出路径调用（此时无并发日志洪峰）。
void WaitForWriterIdle() {
    std::unique_lock<std::mutex> lock(g_log_mutex);
    while (g_writing) {
        lock.unlock();
        std::this_thread::yield();
        lock.lock();
    }
}

LogLevel ParseLevel(const std::string& text) {
    if (text == "debug") return LogLevel::kDebug;
    if (text == "warn" || text == "warning") return LogLevel::kWarn;
    if (text == "error") return LogLevel::kError;
    return LogLevel::kInfo;
}

const char* LevelName(LogLevel level) {
    switch (level) {
        case LogLevel::kDebug: return "debug";
        case LogLevel::kInfo: return "info";
        case LogLevel::kWarn: return "warn";
        case LogLevel::kError: return "error";
    }
    return "unknown";
}

std::string NowStamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()) % 1000;
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &seconds) != 0) return {};
#else
    if (localtime_r(&seconds, &local) == nullptr) return {};
#endif
    char buffer[32];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local) == 0) return {};
    char suffix[8];
    std::snprintf(suffix, sizeof(suffix), ".%03d", static_cast<int>(millis.count()));
    return std::string(buffer) + suffix;
}

}  // namespace

bool InitLogger(const std::string& file_path, const std::string& level_text, std::string* error) {
    WaitForWriterIdle();
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_shutdown = false;
    g_min_level.store(ParseLevel(level_text), std::memory_order_release);
    g_log_file.close();
    g_log_file.open(file_path, std::ios::out | std::ios::app);
    g_file_ready = g_log_file.is_open();
    if (!g_file_ready) {
        if (error != nullptr) *error = "无法打开日志文件: " + file_path;
        return false;
    }
    return true;
}

void ShutdownLogger() {
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        g_shutdown = true;
    }
    WaitForWriterIdle();
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_pending.clear();
    if (g_file_ready) {
        g_log_file.flush();
        g_log_file.close();
        g_file_ready = false;
    }
}

void LogMessage(LogLevel level, const std::string& message) {
    if (static_cast<int>(level) < static_cast<int>(g_min_level.load(std::memory_order_acquire))) {
        return;
    }
    const std::string line = "[" + NowStamp() + "] [" + LevelName(level) + "] " + message + "\n";

    // 锁内只入队（纯内存）；若已有写者，本条由它按 FIFO 一并写出。
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (g_shutdown) {
            return;
        }
        g_pending.push_back(line);
        if (g_writing) {
            return;
        }
        g_writing = true;
    }

    // 锁外：唯一写者，按 FIFO 写完全部积压（含其他线程刚入队的）。
    // cout flush 阻塞时只 park 当前写者，不持有 g_log_mutex。
    for (;;) {
        std::string next;
        bool write_file = false;
        {
            std::lock_guard<std::mutex> lock(g_log_mutex);
            if (g_pending.empty() || g_shutdown) {
                g_writing = false;
                break;
            }
            next = std::move(g_pending.front());
            g_pending.pop_front();
            write_file = g_file_ready;
        }
        std::cout << next << std::flush;
        if (write_file && g_log_file.is_open()) {
            g_log_file << next << std::flush;
        }
    }
}

void LogDebug(const std::string& message) { LogMessage(LogLevel::kDebug, message); }
void LogInfo(const std::string& message) { LogMessage(LogLevel::kInfo, message); }
void LogWarn(const std::string& message) { LogMessage(LogLevel::kWarn, message); }
void LogError(const std::string& message) { LogMessage(LogLevel::kError, message); }

}  // namespace chat
