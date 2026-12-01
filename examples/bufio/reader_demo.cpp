// Go2Cpp bufio 模块最小示例：Reader::ReadLine 与 Scanner 两种逐行读法。
//
// 编译（仓库根目录）：
//   mkdir -p .build-example-bufio && g++ -std=c++17 -O2 -Iinclude \
//     examples/bufio/reader_demo.cpp src/bufio/bufio.cpp src/error/legacy.cpp -pthread \
//     -o .build-example-bufio/reader_demo
//   ./.build-example-bufio/reader_demo
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "go2cpp/bufio/bufio.hpp"

namespace {

// 内存源：只实现 Read(char*, size_t)，模拟 Go 的 strings.Reader。
struct MemorySource {
    std::string data;
    std::size_t position{0};

    explicit MemorySource(std::string text) : data(std::move(text)) {}

    go2cpp::streams::ReadResult Read(char* buffer, std::size_t size) {
        if (position >= data.size()) {
            return go2cpp::streams::ReadResult{0, go2cpp::streams::IoEof()};
        }
        const std::size_t take = std::min(size, data.size() - position);
        std::memcpy(buffer, data.data() + position, take);
        position += take;
        return go2cpp::streams::ReadResult{take, {}};
    }
};

}  // namespace

int main() {
    using go2cpp::bufio::Reader;
    using go2cpp::bufio::Scanner;

    // 1) Reader::ReadLine：CRLF 归一去 '\r'、空行保留、末尾换行后读 EOF
    {
        MemorySource source("name=douyin\r\n\nport=30080\r\n");
        Reader<MemorySource> reader(source, 16);
        std::string joined;
        int count = 0;
        for (;;) {
            const auto got = reader.ReadLine();
            if (!got.ok()) {
                break;
            }
            ++count;
            joined += got.Value() + "|";
        }
        std::printf("ReadLine count=%d lines=%s\n", count, joined.c_str());
        if (count != 3 || joined != "name=douyin||port=30080|") {
            std::printf("MISMATCH: ReadLine 结果与预期不一致\n");
            return 1;
        }
    }

    // 2) Scanner：默认按行切分，空行也是合法 token
    {
        MemorySource source("alpha\n\nbeta\r\ngamma");
        Scanner<MemorySource> scanner(source);
        std::string joined;
        int count = 0;
        while (scanner.Scan()) {
            ++count;
            joined += scanner.Text() + "/";
        }
        std::printf("Scanner count=%d tokens=%s err=%d\n", count, joined.c_str(),
                    scanner.Err() ? 1 : 0);
        if (count != 4 || joined != "alpha//beta/gamma/" || scanner.Err()) {
            std::printf("MISMATCH: Scanner 结果与预期不一致\n");
            return 1;
        }
    }

    std::printf("OK\n");
    return 0;
}
