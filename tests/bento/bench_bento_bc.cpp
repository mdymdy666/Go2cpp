/**
 * @file bench_bento_bc.cpp
 * @brief bento B/C 关键路径 ns/次：protocol 帧头/ACK 编解码、HTTP 头解析、
 *        SOCKS5 握手解析，与 memcpy 基线对照。5 轮中位 + CV（调用方用
 *        taskset -c 2 绑核，外部脚本/报告记录 loadavg）。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/bento/net/socks5.hpp"
#include "go2cpp/network/http.hpp"

namespace {

using Clock = std::chrono::steady_clock;

double Median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

double Cv(const std::vector<double>& values) {
    double sum = 0;
    for (double v : values) {
        sum += v;
    }
    const double mean = sum / static_cast<double>(values.size());
    double variance = 0;
    for (double v : values) {
        variance += (v - mean) * (v - mean);
    }
    return mean == 0 ? 0 : std::sqrt(variance / static_cast<double>(values.size())) / mean * 100.0;
}

template <typename Fn>
double MeasureNsPerOp(Fn fn, std::uint64_t iterations) {
    // 预热，避免首轮页错误污染样本。
    for (int i = 0; i < 1000; ++i) {
        fn();
    }
    const auto start = Clock::now();
    for (std::uint64_t i = 0; i < iterations; ++i) {
        fn();
    }
    const auto end = Clock::now();
    return static_cast<double>(
               std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
           static_cast<double>(iterations);
}

void Report(const char* name, const std::vector<double>& samples) {
    std::printf("%-26s median=%8.3f ns  cv=%5.2f%%  rounds=", name, Median(samples), Cv(samples));
    for (double v : samples) {
        std::printf("%.3f ", v);
    }
    std::printf("\n");
}

}  // namespace

int main() {
    using namespace go2cpp::bento;
    std::uint8_t header[64] = {};
    std::uint8_t ack_scratch[128] = {};
    FrameHeader frame_header;
    frame_header.type = FrameType::kStream;
    frame_header.channel = 1;
    frame_header.conn_id = 0x12345678U;
    frame_header.seq = 42424242U;
    frame_header.dep_seq = 7;

    const std::string http_request =
        "GET /api/v1/items?page=3 HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: bench\r\n"
        "X-Trace: 0123456789abcdef\r\nAccept: */*\r\n\r\n";

    const std::uint8_t socks_request[] = {0x05, 0x01, 0x00, 0x01, 10, 0, 0, 1, 0x1F, 0x90};
    const std::uint8_t memcpy_source[64] = {1, 2, 3, 4, 5, 6, 7, 8};

    constexpr std::uint64_t kFastIterations = 1000000;
    constexpr std::uint64_t kHttpIterations = 200000;
    constexpr int kRounds = 5;

    std::vector<double> proto_encode;
    std::vector<double> proto_decode;
    std::vector<double> ack_roundtrip;
    std::vector<double> http_parse;
    std::vector<double> socks_parse;
    std::vector<double> memcpy16;
    std::vector<double> memcpy64;

    for (int round = 0; round < kRounds; ++round) {
        proto_encode.push_back(MeasureNsPerOp(
            [&] {
                EncodeHeader(frame_header, header);
            },
            kFastIterations));
        proto_decode.push_back(MeasureNsPerOp(
            [&] {
                FrameHeader out;
                (void)DecodeHeader(header, kFrameHeaderBytes, &out);
            },
            kFastIterations));
        ack_roundtrip.push_back(MeasureNsPerOp(
            [&] {
                AckState ack;
                ack.ack_seq = 99;
                ack.ack_bits = 0xA5A5A5A5U;
                EncodeAck(ack, ack_scratch);
                AckState out;
                (void)DecodeAck(ack_scratch, kAckBytes, &out);
            },
            kFastIterations));
        http_parse.push_back(MeasureNsPerOp(
            [&] {
                go2cpp::http::Parser parser;
                go2cpp::http::Request request;
                (void)parser.feed(http_request, request);
            },
            kHttpIterations));
        socks_parse.push_back(MeasureNsPerOp(
            [&] {
                go2cpp::bento::socks5::Socks5Request request;
                (void)go2cpp::bento::socks5::ParseSocks5Request(socks_request, sizeof(socks_request), request);
            },
            kFastIterations));
        memcpy16.push_back(MeasureNsPerOp(
            [&] {
                std::memcpy(header, memcpy_source, 16);
            },
            kFastIterations));
        memcpy64.push_back(MeasureNsPerOp(
            [&] {
                std::memcpy(header, memcpy_source, sizeof(memcpy_source));
            },
            kFastIterations));
    }

    Report("protocol.encode_header", proto_encode);
    Report("protocol.decode_header", proto_decode);
    Report("protocol.ack_roundtrip", ack_roundtrip);
    Report("http.parse_request", http_parse);
    Report("socks5.parse_request", socks_parse);
    Report("baseline.memcpy16", memcpy16);
    Report("baseline.memcpy64", memcpy64);
    return 0;
}
