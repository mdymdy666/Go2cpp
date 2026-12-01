// Go2Cpp frame 模块最小示例：FrameSpec 定界 + Encode/Feed 往返 + 校验和拦截篡改。
/*
 * 编译（仓库根目录，命令写成单行，避免注释行尾的反斜杠触发续行警告）：
 *   mkdir -p .build-example-frame && g++ -std=c++17 -O2 -Iinclude examples/frame/frame_demo.cpp src/frame/frame_codec.cpp src/hash/crc32.cpp -pthread -o .build-example-frame/frame_demo
 *   ./.build-example-frame/frame_demo
 *
 * 依赖：frame 不是 header-only。FrameCodec 的成员函数与默认 CRC-32/IEEE
 * 校验和都实现在 src/frame/frame_codec.cpp（后者调用 src/hash/crc32.cpp），
 * 所以直编时必须带上这两个 .cpp；CMake 里的 go2cpp_frame 也是 STATIC 库，
 * 不是 INTERFACE target（见 cmake/Go2CppFrame.cmake）。
 */
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "go2cpp/frame/frame_codec.hpp"

namespace {

// 期望值集中在这里，变异时只改一处（README 的「变异」用它演示红绿）。
constexpr std::size_t kPayloadBytes = 11;  // "hello frame"
constexpr std::size_t kHeaderBytes = 12;   // magic 4 + version 1 + type 1 + flags 2 + length 4
constexpr std::size_t kChecksumBytes = 4;  // CRC-32/IEEE 放在帧尾
constexpr std::size_t kWireBytes = kHeaderBytes + kPayloadBytes + kChecksumBytes;

// 任一条断言失败就打印 MISMATCH，main 汇总后返回 1。
bool Check(bool condition, const char* what) {
    if (condition) {
        return true;
    }
    std::printf("MISMATCH: %s\n", what);
    return false;
}

// 解码出的 payload 按文本打印（本示例载荷是 ASCII）。
std::string PayloadText(const std::vector<std::uint8_t>& payload) {
    return std::string(payload.begin(), payload.end());
}

// 帧头线上的 magic 是否与 spec 逐字节相等。
bool WireMagicMatches(const std::vector<std::uint8_t>& wire,
                      const std::array<std::uint8_t, go2cpp::frame::kMagicBytes>& magic) {
    if (wire.size() < magic.size()) {
        return false;
    }
    for (std::size_t i = 0; i < magic.size(); ++i) {
        if (wire[i] != magic[i]) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    using go2cpp::frame::Error;
    using go2cpp::frame::ErrorCode;
    using go2cpp::frame::Frame;
    using go2cpp::frame::FrameCodec;
    using go2cpp::frame::MakeFrameSpec;
    using go2cpp::frame::MakeMagic;

    bool ok = true;

    // 1) FrameSpec：magic / version / max_payload 显式给出；checksum 字段的类型是
    //    std::function<std::uint32_t(const std::uint8_t*, std::size_t)>，
    //    这里显式指向默认的 CRC-32/IEEE 实现（与不赋值时的默认值相同）。
    go2cpp::frame::FrameSpec spec = MakeFrameSpec(MakeMagic("GFMM"), 1, 65536);
    spec.checksum = &go2cpp::frame::Crc32IeeeFrameChecksum;
    std::printf(
        "spec: magic=GFMM version=%u header_len=%d max_payload=%d "
        "checksum=crc32\n",
        static_cast<unsigned>(spec.version), spec.header_len, spec.max_payload);
    ok = Check(spec.Valid(), "构造出的 FrameSpec 应合法") && ok;

    // 2) 编码一条 Frame：type=1、flags=0、payload="hello frame"。
    Frame out;
    out.type = 1;
    out.flags = 0;
    const std::string text = "hello frame";
    out.payload.assign(text.begin(), text.end());

    FrameCodec encoder(spec);
    std::vector<std::uint8_t> wire;
    Error err;
    const bool encoded = encoder.Encode(out, &wire, &err);
    ok = Check(encoded, "Encode 应成功") && ok;
    if (!encoded) {
        std::printf("encode error: %s (%d)\n", go2cpp::frame::ErrorCodeName(err.code),
                    static_cast<int>(err.code));
        return 1;
    }
    std::printf("encoded: %zu bytes\n", wire.size());
    ok = Check(wire.size() == kWireBytes, "整帧字节数应等于 12 + 11 + 4") && ok;

    // 3) 线上帧头：magic 逐字节相等、version 相等（往返覆盖 magic/version）。
    ok = Check(WireMagicMatches(wire, spec.magic), "线上 magic 与 FrameSpec 不一致") && ok;
    ok = Check(wire.size() >= 5 && wire[4] == spec.version,
               "线上 version 与 FrameSpec 不一致") &&
         ok;

    // 4) 解码回来：新 codec 用同一 spec，一次 Feed 应恰好解出一帧。
    //    变异点：把下面的 MakeFrameSpec(MakeMagic("GFMM"), ...) 改成
    //    MakeFrameSpec(MakeMagic("GFMN"), ...)，解码会返回 kBadMagic。
    FrameCodec decoder(MakeFrameSpec(MakeMagic("GFMM"), 1, 65536));
    std::vector<Frame> frames;
    std::size_t consumed = 0;
    err.Clear();
    const bool decoded =
        decoder.Feed(wire.data(), wire.size(), &frames, &consumed, &err);
    ok = Check(decoded, "Feed 应成功解出一帧") && ok;
    ok = Check(consumed == wire.size(), "consumed 应等于整帧字节数") && ok;
    ok = Check(frames.size() == 1, "应恰好解出一帧") && ok;

    if (decoded && frames.size() == 1) {
        const Frame& got = frames[0];
        const std::string got_text = PayloadText(got.payload);
        std::printf("roundtrip: type=%u flags=%u payload=\"%s\"\n",
                    static_cast<unsigned>(got.type), static_cast<unsigned>(got.flags),
                    got_text.c_str());
        ok = Check(got.type == out.type, "type 往返不一致") && ok;
        ok = Check(got.flags == out.flags, "flags 往返不一致") && ok;
        ok = Check(got.payload == out.payload, "payload 往返不一致") && ok;
    } else {
        ok = false;
    }

    // 5) 失败路径 A：篡改 payload 的一个字节（'h' -> 'i'），CRC 应报错。
    std::vector<std::uint8_t> bad_payload = wire;
    const std::uint8_t payload_before = bad_payload[kHeaderBytes];
    bad_payload[kHeaderBytes] ^= 0x01;
    FrameCodec payload_decoder(spec);
    frames.clear();
    consumed = 0;
    err.Clear();
    const bool payload_accepted =
        payload_decoder.Feed(bad_payload.data(), bad_payload.size(), &frames,
                             &consumed, &err);
    std::printf(
        "tamper payload byte[%zu] 0x%02x -> 0x%02x: error=%s (%d)\n",
        kHeaderBytes, static_cast<unsigned>(payload_before),
        static_cast<unsigned>(bad_payload[kHeaderBytes]),
        go2cpp::frame::ErrorCodeName(err.code), static_cast<int>(err.code));
    ok = Check(!payload_accepted, "篡改 payload 后 Feed 应失败") && ok;
    ok = Check(err.code == ErrorCode::kChecksumMismatch,
               "篡改 payload 应返回 kChecksumMismatch") &&
         ok;
    ok = Check(frames.empty(), "校验失败时不应产出帧") && ok;

    // 6) 失败路径 B：篡改帧尾校验和自己的一个字节，同样应报 kChecksumMismatch。
    std::vector<std::uint8_t> bad_checksum = wire;
    const std::uint8_t checksum_before = bad_checksum.back();
    bad_checksum.back() ^= 0x01;
    FrameCodec checksum_decoder(spec);
    frames.clear();
    consumed = 0;
    err.Clear();
    const bool checksum_accepted =
        checksum_decoder.Feed(bad_checksum.data(), bad_checksum.size(), &frames,
                              &consumed, &err);
    std::printf(
        "tamper checksum last byte 0x%02x -> 0x%02x: error=%s (%d)\n",
        static_cast<unsigned>(checksum_before),
        static_cast<unsigned>(bad_checksum.back()),
        go2cpp::frame::ErrorCodeName(err.code), static_cast<int>(err.code));
    ok = Check(!checksum_accepted, "篡改校验和后 Feed 应失败") && ok;
    ok = Check(err.code == ErrorCode::kChecksumMismatch,
               "篡改校验和应返回 kChecksumMismatch") &&
         ok;
    ok = Check(frames.empty(), "校验和失败时不应产出帧") && ok;

    if (!ok) {
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
