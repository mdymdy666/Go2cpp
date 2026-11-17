// Logging 示例：默认配置、级别过滤、自定义 worker、自定义 Sink、轮转。
#include "go2cpp/logging/log.hpp"
#include "go2cpp/logging/rotate.hpp"

#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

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

    // 3) 自定义 Sink：CallbackSink 把日志收进内存，无需继承 LogSink 即可接第三方
    std::vector<std::string> collected;
    auto collect_sink = std::make_shared<go2cpp::log::CallbackSink>(
        [&collected](const go2cpp::log::LogRecord& /*record*/, std::string_view text) {
            collected.emplace_back(text.data(), text.size());
        });
    auto collect_worker = std::make_shared<go2cpp::log::LogItemWorker>(
        std::make_shared<go2cpp::log::MinimumLevelFilter>(Level::Info),
        std::make_shared<go2cpp::log::PatternFormatter>("[callback] {logger} {message}\n"),
        collect_sink);
    LoggerManager::Instance().ConfigureLogger("collect", Level::Info, /*propagate=*/false,
                                              {collect_worker});
    auto collect = GO2CPP_LOG_NAME("collect");
    GO2CPP_LOG_INFO(collect) << "callback sink line";
    for (const auto& line : collected) std::fputs(line.c_str(), stdout);

    // 4) 轮转：RotatingLogSink 按大小轮转（示例关掉 gzip 以便直接阅读归档）
    go2cpp::log::RotationOptions options;
    options.max_bytes = 4u * 1024u;  // 4 KiB 便于在小示例里触发轮转
    options.max_files = 3;
    options.compress = false;
    options.fsync_on_rotate = false;
    auto rotating = std::make_shared<go2cpp::log::RotatingLogSink>(
        "/tmp/go2cpp_log_demo/rotate.log", options);
    auto rotate_worker = std::make_shared<go2cpp::log::LogItemWorker>(
        std::make_shared<go2cpp::log::MinimumLevelFilter>(Level::Info),
        std::make_shared<go2cpp::log::PatternFormatter>("{message}\n"), rotating);
    LoggerManager::Instance().ConfigureLogger("rotate", Level::Info, /*propagate=*/false,
                                              {rotate_worker});
    auto rotate = GO2CPP_LOG_NAME("rotate");
    for (int i = 0; i < 200; ++i) {
        GO2CPP_LOG_INFO(rotate) << "rotate line " << i << " with some padding to fill the file";
    }
    rotating->file().RotateNow();  // 等价于 SIGHUP 手动轮转
    rotating->file().Flush();
    std::printf("[rotate] rotations=%llu accepted=%llu pending=%zu\n",
                static_cast<unsigned long long>(rotating->file().rotations()),
                static_cast<unsigned long long>(rotating->file().accepted_bytes()),
                rotating->file().pending_bytes());

    LoggerManager::Instance().Flush();
    std::printf("logging demo done; file=/tmp/go2cpp_log_demo/demo.log\n");
    return 0;
}
