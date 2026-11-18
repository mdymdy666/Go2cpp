// json vs simdjson 同口径对照基准（补充测试，2026-11-18）。
//
// 口径：同一份 JSON 文本；go2cpp 用 `json::Parser::Parse` 写进 `Document`
// （扁平池 DOM），simdjson 用 `simdjson::dom::parser::parse`（DOM）。
// 每轮 N 次，取中位；--small/--medium/--large 选文档尺寸。
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

#include "go2cpp/json.hpp"
#include "simdjson.h"

namespace {

using Clock = std::chrono::steady_clock;

std::string MakeSmall() {
    return R"({"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5,"tags":["a","b","c"]})";
}

std::string MakeArray(std::size_t elements) {
    std::string text = "[";
    text.reserve(elements * 40);
    for (std::size_t i = 0; i < elements; ++i) {
        if (i != 0) text.push_back(',');
        text += R"({"id":)" + std::to_string(i) + R"(,"name":"bench-item","ok":true,"score":3.5})";
    }
    text.push_back(']');
    return text;
}

double NsPerOp(Clock::duration d, std::size_t n) {
    return static_cast<double>(
               std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()) /
           static_cast<double>(n);
}

}  // namespace

int main(int argc, char** argv) {
    std::string text;
    std::size_t rounds = 5;
    std::size_t n = 200000;
    if (argc > 1 && std::strcmp(argv[1], "--flat") == 0) {
        // 全标量对象：应命中 TryParseFlatObjectBody 快路径
        text = R"({"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5})";
        n = 200000;
    } else if (argc > 1 && std::strcmp(argv[1], "--large") == 0) {
        text = MakeArray(20000);   // ~1 MB
        n = 50;
    } else if (argc > 1 && std::strcmp(argv[1], "--medium") == 0) {
        text = MakeArray(200);     // ~10 KB
        n = 2000;
    } else {
        text = MakeSmall();
    }
    std::printf("doc_bytes=%zu n_per_round=%zu rounds=%zu\n", text.size(), n, rounds);

    // go2cpp：DOM（Document 扁平池）
    {
        double best = 1e18;
        for (std::size_t r = 0; r < rounds; ++r) {
            std::size_t sink = 0;
            go2cpp::json::Document reused;
            const auto t0 = Clock::now();
            for (std::size_t i = 0; i < n; ++i) {
                reused.Clear();  // 复用池：长生命周期 Document 的真实用法
                go2cpp::ErrorPtr error;
                if (go2cpp::json::Parser{}.Parse(text, reused, error)) {
                    sink += reused.Root().Size();
                }
            }
            const auto t1 = Clock::now();
            const double ns = NsPerOp(t1 - t0, n);
            best = ns < best ? ns : best;
            std::printf("go2cpp round=%zu ns=%.2f sink=%zu\n", r + 1, ns, sink);
        }
        std::printf("go2cpp best_ns=%.2f\n", best);
    }

    // simdjson：DOM
    {
        simdjson::dom::parser parser;
        double best = 1e18;
        for (std::size_t r = 0; r < rounds; ++r) {
            std::size_t sink = 0;
            const auto t0 = Clock::now();
            for (std::size_t i = 0; i < n; ++i) {
                auto doc = parser.parse(text);
                if (doc.error() == simdjson::SUCCESS) {
                    sink += 1;
                }
            }
            const auto t1 = Clock::now();
            const double ns = NsPerOp(t1 - t0, n);
            best = ns < best ? ns : best;
            std::printf("simdjson round=%zu ns=%.2f sink=%zu\n", r + 1, ns, sink);
        }
        std::printf("simdjson best_ns=%.2f\n", best);
    }
    return 0;
}
