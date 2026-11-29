// frame 九阶段 ⑤ 基准：拷贝路径 vs 视图路径 vs EncodeInto，附 RESP/Kafka 格式 5 维对照。
// 直编: g++ -std=c++17 -O2 -msse4.2 -Iinclude bench/frame/bench_frame_r12.cpp \
//         src/frame/frame_codec.cpp src/hash/crc32.cpp -o .build-frm9/bench_r12 -pthread
#include "go2cpp/frame/frame_codec.hpp"

#include <immintrin.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {

using go2cpp::frame::Error;
using go2cpp::frame::Frame;
using go2cpp::frame::FrameCodec;
using go2cpp::frame::FrameSpec;
using go2cpp::frame::FrameView;
using go2cpp::frame::MakeFrameSpec;
using go2cpp::frame::MakeMagic;

FrameSpec RdrlSpec() { return MakeFrameSpec(MakeMagic("RDRL"), 1, 65536); }

int g_new_calls = 0;

double NowNs() {
    return static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

// ---- RESP: *3\r\n$3\r\nSET\r\n$3\r\nkey\r\n$5\r\nvalue\r\n 游标解析（模拟 processMultibulkBuffer）。
bool ParseResp(const std::uint8_t* data, std::size_t len, std::size_t* consumed) {
    std::size_t pos = 0;
    if (len < 2 || data[0] != '*' || data[1] == 0) return false;
    std::size_t argc = 0;
    ++pos;
    while (pos < len && data[pos] >= '0' && data[pos] <= '9') {
        argc = argc * 10 + static_cast<std::size_t>(data[pos] - '0');
        ++pos;
    }
    if (pos + 1 >= len || data[pos] != '\r' || data[pos + 1] != '\n') return false;
    pos += 2;
    for (std::size_t i = 0; i < argc; ++i) {
        if (pos >= len || data[pos] != '$') return false;
        ++pos;
        std::size_t n = 0;
        while (pos < len && data[pos] >= '0' && data[pos] <= '9') {
            n = n * 10 + static_cast<std::size_t>(data[pos] - '0');
            ++pos;
        }
        if (pos + 1 >= len || data[pos] != '\r' || data[pos + 1] != '\n') return false;
        pos += 2;
        if (pos + n + 2 > len) return false;
        pos += n + 2;
    }
    *consumed = pos;
    return true;
}

// ---- Kafka RecordBatch: 61B 头 + payload，CRC-32C 覆盖 attributes..尾（DefaultRecordBatch）。
std::uint32_t Crc32c(const std::uint8_t* data, std::size_t len) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) crc = _mm_crc32_u8(crc, data[i]);
    return ~crc;
}

constexpr std::size_t kKafkaOverhead = 61;

std::vector<std::uint8_t> MakeKafkaBatch(const std::uint8_t* payload, std::size_t n) {
    std::vector<std::uint8_t> b(kKafkaOverhead + n, 0);
    // batchLength @8 (不含自身 12B)，magic @16=2，attributes @21，count @57=1，crc @17。
    const std::uint32_t body = static_cast<std::uint32_t>(kKafkaOverhead + n - 12);
    std::memcpy(b.data() + 8, &body, 4);
    b[16] = 2;
    std::memcpy(b.data() + 21 + 8, payload, n);
    const std::uint32_t crc = Crc32c(b.data() + 21, 61 - 21 + n);
    std::memcpy(b.data() + 17, &crc, 4);
    return b;
}

bool ParseKafka(const std::uint8_t* b, std::size_t len) {
    if (len < kKafkaOverhead) return false;
    std::uint32_t body = 0;
    std::memcpy(&body, b + 8, 4);
    if (static_cast<std::size_t>(body) + 12u != len) return false;
    std::uint32_t crc = 0;
    std::memcpy(&crc, b + 17, 4);
    return Crc32c(b + 21, len - 21) == crc;
}

}  // namespace

int main() {
    constexpr int kIters = 1000000;
    const std::size_t kPayload = 256;
    FrameCodec codec(RdrlSpec());
    Frame frame;
    frame.type = 1;
    frame.flags = 0;
    frame.payload.assign(kPayload, 0x5Au);

    std::vector<std::uint8_t> wire;
    Error err;
    codec.Encode(frame, &wire, &err);
    std::vector<Frame> frames;
    std::size_t consumed = 0;
    std::array<std::uint8_t, 65536> out{};

    // Encode (vector 分配 + payload 拷贝)
    double t0 = NowNs();
    for (int i = 0; i < kIters; ++i) codec.Encode(frame, &wire, &err);
    const double enc = (NowNs() - t0) / kIters;

    // EncodeInto (调用方固定缓冲，零分配)
    std::size_t written = 0;
    t0 = NowNs();
    for (int i = 0; i < kIters; ++i)
        codec.EncodeInto(frame.type, frame.flags, frame.payload.data(),
                         frame.payload.size(), out.data(), out.size(), &written,
                         &err);
    const double enc_into = (NowNs() - t0) / kIters;

    // Feed (每帧 payload 拷贝)
    t0 = NowNs();
    for (int i = 0; i < kIters; ++i) {
        frames.clear();
        codec.Feed(wire.data(), wire.size(), &frames, &consumed, &err);
    }
    const double feed = (NowNs() - t0) / kIters;

    // SplitFrames (零拷贝视图 + 延迟 CRC)
    std::vector<FrameView> views;
    t0 = NowNs();
    for (int i = 0; i < kIters; ++i) {
        views.clear();
        go2cpp::frame::SplitFrames(wire.data(), wire.size(), codec.Spec(), &views,
                                   &consumed, &err);
    }
    const double split = (NowNs() - t0) / kIters;

    // SplitFrames + VerifyFrame（视图路径含 CRC）
    t0 = NowNs();
    for (int i = 0; i < kIters; ++i) {
        views.clear();
        go2cpp::frame::SplitFrames(wire.data(), wire.size(), codec.Spec(), &views,
                                   &consumed, &err);
        go2cpp::frame::VerifyFrame(views[0], codec.Spec(), &err);
    }
    const double split_verify = (NowNs() - t0) / kIters;

    // RESP 对照：3 个 bulk 的 SET 命令（30 字节），游标解析。
    const char* resp_text = "*3\r\n$3\r\nSET\r\n$3\r\nkey\r\n$5\r\nvalue\r\n";
    std::vector<std::uint8_t> resp(resp_text, resp_text + std::strlen(resp_text));
    t0 = NowNs();
    for (int i = 0; i < kIters; ++i) {
        if (!ParseResp(resp.data(), resp.size(), &consumed)) return 2;
    }
    const double resp_ns = (NowNs() - t0) / kIters;

    // Kafka 对照：61B 头 + 256B payload，CRC-32C 全量校验。
    const std::vector<std::uint8_t> batch = MakeKafkaBatch(frame.payload.data(), kPayload);
    t0 = NowNs();
    for (int i = 0; i < kIters; ++i) {
        if (!ParseKafka(batch.data(), batch.size())) return 3;
    }
    const double kafka_ns = (NowNs() - t0) / kIters;

    // L3: 10 万固定种子随机长度，SplitFrames 定界 + VerifyFrame 全绿。
    std::mt19937 rng(0x4652414D45313233ULL);  // "FRAME123"
    std::uniform_int_distribution<int> dist(0, 1024);
    std::vector<std::vector<std::uint8_t>> rand_wire(100000);
    for (auto& w : rand_wire) {
        Frame f;
        f.type = static_cast<std::uint8_t>(dist(rng) & 0xFF);
        f.flags = static_cast<std::uint16_t>(dist(rng) & 0xFFFF);
        f.payload.resize(static_cast<std::size_t>(dist(rng)));
        for (auto& b : f.payload) b = static_cast<std::uint8_t>(dist(rng) & 0xFF);
        codec.Encode(f, &w, &err);
    }
    std::size_t l3_frames = 0;
    std::size_t l3_bad = 0;
    for (const auto& w : rand_wire) {
        views.clear();
        if (!go2cpp::frame::SplitFrames(w.data(), w.size(), codec.Spec(), &views,
                                        &consumed, &err) ||
            consumed != w.size() || views.size() != 1u) {
            ++l3_bad;
            continue;
        }
        if (!go2cpp::frame::VerifyFrame(views[0], codec.Spec(), &err)) ++l3_bad;
        ++l3_frames;
    }

    std::printf("payload=%zu\n", kPayload);
    std::printf("encode_ns=%.2f\n", enc);
    std::printf("encode_into_ns=%.2f\n", enc_into);
    std::printf("feed_ns=%.2f\n", feed);
    std::printf("split_ns=%.2f\n", split);
    std::printf("split_verify_ns=%.2f\n", split_verify);
    std::printf("resp_ns=%.2f bytes=%zu\n", resp_ns, resp.size());
    std::printf("kafka_ns=%.2f bytes=%zu\n", kafka_ns, batch.size());
    std::printf("wire_bytes=%zu header=12 crc=4\n", wire.size());
    std::printf("l3_frames=%zu l3_bad=%zu\n", l3_frames, l3_bad);
    std::printf("new_calls=%d\n", g_new_calls);
    return l3_bad == 0 ? 0 : 4;
}
