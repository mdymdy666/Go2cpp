// Logging 示例：默认配置（控制台+文件）、级别过滤、自定义 worker。
#include "go2cpp/logging/log.hpp"

#include <cstdio>
#include <memory>

int main() {
    using go2cpp::log::Level;
    using go2cpp::log::LoggerManager;

    // 1) 全局默认：Info 级别、控制台 + 文件（目录不存在时自动创建）
    LoggerManager::Instance().Configure(
        Level::Info, /*stdout_enabled=*/true, "/tmp/go2cpp_log_demo", "demo.log",
        "{time} [{level}] {logger} {message}\n");

    auto logger = GO2CPP_LOG_NAME("demo");
    GO2CPP_LOG_INFO(logger) << "hello logging";
    GO2CPP_LOG_DEBUG(logger) << "this debug line is filtered by Info level";

    // 2) 自定义 worker：只把 Warn 及以上写到控制台，自定义格式
    auto worker = std::make_shared<go2cpp::log::LogItemWorker>(
        std::make_shared<go2cpp::log::MinimumLevelFilter>(Level::Warn),
        std::make_shared<go2cpp::log::PatternFormatter>("[custom] [{level}] {message}\n"),
        std::make_shared<go2cpp::log::StdoutSink>());
    LoggerManager::Instance().ConfigureLogger("custom", Level::Warn, /*propagate=*/false,
                                              {worker});
    auto custom = GO2CPP_LOG_NAME("custom");
    GO2CPP_LOG_WARN(custom) << "custom warn line";
    GO2CPP_LOG_INFO(custom) << "this info line is below custom level";

    LoggerManager::Instance().Flush();
    std::printf("logging demo done; file=/tmp/go2cpp_log_demo/demo.log\n");
    return 0;
}
