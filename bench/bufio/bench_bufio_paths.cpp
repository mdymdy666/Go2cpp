// bufio 路径级微基准：给 objdump / cachegrind 提供稳定的 noinline 入口。
// 编译（WSL，真树根目录）：
//   g++ -O3 -DNDEBUG -Iinclude bench/bufio/bench_bufio_paths.cpp \
//       -L.build-buf9 -lgo2cpp_error -Wl,-rpath,$PWD/.build-buf9 -o /tmp/bench_paths
// 运行：/tmp/bench_paths read 200000 | lines 100000 | peek 200000
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/bufio/bufio.hpp"

namespace streams = go2cpp::streams;
using namespace go2cpp::bufio;

namespace {

struct MemSource {
    std::string data;
    std::size_t position{0};

    streams::ReadResult Read(char* out, std::size_t n) {
        if (position >= data.size()) {
            return {0, streams::IoEof()};
        }
        const std::size_t take = std::min(n, data.size() - position);
        std::memcpy(out, data.data() + position, take);
        position += take;
        return {take, {}};
    }
};

std::string BuildLines(int count) {
    std::string text;
    text.reserve(static_cast<std::size_t>(count) * 16);
    static constexpr char kLine[] = "0000000 payload\n";
    for (int i = 0; i < count; ++i) {
        text.append(kLine, sizeof(kLine) - 1);
    }
    return text;
}

}  // namespace

// 每个入口独立成符号，objdump --disassemble=<name> 可精确数指令。
extern "C" __attribute__((noinline)) std::size_t bufio_read_path(
    Reader<MemSource>* reader, std::uint8_t* out, std::size_t n) {
    return reader->Read(ByteSpan(out, n));
}

extern "C" __attribute__((noinline)) std::size_t bufio_peek_path(
    Reader<MemSource>* reader, std::size_t n) {
    Result<ByteSpan> span = reader->Peek(n);
    return span.ok() ? span.Value().size() : 0;
}

extern "C" __attribute__((noinline)) std::size_t bufio_lines_path(
    Reader<MemSource>* reader, std::size_t max_lines) {
    static std::vector<ByteSpan> lines;
    return reader->ReadLinesView(lines, max_lines);
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "read";
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 100000;
    const std::string text = BuildLines(std::max(rounds, 1000));
    MemSource source{text, 0};

    if (mode == "read") {
        Reader<MemSource> reader(source, 64 * 1024);
        std::uint8_t buffer[512];
        std::size_t total = 0;
        for (int i = 0; i < rounds; ++i) {
            total += bufio_read_path(&reader, buffer, sizeof(buffer));
        }
        std::printf("mode=read rounds=%d bytes=%zu\n", rounds, total);
    } else if (mode == "peek") {
        Reader<MemSource> reader(source, 64 * 1024);
        std::size_t total = 0;
        for (int i = 0; i < rounds; ++i) {
            total += bufio_peek_path(&reader, 512);
            reader.Discard(512);
        }
        std::printf("mode=peek rounds=%d bytes=%zu\n", rounds, total);
    } else {
        Reader<MemSource> reader(source, 64 * 1024);
        std::size_t total = 0;
        int calls = 0;
        int lines = 0;
        while (lines < rounds) {
            const std::size_t got = bufio_lines_path(&reader, 64);
            ++calls;
            if (got == 0) {
                const auto line = reader.ReadLine();
                if (!line.ok()) {
                    break;
                }
                ++lines;
                continue;
            }
            lines += static_cast<int>(got);
            total += got;
        }
        std::printf("mode=lines rounds=%d lines=%d calls=%d\n", rounds, lines,
                    calls);
    }
    return 0;
}
