// Go2Cpp encoding 模块最小示例：hex / base64 编码 + 解码往返，含大小写兼容。
//
// 编译（仓库根目录）：
//   mkdir -p .build-example-encoding && g++ -std=c++17 -O2 -Iinclude \
//     examples/encoding/hex_base64_demo.cpp src/encoding/hex.cpp \
//     src/encoding/base64.cpp src/error/legacy.cpp -pthread \
//     -o .build-example-encoding/hex_base64_demo
//   ./.build-example-encoding/hex_base64_demo
#include <cstdio>
#include <string>

#include "go2cpp/encoding/base64.hpp"
#include "go2cpp/encoding/hex.hpp"

int main() {
    using go2cpp::encoding::Hex;
    using go2cpp::encoding::RawURLEncoding;
    using go2cpp::encoding::StdEncoding;

    // 1) hex：编码恒为小写；解码接受大写、小写与混合大小写
    const std::string bytes("\xab\xcd\xef", 3);
    const std::string hex = Hex::EncodeToString(bytes);
    std::printf("hex = %s\n", hex.c_str());
    if (hex != "abcdef") {
        std::printf("MISMATCH: hex 编码\n");
        return 1;
    }
    const auto decoded = Hex::DecodeString("AbCdEf");
    if (!decoded || decoded.data != bytes) {
        std::printf("MISMATCH: hex 解码\n");
        return 1;
    }
    std::printf("hex round-trip ok\n");

    // 2) std base64：带 '=' 填充
    const std::string text = "hello";
    const std::string b64 = StdEncoding.EncodeToString(text);
    std::printf("base64 = %s\n", b64.c_str());
    if (b64 != "aGVsbG8=") {
        std::printf("MISMATCH: base64 编码\n");
        return 1;
    }
    const auto back = StdEncoding.DecodeString(b64);
    if (!back || back.data != text) {
        std::printf("MISMATCH: base64 解码\n");
        return 1;
    }
    std::printf("base64 round-trip ok\n");

    // 3) raw URL base64：无填充，'-'/'_' 字母表
    const std::string raw = RawURLEncoding.EncodeToString(std::string("\xfb\xff", 2));
    std::printf("rawurl = %s\n", raw.c_str());
    const auto raw_back = RawURLEncoding.DecodeString(raw);
    if (!raw_back || raw_back.data != std::string("\xfb\xff", 2)) {
        std::printf("MISMATCH: rawurl 解码\n");
        return 1;
    }
    std::printf("rawurl round-trip ok\n");
    std::printf("OK\n");
    return 0;
}
