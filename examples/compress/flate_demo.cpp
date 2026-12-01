// Go2Cpp compress 模块最小示例：flate 压缩 -> 解压 -> 字节级往返校验。
//
// 编译（仓库根目录）：
//   mkdir -p .build-example-compress && g++ -std=c++17 -O2 -Iinclude \
//     examples/compress/flate_demo.cpp src/compress/compress.cpp \
//     src/compress/deflater.cpp src/compress/inflater.cpp \
//     src/compress/errors.cpp src/error/legacy.cpp src/hash/crc32.cpp src/hash/hash.cpp -pthread \
//     -o .build-example-compress/flate_demo
//   ./.build-example-compress/flate_demo
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/compress/compress.hpp"

namespace {

class StringSource {
 public:
    explicit StringSource(std::string data) : m_data(std::move(data)) {}

    go2cpp::streams::ReadResult Read(char* buffer, std::size_t size) {
        if (m_offset >= m_data.size()) {
            return go2cpp::streams::ReadResult{0, go2cpp::streams::IoEof()};
        }
        const std::size_t take =
            std::min(size, m_data.size() - m_offset);
        std::memcpy(buffer, m_data.data() + m_offset, take);
        m_offset += take;
        return go2cpp::streams::ReadResult{take, {}};
    }

 private:
    std::string m_data;
    std::size_t m_offset{0};
};

class StringSink {
 public:
    go2cpp::streams::WriteResult Write(const char* data, std::size_t size) {
        m_data.append(data, size);
        return go2cpp::streams::WriteResult{size, {}};
    }
    const std::string& data() const noexcept { return m_data; }

 private:
    std::string m_data;
};

// 与 Go io.Copy 等价的抽干循环：读到 EOF 为止，非 EOF 错误返回 false。
bool Drain(go2cpp::compress::Flate::Reader<StringSource>& reader,
           std::string* output) {
    std::vector<std::uint8_t> buffer(4096);
    for (;;) {
        const std::size_t count = reader.Read(
            go2cpp::compress::ByteSpan(buffer.data(), buffer.size()));
        if (count > 0) {
            output->append(reinterpret_cast<const char*>(buffer.data()), count);
        }
        const auto& current = reader.Err();
        if (current) {
            return go2cpp::Is(current, go2cpp::streams::IoEof());
        }
    }
}

}  // namespace

int main() {
    using go2cpp::compress::Flate;

    // 输入：重复文本，压得动，结果确定（不依赖随机数）。
    std::string input;
    for (int i = 0; i < 128; ++i) {
        input += "Go2Cpp compress demo line ";
        input += std::to_string(i);
        input += "\n";
    }

    // 1) 压缩：level=6（默认），Write 满 + Close 收尾。
    constexpr int kLevel = 6;
    StringSink sink;
    {
        Flate::Writer<StringSink> writer(sink, kLevel);
        const std::size_t accepted = writer.Write(
            go2cpp::compress::AsBytes(input));
        if (accepted != input.size() || writer.Err()) {
            std::printf("MISMATCH: 压缩写入失败\n");
            return 1;
        }
        if (writer.Close()) {
            std::printf("MISMATCH: Close 返回错误\n");
            return 1;
        }
    }
    const std::string compressed = sink.data();

    // 2) 解压并逐字节比对。
    StringSource source(compressed);
    Flate::Reader<StringSource> reader(source);
    std::string decompressed;
    if (!Drain(reader, &decompressed)) {
        std::printf("MISMATCH: 解压返回非 EOF 错误\n");
        return 1;
    }

    const double ratio = input.empty()
                             ? 0.0
                             : static_cast<double>(compressed.size()) / input.size();
    std::printf("input=%zu compressed=%zu ratio=%.3f decompressed=%zu\n",
                input.size(), compressed.size(), ratio, decompressed.size());
    if (decompressed != input) {
        std::printf("MISMATCH: 解压结果与原文不一致\n");
        return 1;
    }
    if (compressed.size() >= input.size()) {
        std::printf("MISMATCH: 重复文本未被压缩\n");
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
