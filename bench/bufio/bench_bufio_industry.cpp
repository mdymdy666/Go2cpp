// bufio 工业对照（C++ 侧）：ours = go2cpp::bufio::Reader::ReadLine；
// glibc = FILE* + getline（作为 Rust BufReader 的替代：本机无 rustc）。
// 同一进程、同一份 1e6 行数据、5 轮由驱动脚本比较。
// 编译：g++ -O3 -DNDEBUG -Iinclude bench/bufio/bench_bufio_industry.cpp \
//          -L.build-buf9 -lgo2cpp_error -Wl,-rpath,$PWD/.build-buf9 -o /tmp/bench_ind
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/resource.h>

#include "go2cpp/bufio/bufio.hpp"

namespace streams = go2cpp::streams;
using namespace go2cpp::bufio;

namespace {

struct MemSource {
    std::string data;
    std::size_t position{0};
    std::size_t calls{0};

    streams::ReadResult Read(char* out, std::size_t n) {
        ++calls;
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

std::size_t PeakRssKib() {
    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
    return static_cast<std::size_t>(usage.ru_maxrss);
}

// fopencookie 读回调：从同一份内存喂给 glibc，并统计底层读次数。
struct Cookie {
    const std::string* text;
    std::size_t position;
    std::size_t calls;
};

ssize_t CookieRead(void* cookie, char* out, std::size_t size) {
    Cookie* state = static_cast<Cookie*>(cookie);
    ++state->calls;
    if (state->position >= state->text->size()) {
        return 0;
    }
    const std::size_t take =
        std::min(size, state->text->size() - state->position);
    std::memcpy(out, state->text->data() + state->position, take);
    state->position += take;
    return static_cast<ssize_t>(take);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string impl = argc > 1 ? argv[1] : "ours";
    constexpr int kLines = 1000000;
    const std::string text = BuildLines(kLines);

    int lines = 0;
    std::size_t calls = 0;
    const auto start = std::chrono::steady_clock::now();
    if (impl == "ours") {
        MemSource source{text, 0, 0};
        Reader<MemSource> reader(source, 64 * 1024);
        while (true) {
            const auto line = reader.ReadLine();
            if (!line.ok()) {
                break;
            }
            ++lines;
        }
        calls = source.calls;
    } else if (impl == "ours_batch") {
        MemSource source{text, 0, 0};
        Reader<MemSource> reader(source, 64 * 1024);
        std::vector<ByteSpan> views;
        std::size_t seen = 0;
        while (true) {
            const std::size_t got = reader.ReadLinesView(views, 64);
            if (got == 0) {
                const auto line = reader.ReadLine();
                if (!line.ok()) {
                    break;
                }
                ++lines;
                continue;
            }
            for (const ByteSpan& view : views) {
                seen += view.size();
            }
            lines += static_cast<int>(got);
        }
        calls = source.calls;
        if (seen == 0) {
            std::fprintf(stderr, "empty batch\n");
            return 1;
        }
    } else {
        Cookie cookie{&text, 0, 0};
        cookie_io_functions_t functions{};
        functions.read = CookieRead;
        FILE* file = fopencookie(&cookie, "r", functions);
        if (file == nullptr) {
            std::perror("fopencookie");
            return 1;
        }
        char* line = nullptr;
        std::size_t capacity = 0;
        while (getline(&line, &capacity, file) >= 0) {
            ++lines;
        }
        std::free(line);
        std::fclose(file);
        calls = cookie.calls;
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(end - start).count();
    const double mib = static_cast<double>(text.size()) / (1024.0 * 1024.0);
    std::printf(
        "impl=%s lines=%d bytes=%zu seconds=%.6f mibps=%.1f ns_per_line=%.2f "
        "src_calls=%zu maxrss_kib=%zu\n",
        impl.c_str(), lines, text.size(), seconds, mib / seconds,
        seconds * 1e9 / static_cast<double>(lines), calls, PeakRssKib());
    return 0;
}
