// Go2Cpp os 模块最小示例：环境变量读写 + 整文件读写 + 临时文件清理。
//
// 编译（仓库根目录）：
// 编译命令见 examples/os/README.md（6 个源文件，含 config/reflect 传递依赖）。
//   ./.build-example-os/file_env_demo
#include <cstdio>
#include <optional>
#include <string>

#include "go2cpp/os/file.hpp"

namespace {

// 断言失败的统一出口：打印 MISMATCH 并返回 1，便于脚本按退出码判断。
int Fail(const char* what) {
    std::printf("MISMATCH: %s\n", what);
    return 1;
}

}  // namespace

int main() {
    using go2cpp::os::Getenv;
    using go2cpp::os::ReadFile;
    using go2cpp::os::Setenv;
    using go2cpp::os::WriteFile;

    // 1) 环境变量：Setenv 写入，Getenv 必须原样读回。
    constexpr char kEnvName[] = "GO2CPP_DEMO";
    constexpr char kEnvValue[] = "42";
    constexpr char kExpectedEnvValue[] = "42";
    if (!Setenv(kEnvName, kEnvValue).ok()) {
        return Fail("Setenv(GO2CPP_DEMO) 失败");
    }
    std::printf("setenv %s=%s ok\n", kEnvName, kEnvValue);

    const std::optional<std::string> env = Getenv(kEnvName);
    if (!env.has_value()) {
        return Fail("Getenv(GO2CPP_DEMO) 未取回值");
    }
    std::printf("getenv %s = %s\n", kEnvName, env->c_str());
    if (*env != kExpectedEnvValue) {
        return Fail("Getenv(GO2CPP_DEMO) 与写入值不一致");
    }

    // 2) 整文件写：WriteFile 创建并写入，返回状态必须成功。
    constexpr char kPath[] = "/tmp/go2cpp_os_demo.txt";
    const std::string content = "hello";
    if (!WriteFile(kPath, content).ok()) {
        return Fail("WriteFile(/tmp/go2cpp_os_demo.txt) 失败");
    }
    std::printf("writefile %s: %zu bytes\n", kPath, content.size());

    // 3) 整文件读：ReadFile 读回，逐字节比对内容与长度。
    std::string read_back;
    if (!ReadFile(kPath, &read_back).ok()) {
        return Fail("ReadFile(/tmp/go2cpp_os_demo.txt) 失败");
    }
    std::printf("readfile: %s (%zu bytes)\n", read_back.c_str(), read_back.size());
    if (read_back != content) {
        return Fail("ReadFile 内容与 WriteFile 写入不一致");
    }
    std::printf("content match\n");

    // 4) 清理临时文件：删除失败同样视为本轮示例失败，不留残留。
    if (std::remove(kPath) != 0) {
        return Fail("删除 /tmp/go2cpp_os_demo.txt 失败");
    }
    std::printf("removed %s\n", kPath);
    std::printf("OK\n");
    return 0;
}
