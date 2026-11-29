/**
 * @file bench_rpc_send.cpp
 * @brief RPC 发送路径 A/B 微基准：旧路径（Frame 拷贝 + Encode）vs 新路径（EncodeInto）。
 *
 * @details 该基准只测「编码一帧」的部分，不含 socket 写：
 *          - A（改造前）：`Frame{payload = payload}`（整块拷贝）→ `Codec::Encode`（再写 wire）；
 *          - B（改造后）：`Codec::EncodeInto` 直接写线程本地 wire（无 Frame 拷贝）。
 *          同一进程、同一 payload 缓冲、交替测量，5 轮取中位并给 CV，避免跨窗口漂移。
 *
 *          编译（不依赖 CMake，避免改共享 cmake 文件）：
 *          g++ -O2 -std=c++17 -I include bench/rpc/bench_rpc_send.cpp \
 *              .build-rpc9/libgo2cpp_frame.a -o .build-rpc9/bench_rpc_send
 *
 *          运行：`.build-rpc9/bench_rpc_send`
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "go2cpp/frame/frame_codec.hpp"

namespace {

using namespace go2cpp;

using Clock = std::chrono::steady_clock;

double NowMicros() {
    return std::chrono::duration<double, std::micro>(Clock::now().time_since_epoch()).count();
}

/// @brief 单档 payload 的 5 轮结果（µs/帧）。
struct Result {
    double median_us = 0.0;
    double cv_percent = 0.0;
};

Result Summarize(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    Result result;
    result.median_us = samples[samples.size() / 2];
    double sum = 0.0;
    for (double value : samples) {
        sum += value;
    }
    const double mean = sum / static_cast<double>(samples.size());
    double variance = 0.0;
    for (double value : samples) {
        variance += (value - mean) * (value - mean);
    }
    variance /= static_cast<double>(samples.size());
    const double stddev = std::sqrt(variance);
    result.cv_percent = mean > 0.0 ? stddev / mean * 100.0 : 0.0;
    return result;
}

/// @brief A：改造前路径（Frame 整块拷贝 + Encode 内部再写 wire）。
double MeasureLegacy(frame::FrameCodec& codec, const std::vector<std::uint8_t>& payload,
                     int iterations) {
    std::vector<std::uint8_t> wire;
    for (int index = 0; index < 200; ++index) {
        frame::Frame frame;
        frame.type = 1;
        frame.flags = 0;
        frame.payload = payload;
        if (!codec.Encode(frame, &wire)) {
            return -1.0;
        }
    }
    const double start = NowMicros();
    for (int index = 0; index < iterations; ++index) {
        frame::Frame frame;
        frame.type = 1;
        frame.flags = 0;
        frame.payload = payload;
        if (!codec.Encode(frame, &wire)) {
            return -1.0;
        }
    }
    return (NowMicros() - start) / static_cast<double>(iterations);
}

/// @brief B：改造后路径（EncodeInto 直写复用缓冲，容量 payload + 64）。
double MeasureNew(frame::FrameCodec& codec, const std::vector<std::uint8_t>& payload,
                  int iterations) {
    const std::size_t capacity = payload.size() + 64;
    std::unique_ptr<std::uint8_t[]> wire(new (std::nothrow) std::uint8_t[capacity]);
    if (!wire) {
        return -1.0;
    }
    for (int index = 0; index < 200; ++index) {
        std::size_t written = 0;
        if (!codec.EncodeInto(1, 0, payload.data(), payload.size(), wire.get(), capacity,
                              &written)) {
            return -1.0;
        }
    }
    const double start = NowMicros();
    for (int index = 0; index < iterations; ++index) {
        std::size_t written = 0;
        if (!codec.EncodeInto(1, 0, payload.data(), payload.size(), wire.get(), capacity,
                              &written)) {
            return -1.0;
        }
    }
    return (NowMicros() - start) / static_cast<double>(iterations);
}

}  // namespace

int main() {
    frame::FrameSpec spec = frame::MakeFrameSpec(frame::MakeMagic("RDRL"));
    spec.max_payload = 16 * 1024 * 1024;
    frame::FrameCodec codec(spec);
    std::printf("# RPC 发送路径 A/B（Frame 拷贝 + Encode vs EncodeInto）\n\n");
    std::printf("| payload | A 旧路径 µs/帧 | B 新路径 µs/帧 | B/A | A CV%% | B CV%% |\n");
    std::printf("|---:|---:|---:|---:|---:|---:|\n");
    const std::size_t sizes[] = {64, 4096, 65536};
    const int iterations[] = {200000, 50000, 5000};
    for (std::size_t index = 0; index < 3; ++index) {
        std::vector<std::uint8_t> payload(sizes[index], 0x5A);
        std::vector<double> legacy;
        std::vector<double> modern;
        for (int round = 0; round < 5; ++round) {
            legacy.push_back(MeasureLegacy(codec, payload, iterations[index]));
            modern.push_back(MeasureNew(codec, payload, iterations[index]));
        }
        const Result legacy_result = Summarize(std::move(legacy));
        const Result modern_result = Summarize(std::move(modern));
        std::printf("| %zu B | %.3f | %.3f | %.2fx | %.2f | %.2f |\n", sizes[index],
                    legacy_result.median_us, modern_result.median_us,
                    legacy_result.median_us / modern_result.median_us,
                    legacy_result.cv_percent, modern_result.cv_percent);
    }
    return 0;
}
