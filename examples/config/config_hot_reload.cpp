/**
 * @file examples/config/config_hot_reload.cpp
 * @brief config 模块最小可运行示例：`ConfigVar<T>` + INI 加载 + 文件监听热更新。
 *
 * 运行流程（正常输出三行）：
 *   1. `LoadFromFile` 把 INI 中的 `demo.port`/`demo.name` 应用到已注册变量；
 *   2. 监听器打印 `demo.port` 从默认值变为 9301；
 *   3. `StartWatcher` 后改写同一文件，约 50~200 ms 内打印 `9301 -> 9311`。
 *
 * 说明：示例只用公开头文件；`Config::StartWatcher` 以 50 ms 轮询同一路径，
 * 演示「进程不重启、配置生效」。
 */
#include "go2cpp/config/config.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

constexpr int kInitialPort = 9301;
constexpr int kReloadedPort = 9311;

/// 以截断方式写一份最小 INI；两次写入的长度不同，保证文件指纹一定变化。
bool WriteIni(const std::string &path, int port) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    out << "[demo]\nport = " << port << "\nname = go2cpp\n";
    return static_cast<bool>(out);
}

}  // namespace

int main() {
    const std::string path =
        (std::filesystem::temp_directory_path() / "go2cpp_config_example.ini").string();
    if (!WriteIni(path, kInitialPort)) {
        std::printf("写入临时 INI 失败: %s\n", path.c_str());
        return 1;
    }

    auto &config = go2cpp::config::Config::Instance();
    auto port = config.Lookup<int>("demo.port", 1, "示例端口");
    auto name = config.Lookup<std::string>("demo.name", "unknown", "示例名称");
    port->SetValidator([](const int &value, std::string *error) {
        if (value > 0 && value < 65536) return true;
        if (error) *error = "port 超出 1..65535";
        return false;
    });
    port->AddListener([](const int &old_value, const int &new_value) {
        std::printf("listener: demo.port %d -> %d\n", old_value, new_value);
    });

    std::string error;
    if (!config.LoadFromFile(path, &error)) {
        std::printf("加载 INI 失败: %s\n", error.c_str());
        return 1;
    }
    std::printf("loaded: demo.name=%s demo.port=%d\n", name->GetValue().c_str(),
                port->GetValue());

    if (!config.StartWatcher(path, std::chrono::milliseconds(50), &error)) {
        std::printf("启动监听失败: %s\n", error.c_str());
        return 1;
    }
    // 先让监听线程完成首轮扫描，再写入不同长度的新值。
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (!WriteIni(path, kReloadedPort)) {
        std::printf("改写 INI 失败: %s\n", path.c_str());
        config.StopWatcher();
        return 1;
    }

    bool reloaded = false;
    for (int i = 0; i < 100 && !reloaded; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        reloaded = port->GetValue() == kReloadedPort;
    }
    config.StopWatcher();
    std::printf("reloaded: demo.port=%d ok=%d\n", port->GetValue(), reloaded ? 1 : 0);

    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return reloaded ? 0 : 1;
}
