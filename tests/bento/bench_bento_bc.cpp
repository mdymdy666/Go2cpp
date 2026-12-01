/**
 * @file bench_bento_bc.cpp
 * @brief bento B/C 关键路径 ns/次：protocol 帧头/ACK 编解码、HTTP 头解析、
 *        SOCKS5 握手解析、keystore 加载/比较、capability 矩阵判定、
 *        transport 内存往返、session_table 查改，与 memcpy 基线对照。
 *        5 轮中位 + CV（调用方用 taskset -c 2 绑核，外部脚本/报告记录
 *        loadavg）。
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

#include "go2cpp/bento/app/capability.hpp"
#include "go2cpp/bento/net/keystore.hpp"
#include "go2cpp/bento/net/memory_transport.hpp"
#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/bento/net/session_table.hpp"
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

#ifndef GO2CPP_BENCH_INDUSTRY_FRAME
int main() {
    using namespace go2cpp::bento;
    using go2cpp::bento::app::CapabilityStatus;
    using go2cpp::bento::net::MemoryTransport;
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

    // keystore：32B 密钥的 hex 编码（64 字符）。
    std::uint8_t key_bytes[32];
    for (std::uint8_t i = 0; i < 32; ++i) {
        key_bytes[i] = i;
    }
    static const char* kHexDigits = "0123456789abcdef";
    std::string key_hex;
    for (std::size_t i = 0; i < sizeof(key_bytes); ++i) {
        key_hex.push_back(kHexDigits[key_bytes[i] >> 4]);
        key_hex.push_back(kHexDigits[key_bytes[i] & 0x0F]);
    }
    KeyStore key_store;
    (void)key_store.LoadFromString(key_hex);
    const KeyStore::Key stored_key = KeyStore::Key::FromBytes(key_bytes, sizeof(key_bytes));

    // capability：只 Probe 一次，循环内测矩阵判定（探测含系统调用，不进样本）。
    const auto capability = go2cpp::bento::app::Probe();

    // transport：一对内存端点，单字节往返。
    auto memory_pair = MemoryTransport::CreatePair();
    std::uint8_t byte = 0x5A;
    std::uint8_t sink = 0;

    // session_table：永不过期配置，循环内 AddClient/RemoveClient 保持条目存在。
    SessionTableConfig session_config;
    session_config.lease_ms = 0;
    SessionTable session(session_config);
    (void)session.AddServer("bench", 1, 0);
    (void)session.AddClient("bench", 1, 0);

    constexpr std::uint64_t kFastIterations = 1000000;
    constexpr std::uint64_t kHttpIterations = 200000;
    constexpr std::uint64_t kSessionMutateIterations = 200000;
    constexpr int kRounds = 5;

    std::vector<double> proto_encode;
    std::vector<double> proto_decode;
    std::vector<double> ack_roundtrip;
    std::vector<double> http_parse;
    std::vector<double> socks_parse;
    std::vector<double> keystore_load;
    std::vector<double> keystore_accepts;
    std::vector<double> keystore_ct_equals;
    std::vector<double> capability_find;
    std::vector<double> capability_count;
    std::vector<double> transport_roundtrip;
    std::vector<double> session_find;
    std::vector<double> session_mutate;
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
        keystore_load.push_back(MeasureNsPerOp(
            [&] {
                (void)key_store.LoadFromString(key_hex);
            },
            100000));
        keystore_accepts.push_back(MeasureNsPerOp(
            [&] {
                (void)key_store.Accepts(stored_key);
            },
            kFastIterations));
        keystore_ct_equals.push_back(MeasureNsPerOp(
            [&] {
                (void)KeyStore::ConstantTimeEquals(stored_key, stored_key);
            },
            kFastIterations));
        capability_find.push_back(MeasureNsPerOp(
            [&] {
                (void)capability.Find("rlimit.nofile");
            },
            kFastIterations));
        capability_count.push_back(MeasureNsPerOp(
            [&] {
                (void)capability.Count(CapabilityStatus::kAvailable);
            },
            kFastIterations));
        transport_roundtrip.push_back(MeasureNsPerOp(
            [&] {
                (void)memory_pair.first->Write(&byte, 1, std::chrono::milliseconds(0));
                (void)memory_pair.second->Read(&sink, 1, std::chrono::milliseconds(0));
            },
            kFastIterations));
        session_find.push_back(MeasureNsPerOp(
            [&] {
                (void)session.FindShared("bench", 0);
            },
            kFastIterations));
        session_mutate.push_back(MeasureNsPerOp(
            [&] {
                (void)session.AddClient("bench", 2, 0);
                (void)session.RemoveClient("bench", 2, 0);
            },
            kSessionMutateIterations));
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
    Report("keystore.load_32b", keystore_load);
    Report("keystore.accepts", keystore_accepts);
    Report("keystore.ct_equals", keystore_ct_equals);
    Report("capability.find", capability_find);
    Report("capability.count", capability_count);
    Report("transport.mem_1b_rt", transport_roundtrip);
    Report("session.find_shared", session_find);
    Report("session.add_remove", session_mutate);
    Report("baseline.memcpy16", memcpy16);
    Report("baseline.memcpy64", memcpy64);
    return 0;
}
#endif  // GO2CPP_BENCH_INDUSTRY_FRAME

// ===== 同口径工业库帧编解码基准（独立入口）=====
// 用块注释保留可直接复制的续行命令：C++20 把行尾反斜杠的行注释视为续行，
// GCC 13 会报 -Wcomment（multi-line comment），C++17 不报。
/*
编译：g++ -O3 -DNDEBUG -std=c++20 -Iinclude -DGO2CPP_BENCH_INDUSTRY_FRAME \
  tests/bento/bench_bento_bc.cpp src/bento/net/frame.cpp src/hash/crc32.cpp \
  -I$HOME/bento11-deps/root/usr/include \
  -L$HOME/bento11-deps/root/usr/lib/x86_64-linux-gnu \
  -Wl,-rpath,$HOME/bento11-deps/root/usr/lib/x86_64-linux-gnu \
  -lprotobuf -lflatbuffers -lmsgpackc -o /tmp/bench_bento11
运行：taskset -c 2 /tmp/bench_bento11
*/

#ifdef GO2CPP_BENCH_INDUSTRY_FRAME
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <flatbuffers/flatbuffers.h>
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <msgpack.h>

#include "go2cpp/bento/net/frame.hpp"
#include "go2cpp/hash/crc32.hpp"

namespace {

using Clock = std::chrono::steady_clock;
namespace pbio = google::protobuf::io;
using go2cpp::bento::net::ComputeFrameChecksum;
using go2cpp::bento::net::DecodeView;
using go2cpp::bento::net::EncodeInto;
using go2cpp::bento::net::Frame;
using go2cpp::bento::net::FrameStatus;
using go2cpp::bento::net::FrameView;
using go2cpp::hash::AsBytes;
using go2cpp::hash::Crc32;
using go2cpp::hash::IEEETable;

constexpr std::size_t kPayload = 1024;
constexpr int kRounds = 5;
constexpr std::uint64_t kIters = 300000;

volatile std::uint64_t g_sink = 0;

double MedianI(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

double CvI(const std::vector<double>& v) {
    double sum = 0;
    for (double x : v) sum += x;
    const double mean = sum / static_cast<double>(v.size());
    double var = 0;
    for (double x : v) var += (x - mean) * (x - mean);
    return mean == 0 ? 0 : std::sqrt(var / static_cast<double>(v.size())) / mean * 100.0;
}

template <typename Fn>
double MeasureI(Fn fn, std::uint64_t iters) {
    for (int i = 0; i < 2000; ++i) fn();
    const auto start = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) fn();
    const auto end = Clock::now();
    return static_cast<double>(
               std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
           static_cast<double>(iters);
}

void RunI(const char* name, const std::vector<double>& samples) {
    std::printf("RESULT %-30s median_ns=%8.3f cv_pct=%5.2f min_ns=%8.3f max_ns=%8.3f\n", name,
                MedianI(samples), CvI(samples),
                *std::min_element(samples.begin(), samples.end()),
                *std::max_element(samples.begin(), samples.end()));
}

// protobuf：field 1 = bytes（wire type 2），与 tests/bench/a3_bento_bench.cpp 一致。
std::size_t PbEncode(const std::string& payload, std::string* out) {
    pbio::ArrayOutputStream stream(out->data(), static_cast<int>(out->size()));
    pbio::CodedOutputStream coded(&stream);
    coded.WriteVarint32((1u << 3) | 2u);
    coded.WriteVarint32(static_cast<std::uint32_t>(payload.size()));
    coded.WriteRaw(payload.data(), static_cast<int>(payload.size()));
    coded.Trim();
    return static_cast<std::size_t>(coded.ByteCount());
}

bool PbDecode(const char* data, std::size_t size, std::string* payload) {
    pbio::ArrayInputStream stream(data, static_cast<int>(size));
    pbio::CodedInputStream coded(&stream);
    std::uint32_t tag = 0;
    std::uint32_t length = 0;
    if (!coded.ReadVarint32(&tag) || !coded.ReadVarint32(&length)) return false;
    if (length > payload->size()) payload->resize(length);
    return coded.ReadRaw(length == 0 ? nullptr : &(*payload)[0], static_cast<int>(length));
}

}  // namespace

int main() {
    Frame frame;
    frame.type = 7;
    frame.payload.assign(kPayload, 0x5A);
    std::vector<std::uint8_t> wire(go2cpp::bento::net::kMaxEncodedFrameBytes);
    std::size_t written = 0;
    if (!EncodeInto(frame, wire.data(), wire.size(), &written)) return 2;

    std::string pb_payload(kPayload, 'a');
    std::string pb_wire(2048, '\0');
    const std::size_t pb_bytes = PbEncode(pb_payload, &pb_wire);
    std::string pb_decoded(kPayload, '\0');

    flatbuffers::FlatBufferBuilder fbb(2048);
    {
        const auto vec = fbb.CreateVector(frame.payload.data(), frame.payload.size());
        fbb.Finish(vec);
    }
    const std::size_t fb_bytes = fbb.GetSize();

    msgpack_sbuffer msbuf;
    msgpack_sbuffer_init(&msbuf);
    {
        msgpack_packer pk;
        msgpack_packer_init(&pk, &msbuf, msgpack_sbuffer_write);
        msgpack_pack_str(&pk, kPayload);
        msgpack_pack_str_body(&pk, frame.payload.data(), kPayload);
    }
    const std::size_t mp_bytes = msbuf.size;
    std::string mp_decoded(kPayload, '\0');

    std::printf("WIRE bento=%zu protobuf=%zu flatbuffers=%zu msgpack=%zu\n", written, pb_bytes,
                fb_bytes, mp_bytes);

    std::vector<double> bento_enc, bento_dec, bento_crc;
    std::vector<double> pb_enc, pb_dec, pbcrc_enc, pbcrc_dec;
    std::vector<double> fb_enc, fb_dec, fbcrc_enc, fbcrc_dec;
    std::vector<double> mp_enc, mp_dec, mpcrc_enc, mpcrc_dec;
    std::vector<double> memcpy1k;

    for (int r = 0; r < kRounds; ++r) {
        bento_enc.push_back(MeasureI(
            [&] {
                if (!EncodeInto(frame, wire.data(), wire.size(), &written)) std::abort();
                g_sink += written;
            },
            kIters));
        bento_dec.push_back(MeasureI(
            [&] {
                FrameView view;
                if (DecodeView(wire.data(), written, &view) != FrameStatus::kOk) std::abort();
                g_sink += view.payload_bytes;
            },
            kIters));
        bento_crc.push_back(MeasureI(
            [&] { g_sink += ComputeFrameChecksum(wire.data(), frame.payload.data(), kPayload); },
            kIters));

        pb_enc.push_back(MeasureI(
            [&] {
                g_sink += PbEncode(pb_payload, &pb_wire);
            },
            kIters));
        pb_dec.push_back(MeasureI(
            [&] {
                if (!PbDecode(pb_wire.data(), pb_bytes, &pb_decoded)) std::abort();
                g_sink += pb_decoded.size();
            },
            kIters));
        pbcrc_enc.push_back(MeasureI(
            [&] {
                const std::size_t n = PbEncode(pb_payload, &pb_wire);
                g_sink += Crc32::Update(0, IEEETable, AsBytes(pb_wire.data(), n));
            },
            kIters));
        pbcrc_dec.push_back(MeasureI(
            [&] {
                g_sink += Crc32::Update(0, IEEETable, AsBytes(pb_wire.data(), pb_bytes));
                if (!PbDecode(pb_wire.data(), pb_bytes, &pb_decoded)) std::abort();
                g_sink += pb_decoded.size();
            },
            kIters));

        fb_enc.push_back(MeasureI(
            [&] {
                fbb.Clear();
                const auto vec = fbb.CreateVector(frame.payload.data(), frame.payload.size());
                fbb.Finish(vec);
                g_sink += fbb.GetSize();
            },
            kIters));
        fb_dec.push_back(MeasureI(
            [&] {
                const auto* v = flatbuffers::GetRoot<flatbuffers::Vector<std::uint8_t>>(
                    fbb.GetBufferPointer());
                g_sink += v->size() + v->Get(0);
            },
            kIters));
        fbcrc_enc.push_back(MeasureI(
            [&] {
                fbb.Clear();
                const auto vec = fbb.CreateVector(frame.payload.data(), frame.payload.size());
                fbb.Finish(vec);
                g_sink += Crc32::Update(0, IEEETable,
                                        AsBytes(fbb.GetBufferPointer(), fbb.GetSize()));
            },
            kIters));
        fbcrc_dec.push_back(MeasureI(
            [&] {
                g_sink += Crc32::Update(0, IEEETable,
                                        AsBytes(fbb.GetBufferPointer(), fbb.GetSize()));
                const auto* v = flatbuffers::GetRoot<flatbuffers::Vector<std::uint8_t>>(
                    fbb.GetBufferPointer());
                g_sink += v->size();
            },
            kIters));

        mp_enc.push_back(MeasureI(
            [&] {
                msgpack_sbuffer_clear(&msbuf);
                msgpack_packer pk;
                msgpack_packer_init(&pk, &msbuf, msgpack_sbuffer_write);
                msgpack_pack_str(&pk, kPayload);
                msgpack_pack_str_body(&pk, frame.payload.data(), kPayload);
                g_sink += msbuf.size;
            },
            kIters));
        mp_dec.push_back(MeasureI(
            [&] {
                msgpack_unpacked result;
                msgpack_unpacked_init(&result);
                if (msgpack_unpack_next(&result, msbuf.data, msbuf.size, nullptr) !=
                    MSGPACK_UNPACK_SUCCESS) {
                    std::abort();
                }
                std::memcpy(mp_decoded.data(), result.data.via.str.ptr, result.data.via.str.size);
                msgpack_unpacked_destroy(&result);
                g_sink += mp_decoded.size();
            },
            kIters));
        mpcrc_enc.push_back(MeasureI(
            [&] {
                msgpack_sbuffer_clear(&msbuf);
                msgpack_packer pk;
                msgpack_packer_init(&pk, &msbuf, msgpack_sbuffer_write);
                msgpack_pack_str(&pk, kPayload);
                msgpack_pack_str_body(&pk, frame.payload.data(), kPayload);
                g_sink += Crc32::Update(0, IEEETable, AsBytes(msbuf.data, msbuf.size));
            },
            kIters));
        mpcrc_dec.push_back(MeasureI(
            [&] {
                g_sink += Crc32::Update(0, IEEETable, AsBytes(msbuf.data, msbuf.size));
                msgpack_unpacked result;
                msgpack_unpacked_init(&result);
                if (msgpack_unpack_next(&result, msbuf.data, msbuf.size, nullptr) !=
                    MSGPACK_UNPACK_SUCCESS) {
                    std::abort();
                }
                std::memcpy(mp_decoded.data(), result.data.via.str.ptr, result.data.via.str.size);
                msgpack_unpacked_destroy(&result);
                g_sink += mp_decoded.size();
            },
            kIters));

        memcpy1k.push_back(MeasureI(
            [&] {
                std::memcpy(wire.data(), frame.payload.data(), kPayload);
                g_sink += wire[0];
            },
            kIters));
    }

    RunI("bento_frame_encode_1k", bento_enc);
    RunI("bento_frame_decode_1k", bento_dec);
    RunI("bento_crc_only_1k", bento_crc);
    RunI("protobuf_encode_1k", pb_enc);
    RunI("protobuf_decode_1k", pb_dec);
    RunI("protobuf_crc_encode_1k", pbcrc_enc);
    RunI("protobuf_crc_decode_1k", pbcrc_dec);
    RunI("flatbuffers_encode_1k", fb_enc);
    RunI("flatbuffers_decode_1k", fb_dec);
    RunI("flatbuffers_crc_encode_1k", fbcrc_enc);
    RunI("flatbuffers_crc_decode_1k", fbcrc_dec);
    RunI("msgpack_encode_1k", mp_enc);
    RunI("msgpack_decode_1k", mp_dec);
    RunI("msgpack_crc_encode_1k", mpcrc_enc);
    RunI("msgpack_crc_decode_1k", mpcrc_dec);
    RunI("memcpy_1k", memcpy1k);
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
#endif
