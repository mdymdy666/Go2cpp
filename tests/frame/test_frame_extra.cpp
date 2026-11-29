/**
 * @file test_frame_extra.cpp
 * @brief Extra frame tests: spec predicates, CRC entry point, length-field
 *        overflow and checksum-path tamper matrix (T4 batch 7).
 *
 * Kept as a separate executable (own main) so the aggregate frame test is not
 * modified; registered as go2cpp_frame_extra_test in cmake/Go2CppFrame.cmake.
 */

#include "go2cpp/frame/frame_codec.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <string>
#include <vector>

namespace {

using go2cpp::frame::Crc32IeeeFrameChecksum;
using go2cpp::frame::Error;
using go2cpp::frame::ErrorCode;
using go2cpp::frame::Frame;
using go2cpp::frame::FrameCodec;
using go2cpp::frame::FrameSpec;
using go2cpp::frame::MakeFrameSpec;
using go2cpp::frame::MakeMagic;

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* expr, int line) {
    ++g_checks;
    if (condition) {
        return;
    }
    ++g_failures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::uint32_t NaiveCrc32(const std::uint8_t* data, std::size_t len) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

FrameSpec RdrlSpec() {
    return MakeFrameSpec(MakeMagic("RDRL"), 1, 65536);
}

std::vector<std::uint8_t> EncodeOk(const FrameCodec& codec, const Frame& frame) {
    std::vector<std::uint8_t> wire;
    Error err;
    if (!codec.Encode(frame, &wire, &err)) {
        std::fprintf(stderr, "  encode failed: code=%s msg=%s\n",
                     go2cpp::frame::ErrorCodeName(err.code), err.message.c_str());
    }
    return wire;
}

// 1. FrameSpec predicate boundaries: Valid(), HasChecksum(), MaxFrameBytes().
void TestSpecPredicates() {
    std::printf("[extra] spec predicates\n");
    FrameSpec spec = RdrlSpec();
    CHECK(spec.Valid());
    CHECK(spec.HasChecksum());
    CHECK(spec.MaxFrameBytes() == 12u + 65536u + 4u);

    spec.checksum = nullptr;
    CHECK(!spec.HasChecksum());
    CHECK(spec.MaxFrameBytes() == 12u + 65536u);

    // header_len bounds are inclusive at 12 and 4096, rejected outside.
    spec.header_len = 12;
    CHECK(spec.Valid());
    spec.header_len = 4096;
    CHECK(spec.Valid());
    CHECK(spec.MaxFrameBytes() == 4096u + 65536u);
    spec.header_len = 11;
    CHECK(!spec.Valid());
    CHECK(spec.MaxFrameBytes() == 0u);
    spec.header_len = 4097;
    CHECK(!spec.Valid());
    CHECK(spec.MaxFrameBytes() == 0u);

    spec.header_len = 12;
    spec.max_payload = 0;
    CHECK(spec.Valid());
    CHECK(spec.MaxFrameBytes() == 12u);
    spec.max_payload = -1;
    CHECK(!spec.Valid());
    CHECK(spec.MaxFrameBytes() == 0u);

    // MakeMagic copies the four literal bytes in order.
    const auto magic = MakeMagic("RDRL");
    CHECK(magic[0] == 'R' && magic[1] == 'D' && magic[2] == 'R' && magic[3] == 'L');
}

// 2. Default checksum entry point, called directly (also FrameSpec default).
void TestChecksumEntryPoint() {
    std::printf("[extra] crc32 entry point\n");
    const std::uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(Crc32IeeeFrameChecksum(digits, sizeof(digits)) == 0xCBF43926u);
    CHECK(Crc32IeeeFrameChecksum(nullptr, 0) == 0u);

    std::uint8_t buffer[256];
    for (std::size_t i = 0; i < sizeof(buffer); ++i) {
        buffer[i] = static_cast<std::uint8_t>(i);
    }
    for (const std::size_t len : {std::size_t{0}, std::size_t{1}, std::size_t{12},
                                  std::size_t{64}, std::size_t{256}}) {
        CHECK(Crc32IeeeFrameChecksum(buffer, len) == NaiveCrc32(buffer, len));
    }

    // The FrameSpec default must agree with the exported function.
    FrameSpec spec = RdrlSpec();
    CHECK(spec.checksum(buffer, sizeof(buffer)) ==
          Crc32IeeeFrameChecksum(buffer, sizeof(buffer)));
}

// 3. Length field is 32-bit on the wire; hostile values must be rejected
//    before any allocation, including 0xFFFFFFFF (size_t would grow huge).
void TestLengthFieldOverflow() {
    std::printf("[extra] length-field overflow\n");
    FrameCodec codec{RdrlSpec()};
    Frame frame;
    frame.type = 1;
    frame.payload = {0xDE, 0xAD, 0xBE, 0xEF};
    const auto wire = EncodeOk(codec, frame);
    CHECK(wire.size() == 12u + 4u + 4u);

    const std::uint32_t hostile[] = {0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 65537u};
    for (const std::uint32_t length : hostile) {
        auto bad = wire;
        bad[8] = static_cast<std::uint8_t>(length & 0xFFu);
        bad[9] = static_cast<std::uint8_t>((length >> 8) & 0xFFu);
        bad[10] = static_cast<std::uint8_t>((length >> 16) & 0xFFu);
        bad[11] = static_cast<std::uint8_t>((length >> 24) & 0xFFu);
        FrameCodec decoder{RdrlSpec()};
        std::vector<Frame> frames;
        std::size_t consumed = 123;
        Error err;
        CHECK(!decoder.Feed(bad.data(), bad.size(), &frames, &consumed, &err));
        CHECK(err.code == ErrorCode::kLengthExceeded);
        CHECK(frames.empty());
        CHECK(consumed == 0u);
        CHECK(decoder.BufferedBytes() == 0u);
    }

    // A declared length equal to max_payload is legal; only +1 is rejected.
    FrameSpec tight = RdrlSpec();
    tight.max_payload = 8;
    FrameCodec tight_codec(tight);
    Frame exact;
    exact.type = 2;
    exact.payload.assign(8, 0x5A);
    const auto exact_wire = EncodeOk(tight_codec, exact);
    std::vector<Frame> frames;
    std::size_t consumed = 0;
    Error err;
    CHECK(tight_codec.Feed(exact_wire.data(), exact_wire.size(), &frames, &consumed,
                           &err));
    CHECK(frames.size() == 1u);
    CHECK(consumed == exact_wire.size());
}

// 4. Checksum path: every covered byte (header, extended header, payload) must
//    trip kChecksumMismatch; bytes past the checksum field never matter.
void TestChecksumTamperMatrix() {
    std::printf("[extra] checksum tamper matrix\n");
    FrameSpec spec = RdrlSpec();
    spec.header_len = 16;  // 4-byte reserved area is also covered by the CRC
    FrameCodec codec(spec);
    Frame frame;
    frame.type = 7;
    frame.flags = 0x0102;
    frame.payload.assign(24, 0x33);
    const auto wire = EncodeOk(codec, frame);
    CHECK(wire.size() == 16u + 24u + 4u);

    // Covered offsets: magic (0), version (4), type (5), flags (6-7),
    // reserved (12-15), payload (16-39). The length field is exercised
    // separately below because it changes where the frame ends.
    const std::size_t covered[] = {0, 4, 5, 6, 12, 15, 16, 39};
    for (const std::size_t offset : covered) {
        auto bad = wire;
        bad[offset] ^= 0x01u;
        FrameCodec decoder(spec);
        std::vector<Frame> frames;
        std::size_t consumed = 0;
        Error err;
        CHECK(!decoder.Feed(bad.data(), bad.size(), &frames, &consumed, &err));
        // Magic and version are checked before the CRC; the rest is CRC.
        const ErrorCode want =
            offset == 0 ? ErrorCode::kBadMagic
                        : (offset == 4 ? ErrorCode::kBadVersion
                                       : ErrorCode::kChecksumMismatch);
        if (err.code != want) {
            std::fprintf(stderr, "  offset %zu: got %s want %s\n", offset,
                         go2cpp::frame::ErrorCodeName(err.code),
                         go2cpp::frame::ErrorCodeName(want));
        }
        CHECK(err.code == want);
        CHECK(frames.empty());
        CHECK(decoder.BufferedBytes() == 0u);
    }

    // Length field: the CRC covers it, but the decoder must first receive the
    // declared number of bytes. A longer declared length therefore shows up as
    // a half packet first, and as kChecksumMismatch once the frame completes.
    {
        auto bad = wire;
        bad[8] ^= 0x01u;  // declared payload 24 -> 25
        FrameCodec decoder(spec);
        std::vector<Frame> frames;
        std::size_t consumed = 0;
        Error err;
        CHECK(decoder.Feed(bad.data(), bad.size(), &frames, &consumed, &err));
        CHECK(frames.empty());
        CHECK(decoder.BufferedBytes() == bad.size());
        const std::uint8_t extra = 0;
        CHECK(!decoder.Feed(&extra, 1, &frames, &consumed, &err));
        CHECK(err.code == ErrorCode::kChecksumMismatch);
    }

    // Tail checksum field itself: flip each of the four bytes.
    for (std::size_t i = 0; i < 4; ++i) {
        auto bad = wire;
        bad[wire.size() - 4 + i] ^= 0xFFu;
        FrameCodec decoder(spec);
        std::vector<Frame> frames;
        std::size_t consumed = 0;
        Error err;
        CHECK(!decoder.Feed(bad.data(), bad.size(), &frames, &consumed, &err));
        CHECK(err.code == ErrorCode::kChecksumMismatch);
    }
}

// 5. Two-stage Feed: split every possible boundary of one frame.
void TestFeedSplitBoundaries() {
    std::printf("[extra] feed split boundaries\n");
    FrameCodec encoder{RdrlSpec()};
    Frame frame;
    frame.type = 3;
    frame.payload.assign(10, 0x11);
    const auto wire = EncodeOk(encoder, frame);

    for (std::size_t split = 0; split <= wire.size(); ++split) {
        FrameCodec decoder{RdrlSpec()};
        std::vector<Frame> frames;
        std::size_t consumed = 0;
        Error err;
        CHECK(decoder.Feed(wire.data(), split, &frames, &consumed, &err));
        CHECK(consumed == split);
        if (split < wire.size()) {
            CHECK(frames.empty());
            CHECK(decoder.BufferedBytes() == split);
        }
        CHECK(decoder.Feed(wire.data() + split, wire.size() - split, &frames,
                           &consumed, &err));
        CHECK(consumed == wire.size() - split);
        CHECK(frames.size() == 1u);
        CHECK(decoder.BufferedBytes() == 0u);
        if (!frames.empty()) {
            CHECK(frames[0].type == frame.type);
            CHECK(frames[0].payload == frame.payload);
        }
    }

    // nullptr + len 0 is a no-op success, even before any byte arrives.
    FrameCodec empty{RdrlSpec()};
    std::vector<Frame> frames;
    std::size_t consumed = 1;
    Error err;
    CHECK(empty.Feed(nullptr, 0, &frames, &consumed, &err));
    CHECK(consumed == 0u);
    CHECK(frames.empty());
}

// 6. Reset releases the partial buffer and keeps the spec.
void TestResetKeepsSpec() {
    std::printf("[extra] reset\n");
    FrameCodec codec{RdrlSpec()};
    Frame frame;
    frame.type = 4;
    frame.payload.assign(5, 0x22);
    const auto wire = EncodeOk(codec, frame);

    std::vector<Frame> frames;
    std::size_t consumed = 0;
    Error err;
    CHECK(codec.Feed(wire.data(), 7, &frames, &consumed, &err));
    CHECK(codec.BufferedBytes() == 7u);
    codec.Reset();
    CHECK(codec.BufferedBytes() == 0u);
    CHECK(codec.Spec().max_payload == 65536);
    CHECK(codec.SpecValid());

    CHECK(codec.Feed(wire.data(), wire.size(), &frames, &consumed, &err));
    CHECK(frames.size() == 1u);
}

// 7. Error value semantics (Clear/Ok) and ErrorCodeName stability.
void TestErrorValueSemantics() {
    std::printf("[extra] error value semantics\n");
    Error err;
    CHECK(err.Ok());
    CHECK(err.message.empty());
    err.code = ErrorCode::kBadMagic;
    err.message = "boom";
    CHECK(!err.Ok());
    err.Clear();
    CHECK(err.Ok());
    CHECK(err.message.empty());

    CHECK(std::string(go2cpp::frame::ErrorCodeName(ErrorCode::kNone)) == "none");
    for (const ErrorCode code :
         {ErrorCode::kInvalidArgument, ErrorCode::kInvalidSpec,
          ErrorCode::kPayloadTooLarge, ErrorCode::kLengthExceeded,
          ErrorCode::kBadMagic, ErrorCode::kBadVersion,
          ErrorCode::kChecksumMismatch, ErrorCode::kOutOfMemory}) {
        CHECK(std::string(go2cpp::frame::ErrorCodeName(code)) != "none");
        CHECK(std::string(go2cpp::frame::ErrorCodeName(code)) != "unknown");
    }
}

// 8. length_error boundary: explicit kMaxFrameSize pre-check + defensive catch.
//    Every path must return an error code instead of throwing, even when the
//    declared length is 4 GiB / 2 GiB or a custom checksum throws length_error.
void TestLengthErrorBoundary() {
    std::printf("[extra] length-error boundary\n");

    // (1) 4 GiB declared length (0xFFFFFFFF) is rejected before any allocation.
    {
        FrameCodec codec{RdrlSpec()};
        const std::uint8_t header[12] = {'R', 'D', 'R', 'L', 1, 7, 0, 0,
                                         0xFF, 0xFF, 0xFF, 0xFF};
        std::vector<Frame> frames;
        std::size_t consumed = 9;
        Error err;
        const bool ok = codec.Feed(header, sizeof(header), &frames, &consumed, &err);
        CHECK(!ok);
        CHECK(err.code == ErrorCode::kLengthExceeded);
        CHECK(frames.empty());
        CHECK(consumed == 0u);
        CHECK(codec.BufferedBytes() == 0u);
    }

    // (2) max_payload=INT_MAX does not disable the implementation hard limit:
    //     a 0x7FFFFFFF declared length (2 GiB-1) must be rejected, not buffered.
    {
        FrameSpec huge = RdrlSpec();
        huge.max_payload = 2147483647;
        FrameCodec codec(huge);
        const std::uint8_t header[12] = {'R', 'D', 'R', 'L', 1, 7, 0, 0,
                                         0xFF, 0xFF, 0xFF, 0x7F};
        std::vector<Frame> frames;
        std::size_t consumed = 9;
        Error err;
        const bool ok = codec.Feed(header, sizeof(header), &frames, &consumed, &err);
        CHECK(!ok);
        CHECK(err.code == ErrorCode::kLengthExceeded);
        CHECK(err.message.find("kMaxFrameSize") != std::string::npos);
        CHECK(frames.empty());
        CHECK(consumed == 0u);
        CHECK(codec.BufferedBytes() == 0u);
    }

    // (3) Encode mirror: a payload that makes total > kMaxFrameSize is rejected
    //     with kPayloadTooLarge instead of attempting the allocation.
    {
        FrameSpec huge = RdrlSpec();
        huge.max_payload = 2147483647;
        FrameCodec codec(huge);
        Frame frame;
        frame.type = 9;
        frame.payload.assign(go2cpp::frame::kMaxFrameSize - 12u - 4u + 1u, 0x5A);
        std::vector<std::uint8_t> wire;
        Error err;
        const bool ok = codec.Encode(frame, &wire, &err);
        CHECK(!ok);
        CHECK(err.code == ErrorCode::kPayloadTooLarge);
        CHECK(err.message.find("kMaxFrameSize") != std::string::npos);
        CHECK(wire.empty());
    }

    // (4) Defensive catch: a custom checksum throwing std::length_error must be
    //     converted to kLengthExceeded (and the partial buffer cleared), never
    //     escape Feed(). The frame is hand-written so Encode is not involved.
    {
        FrameSpec spec = RdrlSpec();
        spec.checksum = [](const std::uint8_t*, std::size_t) -> std::uint32_t {
            throw std::length_error("simulated length_error");
        };
        FrameCodec codec(spec);
        const std::uint8_t wire[19] = {'R', 'D', 'R', 'L', 1, 1, 0, 0, 3, 0,
                                       0,   0,   0xAA, 0xBB, 0xCC, 0, 0, 0, 0};
        std::vector<Frame> frames;
        std::size_t consumed = 0;
        Error err;
        const bool ok = codec.Feed(wire, sizeof(wire), &frames, &consumed, &err);
        CHECK(!ok);
        CHECK(err.code == ErrorCode::kLengthExceeded);
        CHECK(frames.empty());
        CHECK(codec.BufferedBytes() == 0u);
    }
}

// 9. ④ Mixed scenario: concurrent encode/decode, a slow consumer, a truncated
//    stream and a frame with a corrupt checksum in the middle.
void TestConcurrentMixedScenario() {
    std::printf("[extra] mixed: threads + slow consumer + truncation + bad frame\n");

    constexpr int kThreads = 6;
    constexpr std::size_t kFramesPerThread = 120;
    struct WorkerJob {
        std::uint64_t seed = 0;
        int mismatches = 0;
    };
    std::array<WorkerJob, kThreads> jobs{};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        jobs[static_cast<std::size_t>(t)].seed =
            0x5EED0000ULL + static_cast<std::uint64_t>(t);
        workers.emplace_back([&jobs, t] {
            WorkerJob& job = jobs[static_cast<std::size_t>(t)];
            const FrameSpec spec = RdrlSpec();
            FrameCodec encoder(spec);
            FrameCodec decoder(spec);
            std::uint64_t state = job.seed;
            for (std::size_t i = 0; i < kFramesPerThread; ++i) {
                state = state * 6364136223846793005ULL + 1442695040888963407ULL;
                const std::size_t len =
                    1u + static_cast<std::size_t>(state % 97u) +
                    ((i % 5u) == 0u ? 300u : 0u);
                Frame frame;
                frame.type =
                    static_cast<std::uint8_t>(t * 17 + static_cast<int>(i));
                frame.flags = static_cast<std::uint16_t>(i & 0x7FFFu);
                frame.payload.resize(len);
                for (std::size_t k = 0; k < len; ++k) {
                    state = state * 6364136223846793005ULL +
                            1442695040888963407ULL;
                    frame.payload[k] = static_cast<std::uint8_t>(state >> 56);
                }
                std::vector<std::uint8_t> wire;
                Error err;
                if (!encoder.Encode(frame, &wire, &err)) {
                    ++job.mismatches;
                    continue;
                }
                // Feed in pseudo-random 1..37 byte chunks: header, payload and
                // checksum are all split at boundaries that are not aligned.
                std::vector<Frame> got;
                std::size_t offset = 0;
                bool feed_ok = true;
                while (offset < wire.size()) {
                    state = state * 6364136223846793005ULL +
                            1442695040888963407ULL;
                    const std::size_t take = std::min<std::size_t>(
                        wire.size() - offset,
                        1u + static_cast<std::size_t>(state % 37u));
                    std::size_t consumed = 0;
                    if (!decoder.Feed(wire.data() + offset, take, &got, &consumed,
                                      &err) ||
                        consumed != take) {
                        feed_ok = false;
                        break;
                    }
                    offset += take;
                }
                if (!feed_ok || got.size() != 1u || got[0].type != frame.type ||
                    got[0].flags != frame.flags ||
                    got[0].payload != frame.payload) {
                    ++job.mismatches;
                }
                if (decoder.BufferedBytes() != 0u) {
                    ++job.mismatches;
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    for (int t = 0; t < kThreads; ++t) {
        CHECK(jobs[static_cast<std::size_t>(t)].mismatches == 0);
    }

    // Slow consumer: bounded queue + 200 us per-frame decode delay. The producer
    // must drop instead of blocking; every accepted frame stays byte-exact.
    constexpr std::size_t kTotal = 400;
    constexpr std::size_t kQueueCap = 8;
    std::deque<std::vector<std::uint8_t>> queue;
    std::mutex queue_mutex;
    std::condition_variable queue_cv;
    bool producer_done = false;
    std::size_t dropped = 0;
    std::size_t consumed = 0;
    int consumer_mismatch = 0;
    const FrameSpec spec = RdrlSpec();

    std::thread producer([&] {
        FrameCodec encoder(spec);
        for (std::size_t i = 0; i < kTotal; ++i) {
            Frame frame;
            frame.type = static_cast<std::uint8_t>(i % 251u);
            frame.flags = static_cast<std::uint16_t>(i & 0x7FFFu);
            frame.payload.assign(1u + i % 64u, static_cast<std::uint8_t>(i));
            std::vector<std::uint8_t> wire;
            Error err;
            if (!encoder.Encode(frame, &wire, &err)) {
                std::lock_guard<std::mutex> lock(queue_mutex);
                ++dropped;
                continue;
            }
            std::lock_guard<std::mutex> lock(queue_mutex);
            if (queue.size() >= kQueueCap) {
                ++dropped;
                continue;
            }
            queue.push_back(std::move(wire));
            queue_cv.notify_one();
        }
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            producer_done = true;
        }
        queue_cv.notify_all();
    });

    std::thread consumer([&] {
        FrameCodec decoder(spec);
        for (;;) {
            std::vector<std::uint8_t> wire;
            {
                std::unique_lock<std::mutex> lock(queue_mutex);
                queue_cv.wait(lock,
                              [&] { return !queue.empty() || producer_done; });
                if (queue.empty()) {
                    break;
                }
                wire = std::move(queue.front());
                queue.pop_front();
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            std::vector<Frame> frames;
            std::size_t consumed_bytes = 0;
            Error err;
            bool good = decoder.Feed(wire.data(), wire.size(), &frames,
                                     &consumed_bytes, &err) &&
                        frames.size() == 1u && !frames[0].payload.empty();
            if (good) {
                const std::uint8_t first = frames[0].payload[0];
                for (const std::uint8_t byte : frames[0].payload) {
                    if (byte != first) {
                        good = false;
                        break;
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                if (!good) {
                    ++consumer_mismatch;
                }
                ++consumed;
            }
        }
    });

    producer.join();
    consumer.join();
    CHECK(consumer_mismatch == 0);
    CHECK(consumed + dropped == kTotal);
    CHECK(dropped > 0u);

    // Truncated stream, then a corrupt middle frame: after a checksum failure the
    // decoder must drop the rest of the stream (BufferedBytes == 0); only Reset
    // makes the following good frame decodable again.
    FrameCodec codec(spec);
    Frame first_frame;
    first_frame.type = 1;
    first_frame.flags = 0x1234;
    first_frame.payload = {0x11, 0x22, 0x33};
    Frame bad_frame;
    bad_frame.type = 2;
    bad_frame.payload = {0xAA, 0xBB, 0xCC, 0xDD};
    Frame last_frame;
    last_frame.type = 3;
    last_frame.payload = {0x33, 0x44, 0x55};
    const std::vector<std::uint8_t> w1 = EncodeOk(codec, first_frame);
    std::vector<std::uint8_t> w2 = EncodeOk(codec, bad_frame);
    const std::vector<std::uint8_t> w3 = EncodeOk(codec, last_frame);
    CHECK(!w1.empty() && !w2.empty() && !w3.empty());
    if (w1.empty() || w2.empty() || w3.empty()) {
        return;
    }
    w2.back() ^= 0xFFu;

    std::vector<std::uint8_t> truncated(w1);
    truncated.insert(truncated.end(), w2.begin(),
                     w2.begin() + static_cast<std::ptrdiff_t>(w2.size() / 2u));
    std::vector<Frame> frames;
    std::size_t consumed_bytes = 0;
    Error err;
    CHECK(codec.Feed(truncated.data(), truncated.size(), &frames,
                     &consumed_bytes, &err));
    CHECK(frames.size() == 1u);
    CHECK(consumed_bytes == truncated.size());
    CHECK(codec.BufferedBytes() == w2.size() / 2u);
    codec.Reset();
    CHECK(codec.BufferedBytes() == 0u);

    std::vector<std::uint8_t> stream(w1);
    stream.insert(stream.end(), w2.begin(), w2.end());
    stream.insert(stream.end(), w3.begin(), w3.end());
    frames.clear();
    consumed_bytes = 0;
    CHECK(!codec.Feed(stream.data(), stream.size(), &frames, &consumed_bytes,
                      &err));
    CHECK(err.code == ErrorCode::kChecksumMismatch);
    CHECK(frames.size() == 1u);
    CHECK(frames[0].payload == first_frame.payload);
    CHECK(codec.BufferedBytes() == 0u);
    codec.Reset();
    frames.clear();
    consumed_bytes = 0;
    CHECK(codec.Feed(w3.data(), w3.size(), &frames, &consumed_bytes, &err));
    CHECK(frames.size() == 1u && frames[0].type == last_frame.type);
}


// 10. Zero-copy header parse: metadata, error codes, expanded header, no-checksum.
void TestParseFrameHeader() {
    std::printf("[extra] zero-copy header parse\n");
    FrameCodec codec(RdrlSpec());
    Frame frame;
    frame.type = 7;
    frame.flags = 0x1234;
    frame.payload = {0x11, 0x22, 0x33};
    const std::vector<std::uint8_t> wire = EncodeOk(codec, frame);
    CHECK(wire.size() == 12u + 3u + 4u);

    go2cpp::frame::FrameHeader header;
    Error err;
    CHECK(go2cpp::frame::ParseFrameHeader(wire.data(), wire.size(), codec.Spec(),
                                          &header, &err));
    CHECK(header.type == 7);
    CHECK(header.flags == 0x1234);
    CHECK(header.payload_size == 3);
    CHECK(header.header_len == 12);
    CHECK(header.frame_bytes == wire.size());
    CHECK(header.has_checksum);

    // Short input: kInvalidArgument and the output header stays untouched.
    go2cpp::frame::FrameHeader untouched;
    untouched.payload_size = 0xAABBCCDDu;
    CHECK(!go2cpp::frame::ParseFrameHeader(wire.data(), 11, codec.Spec(),
                                           &untouched, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
    CHECK(untouched.payload_size == 0xAABBCCDDu);

    // Bad magic / bad version / oversized length have distinct codes.
    std::vector<std::uint8_t> bad(wire);
    bad[0] ^= 0xFFu;
    CHECK(!go2cpp::frame::ParseFrameHeader(bad.data(), bad.size(), codec.Spec(),
                                           &header, &err));
    CHECK(err.code == ErrorCode::kBadMagic);
    bad = wire;
    bad[4] = 2;
    CHECK(!go2cpp::frame::ParseFrameHeader(bad.data(), bad.size(), codec.Spec(),
                                           &header, &err));
    CHECK(err.code == ErrorCode::kBadVersion);
    bad = wire;
    bad[8] = 0xFFu;
    bad[9] = 0xFFu;
    bad[10] = 0xFFu;
    bad[11] = 0x7Fu;
    CHECK(!go2cpp::frame::ParseFrameHeader(bad.data(), bad.size(), codec.Spec(),
                                           &header, &err));
    CHECK(err.code == ErrorCode::kLengthExceeded);

    // No-checksum spec: frame_bytes = header + payload, has_checksum == false.
    FrameSpec raw = RdrlSpec();
    raw.checksum = nullptr;
    FrameCodec raw_codec(raw);
    const std::vector<std::uint8_t> w2 = EncodeOk(raw_codec, frame);
    CHECK(w2.size() == 12u + 3u);
    go2cpp::frame::FrameHeader h2;
    CHECK(go2cpp::frame::ParseFrameHeader(w2.data(), w2.size(), raw, &h2, &err));
    CHECK(!h2.has_checksum);
    CHECK(h2.frame_bytes == 15u);

    // Expanded header (header_len = 20) is parsed and counted.
    FrameSpec wide = RdrlSpec();
    wide.header_len = 20;
    FrameCodec wide_codec(wide);
    const std::vector<std::uint8_t> w3 = EncodeOk(wide_codec, frame);
    CHECK(w3.size() == 20u + 3u + 4u);
    go2cpp::frame::FrameHeader h3;
    CHECK(go2cpp::frame::ParseFrameHeader(w3.data(), w3.size(), wide, &h3, &err));
    CHECK(h3.header_len == 20u);
    CHECK(h3.frame_bytes == w3.size());

    // Invalid spec / null header / null data with len == 0.
    FrameSpec invalid = RdrlSpec();
    invalid.header_len = 11;
    CHECK(!go2cpp::frame::ParseFrameHeader(wire.data(), wire.size(), invalid,
                                           &header, &err));
    CHECK(err.code == ErrorCode::kInvalidSpec);
    CHECK(!go2cpp::frame::ParseFrameHeader(wire.data(), wire.size(),
                                           codec.Spec(), nullptr, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
    CHECK(!go2cpp::frame::ParseFrameHeader(nullptr, 0, codec.Spec(), &header,
                                           &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
}

// 11. Batch split: zero-copy views, pointer identity, half frame, bad magic,
//     CRC deferred to VerifyFrame.
void TestSplitFrames() {
    std::printf("[extra] zero-copy batch split\n");
    FrameCodec codec(RdrlSpec());
    Frame a;
    a.type = 1;
    a.payload = {1, 2, 3};
    Frame b;
    b.type = 2;
    b.flags = 9;
    Frame c;
    c.type = 3;
    c.payload = {0xAA, 0xBB};
    std::vector<std::uint8_t> stream;
    for (const Frame* f : {&a, &b, &c}) {
        const std::vector<std::uint8_t> w = EncodeOk(codec, *f);
        stream.insert(stream.end(), w.begin(), w.end());
    }

    std::vector<go2cpp::frame::FrameView> views;
    std::size_t consumed = 0;
    Error err;
    CHECK(go2cpp::frame::SplitFrames(stream.data(), stream.size(), codec.Spec(),
                                     &views, &consumed, &err));
    CHECK(views.size() == 3u);
    CHECK(consumed == stream.size());
    CHECK(views[0].payload == stream.data() + 12);
    CHECK(views[0].payload_size == 3u);
    CHECK(views[0].payload[0] == 1 && views[0].payload[2] == 3);
    CHECK(views[1].header.type == 2 && views[1].header.flags == 9);
    CHECK(views[1].payload_size == 0u);
    CHECK(views[2].header.type == 3 && views[2].payload[1] == 0xBB);
    for (const auto& v : views) {
        CHECK(go2cpp::frame::VerifyFrame(v, codec.Spec(), &err));
    }

    // Tamper payload of frame 3: split still succeeds (CRC deferred), verify fails.
    const std::size_t last_payload_offset =
        static_cast<std::size_t>(views[2].payload - stream.data());
    stream[last_payload_offset] ^= 0x01u;
    views.clear();
    consumed = 0;
    CHECK(go2cpp::frame::SplitFrames(stream.data(), stream.size(), codec.Spec(),
                                     &views, &consumed, &err));
    CHECK(views.size() == 3u);
    CHECK(go2cpp::frame::VerifyFrame(views[0], codec.Spec(), &err));
    CHECK(!go2cpp::frame::VerifyFrame(views[2], codec.Spec(), &err));
    CHECK(err.code == ErrorCode::kChecksumMismatch);

    // Half frame at the tail: only complete frames are returned, consumed stops.
    const std::size_t two_frames =
        views[0].frame_bytes + views[1].frame_bytes;
    views.clear();
    consumed = 0;
    CHECK(go2cpp::frame::SplitFrames(stream.data(), two_frames + 5u,
                                     codec.Spec(), &views, &consumed, &err));
    CHECK(views.size() == 2u);
    CHECK(consumed == two_frames);

    // Bad magic in the second frame: first frame kept, consumed = frame 1 bytes.
    std::vector<std::uint8_t> broken(stream);
    broken[views[0].frame_bytes + 1u] ^= 0xFFu;
    views.clear();
    consumed = 0;
    CHECK(!go2cpp::frame::SplitFrames(broken.data(), broken.size(),
                                      codec.Spec(), &views, &consumed, &err));
    CHECK(views.size() == 1u);
    CHECK(consumed == views[0].frame_bytes);
    CHECK(err.code == ErrorCode::kBadMagic);

    // Empty input and argument checks.
    views.clear();
    consumed = 123;
    CHECK(go2cpp::frame::SplitFrames(nullptr, 0, codec.Spec(), &views,
                                     &consumed, &err));
    CHECK(views.empty());
    CHECK(consumed == 0u);
    CHECK(!go2cpp::frame::SplitFrames(stream.data(), stream.size(),
                                      codec.Spec(), nullptr, &consumed, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
    CHECK(!go2cpp::frame::SplitFrames(stream.data(), stream.size(),
                                      codec.Spec(), &views, nullptr, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);

    // No-checksum spec: VerifyFrame succeeds even after tampering.
    FrameSpec raw = RdrlSpec();
    raw.checksum = nullptr;
    FrameCodec raw_codec(raw);
    const std::vector<std::uint8_t> w = EncodeOk(raw_codec, a);
    std::vector<std::uint8_t> raw_wire(w);
    raw_wire[12] ^= 0xFFu;
    views.clear();
    consumed = 0;
    CHECK(go2cpp::frame::SplitFrames(raw_wire.data(), raw_wire.size(), raw,
                                     &views, &consumed, &err));
    CHECK(views.size() == 1u);
    CHECK(go2cpp::frame::VerifyFrame(views[0], raw, &err));
}

// 12. EncodeInto: byte-identical to Encode, no allocation, capacity/parameter errors.
void TestEncodeInto() {
    std::printf("[extra] zero-allocation encode\n");
    FrameCodec codec(RdrlSpec());
    Frame frame;
    frame.type = 5;
    frame.flags = 0x0102;
    frame.payload = {9, 8, 7, 6};
    const std::vector<std::uint8_t> ref = EncodeOk(codec, frame);

    std::array<std::uint8_t, 64> out{};
    Error err;
    std::size_t written = 0;
    CHECK(codec.EncodeInto(frame.type, frame.flags, frame.payload.data(),
                           frame.payload.size(), out.data(), out.size(),
                           &written, &err));
    CHECK(written == ref.size());
    CHECK(std::equal(ref.begin(), ref.end(), out.begin()));

    // Capacity too small: kInvalidArgument, written reset to 0.
    std::array<std::uint8_t, 8> tiny{};
    CHECK(!codec.EncodeInto(frame.type, frame.flags, frame.payload.data(),
                            frame.payload.size(), tiny.data(), tiny.size(),
                            &written, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
    CHECK(written == 0u);

    // Parameter checks.
    CHECK(!codec.EncodeInto(frame.type, frame.flags, frame.payload.data(),
                            frame.payload.size(), nullptr, 64, &written, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
    CHECK(!codec.EncodeInto(frame.type, frame.flags, frame.payload.data(),
                            frame.payload.size(), out.data(), out.size(),
                            nullptr, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);
    CHECK(!codec.EncodeInto(frame.type, frame.flags, nullptr, 5, out.data(),
                            out.size(), &written, &err));
    CHECK(err.code == ErrorCode::kInvalidArgument);

    // Oversized payload: kPayloadTooLarge.
    std::array<std::uint8_t, 8> big_payload{};
    CHECK(!codec.EncodeInto(frame.type, frame.flags, big_payload.data(),
                            65537u, out.data(), out.size(), &written, &err));
    CHECK(err.code == ErrorCode::kPayloadTooLarge);

    // Empty payload + no checksum: exactly header_len bytes.
    FrameSpec raw = RdrlSpec();
    raw.checksum = nullptr;
    FrameCodec raw_codec(raw);
    CHECK(raw_codec.EncodeInto(1, 0, nullptr, 0, out.data(), out.size(),
                               &written, &err));
    CHECK(written == 12u);

    // Reuse one buffer for two consecutive frames.
    std::array<std::uint8_t, 128> two{};
    std::size_t first = 0;
    std::size_t second = 0;
    CHECK(codec.EncodeInto(6, 0, frame.payload.data(), 4, two.data(),
                           two.size(), &first, &err));
    CHECK(codec.EncodeInto(7, 0, frame.payload.data(), 4, two.data() + first,
                           two.size() - first, &second, &err));
    CHECK(first + second == 2u * ref.size());
    CHECK(two[first + 5] == 7);
}

}  // namespace

int main() {
    std::printf("[frame-extra] === supplementary frame tests ===\n");
    TestSpecPredicates();
    TestChecksumEntryPoint();
    TestLengthFieldOverflow();
    TestChecksumTamperMatrix();
    TestFeedSplitBoundaries();
    TestResetKeepsSpec();
    TestErrorValueSemantics();
    TestLengthErrorBoundary();
    TestConcurrentMixedScenario();
    TestParseFrameHeader();
    TestSplitFrames();
    TestEncodeInto();
    std::printf("[frame-extra] checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        std::fprintf(stderr, "[frame-extra] FAILED: %d failures\n", g_failures);
        return 1;
    }
    std::printf("[frame-extra] PASSED\n");
    return 0;
}
