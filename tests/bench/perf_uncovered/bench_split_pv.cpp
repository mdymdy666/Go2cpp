// 临时基准（不进仓库）：量化 ParseJson 的三段开销。
//
// 段定义：
//   A = 只跑 json::Parser::Parse（SSE2 扫描 + 写入 Document 扁平池）
//   F = ParseJsonView（只读 fast path；与 A 的差别仅是好用的结果封装）
//
// 旧的 B/C/D 三段（ParseJson 全流程 / 深拷贝 DOM / JsonScanDepth）随
// `tools/json.hpp` 一起删除：DOM 树与深度扫描器都不再存在。
//
// 用法：bench_split_pv <input.json>
// 输出：每段一行 "TAG ns_per_op=N total_ms=.. ops=.."，由外部脚本聚合 5 轮。

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include "go2cpp/json/document.hpp"
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/view.hpp"

namespace {

using Clock = std::chrono::steady_clock;
volatile std::size_t g_sink = 0;

/// @brief 读整个文件为 string（1 MB 输入只读一次，不计入任何段）。
std::string ReadFile(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

/// @brief 校准迭代次数，让单样本落在 100 ms - 1 s（目标 300 ms）。
template <typename Body>
std::size_t Calibrate(Body&& body) {
    const auto t0 = Clock::now();
    body(std::size_t{1});
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    if (!(ms > 0.0)) {
        return 1;
    }
    const double target = 300.0 / ms;
    const std::size_t n = static_cast<std::size_t>(target < 1.0 ? 1.0 : target);
    return n == 0 ? std::size_t{1} : n;
}

/// @brief 计时一次并返回 ns/op。
template <typename Body>
double TimeOnce(std::size_t n, Body&& body) {
    const auto t0 = Clock::now();
    g_sink += body(n);
    const double ns = std::chrono::duration<double, std::nano>(Clock::now() - t0).count();
    return ns / static_cast<double>(n);
}

template <typename Body>
void Bench(const char* tag, Body&& body) {
    const std::size_t n = Calibrate(body);
    const double ns = TimeOnce(n, body);
    std::printf("%s ns_per_op=%.1f ops=%zu\n", tag, ns, n);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <input.json>\n", argv[0]);
        return 2;
    }
    const std::string text = ReadFile(argv[1]);
    const std::string_view view(text);
    std::printf("bytes=%zu\n", text.size());

    // A: 只跑 Parser::Parse；Document 与 Parser 每次新建，和 ParseJson 内一致。
    Bench("A_parser_only", [&](std::size_t n) -> std::size_t {
        std::size_t acc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            go2cpp::json::Document document;
            go2cpp::json::Parser parser;
            go2cpp::ErrorPtr error;
            if (parser.Parse(view, document, error)) {
                acc += document.ValueCount();
            }
        }
        return acc;
    });

    // F: ParseJsonView（只读 fast path）。
    Bench("F_parsejsonview", [&](std::size_t n) -> std::size_t {
        std::size_t acc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const go2cpp::JsonViewResult result = go2cpp::ParseJsonView(view);
            acc += result.document().ValueCount();
        }
        return acc;
    });

    std::printf("sink=%zu\n", g_sink);
    return 0;
}
