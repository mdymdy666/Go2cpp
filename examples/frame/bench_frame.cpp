// frame 模块微基准：Encode / Feed 单帧成本（ns/帧）。
//
// 背景：仓库的 tests/bench 没有针对 go2cpp::frame::FrameCodec 的基准
// （a3_bento_bench --frame 测的是 bento::net::Frame，a3_app_bench --bench framecodec
// 测的是 app 层 FrameProducer），因此本文件作为 T3 审查的可复现基准。
//
// 编译（在仓库根，使用 .build-t3-frame 的 Release 产物）：
//   g++ -std=c++17 -O3 -DNDEBUG -Iinclude examples/frame/bench_frame.cpp \
//       .build-t3-frame/libgo2cpp_frame.a -L.build-t3-frame -lgo2cpp_hash \
//       -Wl,-rpath,'$ORIGIN' -o /tmp/frame_bench
//
// 运行（绑核；5 轮）：
//   taskset -c 2 /tmp/frame_bench --payload 1024 --iters 2000000 --rounds 5
//
// 输出：每轮一行 TSV；encode/decode 的 ns 为「单帧平均」。
// 校验和默认 CRC-32/IEEE（与生产默认一致）；--no-crc 关闭校验做对照。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/frame/frame_codec.hpp"

namespace {

using Clock = std::chrono::steady_clock;

double NsSince(Clock::time_point start) {
    return std::chrono::duration<double, std::nano>(Clock::now() - start).count();
}

}  // namespace

int main(int argc, char** argv) {
    int payload = 1024;
    long iters = 1000000;
    int rounds = 5;
    bool with_crc = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--payload") == 0 && i + 1 < argc) {
            payload = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = std::atol(argv[++i]);
        } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--no-crc") == 0) {
            with_crc = false;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--payload N] [--iters N] [--rounds N] [--no-crc]\n",
                         argv[0]);
            return 2;
        }
    }
    if (payload < 0 || iters <= 0 || rounds <= 0) {
        std::fprintf(stderr, "invalid arguments\n");
        return 2;
    }

    go2cpp::frame::FrameSpec spec =
        go2cpp::frame::MakeFrameSpec(go2cpp::frame::MakeMagic("RDRL"), 1, 65536);
    if (!with_crc) {
        spec.checksum = nullptr;
    }
    go2cpp::frame::FrameCodec codec(spec);

    go2cpp::frame::Frame frame;
    frame.type = 7;
    frame.flags = 0;
    frame.payload.assign(static_cast<std::size_t>(payload), 0x5A);

    std::vector<std::uint8_t> wire;
    std::vector<go2cpp::frame::Frame> frames;
    frames.reserve(1);
    go2cpp::frame::Error err;

    // 预热：让 vector 容量、CRC 表与指令缓存进入稳态。
    for (int i = 0; i < 1000; ++i) {
        if (!codec.Encode(frame, &wire, &err)) {
            std::fprintf(stderr, "encode failed: %s\n", err.message.c_str());
            return 1;
        }
        std::size_t consumed = 0;
        if (!codec.Feed(wire.data(), wire.size(), &frames, &consumed, &err)) {
            std::fprintf(stderr, "decode failed: %s\n", err.message.c_str());
            return 1;
        }
        frames.clear();
    }

    std::uint64_t sink = 0;
    for (int round = 1; round <= rounds; ++round) {
        const auto encode_start = Clock::now();
        for (long i = 0; i < iters; ++i) {
            if (!codec.Encode(frame, &wire, &err)) {
                std::fprintf(stderr, "encode failed: %s\n", err.message.c_str());
                return 1;
            }
            sink += wire[0] + wire.size();
        }
        const double encode_ns = NsSince(encode_start) / static_cast<double>(iters);

        const auto decode_start = Clock::now();
        for (long i = 0; i < iters; ++i) {
            std::size_t consumed = 0;
            if (!codec.Feed(wire.data(), wire.size(), &frames, &consumed, &err)) {
                std::fprintf(stderr, "decode failed: %s\n", err.message.c_str());
                return 1;
            }
            sink += frames.size() + frames[0].payload.size() + consumed;
            frames.clear();
        }
        const double decode_ns = NsSince(decode_start) / static_cast<double>(iters);

        std::printf(
            "round=%d payload=%d crc=%d encode_ns=%.2f decode_ns=%.2f "
            "encode_Mfps=%.2f decode_Mfps=%.2f\n",
            round, payload, with_crc ? 1 : 0, encode_ns, decode_ns,
            1000.0 / encode_ns, 1000.0 / decode_ns);
        std::fflush(stdout);
    }
    std::printf("sink=%llu\n", static_cast<unsigned long long>(sink));
    return 0;
}
