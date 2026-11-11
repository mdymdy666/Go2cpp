/**
 * @file app_test_frame_bits.cpp
 * @brief Bit-level frame codec round trips, protocol-code separation and
 *        bento_bridge status mapping.
 *
 * Coverage adds to `app_test_frame.cpp` (which already covers per-type round
 * trips, sticky/half packets, invalid R-bit/length/type and the standard
 * payload codecs):
 *
 * - exact 9-byte header layout (24-bit length, type, flags, 31-bit stream id);
 * - every header bit flipped independently: the decoder must either reject
 *   the frame or expose exactly the flipped field value;
 * - every payload bit flipped independently: byte-exact round trip;
 * - all 256 flag values survive (unknown bits are preserved, not masked);
 * - 24-bit length boundaries and the 1 MiB default / 16 MiB hard limit;
 * - streaming decoder fed one byte at a time;
 * - `ErrorCode` (uint32_t protocol code) and `FrameStatus` (uint8_t decode
 *   status) are distinct types with distinct value spaces - neither is wired
 *   into the other;
 * - bento_bridge `Status` mapping for every documented failure class.
 *
 * The file uses only the C++ standard library so it builds on Windows and
 * POSIX alike; the `_WIN32` branch keeps the protocol-code ABI assertions.
 *
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#include "go2cpp/app/frame.hpp"

#include "app_test_support.hpp"

#if defined(GO2CPP_APP_HAS_BENTO)
#include "go2cpp/app/bento_bridge.hpp"
#include "go2cpp/bento/net/frame.hpp"
#include "go2cpp/network/endian.hpp"
#endif

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace go2cpp::app;

/// @brief Known frame-type bytes (0x00..0x04, 0x06, 0x07, 0x08, 0x0d).
bool IsKnownTypeByte(std::uint8_t value) {
    return value <= 0x0du && ((0x21DFu >> value) & 1u) != 0;
}

std::vector<std::uint8_t> Pattern(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> bytes(size);
    std::uint32_t state = 0x9E3779B9u ^ seed;
    for (std::size_t index = 0; index < size; ++index) {
        state = state * 1664525u + 1013904223u;
        bytes[index] = static_cast<std::uint8_t>(state >> 24);
    }
    return bytes;
}

Frame MakeFrame(FrameType type, std::uint8_t flags, std::uint32_t stream_id,
                std::vector<std::uint8_t> payload) {
    Frame frame;
    frame.type = type;
    frame.flags = flags;
    frame.stream_id = stream_id;
    frame.payload = std::move(payload);
    return frame;
}

/// @brief 24-bit big-endian length stored in header bytes [0,3).
std::uint32_t HeaderLength(const std::vector<std::uint8_t>& bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 16) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           static_cast<std::uint32_t>(bytes[2]);
}

/// @brief 31-bit big-endian stream id stored in header bytes [5,9).
std::uint32_t HeaderStreamId(const std::vector<std::uint8_t>& bytes) {
    return (static_cast<std::uint32_t>(bytes[5]) << 24) |
           (static_cast<std::uint32_t>(bytes[6]) << 16) |
           (static_cast<std::uint32_t>(bytes[7]) << 8) |
           static_cast<std::uint32_t>(bytes[8]);
}

void HeaderBitLayout() {
    APP_SCENARIO("frame: exact 9-byte header layout");
    // Length 0x010203 (66051) must be big-endian in bytes [0,3).
    Frame frame = MakeFrame(FrameType::kResourceIndex, 0xA5u, 0x12345678u,
                            Pattern(0x010203u, 7));
    const std::vector<std::uint8_t> bytes = EncodeFrame(frame);
    APP_REQUIRE(bytes.size() == kFrameHeaderBytes + 0x010203u);
    APP_CHECK(bytes[0] == 0x01u);
    APP_CHECK(bytes[1] == 0x02u);
    APP_CHECK(bytes[2] == 0x03u);
    APP_CHECK(bytes[3] == 0x0du);
    APP_CHECK(bytes[4] == 0xA5u);
    APP_CHECK(bytes[5] == 0x12u);
    APP_CHECK(bytes[6] == 0x34u);
    APP_CHECK(bytes[7] == 0x56u);
    APP_CHECK(bytes[8] == 0x78u);
    APP_CHECK(HeaderLength(bytes) == 0x010203u);
    APP_CHECK(HeaderStreamId(bytes) == 0x12345678u);
    // Payload starts exactly at byte 9 and is byte-identical.
    APP_CHECK(std::equal(frame.payload.begin(), frame.payload.end(),
                         bytes.begin() + static_cast<std::ptrdiff_t>(kFrameHeaderBytes)));
}

void HeaderBitFlips() {
    APP_SCENARIO("frame: every header bit flip is rejected or exactly exposed");
    const std::vector<std::uint8_t> payload = Pattern(8, 11);
    Frame base = MakeFrame(FrameType::kData, 0x00u, 0x00010203u, payload);
    const std::vector<std::uint8_t> good = EncodeFrame(base);
    APP_REQUIRE(good.size() == kFrameHeaderBytes + payload.size());

    // --- type byte (index 3): known type stays decodable, unknown rejects. ---
    for (int bit = 0; bit < 8; ++bit) {
        std::vector<std::uint8_t> bytes = good;
        bytes[3] = static_cast<std::uint8_t>(bytes[3] ^ (1u << bit));
        Frame decoded;
        const FrameStatus status = DecodeFrame(bytes.data(), bytes.size(), &decoded);
        if (IsKnownTypeByte(bytes[3])) {
            APP_CHECK(status == FrameStatus::kOk);
            APP_CHECK(static_cast<std::uint8_t>(decoded.type) == bytes[3]);
        } else {
            APP_CHECK(status == FrameStatus::kInvalidType);
        }
    }

    // --- flags byte (index 4): all 8 bits are opaque and preserved. ---
    for (int bit = 0; bit < 8; ++bit) {
        std::vector<std::uint8_t> bytes = good;
        bytes[4] = static_cast<std::uint8_t>(bytes[4] ^ (1u << bit));
        Frame decoded;
        APP_CHECK(DecodeFrame(bytes.data(), bytes.size(), &decoded) == FrameStatus::kOk);
        APP_CHECK(decoded.flags == bytes[4]);
        APP_CHECK(decoded.stream_id == base.stream_id);
    }

    // --- stream id bytes (index 5..8): R-bit must reject, other 31 bits pass. ---
    for (int byte_index = 5; byte_index <= 8; ++byte_index) {
        for (int bit = 0; bit < 8; ++bit) {
            std::vector<std::uint8_t> bytes = good;
            bytes[static_cast<std::size_t>(byte_index)] =
                static_cast<std::uint8_t>(bytes[static_cast<std::size_t>(byte_index)] ^
                                          (1u << bit));
            Frame decoded;
            const FrameStatus status = DecodeFrame(bytes.data(), bytes.size(), &decoded);
            if (byte_index == 5 && bit == 7) {
                APP_CHECK(status == FrameStatus::kInvalidStreamId);
            } else {
                APP_CHECK(status == FrameStatus::kOk);
                APP_CHECK(decoded.stream_id == HeaderStreamId(bytes));
                APP_CHECK((decoded.stream_id & 0x80000000u) == 0);
            }
        }
    }

    // --- length bytes (index 0..2): exact 24-bit arithmetic. ---
    for (int byte_index = 0; byte_index <= 2; ++byte_index) {
        for (int bit = 0; bit < 8; ++bit) {
            std::vector<std::uint8_t> bytes = good;
            bytes[static_cast<std::size_t>(byte_index)] =
                static_cast<std::uint8_t>(bytes[static_cast<std::size_t>(byte_index)] ^
                                          (1u << bit));
            const std::uint32_t length = HeaderLength(bytes);
            Frame decoded;
            std::size_t consumed = 0;
            const FrameStatus status =
                DecodeFrame(bytes.data(), bytes.size(), &decoded, &consumed);
            if (length > kDefaultMaxFramePayload) {
                APP_CHECK(status == FrameStatus::kLengthExceeded);
            } else if (length + kFrameHeaderBytes > bytes.size()) {
                APP_CHECK(status == FrameStatus::kNeedMoreData);
            } else {
                APP_CHECK(status == FrameStatus::kOk);
                APP_CHECK(consumed == kFrameHeaderBytes + length);
                APP_CHECK(decoded.Size() == length);
            }
        }
    }

    // --- every payload bit flipped: byte-exact round trip. ---
    Frame base_payload = MakeFrame(FrameType::kHeaders, 0x0Fu, 9u, Pattern(64, 13));
    const std::vector<std::uint8_t> good_payload = EncodeFrame(base_payload);
    for (std::size_t index = 0; index < base_payload.payload.size(); ++index) {
        for (int bit = 0; bit < 8; ++bit) {
            Frame flipped = base_payload;
            flipped.payload[index] =
                static_cast<std::uint8_t>(flipped.payload[index] ^ (1u << bit));
            const std::vector<std::uint8_t> bytes = EncodeFrame(flipped);
            APP_REQUIRE(bytes.size() == flipped.payload.size() + kFrameHeaderBytes);
            Frame decoded;
            APP_CHECK(DecodeFrame(bytes.data(), bytes.size(), &decoded) == FrameStatus::kOk);
            APP_CHECK(decoded.payload == flipped.payload);
            APP_CHECK(decoded.type == flipped.type);
            APP_CHECK(decoded.flags == flipped.flags);
            APP_CHECK(decoded.stream_id == flipped.stream_id);
            // Bytes outside the flipped bit are identical to the original frame.
            const std::size_t changed = index + kFrameHeaderBytes;
            APP_CHECK(std::equal(good_payload.begin(), good_payload.begin() +
                                                        static_cast<std::ptrdiff_t>(changed),
                                 bytes.begin()));
        }
    }
}

void LengthBoundaries() {
    APP_SCENARIO("frame: 24-bit length boundaries");
    const std::vector<std::size_t> sizes = {0,  1,  2,  3,  127,  128,
                                            255, 256, 257, 65535, 65536, 65537};
    for (const std::size_t size : sizes) {
        Frame frame = MakeFrame(FrameType::kData, kFlagEndStream, 5u, Pattern(size, 3));
        const std::vector<std::uint8_t> bytes = EncodeFrame(frame);
        APP_REQUIRE(bytes.size() == kFrameHeaderBytes + size);
        APP_CHECK(HeaderLength(bytes) == size);
        Frame decoded;
        std::size_t consumed = 0;
        APP_CHECK(DecodeFrame(bytes.data(), bytes.size(), &decoded, &consumed) ==
                  FrameStatus::kOk);
        APP_CHECK(consumed == bytes.size());
        APP_CHECK(decoded.payload == frame.payload);
        APP_CHECK(decoded.Size() == size);
    }

    // Exactly 1 MiB is the default limit (inclusive), 1 MiB + 1 is rejected.
    Frame at_limit = MakeFrame(FrameType::kData, 0x00u, 1u, Pattern(kDefaultMaxFramePayload, 9));
    const std::vector<std::uint8_t> at_limit_bytes = EncodeFrame(at_limit);
    APP_REQUIRE(!at_limit_bytes.empty());
    Frame decoded;
    APP_CHECK(DecodeFrame(at_limit_bytes.data(), at_limit_bytes.size(), &decoded) ==
              FrameStatus::kOk);
    APP_CHECK(decoded.Size() == kDefaultMaxFramePayload);

    Frame over_limit =
        MakeFrame(FrameType::kData, 0x00u, 1u, Pattern(kDefaultMaxFramePayload + 1, 9));
    const std::vector<std::uint8_t> over_limit_bytes = EncodeFrame(over_limit);
    APP_REQUIRE(!over_limit_bytes.empty());
    APP_CHECK(DecodeFrame(over_limit_bytes.data(), over_limit_bytes.size(), &decoded) ==
              FrameStatus::kLengthExceeded);
    // Explicit max_payload is honoured at the exact boundary.
    APP_CHECK(DecodeFrame(over_limit_bytes.data(), over_limit_bytes.size(),
                          kDefaultMaxFramePayload + 1, &decoded) == FrameStatus::kOk);
    APP_CHECK(DecodeFrame(over_limit_bytes.data(), over_limit_bytes.size(),
                          kDefaultMaxFramePayload, &decoded) ==
              FrameStatus::kLengthExceeded);

    // The hard 24-bit limit: (1 << 24) - 1 encodes, (1 << 24) is refused.
    Frame hard_max =
        MakeFrame(FrameType::kData, 0x00u, 1u, Pattern(kMaxFramePayloadLimit, 21));
    APP_CHECK(EncodeFrame(hard_max).size() ==
              kFrameHeaderBytes + static_cast<std::size_t>(kMaxFramePayloadLimit));
    Frame beyond = MakeFrame(FrameType::kData, 0x00u, 1u,
                             Pattern(static_cast<std::size_t>(kMaxFramePayloadLimit) + 1, 21));
    APP_CHECK(EncodeFrame(beyond).empty());
    // stream id above 31 bits is refused by the encoder.
    Frame bad_stream = MakeFrame(FrameType::kData, 0x00u, kMaxStreamId + 1, {});
    APP_CHECK(EncodeFrame(bad_stream).empty());
}

void FlagAllValues() {
    APP_SCENARIO("frame: all 256 flag values are preserved");
    for (int value = 0; value < 256; ++value) {
        Frame frame = MakeFrame(FrameType::kPing, static_cast<std::uint8_t>(value), 0u,
                                Pattern(static_cast<std::size_t>(value % 17), 2));
        const std::vector<std::uint8_t> bytes = EncodeFrame(frame);
        APP_REQUIRE(bytes.size() == kFrameHeaderBytes + frame.payload.size());
        APP_CHECK(bytes[4] == static_cast<std::uint8_t>(value));
        Frame decoded;
        APP_CHECK(DecodeFrame(bytes.data(), bytes.size(), &decoded) == FrameStatus::kOk);
        APP_CHECK(decoded.flags == static_cast<std::uint8_t>(value));
        APP_CHECK(decoded.HasFlag(kFlagAck) == ((value & kFlagAck) != 0));
    }
}

void RandomBitwiseRoundTrip() {
    APP_SCENARIO("frame: 1000 random frames byte-exact, copy vs view identical");
    std::mt19937_64 rng(0xC0FFEEULL);
    const std::array<FrameType, 9> types = {
        FrameType::kData,       FrameType::kHeaders,     FrameType::kPriority,
        FrameType::kRstStream,  FrameType::kSettings,    FrameType::kPing,
        FrameType::kGoAway,     FrameType::kWindowUpdate, FrameType::kResourceIndex};
    for (int iteration = 0; iteration < 1000; ++iteration) {
        Frame frame;
        frame.type = types[static_cast<std::size_t>(rng() % types.size())];
        frame.flags = static_cast<std::uint8_t>(rng());
        frame.stream_id = static_cast<std::uint32_t>(rng() & kMaxStreamId);
        const std::size_t size = static_cast<std::size_t>(rng() % 256);
        frame.payload.resize(size);
        for (std::size_t index = 0; index < size; ++index) {
            frame.payload[index] = static_cast<std::uint8_t>(rng());
        }
        const std::vector<std::uint8_t> bytes = EncodeFrame(frame);
        APP_REQUIRE(bytes.size() == size + kFrameHeaderBytes);
        Frame copy;
        std::size_t consumed = 0;
        APP_REQUIRE(DecodeFrame(bytes.data(), bytes.size(), &copy, &consumed) ==
                    FrameStatus::kOk);
        APP_CHECK(consumed == bytes.size());
        APP_CHECK(copy.is_view() == false);
        APP_CHECK(copy.type == frame.type);
        APP_CHECK(copy.flags == frame.flags);
        APP_CHECK(copy.stream_id == frame.stream_id);
        APP_CHECK(copy.payload == frame.payload);
        Frame view;
        APP_REQUIRE(DecodeFrameView(bytes.data(), bytes.size(), kDefaultMaxFramePayload,
                                    &view, &consumed) == FrameStatus::kOk);
        APP_CHECK(consumed == bytes.size());
        // A zero-length payload is represented by a null view, so is_view() is
        // only true for non-empty payloads (see Frame::SetView's contract).
        APP_CHECK(view.is_view() == !frame.payload.empty());
        APP_CHECK(view.Size() == frame.payload.size());
        if (!frame.payload.empty()) {
            APP_CHECK(std::memcmp(view.Bytes(), frame.payload.data(), frame.payload.size()) == 0);
        }
    }
}

void StreamingDecoderBitwise() {
    APP_SCENARIO("frame: streaming decoder accepts every prefix only when complete");
    Frame frame = MakeFrame(FrameType::kHeaders, kFlagEndHeaders, 77u, Pattern(100, 5));
    const std::vector<std::uint8_t> bytes = EncodeFrame(frame);
    FrameDecoder decoder;
    for (std::size_t prefix = 0; prefix + 1 < bytes.size(); ++prefix) {
        decoder.Append(&bytes[prefix], 1);
        Frame partial;
        APP_CHECK(decoder.Next(&partial) == FrameStatus::kNeedMoreData);
        APP_CHECK(decoder.PendingBytes() == prefix + 1);
    }
    // The final byte completes the frame: exactly one kOk, then an empty buffer.
    decoder.Append(&bytes.back(), 1);
    Frame out;
    APP_CHECK(decoder.Next(&out) == FrameStatus::kOk);
    APP_CHECK(out.payload == frame.payload);
    APP_CHECK(decoder.PendingBytes() == 0);
    APP_CHECK(decoder.Next(&out) == FrameStatus::kNeedMoreData);
    // Re-run the whole frame in one append and verify it is decodable.
    FrameDecoder bulk;
    bulk.Append(bytes.data(), bytes.size());
    APP_CHECK(bulk.Next(&out) == FrameStatus::kOk);
    APP_CHECK(out.payload == frame.payload);
    APP_CHECK(bulk.PendingBytes() == 0);
    APP_CHECK(bulk.Next(&out) == FrameStatus::kNeedMoreData);
}

void ProtocolCodeSeparation() {
    APP_SCENARIO("frame: ErrorCode (uint32 protocol code) != FrameStatus (uint8 decode)");
    static_assert(sizeof(ErrorCode) == 4, "ErrorCode is a 32-bit protocol code");
    static_assert(sizeof(FrameStatus) == 1, "FrameStatus is a 1-byte decode status");
    static_assert(!std::is_same<ErrorCode, FrameStatus>::value,
                  "protocol code and decode status are distinct types");
    static_assert(static_cast<std::uint32_t>(ErrorCode::kNoError) == 0,
                  "ErrorCode numbering starts at 0");
    static_assert(static_cast<std::uint8_t>(FrameStatus::kOk) == 0,
                  "FrameStatus numbering starts at 0");

    const std::array<const char*, 12> error_names = {
        "NO_ERROR",          "PROTOCOL_ERROR", "INTERNAL_ERROR",   "FLOW_CONTROL_ERROR",
        "STREAM_CLOSED",     "FRAME_SIZE_ERROR", "REFUSED_STREAM",  "CANCEL",
        "CHECKSUM_ERROR",    "RESOURCE_NOT_FOUND", "RESUME_OUT_OF_RANGE",
        "INVALID_CHUNK"};
    for (std::size_t index = 0; index < error_names.size(); ++index) {
        const std::string name =
            ErrorCodeName(static_cast<ErrorCode>(static_cast<std::uint32_t>(index)));
        APP_CHECK(name == error_names[index]);
    }
    APP_CHECK(std::string(ErrorCodeName(static_cast<ErrorCode>(12u))) == "UNKNOWN");
    APP_CHECK(std::string(ErrorCodeName(static_cast<ErrorCode>(0xFFFFFFFFu))) == "UNKNOWN");

    const std::array<const char*, 6> status_names = {
        "OK", "NEED_MORE_DATA", "LENGTH_EXCEEDED", "INVALID_TYPE", "INVALID_STREAM_ID",
        "INVALID_ARGUMENT"};
    for (std::size_t index = 0; index < status_names.size(); ++index) {
        const std::string name =
            FrameStatusName(static_cast<FrameStatus>(static_cast<std::uint8_t>(index)));
        APP_CHECK(name == status_names[index]);
    }
    APP_CHECK(std::string(FrameStatusName(static_cast<FrameStatus>(6u))) == "UNKNOWN");
    APP_CHECK(std::string(FrameStatusName(static_cast<FrameStatus>(255u))) == "UNKNOWN");
    // A FrameStatus value must never be interpreted as an ErrorCode: the
    // protocol-code table stays in its own 32-bit space.
    APP_CHECK(static_cast<std::uint32_t>(FrameStatus::kOk) == 0u);
    APP_CHECK(static_cast<std::uint32_t>(ErrorCode::kNoError) == 0u);
    APP_CHECK(sizeof(ErrorCode) != sizeof(FrameStatus));

    // GOAWAY/RST_STREAM carry ErrorCode, never FrameStatus.
    const std::vector<std::uint8_t> goaway =
        EncodeGoAway(3u, ErrorCode::kChecksumError, "bit-level");
    std::uint32_t last_stream = 0;
    ErrorCode error = ErrorCode::kNoError;
    std::string debug;
    APP_REQUIRE(DecodeGoAway(goaway.data(), goaway.size(), &last_stream, &error, &debug));
    APP_CHECK(last_stream == 3u);
    APP_CHECK(error == ErrorCode::kChecksumError);
    APP_CHECK(debug == "bit-level");
    const std::vector<std::uint8_t> rst = EncodeRstStream(ErrorCode::kInvalidChunk);
    ErrorCode rst_error = ErrorCode::kNoError;
    APP_REQUIRE(DecodeRstStream(rst.data(), rst.size(), &rst_error));
    APP_CHECK(rst_error == ErrorCode::kInvalidChunk);
}

#if defined(GO2CPP_APP_HAS_BENTO)
void BentoStatusMatrix() {
    APP_SCENARIO("bento bridge: every Status value has one documented cause");
    namespace bridge = go2cpp::app::bento_bridge;
    const bridge::Config config;
    APP_CHECK(std::string(bridge::StatusName(bridge::Status::kOk)) == "OK");
    APP_CHECK(std::string(bridge::StatusName(bridge::Status::kNeedMoreData)) ==
              "NEED_MORE_DATA");
    APP_CHECK(std::string(bridge::StatusName(bridge::Status::kBadFrame)) == "BAD_FRAME");
    APP_CHECK(std::string(bridge::StatusName(bridge::Status::kBadFrameType)) ==
              "BAD_FRAME_TYPE");
    APP_CHECK(std::string(bridge::StatusName(bridge::Status::kBadPayload)) ==
              "BAD_PAYLOAD");
    APP_CHECK(std::string(bridge::StatusName(static_cast<bridge::Status>(5u))) == "UNKNOWN");
    static_assert(sizeof(bridge::Status) == 1, "bento Status is one byte");
    static_assert(!std::is_same<bridge::Status, FrameStatus>::value,
                  "bento Status must not alias FrameStatus");

    Frame frame = MakeFrame(FrameType::kHeaders, 0x0Bu, 0x00ABCDEFu, Pattern(37, 4));
    const std::vector<std::uint8_t> good = bridge::Encode(frame, config);
    APP_REQUIRE(good.size() ==
                go2cpp::bento::net::kGenericFrameHeaderBytes + kFrameHeaderBytes +
                    frame.payload.size());

    // kOk: copy and view decode agree, and the payload matches byte-for-byte.
    Frame decoded;
    std::size_t consumed = 0;
    APP_CHECK(bridge::Decode(good.data(), good.size(), &decoded, &consumed, config) ==
              bridge::Status::kOk);
    APP_CHECK(consumed == good.size());
    APP_CHECK(decoded.payload == frame.payload);
    Frame view;
    APP_CHECK(bridge::DecodeView(good.data(), good.size(), &view, &consumed, config) ==
              bridge::Status::kOk);
    APP_CHECK(view.is_view());
    APP_CHECK(view.payload.empty());
    APP_CHECK(view.Size() == frame.payload.size());

    // kNeedMoreData: every proper prefix of a complete Bento frame.
    for (std::size_t prefix = 0; prefix < good.size(); ++prefix) {
        const bridge::Status status =
            bridge::Decode(good.data(), prefix, &decoded, nullptr, config);
        APP_CHECK(status == bridge::Status::kNeedMoreData);
        APP_CHECK(bridge::DecodeView(good.data(), prefix, &view, nullptr, config) ==
                  bridge::Status::kNeedMoreData);
    }

    // kBadFrame: magic corruption and checksum corruption.
    std::vector<std::uint8_t> bad_magic = good;
    bad_magic[0] = static_cast<std::uint8_t>(bad_magic[0] ^ 0xFFu);
    APP_CHECK(bridge::Decode(bad_magic.data(), bad_magic.size(), &decoded, nullptr,
                             config) == bridge::Status::kBadFrame);
    std::vector<std::uint8_t> bad_crc = good;
    bad_crc[16] = static_cast<std::uint8_t>(bad_crc[16] ^ 0x01u);
    APP_CHECK(bridge::Decode(bad_crc.data(), bad_crc.size(), &decoded, nullptr, config) ==
              bridge::Status::kBadFrame);
    APP_CHECK(bridge::DecodeView(bad_crc.data(), bad_crc.size(), &view, nullptr, config) ==
              bridge::Status::kBadFrame);

    // kBadFrameType: a valid frame of another Bento type.
    bridge::Config other = config;
    other.frame_type = 0x4242u;
    const std::vector<std::uint8_t> other_type = bridge::Encode(frame, other);
    APP_REQUIRE(!other_type.empty());
    APP_CHECK(bridge::Decode(other_type.data(), other_type.size(), &decoded, nullptr,
                             config) == bridge::Status::kBadFrameType);

    // kBadPayload: a valid Bento frame carrying an invalid App frame type.
    std::vector<std::uint8_t> bad_payload = good;
    const std::size_t app_offset = go2cpp::bento::net::kGenericFrameHeaderBytes;
    bad_payload[app_offset + 3] = 0x7Fu;  // unknown app frame type
    const std::size_t app_bytes = bad_payload.size() - app_offset;
    const std::uint32_t checksum = go2cpp::bento::net::ComputeFrameChecksum(
        bad_payload.data(), bad_payload.data() + app_offset, app_bytes);
    go2cpp::net::WriteBE32(bad_payload.data() + 16, checksum);
    APP_CHECK(bridge::Decode(bad_payload.data(), bad_payload.size(), &decoded, nullptr,
                             config) == bridge::Status::kBadPayload);
    APP_CHECK(bridge::DecodeView(bad_payload.data(), bad_payload.size(), &view, nullptr,
                                 config) == bridge::Status::kBadPayload);

    // kBadPayload: a valid App frame larger than the configured payload cap.
    bridge::Config small = config;
    small.max_app_payload = 4;
    APP_CHECK(bridge::Decode(good.data(), good.size(), &decoded, nullptr, small) ==
              bridge::Status::kBadPayload);

    // Null output is a payload-level argument error, never a frame error.
    APP_CHECK(bridge::Decode(good.data(), good.size(), nullptr, nullptr, config) ==
              bridge::Status::kBadPayload);
    APP_CHECK(bridge::DecodeView(good.data(), good.size(), nullptr, nullptr, config) ==
              bridge::Status::kBadPayload);

    // Streaming Decoder reports the same mapping and keeps half packets pending.
    bridge::Decoder decoder(config);
    decoder.Append(good.data(), good.size() - 1);
    APP_CHECK(decoder.Next(&decoded) == bridge::Status::kNeedMoreData);
    APP_CHECK(decoder.PendingBytes() == good.size() - 1);
    decoder.Append(good.data() + good.size() - 1, 1);
    APP_CHECK(decoder.Next(&decoded) == bridge::Status::kOk);
    APP_CHECK(decoded.payload == frame.payload);
    APP_CHECK(decoder.PendingBytes() == 0);
    APP_CHECK(decoder.Next(&decoded) == bridge::Status::kNeedMoreData);
}
#endif  // GO2CPP_APP_HAS_BENTO

}  // namespace

int main() {
#if defined(_WIN32)
    const std::string platform_name = "Win32";
#else
    const std::string platform_name = "POSIX";
#endif
    APP_SCENARIO(std::string("app_frame_bits: codec invariants under ") + platform_name);
#if defined(_WIN32)
    // Windows/MSVC: the on-the-wire protocol numbers stay ABI-independent.
    APP_CHECK(sizeof(ErrorCode) == 4);
    APP_CHECK(sizeof(FrameStatus) == 1);
    APP_CHECK(kFrameHeaderBytes == 9);
    APP_CHECK(CHAR_BIT == 8);
#else
    // POSIX/GCC: the same wire invariants, verified from the other ABI.
    APP_CHECK(sizeof(ErrorCode) == 4);
    APP_CHECK(sizeof(FrameStatus) == 1);
    APP_CHECK(kFrameHeaderBytes == 9);
    APP_CHECK(CHAR_BIT == 8);
#endif

    HeaderBitLayout();
    HeaderBitFlips();
    LengthBoundaries();
    FlagAllValues();
    RandomBitwiseRoundTrip();
    StreamingDecoderBitwise();
    ProtocolCodeSeparation();
#if defined(GO2CPP_APP_HAS_BENTO)
    BentoStatusMatrix();
#endif
    return app_test::Finish("app_test_frame_bits");
}
