// Go2Cpp hash 模块最小示例：SHA-256 一次性摘要 + 流式摘要，与 FIPS 向量对拍。
//
// 编译（仓库根目录）：
//   mkdir -p .build-example-hash && g++ -std=c++17 -O2 -Iinclude \
//     examples/hash/sha256_demo.cpp src/hash/sha256.cpp src/hash/hash.cpp \
//     -pthread -o .build-example-hash/sha256_demo
//   ./.build-example-hash/sha256_demo
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/hash/sha256.hpp"

namespace {

// 摘要按小写十六进制输出（与 Go 的 hex.EncodeToString 一致）。
std::string ToHex(const std::uint8_t* data, std::size_t size) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 0x0F]);
    }
    return out;
}

}  // namespace

int main() {
    using go2cpp::hash::AsBytes;
    using go2cpp::hash::Sha256;

    // NIST/FIPS 180-4 标准向量：SHA-256("abc")
    constexpr char kAbcDigest[] =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

    // 1) 一次性摘要
    const std::string text = "abc";
    const auto digest = Sha256::Digest(AsBytes(text));
    const std::string hex = ToHex(digest.data(), digest.size());
    std::printf("sha256(\"abc\") = %s\n", hex.c_str());
    if (hex != kAbcDigest) {
        std::printf("MISMATCH: 与 FIPS 向量不一致\n");
        return 1;
    }

    // 2) 流式摘要：分两段 Write，结果必须与一次性摘要一致
    Sha256 streaming;
    streaming.Write(AsBytes(std::string_view("ab")));
    streaming.Write(AsBytes(std::string_view("c")));
    const std::vector<std::uint8_t> streamed = streaming.Sum();
    if (streamed.size() != digest.size() ||
        !std::equal(streamed.begin(), streamed.end(), digest.begin())) {
        std::printf("MISMATCH: 流式摘要与一次性摘要不一致\n");
        return 1;
    }
    std::printf("streaming hex = %s\n",
                ToHex(streamed.data(), streamed.size()).c_str());
    std::printf("OK\n");
    return 0;
}
