/**
 * @file test_audio.cpp
 * @brief 音频链路测试：格式/帧、G.711（穷举 + SNR）、PCM 1e5 帧逐字节一致、
 *        Opus（dlopen）往返与 PLC、RTP 头/标准 RTP 与旧 4B 分片头兼容、
 *        分片/重组（乱序/丢片/重复/超时）、
 *        抖动缓冲（乱序/丢包/自适应/序号回绕）、UDP 回环、端到端会话、
 *        PulseAudio 真实采集/播放 smoke、以及 >=1e7 的吞吐压测。
 * @details 与 `tests/media/test_transport.cpp` 同一套 `media_test_util.hpp`
 *          约定：断言不中断、SKIP 走 CTest 的 77 返回码、失败返回 1。
 *
 *          压测（`TestBench`）默认执行，打印 `[PERF]` 前缀行供报告提取；
 *          规模固定 1e7 样本/包，单次全量 < 2s，不拖慢 CTest。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "go2cpp/media/audio.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

using Clock = std::chrono::steady_clock;

double MsSince(const Clock::time_point& start) {
    return std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(Clock::now() -
                                                                                 start)
        .count();
}

std::int64_t NowNsTest() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
        .count();
}

/// @brief 按给定延迟计算 SNR（dB）：output[i + lag] ≈ input[i]。
/// @details Opus 的编码器 lookahead 是固定的 6.5ms（48kHz 下 312 样本），
///          真实 WebRTC 也用 OPUS_GET_LOOKAHEAD 做同样的补偿。测试不去
///          「猜」延迟，而是按采样率换算后允许 ±4 个样本的微调（重采样相位）。
double SnrAtLag(const std::vector<std::int16_t>& input, const std::vector<std::int16_t>& output,
                int lag) {
    const int count = static_cast<int>(std::min(input.size(), output.size()));
    double signal = 0.0;
    double noise = 0.0;
    for (int i = std::max(0, -lag); i + lag < count; ++i) {
        const double original = static_cast<double>(input[static_cast<std::size_t>(i)]);
        const double restored =
            static_cast<double>(output[static_cast<std::size_t>(i + lag)]);
        signal += original * original;
        noise += (original - restored) * (original - restored);
    }
    return 10.0 * std::log10(signal / std::max(noise, 1e-9));
}

AudioFormat MakeFormat(int rate, int channels, int frames = 0) {
    AudioFormat format;
    format.sample_rate = rate;
    format.channels = channels;
    format.frames_per_packet = frames;
    return format;
}

AudioCaptureConfig MakeCapture(const AudioFormat& format, SyntheticAudioPattern pattern) {
    AudioCaptureConfig config;
    config.format = format;
    config.pattern = pattern;
    return config;
}

// ---------------------------------------------------------------------------
// 1. 格式与帧
// ---------------------------------------------------------------------------

void TestFormatAndFrame() {
    std::printf("[TEST] format/frame\n");
    const AudioFormat mono = MakeFormat(44100, 1);
    MEDIA_CHECK(mono.Valid());
    MEDIA_CHECK_EQ(mono.EffectiveFramesPerPacket(), 441);
    MEDIA_CHECK_EQ(mono.BytesPerFrame(), 2);
    MEDIA_CHECK_EQ(mono.BytesPerPacket(), 882);
    MEDIA_CHECK_EQ(mono.PacketDurationUs(), 10000);

    const AudioFormat stereo = MakeFormat(48000, 2);
    MEDIA_CHECK_EQ(stereo.EffectiveFramesPerPacket(), 480);
    MEDIA_CHECK_EQ(stereo.BytesPerPacket(), 1920);
    MEDIA_CHECK_EQ(stereo.PacketDurationUs(), 10000);

    const AudioFormat twenty_ms = MakeFormat(44100, 1, 882);
    MEDIA_CHECK_EQ(twenty_ms.BytesPerPacket(), 1764);
    MEDIA_CHECK_EQ(twenty_ms.PacketDurationUs(), 20000);

    AudioFormat bad = MakeFormat(0, 1);
    MEDIA_CHECK(!bad.Valid());
    bad = MakeFormat(44100, 3);
    MEDIA_CHECK(!bad.Valid());
    bad = MakeFormat(1000, 1);
    MEDIA_CHECK(!bad.Valid());

    AudioFrame frame;
    frame.format = mono;
    frame.data.assign(882, 0);
    MEDIA_CHECK(frame.Valid());
    MEDIA_CHECK_EQ(frame.samples(), 441U);
    MEDIA_CHECK_EQ(frame.frames(), 441U);
    frame.data.assign(880, 0);
    MEDIA_CHECK(!frame.Valid());
    frame.data.clear();
    MEDIA_CHECK(!frame.Valid());

    // 校验和稳定性 + RMS。
    AudioFrame tone;
    tone.format = mono;
    tone.data.assign(882, 0);
    auto* samples = reinterpret_cast<std::int16_t*>(tone.data.data());
    samples[0] = 1000;
    samples[1] = -1000;
    const std::uint64_t checksum = tone.Checksum();
    MEDIA_CHECK_EQ(checksum, tone.Checksum());
    MEDIA_CHECK_GE(tone.Rms(), 1.0);
    tone.data[0] = static_cast<std::uint8_t>(tone.data[0] ^ 0xFFU);
    MEDIA_CHECK(checksum != tone.Checksum());

    // 编解码名字/解析/负载类型。
    MEDIA_CHECK(std::strcmp(AudioCodecName(AudioCodec::kOpus), "opus") == 0);
    AudioCodec parsed = AudioCodec::kPcmS16LE;
    MEDIA_CHECK(ParseAudioCodec("pcmu", &parsed));
    MEDIA_CHECK(parsed == AudioCodec::kPcmu);
    MEDIA_CHECK(ParseAudioCodec("alaw", &parsed));
    MEDIA_CHECK(parsed == AudioCodec::kPcma);
    MEDIA_CHECK(!ParseAudioCodec("bogus", &parsed));
    MEDIA_CHECK_EQ(DefaultAudioPayloadType(AudioCodec::kOpus), 111);
    MEDIA_CHECK_EQ(DefaultAudioPayloadType(AudioCodec::kPcmu), 0);
    MEDIA_CHECK_EQ(DefaultAudioPayloadType(AudioCodec::kPcma), 8);
}

// ---------------------------------------------------------------------------
// 2. G.711
// ---------------------------------------------------------------------------

void TestG711() {
    std::printf("[TEST] g711\n");
    // 表实现与教科书基线必须逐字节一致（穷举全部 65536 个输入）。
    int mismatches = 0;
    for (int value = -32768; value <= 32767; ++value) {
        const auto sample = static_cast<std::int16_t>(value);
        if (detail::UlawEncodeBaseline(sample) != detail::UlawEncodeTable(sample)) {
            ++mismatches;
        }
    }
    MEDIA_CHECK_EQ(mismatches, 0);

    // 解码单调性：µ-law 的值随码字增大而增大（同一符号内）。
    bool monotonic = true;
    for (int value = 0; value < 127; ++value) {
        if (detail::UlawDecodeTable(static_cast<std::uint8_t>(value)) >
            detail::UlawDecodeTable(static_cast<std::uint8_t>(value + 1))) {
            monotonic = false;
            break;
        }
    }
    MEDIA_CHECK(monotonic);
    MEDIA_CHECK_EQ(detail::UlawDecodeTable(0x7F), 0);
    MEDIA_CHECK_EQ(detail::UlawDecodeTable(0xFF), 0);
    // 标准 µ-law：0x00 是最大负值，0x80 是最大正值。
    MEDIA_CHECK(detail::UlawDecodeTable(0x00) < 0);
    MEDIA_CHECK(detail::UlawDecodeTable(0x80) > 0);

    // 端到端：440Hz 正弦 → G.711 → 解码，SNR 应 >= 30dB（µ-law 理论约 38dB）。
    const AudioFormat format = MakeFormat(44100, 1);
    AudioCaptureConfig capture = MakeCapture(format, SyntheticAudioPattern::kSine440);
    auto source = CreateSyntheticAudioSource(capture, nullptr);
    MEDIA_CHECK(source != nullptr);

    for (const AudioCodec codec : {AudioCodec::kPcmu, AudioCodec::kPcma}) {
        AudioEncoderConfig encoder_config;
        encoder_config.codec = codec;
        encoder_config.format = format;
        std::string error;
        auto encoder = CreateAudioEncoder(encoder_config, &error);
        MEDIA_CHECK(encoder != nullptr);
        auto decoder = CreateAudioDecoder(codec, format, &error);
        MEDIA_CHECK(decoder != nullptr);
        if (encoder == nullptr || decoder == nullptr) {
            continue;
        }

        double signal = 0.0;
        double noise = 0.0;
        std::uint64_t samples_compared = 0;
        for (int frame_index = 0; frame_index < 200; ++frame_index) {
            AudioFrame pcm;
            MEDIA_CHECK(source->Read(&pcm));
            std::vector<std::uint8_t> payload;
            MEDIA_CHECK(encoder->Encode(pcm, &payload));
            if (codec == AudioCodec::kPcmu) {
                MEDIA_CHECK_EQ(payload.size(), pcm.samples());
            }
            AudioFrame decoded;
            MEDIA_CHECK(decoder->Decode(payload.data(), payload.size(), &decoded));
            MEDIA_CHECK(decoded.Valid());
            const auto* in = reinterpret_cast<const std::int16_t*>(pcm.data.data());
            const auto* out = reinterpret_cast<const std::int16_t*>(decoded.data.data());
            for (std::size_t i = 0; i < pcm.samples(); ++i) {
                const double original = static_cast<double>(in[i]);
                const double error_value = original - static_cast<double>(out[i]);
                signal += original * original;
                noise += error_value * error_value;
                ++samples_compared;
            }
        }
        MEDIA_CHECK_GE(samples_compared, 80000U);
        const double snr = 10.0 * std::log10(signal / std::max(noise, 1e-9));
        std::printf("       %s snr=%.2f dB\n", AudioCodecName(codec), snr);
        MEDIA_CHECK_GE(snr, 30.0);
    }

    // PLC：空负载输出等长帧且计入 concealed。
    auto decoder = CreateAudioDecoder(AudioCodec::kPcmu, format, nullptr);
    MEDIA_CHECK(decoder != nullptr);
    if (decoder != nullptr) {
        AudioFrame concealed;
        MEDIA_CHECK(decoder->Decode(nullptr, 0, &concealed));
        MEDIA_CHECK(concealed.Valid());
        MEDIA_CHECK_EQ(concealed.data.size(), static_cast<std::size_t>(format.BytesPerPacket()));
        MEDIA_CHECK_EQ(decoder->concealed_frames(), 1U);
        MEDIA_CHECK_EQ(decoder->decoded_frames(), 0U);
    }
}

// ---------------------------------------------------------------------------
// 3. PCM 1e5 帧逐字节一致
// ---------------------------------------------------------------------------

void TestPcmPipeline1e5() {
    std::printf("[TEST] pcm 1e5 frames\n");
    const AudioFormat format = MakeFormat(44100, 1);
    AudioCaptureConfig capture = MakeCapture(format, SyntheticAudioPattern::kNoise);
    auto source = CreateSyntheticAudioSource(capture, nullptr);
    MEDIA_CHECK(source != nullptr);

    AudioEncoderConfig encoder_config;
    encoder_config.codec = AudioCodec::kPcmS16LE;
    encoder_config.format = format;
    auto encoder = CreateAudioEncoder(encoder_config, nullptr);
    auto decoder = CreateAudioDecoder(AudioCodec::kPcmS16LE, format, nullptr);
    MEDIA_CHECK(encoder != nullptr);
    MEDIA_CHECK(decoder != nullptr);
    if (encoder == nullptr || decoder == nullptr) {
        return;
    }

    AudioRtpPacketizer packetizer(0x0A0B0C0DU, 96);
    AudioRtpReassembler reassembler;
    std::vector<AudioRtpPacket> packets;
    std::vector<ReassembledAudio> complete;
    std::vector<std::uint8_t> payload;

    std::uint64_t mismatch = 0;
    std::uint64_t checksum_chain = 1469598103934665603ULL;
    std::uint64_t bytes = 0;
    std::uint64_t fragments = 0;
    const auto start = Clock::now();
    constexpr int kFrames = 100000;
    for (int index = 0; index < kFrames; ++index) {
        AudioFrame pcm;
        if (!source->Read(&pcm)) {
            ++mismatch;
            break;
        }
        pcm.timestamp = static_cast<std::uint32_t>(index) * 441U;
        if (!encoder->Encode(pcm, &payload)) {
            ++mismatch;
            break;
        }
        packets.clear();
        const int count = packetizer.Packetize(payload.data(), payload.size(), pcm.timestamp,
                                               &packets);
        if (count != 1) {
            ++mismatch;
            break;
        }
        fragments += static_cast<std::uint64_t>(count);
        bytes += payload.size();

        complete.clear();
        reassembler.Push(packets[0], static_cast<std::uint64_t>(index), &complete);
        if (complete.size() != 1) {
            ++mismatch;
            break;
        }
        AudioFrame decoded;
        if (!decoder->Decode(complete[0].payload.data(), complete[0].payload.size(), &decoded)) {
            ++mismatch;
            break;
        }
        if (decoded.data != pcm.data) {
            ++mismatch;
        }
        checksum_chain = checksum_chain * 1099511628211ULL + decoded.Checksum();
    }
    const double elapsed = MsSince(start);
    MEDIA_CHECK_EQ(mismatch, 0U);
    MEDIA_CHECK_EQ(bytes, static_cast<std::uint64_t>(kFrames) * 882U);
    MEDIA_CHECK_EQ(reassembler.completed(), static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(reassembler.fragments(), static_cast<std::uint64_t>(kFrames));
    std::printf("       100000 frames bytes=%llu ms=%.2f checksum=0x%016llx\n",
                static_cast<unsigned long long>(bytes), elapsed,
                static_cast<unsigned long long>(checksum_chain));
    MEDIA_CHECK_GE(fragments, static_cast<std::uint64_t>(kFrames));
}

// ---------------------------------------------------------------------------
// 4. Opus
// ---------------------------------------------------------------------------

void TestOpus() {
    std::printf("[TEST] opus\n");
    const AudioCodecAvailability availability = ProbeAudioCodecs();
    std::printf("       opus=%d library=%s version=%s detail=%s\n",
                availability.opus ? 1 : 0, availability.opus_library.c_str(),
                availability.opus_version.c_str(), availability.detail.c_str());
    if (!availability.opus) {
        media_test::Skip("libopus.so.0 unavailable");
        return;
    }

    struct Case {
        AudioFormat format;
        const char* name;
        double min_snr;
    };
    const Case cases[] = {
        {MakeFormat(48000, 1), "48k mono", 15.0},
        {MakeFormat(48000, 2), "48k stereo", 12.0},
        {MakeFormat(44100, 1), "44.1k mono (resampled)", 10.0},
    };
    for (const Case& item : cases) {
        // 扫频（非周期）用于延迟对齐：周期正弦的 MSE 在 lag±k*周期 上同样小。
        AudioCaptureConfig capture = MakeCapture(item.format, SyntheticAudioPattern::kSine440);
        auto source = CreateSyntheticAudioSource(capture, nullptr);
        AudioEncoderConfig encoder_config;
        encoder_config.codec = AudioCodec::kOpus;
        encoder_config.format = item.format;
        encoder_config.bitrate = 32000;
        std::string error;
        auto encoder = CreateAudioEncoder(encoder_config, &error);
        auto decoder = CreateAudioDecoder(AudioCodec::kOpus, item.format, &error);
        MEDIA_CHECK(encoder != nullptr);
        MEDIA_CHECK(decoder != nullptr);
        if (encoder == nullptr || decoder == nullptr) {
            std::printf("       %s: %s\n", item.name, error.c_str());
            continue;
        }
        std::vector<std::int16_t> input_samples;
        std::vector<std::int16_t> output_samples;
        std::uint64_t encoded_bytes = 0;
        constexpr int kFrames = 300;
        for (int index = 0; index < kFrames; ++index) {
            AudioFrame pcm;
            MEDIA_CHECK(source->Read(&pcm));
            std::vector<std::uint8_t> payload;
            if (!encoder->Encode(pcm, &payload)) {
                MEDIA_CHECK(false);
                break;
            }
            MEDIA_CHECK_GE(payload.size(), 1U);
            MEDIA_CHECK(payload.size() <= 1275U);
            encoded_bytes += payload.size();
            AudioFrame decoded;
            if (!decoder->Decode(payload.data(), payload.size(), &decoded)) {
                MEDIA_CHECK(false);
                break;
            }
            MEDIA_CHECK(decoded.Valid());
            const auto* in = reinterpret_cast<const std::int16_t*>(pcm.data.data());
            const auto* out = reinterpret_cast<const std::int16_t*>(decoded.data.data());
            input_samples.insert(input_samples.end(), in, in + pcm.samples());
            output_samples.insert(output_samples.end(), out, out + decoded.samples());
        }
        // Opus lookahead 6.5ms（312 样本 @48kHz）；按采样率换算后 ±4 微调。
        const int expected_lag = static_cast<int>(
            std::lround(312.0 * static_cast<double>(item.format.sample_rate) / 48000.0)) * item.format.channels;
        double snr = -1e9;
        int best_lag = expected_lag;
        for (int lag = expected_lag - 4; lag <= expected_lag + 4; ++lag) {
            const double candidate = SnrAtLag(input_samples, output_samples, lag);
            if (candidate > snr) {
                snr = candidate;
                best_lag = lag;
            }
        }
        std::printf("       %s snr=%.2f dB lag=%d (expected %d) avg_packet=%.1f B\n", item.name,
                    snr, best_lag, expected_lag,
                    static_cast<double>(encoded_bytes) / static_cast<double>(kFrames));
        MEDIA_CHECK_GE(snr, item.min_snr);
        MEDIA_CHECK_EQ(encoder->encoded_frames(), static_cast<std::uint64_t>(kFrames));
        MEDIA_CHECK_EQ(decoder->decoded_frames(), static_cast<std::uint64_t>(kFrames));

        // PLC。
        AudioFrame concealed;
        MEDIA_CHECK(decoder->Decode(nullptr, 0, &concealed));
        MEDIA_CHECK(concealed.Valid());
        MEDIA_CHECK_EQ(decoder->concealed_frames(), 1U);
    }

    MEDIA_CHECK(PreferredAudioCodec() == AudioCodec::kOpus);
}

// ---------------------------------------------------------------------------
// 5. RTP 头
// ---------------------------------------------------------------------------

void TestRtpHeader() {
    std::printf("[TEST] rtp header\n");
    std::uint8_t buffer[RtpHeader::kBytes] = {0};
    std::mt19937 rng(0xA0D10U);
    for (int i = 0; i < 200000; ++i) {
        RtpHeader header;
        header.payload_type = static_cast<std::uint8_t>(rng() % 128U);
        header.marker = (rng() & 1U) != 0;
        header.sequence = static_cast<std::uint16_t>(rng() & 0xFFFFU);
        header.timestamp = rng();
        header.ssrc = rng();
        EncodeRtpHeader(header, buffer);
        MEDIA_CHECK_EQ(buffer[0], 0x80U);
        RtpHeader decoded;
        MEDIA_CHECK(DecodeRtpHeader(buffer, RtpHeader::kBytes, &decoded));
        if (decoded.payload_type != header.payload_type || decoded.marker != header.marker ||
            decoded.sequence != header.sequence || decoded.timestamp != header.timestamp ||
            decoded.ssrc != header.ssrc) {
            MEDIA_CHECK(false);
            break;
        }
    }

    // 边界：seq 回绕、ts/ssrc 全 1。
    RtpHeader edge;
    edge.sequence = 0xFFFF;
    edge.timestamp = 0xFFFFFFFFU;
    edge.ssrc = 0xFFFFFFFFU;
    edge.payload_type = 111;
    edge.marker = true;
    EncodeRtpHeader(edge, buffer);
    RtpHeader decoded;
    MEDIA_CHECK(DecodeRtpHeader(buffer, 12, &decoded));
    MEDIA_CHECK_EQ(decoded.sequence, 0xFFFFU);
    MEDIA_CHECK_EQ(decoded.timestamp, 0xFFFFFFFFU);
    MEDIA_CHECK_EQ(decoded.ssrc, 0xFFFFFFFFU);
    MEDIA_CHECK(decoded.marker);

    // 非法：版本错误、长度不足、CSRC/扩展位。
    MEDIA_CHECK(!DecodeRtpHeader(buffer, 11, &decoded));
    std::uint8_t bad[12] = {0};
    bad[0] = 0x40;  // version 1
    MEDIA_CHECK(!DecodeRtpHeader(bad, 12, &decoded));
    bad[0] = 0x81;  // CC=1（无 CSRC 数据）
    MEDIA_CHECK(!DecodeRtpHeader(bad, 12, &decoded));
    bad[0] = 0x90;  // X=1
    MEDIA_CHECK(!DecodeRtpHeader(bad, 12, &decoded));
}

// ---------------------------------------------------------------------------
// 6. 分片与重组
// ---------------------------------------------------------------------------

void TestPacketizeReassemble() {
    std::printf("[TEST] packetize/reassemble\n");
    std::vector<std::uint8_t> payload(882);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31U) & 0xFFU);
    }

    // G15：私有 4B 分片头只保留在旧格式路径，用于兼容历史对端。
    AudioRtpPacketizer packetizer(0x11223344U, kAudioLegacyPayloadType, 100,
                                  RtpHeader::kMaxPayloadBytes,
                                  AudioPacketFormat::kLegacyFragment);
    std::vector<AudioRtpPacket> packets;

    // 单包（882 + 4 头 = 886 <= 1188）。
    MEDIA_CHECK_EQ(packetizer.Packetize(payload.data(), payload.size(), 4410, &packets), 1);
    MEDIA_CHECK_EQ(packets.size(), 1U);
    MEDIA_CHECK_EQ(packets[0].header.sequence, 100U);
    MEDIA_CHECK_EQ(packets[0].header.timestamp, 4410U);
    MEDIA_CHECK(packets[0].header.marker);
    MEDIA_CHECK_EQ(packets[0].payload_bytes, 886U);
    MEDIA_CHECK_EQ(packets[0].header.ssrc, 0x11223344U);
    MEDIA_CHECK_EQ(packets[0].header.payload_type, 111U);

    // 多包：1764B 负载 → 2 片；8192B → 7 片。
    std::vector<std::uint8_t> large(1764, 0xAB);
    packets.clear();
    MEDIA_CHECK_EQ(packetizer.Packetize(large.data(), large.size(), 8820, &packets), 2);
    MEDIA_CHECK_EQ(packets.size(), 2U);
    MEDIA_CHECK(!packets[0].header.marker);
    MEDIA_CHECK(packets[1].header.marker);
    MEDIA_CHECK_EQ(packets[0].header.sequence, 101U);
    MEDIA_CHECK_EQ(packets[1].header.sequence, 102U);

    std::vector<std::uint8_t> huge(8192, 0xCD);
    packets.clear();
    MEDIA_CHECK_EQ(packetizer.Packetize(huge.data(), huge.size(), 0, &packets), 7);
    MEDIA_CHECK_EQ(packets.size(), 7U);
    MEDIA_CHECK(packets.back().header.marker);
    MEDIA_CHECK_EQ(packetizer.packets(), 10U);

    // 超过上限拒绝。
    std::vector<std::uint8_t> too_big(kMaxAudioPayloadBytes + 1, 0);
    packets.clear();
    MEDIA_CHECK_EQ(packetizer.Packetize(too_big.data(), too_big.size(), 0, &packets), 0);

    // 重组：顺序。
    {
        AudioRtpReassembler reassembler;
        std::vector<ReassembledAudio> complete;
        packets.clear();
        packetizer.Packetize(huge.data(), huge.size(), 42, &packets);
        for (const auto& packet : packets) {
            reassembler.Push(packet, 100, &complete);
        }
        MEDIA_CHECK_EQ(complete.size(), 1U);
        MEDIA_CHECK_EQ(complete[0].payload.size(), huge.size());
        MEDIA_CHECK(std::memcmp(complete[0].payload.data(), huge.data(), huge.size()) == 0);
        MEDIA_CHECK_EQ(complete[0].fragments, 7);
        MEDIA_CHECK_EQ(reassembler.completed(), 1U);
        MEDIA_CHECK_EQ(reassembler.incomplete(), 0U);
    }

    // 重组：乱序（倒序喂入）。
    {
        AudioRtpReassembler reassembler;
        std::vector<ReassembledAudio> complete;
        packets.clear();
        packetizer.Packetize(huge.data(), huge.size(), 43, &packets);
        for (auto it = packets.rbegin(); it != packets.rend(); ++it) {
            reassembler.Push(*it, 101, &complete);
        }
        MEDIA_CHECK_EQ(complete.size(), 1U);
        MEDIA_CHECK_EQ(complete[0].payload.size(), huge.size());
        MEDIA_CHECK(std::memcmp(complete[0].payload.data(), huge.data(), huge.size()) == 0);
        MEDIA_CHECK_EQ(complete[0].first_sequence, packetizer.next_sequence() - 7);
    }

    // 重组：缺片（丢中间一片），超时后清理并计 incomplete。
    {
        AudioRtpReassembler::Config config;
        config.timeout_ms = 10;
        AudioRtpReassembler reassembler(config);
        std::vector<ReassembledAudio> complete;
        packets.clear();
        packetizer.Packetize(huge.data(), huge.size(), 44, &packets);
        for (std::size_t i = 0; i < packets.size(); ++i) {
            if (i == 3) {
                continue;
            }
            reassembler.Push(packets[i], 200, &complete);
        }
        MEDIA_CHECK_EQ(complete.size(), 0U);
        reassembler.OnTimer(500);
        MEDIA_CHECK_EQ(reassembler.incomplete(), 1U);

        // 重复分片不应重复拼装。
        AudioRtpReassembler reassembler2;
        complete.clear();
        packets.clear();
        packetizer.Packetize(large.data(), large.size(), 45, &packets);
        reassembler2.Push(packets[0], 0, &complete);
        reassembler2.Push(packets[0], 0, &complete);
        MEDIA_CHECK_EQ(complete.size(), 0U);
        reassembler2.Push(packets[1], 0, &complete);
        MEDIA_CHECK_EQ(complete.size(), 1U);
    }

    // 坏分片：长度不足、total=0、index>=total。
    {
        AudioRtpReassembler reassembler;
        std::vector<ReassembledAudio> complete;
        AudioRtpPacket packet;
        packet.header.payload_type = kAudioLegacyPayloadType;
        packet.header.timestamp = 1;
        packet.payload_bytes = 2;
        reassembler.Push(packet, 0, &complete);
        packet.payload_bytes = 6;
        packet.payload[0] = 0;
        packet.payload[1] = 1;
        packet.payload[2] = 0;
        packet.payload[3] = 0;  // total = 0
        reassembler.Push(packet, 0, &complete);
        MEDIA_CHECK_EQ(reassembler.malformed(), 2U);
        MEDIA_CHECK_EQ(complete.size(), 0U);
    }
}


// ---------------------------------------------------------------------------
// 6b. G15：标准 RTP（去掉 4B 私有分片头）与旧格式兼容
// ---------------------------------------------------------------------------

/// @brief 生成可重复的测试负载（第 0 字节固定为 first，其余线性填充）。
std::vector<std::uint8_t> MakePayload(std::size_t bytes, std::uint8_t first = 0x5A) {
    std::vector<std::uint8_t> payload(bytes);
    for (std::size_t i = 0; i < bytes; ++i) {
        payload[i] = i == 0 ? first : static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
    }
    return payload;
}

/// @brief 依次喂包并返回完成的帧（顺序由调用方决定）。
std::vector<ReassembledAudio> FeedReassembler(AudioRtpReassembler* reassembler,
                                              const std::vector<AudioRtpPacket>& packets,
                                              std::uint64_t now_ms = 0) {
    std::vector<ReassembledAudio> complete;
    for (const AudioRtpPacket& packet : packets) {
        reassembler->Push(packet, now_ms, &complete);
    }
    return complete;
}

/// @brief ① 新格式打包 -> 解包 round-trip（payload/seq/ts/ssrc 全对）。
void TestStandardRtpRoundTrip() {
    std::printf("[TEST] standard rtp round-trip\n");
    const std::uint8_t pt = kAudioStandardPayloadType;
    MEDIA_CHECK(pt >= 96 && pt <= 127);
    MEDIA_CHECK(!IsLegacyAudioPayloadType(pt));
    const std::uint32_t ssrc = 0x0A0B0C0DU;
    // 起始 seq=0xFFFF 覆盖回绕；timestamp 取 0xFFFFFFFF 覆盖全 1。
    AudioRtpPacketizer packetizer(ssrc, pt, 0xFFFFU);
    MEDIA_CHECK(packetizer.format() == AudioPacketFormat::kStandardRtp);
    MEDIA_CHECK_EQ(packetizer.max_payload(), RtpHeader::kMaxPayloadBytes);

    // 单包 882B：负载首 4 字节刻意构造成旧分片头 [0,0,0,1]，标准路径不得剥掉。
    std::vector<std::uint8_t> payload = MakePayload(882, 0x00);
    payload[0] = 0x00;
    payload[1] = 0x00;
    payload[2] = 0x00;
    payload[3] = 0x01;
    const std::uint32_t timestamp = 0xFFFFFFFFU;
    std::vector<AudioRtpPacket> packets;
    MEDIA_CHECK_EQ(packetizer.Packetize(payload.data(), payload.size(), timestamp, &packets), 1);
    MEDIA_CHECK_EQ(packets.size(), 1U);
    // 关键：负载字节数 == 原始负载（旧格式会多 4B）；无私有头。
    MEDIA_CHECK_EQ(packets[0].payload_bytes, static_cast<std::uint16_t>(payload.size()));
    MEDIA_CHECK_EQ(packets[0].payload[0], 0x00U);
    MEDIA_CHECK_EQ(packets[0].payload[1], 0x00U);
    MEDIA_CHECK_EQ(packets[0].payload[2], 0x00U);
    MEDIA_CHECK_EQ(packets[0].payload[3], 0x01U);
    MEDIA_CHECK_EQ(packets[0].header.sequence, 0xFFFFU);
    MEDIA_CHECK_EQ(packets[0].header.timestamp, timestamp);
    MEDIA_CHECK_EQ(packets[0].header.ssrc, ssrc);
    MEDIA_CHECK_EQ(packets[0].header.payload_type, pt);
    MEDIA_CHECK(packets[0].header.marker);

    AudioRtpReassembler reassembler;
    const std::vector<ReassembledAudio> complete = FeedReassembler(&reassembler, packets);
    MEDIA_CHECK_EQ(complete.size(), 1U);
    if (!complete.empty()) {
        MEDIA_CHECK_EQ(complete[0].timestamp, timestamp);
        MEDIA_CHECK_EQ(complete[0].ssrc, ssrc);
        MEDIA_CHECK_EQ(complete[0].first_sequence, 0xFFFFU);
        MEDIA_CHECK_EQ(complete[0].fragments, 1);
        MEDIA_CHECK_EQ(complete[0].payload.size(), payload.size());
        MEDIA_CHECK(complete[0].payload == payload);
    }
    MEDIA_CHECK_EQ(reassembler.completed(), 1U);
    MEDIA_CHECK_EQ(reassembler.fragments(), 1U);
    MEDIA_CHECK_EQ(reassembler.malformed(), 0U);

    // 多包：8192B -> 7 片（每片 <= 1188B）；逐片校验 seq/ts/ssrc/PT/M 位。
    std::vector<std::uint8_t> large = MakePayload(kMaxAudioPayloadBytes, 0x00);
    large[0] = 0x00;
    large[1] = 0x00;
    large[2] = 0x00;
    large[3] = 0x01;
    packets.clear();
    MEDIA_CHECK_EQ(packetizer.Packetize(large.data(), large.size(), 0x12345678U, &packets), 7);
    MEDIA_CHECK_EQ(packets.size(), 7U);
    std::uint16_t expected_sequence = 0;  // 0xFFFF 之后回绕到 0
    for (std::size_t i = 0; i < packets.size(); ++i) {
        MEDIA_CHECK_EQ(packets[i].header.sequence, expected_sequence);
        expected_sequence = static_cast<std::uint16_t>(expected_sequence + 1U);
        MEDIA_CHECK_EQ(packets[i].header.timestamp, 0x12345678U);
        MEDIA_CHECK_EQ(packets[i].header.ssrc, ssrc);
        MEDIA_CHECK_EQ(packets[i].header.payload_type, pt);
        MEDIA_CHECK_EQ(packets[i].header.marker, i + 1 == packets.size());
        MEDIA_CHECK(packets[i].payload_bytes > 0U);
        MEDIA_CHECK(packets[i].payload_bytes <= RtpHeader::kMaxPayloadBytes);
        if (i == 0) {
            MEDIA_CHECK_EQ(packets[0].payload[0], large[0]);
            MEDIA_CHECK_EQ(packets[0].payload[3], large[3]);
        }
    }

    // 乱序喂入：交换中间两片（帧尾仍最后到达），按 seq 拼回。
    // 标准 RTP 没有分片总数，帧尾先到的极端乱序依赖 jitter buffer 先重排；
    // 完全倒序不作为支持范围（旧格式有 total，才支持任意乱序）。
    std::vector<AudioRtpPacket> shuffled = packets;
    std::swap(shuffled[2], shuffled[3]);
    AudioRtpReassembler reassembler2;
    const std::vector<ReassembledAudio> complete2 = FeedReassembler(&reassembler2, shuffled);
    MEDIA_CHECK_EQ(complete2.size(), 1U);
    if (!complete2.empty()) {
        MEDIA_CHECK_EQ(complete2[0].payload.size(), large.size());
        MEDIA_CHECK(complete2[0].payload == large);
        MEDIA_CHECK_EQ(complete2[0].fragments, 7);
        MEDIA_CHECK_EQ(complete2[0].first_sequence, packets.front().header.sequence);
    }

    // 标准格式缺片：丢中间一片 -> 不完成，超时计 incomplete。
    {
        AudioRtpReassembler::Config config;
        config.timeout_ms = 10;
        AudioRtpReassembler lossy(config);
        packets.clear();
        packetizer.Packetize(large.data(), large.size(), 0x22223333U, &packets);
        std::vector<ReassembledAudio> none;
        for (std::size_t i = 0; i < packets.size(); ++i) {
            if (i == 3) {
                continue;
            }
            lossy.Push(packets[i], 200, &none);
        }
        MEDIA_CHECK_EQ(none.size(), 0U);
        lossy.OnTimer(500);
        MEDIA_CHECK_EQ(lossy.incomplete(), 1U);
    }
}

/// @brief ② 旧格式（4B 私有分片头）仍能解：本端打包 + 手工构造成对端旧包。
void TestLegacyRtpStillParses() {
    std::printf("[TEST] legacy 4B fragment header\n");
    const std::uint32_t ssrc = 0x11223344U;
    AudioRtpPacketizer packetizer(ssrc, kAudioLegacyPayloadType, 100,
                                  RtpHeader::kMaxPayloadBytes,
                                  AudioPacketFormat::kLegacyFragment);
    MEDIA_CHECK(packetizer.format() == AudioPacketFormat::kLegacyFragment);

    const std::vector<std::uint8_t> payload = MakePayload(2000, 0x9A);
    std::vector<AudioRtpPacket> packets;
    MEDIA_CHECK_EQ(packetizer.Packetize(payload.data(), payload.size(), 4410, &packets), 2);
    MEDIA_CHECK_EQ(packets.size(), 2U);
    // 每片前 4B = [u16 index][u16 total]。
    MEDIA_CHECK_EQ(packets[0].payload[0], 0U);
    MEDIA_CHECK_EQ(packets[0].payload[1], 0U);
    MEDIA_CHECK_EQ(packets[0].payload[2], 0U);
    MEDIA_CHECK_EQ(packets[0].payload[3], 2U);
    MEDIA_CHECK_EQ(packets[1].payload[0], 0U);
    MEDIA_CHECK_EQ(packets[1].payload[1], 1U);
    MEDIA_CHECK_EQ(packets[1].payload[2], 0U);
    MEDIA_CHECK_EQ(packets[1].payload[3], 2U);
    MEDIA_CHECK_EQ(packets[0].payload_bytes, 1188U);
    MEDIA_CHECK_EQ(packets[1].header.payload_type, kAudioLegacyPayloadType);

    AudioRtpReassembler reassembler;
    const std::vector<ReassembledAudio> complete = FeedReassembler(&reassembler, packets);
    MEDIA_CHECK_EQ(complete.size(), 1U);
    if (!complete.empty()) {
        MEDIA_CHECK(complete[0].payload == payload);
        MEDIA_CHECK_EQ(complete[0].fragments, 2);
    }
    MEDIA_CHECK_EQ(reassembler.malformed(), 0U);

    // 手工构造「历史对端」旧包：12B RTP 头 + 4B 头 + 数据，不经过 Packetizer。
    const std::vector<std::uint8_t> small = MakePayload(300, 0x42);
    AudioRtpPacket manual;
    manual.header.payload_type = kAudioLegacyPayloadType;
    manual.header.sequence = 7;
    manual.header.timestamp = 1234;
    manual.header.ssrc = ssrc;
    manual.header.marker = true;
    manual.payload[0] = 0;
    manual.payload[1] = 0;
    manual.payload[2] = 0;
    manual.payload[3] = 1;
    std::memcpy(manual.payload.data() + kAudioFragmentHeaderBytes, small.data(), small.size());
    manual.payload_bytes = static_cast<std::uint16_t>(kAudioFragmentHeaderBytes + small.size());
    AudioRtpReassembler manual_reassembler;
    const std::vector<ReassembledAudio> manual_complete =
        FeedReassembler(&manual_reassembler, {manual});
    MEDIA_CHECK_EQ(manual_complete.size(), 1U);
    if (!manual_complete.empty()) {
        MEDIA_CHECK(manual_complete[0].payload == small);
        MEDIA_CHECK_EQ(manual_complete[0].timestamp, 1234U);
        MEDIA_CHECK_EQ(manual_complete[0].first_sequence, 7U);
    }

    // 旧格式坏包：负载不足 4B、total=0 仍计 malformed。
    AudioRtpReassembler bad_reassembler;
    std::vector<ReassembledAudio> none;
    AudioRtpPacket bad;
    bad.header.payload_type = kAudioLegacyPayloadType;
    bad.payload_bytes = 2;
    bad_reassembler.Push(bad, 0, &none);
    bad.payload_bytes = 6;
    bad.payload[0] = 0;
    bad.payload[1] = 1;
    bad.payload[2] = 0;
    bad.payload[3] = 0;  // total = 0
    bad_reassembler.Push(bad, 0, &none);
    MEDIA_CHECK_EQ(bad_reassembler.malformed(), 2U);
    MEDIA_CHECK_EQ(none.size(), 0U);
}

/// @brief ③ PT 区分正确：同一负载内容在 PT=96 时保留、PT=111 时剥头，互不混淆。
void TestPayloadTypeDisambiguation() {
    std::printf("[TEST] payload type disambiguation\n");
    MEDIA_CHECK(IsLegacyAudioPayloadType(kAudioLegacyPayloadType));
    MEDIA_CHECK(!IsLegacyAudioPayloadType(kAudioStandardPayloadType));
    MEDIA_CHECK(!IsLegacyAudioPayloadType(0));
    MEDIA_CHECK(!IsLegacyAudioPayloadType(8));
    MEDIA_CHECK(!IsLegacyAudioPayloadType(127));

    // 负载首 4B 故意是合法旧头 [frag=0,total=1]：两种 PT 必须得到不同线格式。
    std::vector<std::uint8_t> payload = MakePayload(882, 0x00);
    payload[0] = 0x00;
    payload[1] = 0x00;
    payload[2] = 0x00;
    payload[3] = 0x01;
    AudioRtpPacketizer standard(0xAAU, kAudioStandardPayloadType, 10);
    AudioRtpPacketizer legacy(0xAAU, kAudioLegacyPayloadType, 20,
                              RtpHeader::kMaxPayloadBytes,
                              AudioPacketFormat::kLegacyFragment);
    std::vector<AudioRtpPacket> standard_packets;
    std::vector<AudioRtpPacket> legacy_packets;
    MEDIA_CHECK_EQ(standard.Packetize(payload.data(), payload.size(), 100, &standard_packets), 1);
    MEDIA_CHECK_EQ(legacy.Packetize(payload.data(), payload.size(), 200, &legacy_packets), 1);
    // 同样 882B 输入：标准 882B，旧格式 886B（多 4B）。
    MEDIA_CHECK_EQ(standard_packets[0].payload_bytes, 882U);
    MEDIA_CHECK_EQ(legacy_packets[0].payload_bytes, 886U);

    AudioRtpReassembler standard_reassembler;
    AudioRtpReassembler legacy_reassembler;
    const std::vector<ReassembledAudio> standard_out =
        FeedReassembler(&standard_reassembler, standard_packets);
    const std::vector<ReassembledAudio> legacy_out =
        FeedReassembler(&legacy_reassembler, legacy_packets);
    // 两条路径都还原出同一份原始 882B（README：前 4B 只被旧路径剥掉一次）。
    MEDIA_CHECK_EQ(standard_out.size(), 1U);
    MEDIA_CHECK_EQ(legacy_out.size(), 1U);
    if (!standard_out.empty()) {
        MEDIA_CHECK_EQ(standard_out[0].payload.size(), payload.size());
        MEDIA_CHECK(standard_out[0].payload == payload);
    }
    if (!legacy_out.empty()) {
        MEDIA_CHECK_EQ(legacy_out[0].payload.size(), payload.size());
        MEDIA_CHECK(legacy_out[0].payload == payload);
    }

    // 标准负载（无私有头）如果被错标成旧 PT，应按旧头语义被剥 4B —— 说明区分
    // 只由 PT 决定，不会因为「内容像头」而把标准包当旧包。
    AudioRtpPacket mislabeled = standard_packets[0];
    mislabeled.header.payload_type = kAudioLegacyPayloadType;
    AudioRtpReassembler mislabeled_reassembler;
    const std::vector<ReassembledAudio> mislabeled_out =
        FeedReassembler(&mislabeled_reassembler, {mislabeled});
    MEDIA_CHECK_EQ(mislabeled_out.size(), 1U);
    if (!mislabeled_out.empty()) {
        MEDIA_CHECK_EQ(mislabeled_out[0].payload.size(), payload.size() - kAudioFragmentHeaderBytes);
    }
}

/// @brief ④ 边界：空 payload、Opus 最大 1275B、实现上限 8192B/超限拒绝。
void TestAudioPayloadBoundaries() {
    std::printf("[TEST] payload boundaries\n");
    AudioRtpPacketizer standard(0xBBU, kAudioStandardPayloadType, 5);
    std::vector<AudioRtpPacket> packets;

    // 空负载：标准格式生成 1 个空包（M=1），重组为空帧。
    MEDIA_CHECK_EQ(standard.Packetize(nullptr, 0, 100, &packets), 1);
    MEDIA_CHECK_EQ(packets.size(), 1U);
    MEDIA_CHECK_EQ(packets[0].payload_bytes, 0U);
    MEDIA_CHECK(packets[0].header.marker);
    AudioRtpReassembler reassembler;
    std::vector<ReassembledAudio> complete;
    reassembler.Push(packets[0], 0, &complete);
    MEDIA_CHECK_EQ(complete.size(), 1U);
    if (!complete.empty()) {
        MEDIA_CHECK_EQ(complete[0].payload.size(), 0U);
        MEDIA_CHECK_EQ(complete[0].fragments, 1);
    }
    MEDIA_CHECK_EQ(reassembler.completed(), 1U);
    MEDIA_CHECK_EQ(reassembler.malformed(), 0U);

    // 旧格式空负载：仍写 4B 头（total=1），旧路径可解。
    AudioRtpPacketizer legacy(0xBBU, kAudioLegacyPayloadType, 5,
                              RtpHeader::kMaxPayloadBytes,
                              AudioPacketFormat::kLegacyFragment);
    packets.clear();
    MEDIA_CHECK_EQ(legacy.Packetize(nullptr, 0, 101, &packets), 1);
    MEDIA_CHECK_EQ(packets[0].payload_bytes, 4U);
    AudioRtpReassembler legacy_reassembler;
    const std::vector<ReassembledAudio> legacy_out =
        FeedReassembler(&legacy_reassembler, packets);
    MEDIA_CHECK_EQ(legacy_out.size(), 1U);
    if (!legacy_out.empty()) {
        MEDIA_CHECK_EQ(legacy_out[0].payload.size(), 0U);
    }

    // Opus 最大包 1275B：超过 1188B 单包上限 -> 2 片并重组一致。
    const std::vector<std::uint8_t> opus_max = MakePayload(1275, 0xFC);
    packets.clear();
    MEDIA_CHECK_EQ(standard.Packetize(opus_max.data(), opus_max.size(), 102, &packets), 2);
    MEDIA_CHECK_EQ(packets.size(), 2U);
    AudioRtpReassembler opus_reassembler;
    const std::vector<ReassembledAudio> opus_out = FeedReassembler(&opus_reassembler, packets);
    MEDIA_CHECK_EQ(opus_out.size(), 1U);
    if (!opus_out.empty()) {
        MEDIA_CHECK(opus_out[0].payload == opus_max);
    }

    // 实现上限 8192B：7 片；8193B 直接拒绝；nullptr + 非零长度拒绝。
    const std::vector<std::uint8_t> max_payload = MakePayload(kMaxAudioPayloadBytes, 0x7F);
    packets.clear();
    MEDIA_CHECK_EQ(standard.Packetize(max_payload.data(), max_payload.size(), 103, &packets), 7);
    AudioRtpReassembler max_reassembler;
    const std::vector<ReassembledAudio> max_out = FeedReassembler(&max_reassembler, packets);
    MEDIA_CHECK_EQ(max_out.size(), 1U);
    if (!max_out.empty()) {
        MEDIA_CHECK(max_out[0].payload == max_payload);
        MEDIA_CHECK_EQ(max_out[0].fragments, 7);
    }
    packets.clear();
    std::vector<std::uint8_t> too_big(kMaxAudioPayloadBytes + 1, 0);
    MEDIA_CHECK_EQ(standard.Packetize(too_big.data(), too_big.size(), 104, &packets), 0);
    MEDIA_CHECK_EQ(packets.size(), 0U);
    MEDIA_CHECK_EQ(standard.Packetize(nullptr, 10, 105, &packets), 0);
}

// ---------------------------------------------------------------------------
// 7. 抖动缓冲
// ---------------------------------------------------------------------------

/// @brief 构造一个带序号/时间戳的测试包。
AudioRtpPacket MakePacket(std::uint16_t sequence, std::uint32_t timestamp,
                          std::uint8_t fill = 0x5A) {
    AudioRtpPacket packet;
    packet.header.sequence = sequence;
    packet.header.timestamp = timestamp;
    packet.header.ssrc = 0x99;
    packet.payload[0] = 0;
    packet.payload[1] = 0;
    packet.payload[2] = 0;
    packet.payload[3] = 1;
    std::memset(packet.payload.data() + 4, fill, 882);
    packet.payload_bytes = 886;
    return packet;
}

void TestJitterBuffer() {
    std::printf("[TEST] jitter buffer\n");
    AudioJitterBufferConfig config;
    config.target_delay_packets = 3;
    config.min_delay_packets = 1;
    config.max_delay_packets = 8;
    config.adaptive = false;
    config.packet_ms = 10;

    // 顺序到达：每 10ms 一个包，队列 >= target 后按序交付。
    {
        AudioJitterBuffer jitter(config);
        std::uint64_t now = 1000;
        int delivered = 0;
        std::uint16_t expected = 0;
        for (int i = 0; i < 100; ++i) {
            const auto packet = MakePacket(static_cast<std::uint16_t>(i), i * 441U);
            MEDIA_CHECK(jitter.Push(packet, now));
            now += 10;
            AudioRtpPacket out;
            while (jitter.Pop(&out, now) == JitterPopResult::kPacket) {
                if (out.header.sequence != expected) {
                    MEDIA_CHECK(false);
                }
                ++expected;
                ++delivered;
            }
        }
        // 冲刷：推进时间直到队列为空。
        for (int i = 0; i < 200 && jitter.depth() > 0; ++i) {
            now += 10;
            AudioRtpPacket out;
            while (jitter.Pop(&out, now) == JitterPopResult::kPacket) {
                ++delivered;
            }
        }
        MEDIA_CHECK_EQ(delivered, 100);
        MEDIA_CHECK_EQ(jitter.received(), 100U);
        MEDIA_CHECK_EQ(jitter.lost(), 0U);
        MEDIA_CHECK_EQ(jitter.duplicates(), 0U);
        MEDIA_CHECK_EQ(jitter.late(), 0U);
        MEDIA_CHECK_GE(jitter.queue_delay().p50(), 0.0);
        std::printf("       in-order queue_delay p50=%.2f p99=%.2f ms\n",
                    jitter.queue_delay().p50(), jitter.queue_delay().p99());
    }

    // 乱序：模拟 +-20ms 抖动（20ms 内乱序），目标深度 3 包 + 重排应零丢失。
    {
        AudioJitterBuffer jitter(config);
        std::mt19937 rng(0x51F7U);
        struct Arrival {
            std::uint64_t at;
            AudioRtpPacket packet;
        };
        std::vector<Arrival> arrivals;
        arrivals.reserve(200);
        std::uint64_t base = 5000;
        for (int i = 0; i < 200; ++i) {
            const std::uint64_t send = base + static_cast<std::uint64_t>(i) * 10U;
            const std::uint64_t jitter_ms = rng() % 21U;
            arrivals.push_back({send + jitter_ms, MakePacket(static_cast<std::uint16_t>(i), i * 441U)});
        }
        std::sort(arrivals.begin(), arrivals.end(),
                  [](const Arrival& left, const Arrival& right) { return left.at < right.at; });

        std::uint64_t now = base;
        std::size_t cursor = 0;
        int delivered = 0;
        int lost = 0;
        std::uint16_t expected = 0;
        while (cursor < arrivals.size() || jitter.depth() > 0) {
            while (cursor < arrivals.size() && arrivals[cursor].at <= now) {
                jitter.Push(arrivals[cursor].packet, now);
                ++cursor;
            }
            AudioRtpPacket out;
            JitterPopResult result = jitter.Pop(&out, now);
            while (result != JitterPopResult::kEmpty) {
                if (result == JitterPopResult::kPacket) {
                    if (out.header.sequence != expected) {
                        MEDIA_CHECK(false);
                    }
                    ++expected;
                    ++delivered;
                } else {
                    ++lost;
                    ++expected;
                }
                result = jitter.Pop(&out, now);
            }
            now += 1;
            if (now > base + 100000) {
                break;
            }
        }
        std::printf("       jitter+-20ms delivered=%d lost=%d late=%llu dup=%llu p50=%.2f p99=%.2f\n",
                    delivered, lost, static_cast<unsigned long long>(jitter.late()),
                    static_cast<unsigned long long>(jitter.duplicates()),
                    jitter.queue_delay().p50(), jitter.queue_delay().p99());
        MEDIA_CHECK_EQ(delivered, 200);
        MEDIA_CHECK_EQ(lost, 0);
        MEDIA_CHECK_EQ(jitter.duplicates(), 0U);
    }

    // 丢包：每 10 个丢 1 个（丢第 4 个，保证最后一个包正常发出以便检测缺口），
    // 应产出 90 包 + 10 个 kLost。
    {
        AudioJitterBuffer jitter(config);
        std::uint64_t now = 2000;
        int packets = 0;
        int lost = 0;
        for (int i = 0; i < 100; ++i) {
            if (i % 10 != 4) {
                jitter.Push(MakePacket(static_cast<std::uint16_t>(i), i * 441U), now);
            }
            now += 10;
            AudioRtpPacket out;
            JitterPopResult result = jitter.Pop(&out, now);
            while (result != JitterPopResult::kEmpty) {
                if (result == JitterPopResult::kPacket) {
                    ++packets;
                } else {
                    ++lost;
                }
                result = jitter.Pop(&out, now);
            }
        }
        for (int i = 0; i < 100 && jitter.depth() > 0; ++i) {
            now += 10;
            AudioRtpPacket out;
            JitterPopResult result = jitter.Pop(&out, now);
            while (result != JitterPopResult::kEmpty) {
                if (result == JitterPopResult::kPacket) {
                    ++packets;
                } else {
                    ++lost;
                }
                result = jitter.Pop(&out, now);
            }
        }
        MEDIA_CHECK_EQ(packets, 90);
        MEDIA_CHECK_EQ(lost, 10);
        MEDIA_CHECK_GE(jitter.lost(), 10U);
    }

    // 重复包 / 迟到包。
    {
        AudioJitterBuffer jitter(config);
        MEDIA_CHECK(jitter.Push(MakePacket(10, 0), 100));
        MEDIA_CHECK(!jitter.Push(MakePacket(10, 0), 101));  // 重复
        MEDIA_CHECK_EQ(jitter.duplicates(), 1U);
        // 推进播放游标：先交付 10。
        std::uint64_t now = 200;
        AudioRtpPacket out;
        int guard = 0;
        while (jitter.Pop(&out, now) != JitterPopResult::kPacket && guard++ < 100) {
            now += 10;
        }
        MEDIA_CHECK(!jitter.Push(MakePacket(9, 0), now));  // 迟到
        MEDIA_CHECK_GE(jitter.late(), 1U);
    }

    // 自适应：大抖动应抬高目标深度，小抖动应回落。
    {
        AudioJitterBufferConfig adaptive_config = config;
        adaptive_config.adaptive = true;
        adaptive_config.min_delay_packets = 1;
        adaptive_config.max_delay_packets = 8;
        AudioJitterBuffer jitter(adaptive_config);
        std::uint64_t now = 10000;
        std::mt19937 rng(0x33U);
        for (int i = 0; i < 80; ++i) {
            const std::uint64_t arrival = now + (rng() % 5U);
            jitter.Push(MakePacket(static_cast<std::uint16_t>(i), i * 441U), arrival);
            now += 10;
        }
        const int low_target = jitter.target_delay_packets();
        for (int i = 80; i < 160; ++i) {
            const std::uint64_t arrival = now + (rng() % 45U);
            jitter.Push(MakePacket(static_cast<std::uint16_t>(i), i * 441U), arrival);
            now += 10;
        }
        const int high_target = jitter.target_delay_packets();
        std::printf("       adaptive target low=%d high=%d jitter=%.1f ms\n", low_target,
                    high_target, jitter.jitter_ms());
        MEDIA_CHECK_GE(high_target, low_target);
        MEDIA_CHECK_GE(jitter.jitter_ms(), 0.0);
    }

    // 序号回绕：0xFFFE → 0x0001 连续交付。
    {
        AudioJitterBufferConfig wrap_config = config;
        wrap_config.target_delay_packets = 1;
        wrap_config.adaptive = false;
        AudioJitterBuffer jitter(wrap_config);
        std::uint64_t now = 20000;
        for (std::uint32_t i = 0; i < 4; ++i) {
            const std::uint16_t sequence = static_cast<std::uint16_t>(0xFFFEU + i);
            jitter.Push(MakePacket(sequence, i * 441U), now);
            now += 10;
        }
        int delivered = 0;
        AudioRtpPacket out;
        while (jitter.Pop(&out, now) == JitterPopResult::kPacket) {
            ++delivered;
        }
        MEDIA_CHECK_EQ(delivered, 4);
        MEDIA_CHECK_EQ(jitter.lost(), 0U);
    }
}

// ---------------------------------------------------------------------------
// 8. UDP 回环
// ---------------------------------------------------------------------------

struct UdpCapture {
    std::vector<std::uint32_t> sequences;
    std::vector<std::uint64_t> checksums;
    std::vector<AudioRtpPacket> packets;
};

void OnUdpPacket(void* context, const AudioRtpPacket& packet, std::uint64_t arrival_ms) {
    (void)arrival_ms;
    auto* capture = static_cast<UdpCapture*>(context);
    // G15：旧格式（PT=111）才有 4B 私有头；标准格式负载即编码数据。
    const std::size_t offset = IsLegacyAudioPayloadType(packet.header.payload_type)
                                   ? kAudioFragmentHeaderBytes
                                   : 0;
    capture->sequences.push_back(packet.header.sequence);
    capture->checksums.push_back(AudioFrame::ChecksumBytes(packet.payload.data() + offset,
                                                           packet.payload_bytes - offset));
    capture->packets.push_back(packet);
}

void TestUdpLoopback() {
    std::printf("[TEST] udp loopback\n");
    UdpCapture capture;
    UdpAudioReceiver receiver(&OnUdpPacket, &capture);
    std::string error;
    MEDIA_CHECK(receiver.Open(&error));
    MEDIA_CHECK(receiver.local_port() != 0);

    AudioRtpPacketizer packetizer(0xCAFEBABEU, 96, 0);
    UdpAudioSender sender(packetizer);
    MEDIA_CHECK(sender.Open(receiver.local_port(), &error));
    MEDIA_CHECK(sender.local_port() != 0);

    std::vector<std::uint8_t> payload(882, 0);
    constexpr int kFrames = 1000;
    std::uint64_t expected_checksum = 0;
    for (int index = 0; index < kFrames; ++index) {
        for (std::size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<std::uint8_t>((index + i) & 0xFFU);
        }
        if (index == 0) {
            expected_checksum = AudioFrame::ChecksumBytes(payload.data(), payload.size());
        }
        MEDIA_CHECK(sender.SendPayload(payload.data(), payload.size(),
                                       static_cast<std::uint32_t>(index) * 441U));
        // 边发边收：UDP 回环的接收队列有限，一次灌 1000 个包会触发内核丢包。
        if ((index % 16) == 15) {
            receiver.Pump(0, 64);
        }
    }
    for (int attempt = 0; attempt < 200 && capture.packets.size() < kFrames; ++attempt) {
        receiver.Pump(50, 256);
    }
    MEDIA_CHECK_EQ(capture.packets.size(), static_cast<std::size_t>(kFrames));
    MEDIA_CHECK_EQ(receiver.datagrams(), static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(receiver.malformed(), 0U);
    MEDIA_CHECK_EQ(sender.datagrams(), static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(sender.failures(), 0U);
    if (!capture.checksums.empty()) {
        // UDP 不保证到达顺序（回环通常有序，高负载下仍可能乱序），因此不断言
        // 「严格递增」；改校验序号集合恰好覆盖 0..kFrames-1 的 kFrames 个连续序号：
        // 允许乱序，不允许丢失，也不允许重复。
        // kFrames = 1000 < 65536 且 capture.sequences 按 uint32 存储，无 16 位回绕。
        std::vector<std::uint32_t> sorted = capture.sequences;
        std::sort(sorted.begin(), sorted.end());
        bool complete = sorted.size() == static_cast<std::size_t>(kFrames);
        for (std::size_t i = 0; complete && i < sorted.size(); ++i) {
            if (sorted[i] != static_cast<std::uint32_t>(i)) {
                complete = false;
            }
        }
        MEDIA_CHECK(complete);
        // 负载校验和按序号定位（不依赖到达顺序）：序号 0 的负载须与发送端一致。
        const auto index0 = std::find(capture.sequences.begin(), capture.sequences.end(),
                                      static_cast<std::uint32_t>(0));
        if (index0 != capture.sequences.end()) {
            const std::size_t pos = static_cast<std::size_t>(index0 - capture.sequences.begin());
            MEDIA_CHECK_EQ(capture.checksums[pos], expected_checksum);
        }
    }
    std::printf("       udp packets=%zu datagrams=%llu\n", capture.packets.size(),
                static_cast<unsigned long long>(receiver.datagrams()));
}

// ---------------------------------------------------------------------------
// 9. 进程内端到端延迟（1e5 帧）
// ---------------------------------------------------------------------------

void TestInProcessLatency() {
    std::printf("[TEST] in-process latency 1e5\n");
    const AudioFormat format = MakeFormat(44100, 1);
    AudioCaptureConfig capture = MakeCapture(format, SyntheticAudioPattern::kSine440);
    auto source = CreateSyntheticAudioSource(capture, nullptr);
    MEDIA_CHECK(source != nullptr);

    AudioEncoderConfig encoder_config;
    encoder_config.codec = AudioCodec::kPcmS16LE;
    encoder_config.format = format;
    auto encoder = CreateAudioEncoder(encoder_config, nullptr);
    auto decoder = CreateAudioDecoder(AudioCodec::kPcmS16LE, format, nullptr);
    auto sink = CreateNullAudioSink(format);
    MEDIA_CHECK(encoder != nullptr && decoder != nullptr && sink != nullptr);
    if (encoder == nullptr || decoder == nullptr || sink == nullptr) {
        return;
    }

    AudioRtpPacketizer packetizer(0x11U, 96);
    AudioRtpReassembler reassembler;
    LatencyRecorder latency;
    std::vector<AudioRtpPacket> packets;
    std::vector<ReassembledAudio> complete;
    std::vector<std::uint8_t> payload;
    constexpr int kFrames = 100000;
    std::uint64_t mismatch = 0;
    for (int index = 0; index < kFrames; ++index) {
        AudioFrame pcm;
        if (!source->Read(&pcm)) {
            ++mismatch;
            break;
        }
        pcm.timestamp = static_cast<std::uint32_t>(index) * 441U;
        if (!encoder->Encode(pcm, &payload)) {
            ++mismatch;
            break;
        }
        packets.clear();
        packetizer.Packetize(payload.data(), payload.size(), pcm.timestamp, &packets);
        complete.clear();
        for (const auto& packet : packets) {
            reassembler.Push(packet, static_cast<std::uint64_t>(index), &complete);
        }
        if (complete.size() != 1) {
            ++mismatch;
            continue;
        }
        AudioFrame decoded;
        if (!decoder->Decode(complete[0].payload.data(), complete[0].payload.size(), &decoded) ||
            !sink->Write(decoded)) {
            ++mismatch;
            continue;
        }
        latency.Add(static_cast<double>(NowNsTest() - pcm.capture_ns) / 1e6);
    }
    MEDIA_CHECK_EQ(mismatch, 0U);
    MEDIA_CHECK_EQ(latency.count(), static_cast<std::size_t>(kFrames));
    std::printf("       latency p50=%.4f p99=%.4f max=%.4f ms (n=%zu)\n", latency.p50(),
                latency.p99(), latency.max(), latency.count());
    MEDIA_CHECK(latency.p99() <= 10.0);
    MEDIA_CHECK_EQ(sink->written_frames(), static_cast<std::uint64_t>(kFrames));
}

// ---------------------------------------------------------------------------
// 10. 端到端会话
// ---------------------------------------------------------------------------

void TestSession() {
    std::printf("[TEST] session\n");
    const AudioFormat format = MakeFormat(44100, 1);
    AudioSessionConfig config;
    config.format = format;
    config.codec = AudioCodec::kPcmS16LE;
    config.max_jitter_ms = 10;
    config.jitter.target_delay_packets = 2;
    config.jitter.adaptive = false;

    std::string error;
    auto session = AudioSession::Create(config, &error);
    MEDIA_CHECK(session != nullptr);
    if (session != nullptr) {
        const int played = session->Run(100);
        const AudioSessionStats& stats = session->stats();
        std::printf(
            "       inproc played=%d captured=%llu sent=%llu recv=%llu reassembled=%llu "
            "decoded=%llu lost=%llu p50=%.2f p99=%.2f ms\n",
            played, static_cast<unsigned long long>(stats.captured_frames),
            static_cast<unsigned long long>(stats.sent_packets),
            static_cast<unsigned long long>(stats.recv_packets),
            static_cast<unsigned long long>(stats.reassembled),
            static_cast<unsigned long long>(stats.decoded_frames),
            static_cast<unsigned long long>(stats.dropped_packets), stats.latency.p50(),
            stats.latency.p99());
        MEDIA_CHECK_EQ(stats.captured_frames, 100U);
        MEDIA_CHECK_GE(played, 50);
        MEDIA_CHECK_GE(stats.reassembled, 50U);
        MEDIA_CHECK_GE(stats.latency.p50(), 0.0);
        MEDIA_CHECK_GE(stats.output_rms, 0.0);
    } else {
        std::printf("       session create failed: %s\n", error.c_str());
    }

    // UDP 回环会话。
    AudioSessionConfig udp_config = config;
    udp_config.udp = true;
    auto udp_session = AudioSession::Create(udp_config, &error);
    MEDIA_CHECK(udp_session != nullptr);
    if (udp_session != nullptr) {
        const int played = udp_session->Run(80);
        const AudioSessionStats& stats = udp_session->stats();
        std::printf("       udp played=%d captured=%llu recv=%llu reassembled=%llu p99=%.2f ms\n",
                    played, static_cast<unsigned long long>(stats.captured_frames),
                    static_cast<unsigned long long>(stats.recv_packets),
                    static_cast<unsigned long long>(stats.reassembled), stats.latency.p99());
        MEDIA_CHECK_GE(played, 30);
        MEDIA_CHECK_GE(stats.recv_packets, 30U);
    }

    // Opus 会话（若可用）；44.1k 走重采样路径。
    if (ProbeAudioCodecs().opus) {
        AudioSessionConfig opus_config = config;
        opus_config.codec = AudioCodec::kOpus;
        opus_config.max_jitter_ms = 5;
        auto opus_session = AudioSession::Create(opus_config, &error);
        MEDIA_CHECK(opus_session != nullptr);
        if (opus_session != nullptr) {
            const int played = opus_session->Run(80);
            std::printf("       opus played=%d encoder=%s sink=%s p99=%.2f ms\n", played,
                        opus_session->encoder_name(), opus_session->sink_name(),
                        opus_session->stats().latency.p99());
            MEDIA_CHECK_GE(played, 30);
            MEDIA_CHECK_GE(opus_session->stats().bytes_encoded, 1U);
            MEDIA_CHECK(opus_session->stats().bytes_encoded <
                        opus_session->stats().bytes_captured);
        }
    }
}

// ---------------------------------------------------------------------------
// 11. PulseAudio 真实采集/播放
// ---------------------------------------------------------------------------

void TestPulseCapture() {
    std::printf("[TEST] pulse capture\n");
    if (!PulseCaptureAvailable()) {
        media_test::Skip("parec/PulseAudio unavailable");
        return;
    }
    AudioCaptureConfig config = MakeCapture(MakeFormat(44100, 1), SyntheticAudioPattern::kSine440);
    std::string error;
    auto source = CreatePulseAudioCapture(config, &error);
    if (source == nullptr) {
        std::printf("       pulse capture create failed: %s\n", error.c_str());
        media_test::Skip("parec spawn failed");
        return;
    }
    AudioFrame frame;
    int frames = 0;
    for (int i = 0; i < 5; ++i) {
        if (!source->Read(&frame)) {
            break;
        }
        if (!frame.Valid()) {
            MEDIA_CHECK(false);
            break;
        }
        MEDIA_CHECK_EQ(frame.data.size(), static_cast<std::size_t>(882));
        ++frames;
    }
    std::printf("       pulse frames=%d packets=%llu bytes=%llu\n", frames,
                static_cast<unsigned long long>(source->packets()),
                static_cast<unsigned long long>(source->bytes()));
    if (frames == 0) {
        media_test::Skip("RDPSource produced no data (idle)");
        return;
    }
    MEDIA_CHECK_GE(frames, 1);
    MEDIA_CHECK_GE(source->packets(), 1U);

    // 采集 → Opus/G.711 编码链路（只验证编码器能吃真实 PCM）。
    AudioEncoderConfig encoder_config;
    encoder_config.codec = PreferredAudioCodec();
    encoder_config.format = MakeFormat(44100, 1);
    auto encoder = CreateAudioEncoder(encoder_config, &error);
    MEDIA_CHECK(encoder != nullptr);
    if (encoder != nullptr) {
        std::vector<std::uint8_t> payload;
        MEDIA_CHECK(encoder->Encode(frame, &payload));
        MEDIA_CHECK_GE(payload.size(), 1U);
    }
}

void TestPulsePlayback() {
    std::printf("[TEST] pulse playback\n");
    if (!PulsePlaybackAvailable()) {
        media_test::Skip("pacat/PulseAudio unavailable");
        return;
    }
    const AudioFormat format = MakeFormat(44100, 1);
    AudioSinkConfig config;
    config.format = format;
    std::string error;
    auto sink = CreatePulseAudioSink(config, &error);
    if (sink == nullptr) {
        std::printf("       pulse sink create failed: %s\n", error.c_str());
        media_test::Skip("pacat spawn failed");
        return;
    }
    AudioCaptureConfig capture = MakeCapture(format, SyntheticAudioPattern::kSine440);
    auto source = CreateSyntheticAudioSource(capture, nullptr);
    int written = 0;
    for (int i = 0; i < 20; ++i) {
        AudioFrame frame;
        if (!source->Read(&frame)) {
            break;
        }
        if (!sink->Write(frame)) {
            break;
        }
        ++written;
    }
    std::printf("       pulse written=%d bytes=%llu\n", written,
                static_cast<unsigned long long>(sink->written_bytes()));
    if (written == 0) {
        media_test::Skip("pacat rejected writes (no sink)");
        return;
    }
    MEDIA_CHECK_EQ(sink->written_frames(), static_cast<std::uint64_t>(written));
    MEDIA_CHECK_GE(sink->written_bytes(), static_cast<std::uint64_t>(written) * 882U);
}

// ---------------------------------------------------------------------------
// 12. SIMD 内核：与标量/查表逐字节一致
// ---------------------------------------------------------------------------

void TestAudioSimd() {
    std::printf("[TEST] simd kernels\n");
    const char* kernel = detail::AudioKernelName(detail::SelectedAudioKernel());
    std::printf("       kernel=%s\n", kernel);
    MEDIA_CHECK(kernel != nullptr);

    // 1) µ-law 编码：65536 个输入穷举（SIMD 一次性跑完），与查表逐字节比对。
    std::vector<std::int16_t> all(65536);
    for (std::size_t i = 0; i < all.size(); ++i) {
        all[i] = static_cast<std::int16_t>(static_cast<std::uint32_t>(i) - 32768U);
    }
    std::vector<std::uint8_t> simd(all.size());
    detail::UlawEncodeBlockSimd(all.data(), all.size(), simd.data());
    std::size_t encode_mismatch = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (simd[i] != detail::UlawEncodeTable(all[i])) {
            ++encode_mismatch;
        }
    }
    MEDIA_CHECK_EQ(encode_mismatch, static_cast<std::size_t>(0));

    // 2) 不整齐长度：16 的倍数走 SIMD 主循环，其余是标量尾巴。
    std::mt19937 rng(0x5151U);
    std::size_t tail_mismatch = 0;
    for (std::size_t samples : {1U, 7U, 15U, 16U, 17U, 31U, 441U, 1000U, 4097U}) {
        std::vector<std::int16_t> src(samples);
        for (std::size_t i = 0; i < samples; ++i) {
            src[i] = static_cast<std::int16_t>(rng() & 0xFFFFU);
        }
        std::vector<std::uint8_t> fast(samples);
        detail::UlawEncodeBlockSimd(src.data(), samples, fast.data());
        for (std::size_t i = 0; i < samples; ++i) {
            if (fast[i] != detail::UlawEncodeTable(src[i])) {
                ++tail_mismatch;
            }
        }
    }
    MEDIA_CHECK_EQ(tail_mismatch, static_cast<std::size_t>(0));

    // 3) 重采样：SIMD 与标量逐样本一致（含末端 clamp、超短帧、等采样率）。
    struct ResampleCase {
        int in_frames;
        int in_rate;
        int out_frames;
        int out_rate;
    };
    const ResampleCase cases[] = {
        {441, 44100, 480, 48000}, {882, 44100, 960, 48000}, {480, 48000, 441, 44100},
        {1, 44100, 1, 48000},     {2, 44100, 2, 48000},     {3, 44100, 441, 48000},
        {441, 44100, 441, 44100}, {100, 8000, 480, 48000},  {960, 48000, 441, 44100},
    };
    std::size_t resample_mismatch = 0;
    for (const ResampleCase& item : cases) {
        std::vector<std::int16_t> src(static_cast<std::size_t>(std::max(item.in_frames, 1)));
        for (std::size_t i = 0; i < src.size(); ++i) {
            src[i] = static_cast<std::int16_t>(rng() & 0xFFFFU);
        }
        std::vector<std::int16_t> fast(static_cast<std::size_t>(item.out_frames) + 8);
        std::vector<std::int16_t> slow(static_cast<std::size_t>(item.out_frames) + 8);
        detail::ResampleLinearSimd(src.data(), item.in_frames, item.in_rate, fast.data(),
                                   item.out_frames, item.out_rate, 1);
        detail::ResampleLinearScalar(src.data(), item.in_frames, item.in_rate, slow.data(),
                                     item.out_frames, item.out_rate, 1);
        if (std::memcmp(fast.data(), slow.data(),
                        static_cast<std::size_t>(item.out_frames) * sizeof(std::int16_t)) != 0) {
            ++resample_mismatch;
        }
    }
    // 4) 随机帧数/随机采样率组合。
    const int rates[] = {8000, 12000, 16000, 24000, 44100, 48000};
    for (int round = 0; round < 400; ++round) {
        const int in_frames = 1 + static_cast<int>(rng() % 500U);
        const int out_frames = 1 + static_cast<int>(rng() % 500U);
        const int in_rate = rates[rng() % 6U];
        const int out_rate = rates[rng() % 6U];
        std::vector<std::int16_t> src(static_cast<std::size_t>(in_frames));
        for (std::size_t i = 0; i < src.size(); ++i) {
            src[i] = static_cast<std::int16_t>(rng() & 0xFFFFU);
        }
        // 等采样率时输出帧数 = in_frames（memcpy 分支），缓冲按两者最大值开。
        const std::size_t capacity =
            static_cast<std::size_t>(std::max(in_frames, out_frames)) + 8;
        std::vector<std::int16_t> fast(capacity);
        std::vector<std::int16_t> slow(capacity);
        detail::ResampleLinearSimd(src.data(), in_frames, in_rate, fast.data(), out_frames, out_rate,
                                   1);
        detail::ResampleLinearScalar(src.data(), in_frames, in_rate, slow.data(), out_frames,
                                     out_rate, 1);
        if (std::memcmp(fast.data(), slow.data(),
                        static_cast<std::size_t>(out_frames) * sizeof(std::int16_t)) != 0) {
            ++resample_mismatch;
        }
    }
    MEDIA_CHECK_EQ(resample_mismatch, static_cast<std::size_t>(0));
}

// ---------------------------------------------------------------------------
// 13. 编解码延迟（Opus 包装 vs 源采样率）
// ---------------------------------------------------------------------------

void TestCodecLatency() {
    std::printf("[TEST] codec latency\n");
    const AudioCodecAvailability availability = ProbeAudioCodecs();
    if (!availability.opus) {
        media_test::Skip("libopus.so.0 unavailable");
        return;
    }
    struct Case {
        AudioFormat format;
        const char* name;
        bool resampled;
    };
    const Case cases[] = {
        {MakeFormat(48000, 1), "48k-mono", false},
        {MakeFormat(44100, 1), "44.1k-mono", true},
    };
    for (const Case& item : cases) {
        AudioEncoderConfig config;
        config.codec = AudioCodec::kOpus;
        config.format = item.format;
        config.bitrate = 32000;
        std::string error;
        auto encoder = CreateAudioEncoder(config, &error);
        MEDIA_CHECK(encoder != nullptr);
        if (encoder == nullptr) {
            std::printf("       %s: %s\n", item.name, error.c_str());
            continue;
        }
        AudioCaptureConfig capture = MakeCapture(item.format, SyntheticAudioPattern::kSine440);
        auto source = CreateSyntheticAudioSource(capture, nullptr);
        constexpr int kFrames = 600;
        std::vector<AudioFrame> frames(static_cast<std::size_t>(kFrames));
        for (int i = 0; i < kFrames; ++i) {
            MEDIA_CHECK(source->Read(&frames[static_cast<std::size_t>(i)]));
        }
        std::vector<std::uint8_t> payload;
        payload.reserve(1275);
        for (int i = 0; i < 50; ++i) {  // 预热
            MEDIA_CHECK(encoder->Encode(frames[static_cast<std::size_t>(i)], &payload));
        }
        std::uint64_t bytes = 0;
        const auto start = Clock::now();
        for (int i = 0; i < kFrames; ++i) {
            MEDIA_CHECK(encoder->Encode(frames[static_cast<std::size_t>(i)], &payload));
            bytes += payload.size();
        }
        const double ms = MsSince(start);
        std::printf(
            "[PERF] opus_encode format=%s resampled=%d frames=%d ms=%.3f ns_per_frame=%.1f "
            "avg_packet=%.1f B\n",
            item.name, item.resampled ? 1 : 0, kFrames, ms, ms * 1e6 / kFrames,
            static_cast<double>(bytes) / kFrames);
        MEDIA_CHECK_EQ(encoder->encoded_frames(), static_cast<std::uint64_t>(kFrames + 50));
    }
}

// ---------------------------------------------------------------------------
// 14. 压测（>=1e7）
// ---------------------------------------------------------------------------

void TestBench() {
    std::printf("[TEST] bench 1e7\n");
    constexpr std::size_t kSamples = 10000000;
    std::vector<std::int16_t> pcm(kSamples);
    std::mt19937 rng(0x1234U);
    for (std::size_t i = 0; i < kSamples; ++i) {
        pcm[i] = static_cast<std::int16_t>(rng() & 0xFFFFU);
    }
    std::vector<std::uint8_t> encoded(kSamples);

    // 预热（消除首次缺页与 I-cache 冷启动的影响）。
    for (std::size_t i = 0; i < 4096; ++i) {
        encoded[i] = detail::UlawEncodeTable(pcm[i]);
    }

    auto start = Clock::now();
    for (std::size_t i = 0; i < kSamples; ++i) {
        encoded[i] = detail::UlawEncodeTable(pcm[i]);
    }
    const double encode_ms = MsSince(start);
    std::printf("[PERF] ulaw_encode samples=%zu ms=%.2f ns_per_sample=%.3f M_per_s=%.1f GiB_per_s=%.2f\n",
                kSamples, encode_ms, encode_ms * 1e6 / static_cast<double>(kSamples),
                static_cast<double>(kSamples) / (encode_ms * 1000.0),
                static_cast<double>(kSamples) * 2.0 / (encode_ms * 1000.0) / 1024.0);

    start = Clock::now();
    std::int64_t accumulator = 0;
    for (std::size_t i = 0; i < kSamples; ++i) {
        accumulator += detail::UlawDecodeTable(encoded[i]);
    }
    const double decode_ms = MsSince(start);
    std::printf("[PERF] ulaw_decode samples=%zu ms=%.2f ns_per_sample=%.3f M_per_s=%.1f checksum=%lld\n",
                kSamples, decode_ms, decode_ms * 1e6 / static_cast<double>(kSamples),
                static_cast<double>(kSamples) / (decode_ms * 1000.0),
                static_cast<long long>(accumulator));

    // 生产路径（内联循环）的批量吞吐：排除每样本函数调用开销。
    std::vector<std::int16_t> decoded_block(kSamples);
    start = Clock::now();
    detail::UlawEncodeBlock(pcm.data(), kSamples, encoded.data());
    const double block_encode_ms = MsSince(start);
    start = Clock::now();
    detail::UlawDecodeBlock(encoded.data(), kSamples, decoded_block.data());
    const double block_decode_ms = MsSince(start);
    std::printf("[PERF] ulaw_encode_block samples=%zu ms=%.2f ns_per_sample=%.3f M_per_s=%.1f\n",
                kSamples, block_encode_ms,
                block_encode_ms * 1e6 / static_cast<double>(kSamples),
                static_cast<double>(kSamples) / (block_encode_ms * 1000.0));
    std::printf("[PERF] ulaw_decode_block samples=%zu ms=%.2f ns_per_sample=%.3f M_per_s=%.1f\n",
                kSamples, block_decode_ms,
                block_decode_ms * 1e6 / static_cast<double>(kSamples),
                static_cast<double>(kSamples) / (block_decode_ms * 1000.0));

    // 基线（逐位循环）与查表的 A/B。
    for (std::size_t i = 0; i < 4096; ++i) {
        encoded[i] = detail::UlawEncodeBaseline(pcm[i]);
    }
    start = Clock::now();
    for (std::size_t i = 0; i < kSamples; ++i) {
        encoded[i] = detail::UlawEncodeBaseline(pcm[i]);
    }
    const double baseline_ms = MsSince(start);
    std::printf("[PERF] ulaw_encode_baseline samples=%zu ms=%.2f ns_per_sample=%.3f M_per_s=%.1f speedup=%.2fx\n",
                kSamples, baseline_ms, baseline_ms * 1e6 / static_cast<double>(kSamples),
                static_cast<double>(kSamples) / (baseline_ms * 1000.0),
                baseline_ms / std::max(encode_ms, 1e-9));

    // RTP 头编码 1e7 次（无分配、固定 12B 输出）。
    RtpHeader header;
    std::uint8_t buffer[RtpHeader::kBytes] = {0};
    header.ssrc = 0xAABBCCDDU;
    header.payload_type = 111;
    constexpr std::size_t kHeaders = 10000000;
    start = Clock::now();
    for (std::size_t i = 0; i < kHeaders; ++i) {
        header.sequence = static_cast<std::uint16_t>(i);
        header.timestamp = static_cast<std::uint32_t>(i);
        header.marker = (i & 1U) != 0;
        EncodeRtpHeader(header, buffer);
    }
    const double header_ms = MsSince(start);
    std::printf("[PERF] rtp_header pkts=%zu ms=%.2f ns_per_packet=%.3f M_per_s=%.1f\n", kHeaders,
                header_ms, header_ms * 1e6 / static_cast<double>(kHeaders),
                static_cast<double>(kHeaders) / (header_ms * 1000.0));

    // 整帧分片 1e6 帧（882B → 1 片，标准 RTP：12B 头 + 纯负载，无私有分片头）。
    constexpr std::size_t kFrames = 1000000;
    std::vector<std::uint8_t> payload(882, 0x5A);
    AudioRtpPacketizer packetizer(0x1U, kAudioStandardPayloadType, 0);
    std::vector<AudioRtpPacket> packets;
    packets.reserve(8);
    start = Clock::now();
    std::size_t fragments = 0;
    for (std::size_t i = 0; i < kFrames; ++i) {
        packets.clear();
        fragments += static_cast<std::size_t>(
            packetizer.Packetize(payload.data(), payload.size(), static_cast<std::uint32_t>(i) * 441U,
                                 &packets));
    }
    const double packet_ms = MsSince(start);
    std::printf("[PERF] packetize frames=%zu fragments=%zu ms=%.2f ns_per_frame=%.3f M_frames_per_s=%.2f MiB_per_s=%.1f\n",
                kFrames, fragments, packet_ms, packet_ms * 1e6 / static_cast<double>(kFrames),
                static_cast<double>(kFrames) / (packet_ms * 1000.0),
                static_cast<double>(kFrames) * 882.0 / (packet_ms * 1000.0));
    // 架构对比：每帧新建一个 vector（模拟「未复用输出缓冲」的调用方式）。
    // 每帧 1 次堆分配 + 1 次 1202B 结构拷贝，用于量化复用缓冲的收益。
    constexpr std::size_t kFreshFrames = 200000;
    start = Clock::now();
    for (std::size_t i = 0; i < kFreshFrames; ++i) {
        std::vector<AudioRtpPacket> fresh;
        packetizer.Packetize(payload.data(), payload.size(),
                             static_cast<std::uint32_t>(i) * 441U, &fresh);
    }
    const double fresh_ms = MsSince(start);
    const double fresh_ns = fresh_ms * 1e6 / static_cast<double>(kFreshFrames);
    const double reuse_ns = packet_ms * 1e6 / static_cast<double>(kFrames);
    std::printf(
        "[PERF] packetize_fresh_vector frames=%zu ms=%.2f ns_per_frame=%.3f "
        "reuse_ns_per_frame=%.3f speedup=%.2fx\n",
        kFreshFrames, fresh_ms, fresh_ns, reuse_ns, fresh_ns / std::max(reuse_ns, 1e-9));

    MEDIA_CHECK_GE(kSamples, static_cast<std::size_t>(10000000));
    MEDIA_CHECK_EQ(fragments, kFrames);
    MEDIA_CHECK_GE(fresh_ns, reuse_ns);

    // ---- SIMD 内核：µ-law 编码（1e7）与重采样（1e5 帧 × 441→480）----------
    std::printf("[PERF] audio_kernel=%s\n", detail::AudioKernelName(detail::SelectedAudioKernel()));
    std::vector<std::uint8_t> scalar_encoded(kSamples);
    start = Clock::now();
    detail::UlawEncodeBlockScalar(pcm.data(), kSamples, scalar_encoded.data());
    const double scalar_encode_ms = MsSince(start);
    std::vector<std::uint8_t> simd_encoded(kSamples);
    start = Clock::now();
    detail::UlawEncodeBlockSimd(pcm.data(), kSamples, simd_encoded.data());
    const double simd_encode_ms = MsSince(start);
    std::printf(
        "[PERF] ulaw_encode_simd samples=%zu scalar_ns=%.3f simd_ns=%.3f speedup=%.2fx\n",
        kSamples, scalar_encode_ms * 1e6 / static_cast<double>(kSamples),
        simd_encode_ms * 1e6 / static_cast<double>(kSamples),
        scalar_encode_ms / std::max(simd_encode_ms, 1e-9));
    // 与查表路径（encoded 里是 baseline 的结果）逐字节比对，防止「测了个错的实现」。
    MEDIA_CHECK_EQ(std::memcmp(encoded.data(), simd_encoded.data(), kSamples), 0);
    MEDIA_CHECK_EQ(std::memcmp(encoded.data(), scalar_encoded.data(), kSamples), 0);

    constexpr int kResampleFrames = 100000;
    std::vector<std::int16_t> resample_in(441);
    std::vector<std::int16_t> resample_out(480);
    for (int i = 0; i < 441; ++i) {
        resample_in[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(16000 * std::sin(
            6.283185307179586 * 440.0 * i / 44100.0));
    }
    start = Clock::now();
    for (int i = 0; i < kResampleFrames; ++i) {
        resample_in[0] = static_cast<std::int16_t>(i & 0x7FFF);  // 防止循环被整体提升
        detail::ResampleLinearScalar(resample_in.data(), 441, 44100, resample_out.data(), 480,
                                     48000, 1);
    }
    const double resample_scalar_ms = MsSince(start);
    std::vector<std::int16_t> resample_ref(resample_out);
    start = Clock::now();
    for (int i = 0; i < kResampleFrames; ++i) {
        resample_in[0] = static_cast<std::int16_t>(i & 0x7FFF);
        detail::ResampleLinearSimd(resample_in.data(), 441, 44100, resample_out.data(), 480,
                                   48000, 1);
    }
    const double resample_simd_ms = MsSince(start);
    MEDIA_CHECK_EQ(std::memcmp(resample_ref.data(), resample_out.data(),
                               resample_ref.size() * sizeof(std::int16_t)),
                   0);
    std::printf(
        "[PERF] resample_44100_to_48000 frames=%d scalar_ms=%.2f simd_ms=%.2f "
        "scalar_ns_per_frame=%.1f simd_ns_per_frame=%.1f speedup=%.2fx\n",
        kResampleFrames, resample_scalar_ms, resample_simd_ms,
        resample_scalar_ms * 1e6 / kResampleFrames, resample_simd_ms * 1e6 / kResampleFrames,
        resample_scalar_ms / std::max(resample_simd_ms, 1e-9));
}

/// @brief B-1 专属混合段采样：10ms 帧，扫频 + 确定性低幅噪声（避免周期对齐）。
std::vector<std::int16_t> MakeB1Pcm(int rate, int channels, std::size_t frame_index) {
    const int frames = rate * AudioFormat::kDefaultPacketMs / 1000;  // 10ms 帧。
    std::vector<std::int16_t> pcm(static_cast<std::size_t>(frames) * channels, 0);
    std::uint32_t state = static_cast<std::uint32_t>(frame_index * 2654435761U + 0x9E3779B9U);
    const double frequency = 180.0 + 43.0 * static_cast<double>(frame_index % 13U);
    for (int frame = 0; frame < frames; ++frame) {
        const std::uint64_t t = static_cast<std::uint64_t>(frame_index) * frames + frame;
        for (int channel = 0; channel < channels; ++channel) {
            state = state * 1664525U + 1013904223U;
            const double noise = (static_cast<double>(state >> 16U & 0x7FFFU) / 32767.0 - 0.5) *
                                 0.03;
            const double phase = (channel == 0) ? 0.0 : 0.7;
            const double value =
                0.42 * std::sin(6.283185307179586 * frequency * static_cast<double>(t) /
                                static_cast<double>(rate) + phase) +
                0.18 * std::sin(6.283185307179586 * frequency * 2.7 *
                                static_cast<double>(t) / static_cast<double>(rate)) +
                noise;
            const double clamped = std::max(-1.0, std::min(1.0, value));
            pcm[static_cast<std::size_t>(frame) * channels + channel] =
                static_cast<std::int16_t>(std::lround(clamped * 30000.0));
        }
    }
    return pcm;
}

/// @brief 整段 SNR（dB）与 16bit PSNR（dB）；lag 为输出相对输入的样本延迟。
void B1Measure(const std::vector<std::int16_t>& input, const std::vector<std::int16_t>& output,
               int lag, double* snr_db, double* psnr_db) {
    const int count = static_cast<int>(std::min(input.size(), output.size()));
    double signal = 0.0;
    double noise = 0.0;
    for (int i = std::max(0, -lag); i + lag < count; ++i) {
        const double original = static_cast<double>(input[static_cast<std::size_t>(i)]);
        const double restored = static_cast<double>(output[static_cast<std::size_t>(i + lag)]);
        signal += original * original;
        noise += (original - restored) * (original - restored);
    }
    const double mse = noise / std::max(1, count - std::max(0, -lag) - std::max(0, lag));
    *snr_db = 10.0 * std::log10(signal / std::max(noise, 1e-9));
    *psnr_db = 10.0 * std::log10(32767.0 * 32767.0 / std::max(mse, 1e-9));
}

/// @brief B-1：audio 专属混合段 —— 16k/48k × 单声道/立体声 × PCM/Opus，共 1e4 帧。
/// @details 与复用 `TestSession` 的同场 Pulse/UDP/重组不同，本段**只**走
///          `AudioEncoder`/`AudioDecoder` 编解码矩阵：PCM 要求逐字节无损，
///          Opus 要求整段 SNR 与 PSNR 双阈值，并逐帧断言输出长度/格式/非静音。
void TestB1MixedMatrix() {
    std::printf("[B1] audio mixed matrix: 16k/48k x mono/stereo x PCM/Opus\n");
    const AudioCodecAvailability availability = ProbeAudioCodecs();
    struct Case {
        int rate;
        int channels;
        AudioCodec codec;
        const char* name;
        double min_snr;
    };
    Case cases[] = {
        {16000, 1, AudioCodec::kPcmS16LE, "16k/mono/pcm", 0.0},
        {16000, 2, AudioCodec::kPcmS16LE, "16k/stereo/pcm", 0.0},
        {48000, 1, AudioCodec::kPcmS16LE, "48k/mono/pcm", 0.0},
        {48000, 2, AudioCodec::kPcmS16LE, "48k/stereo/pcm", 0.0},
        {16000, 1, AudioCodec::kOpus, "16k/mono/opus", 10.0},
        {16000, 2, AudioCodec::kOpus, "16k/stereo/opus", 8.0},
        {48000, 1, AudioCodec::kOpus, "48k/mono/opus", 14.0},
        {48000, 2, AudioCodec::kOpus, "48k/stereo/opus", 10.0},
    };
    const std::size_t active_cases = availability.opus ? 8U : 4U;
    const std::size_t frames_per_case = 10000U / active_cases;  // 8 类各 1250；无 Opus 时 4 类各 2500。
    if (!availability.opus) {
        media_test::Skip("libopus.so.0 unavailable: Opus cases skipped, PCM cases cover 1e4 frames");
    }
    std::size_t total_frames = 0;
    std::size_t total_payload_bytes = 0;
    for (const Case& item : cases) {
        if (item.codec == AudioCodec::kOpus && !availability.opus) {
            continue;
        }
        const AudioFormat format = MakeFormat(item.rate, item.channels);
        AudioEncoderConfig config;
        config.codec = item.codec;
        config.format = format;
        config.bitrate = 32000;
        config.complexity = 5;
        std::string error;
        std::unique_ptr<AudioEncoder> encoder = CreateAudioEncoder(config, &error);
        std::unique_ptr<AudioDecoder> decoder = CreateAudioDecoder(item.codec, format, &error);
        MEDIA_CHECK(encoder != nullptr);
        MEDIA_CHECK(decoder != nullptr);
        if (encoder == nullptr || decoder == nullptr) {
            std::printf("       %s: encoder/decoder unavailable: %s\n", item.name, error.c_str());
            continue;
        }
        const int frames_per_packet = format.EffectiveFramesPerPacket();
        std::vector<std::int16_t> all_input;
        std::vector<std::int16_t> all_output;
        all_input.reserve(frames_per_case * static_cast<std::size_t>(frames_per_packet) *
                          static_cast<std::size_t>(item.channels));
        all_output.reserve(all_input.capacity());
        std::size_t decode_ok = 0;
        std::size_t pcm_exact = 0;
        std::size_t non_silent = 0;
        std::uint64_t payload_bytes = 0;
        for (std::size_t index = 0; index < frames_per_case; ++index) {
            const std::vector<std::int16_t> pcm = MakeB1Pcm(item.rate, item.channels, index);
            AudioFrame frame;
            frame.format = format;
            frame.sequence = static_cast<std::uint32_t>(index);
            frame.timestamp = static_cast<std::uint32_t>(index * frames_per_packet);
            frame.ssrc = 0xB1B1B1B1U;
            frame.data.resize(pcm.size() * sizeof(std::int16_t));
            std::memcpy(frame.data.data(), pcm.data(), frame.data.size());
            std::vector<std::uint8_t> payload;
            if (!encoder->Encode(frame, &payload)) {
                MEDIA_CHECK(false);
                break;
            }
            MEDIA_CHECK_GE(payload.size(), std::size_t{1});
            if (item.codec == AudioCodec::kPcmS16LE) {
                MEDIA_CHECK_EQ(payload.size(), frame.data.size());
            } else {
                MEDIA_CHECK(payload.size() <= 1275U);
            }
            AudioFrame decoded;
            if (!decoder->Decode(payload.data(), payload.size(), &decoded)) {
                MEDIA_CHECK(false);
                break;
            }
            MEDIA_CHECK_EQ(decoded.data.size(), frame.data.size());
            MEDIA_CHECK(decoded.format == format);
            if (item.codec == AudioCodec::kPcmS16LE) {
                if (std::memcmp(decoded.data.data(), frame.data.data(), frame.data.size()) == 0) {
                    ++pcm_exact;
                }
                MEDIA_CHECK_EQ(std::memcmp(decoded.data.data(), frame.data.data(), frame.data.size()),
                               0);
            } else {
                const auto* output_ptr = reinterpret_cast<const std::int16_t*>(decoded.data.data());
                bool any_signal = false;
                for (std::size_t sample = 0; sample < decoded.samples(); ++sample) {
                    any_signal = any_signal || output_ptr[sample] != 0;
                }
                if (any_signal) {
                    ++non_silent;
                }
                MEDIA_CHECK(any_signal);
            }
            ++decode_ok;
            payload_bytes += payload.size();
            all_input.insert(all_input.end(), pcm.begin(), pcm.end());
            const auto* output_ptr =
                reinterpret_cast<const std::int16_t*>(decoded.data.data());
            all_output.insert(all_output.end(), output_ptr, output_ptr + decoded.samples());
        }
        MEDIA_CHECK_EQ(decode_ok, frames_per_case);
        // Opus 编解码延迟：6.5ms lookahead（312 样本 @48k）按采样率/声道换算后 ±4 微调；
        // PCM 直通无延迟（lag=0），不做延迟搜索。
        const int expected_lag =
            item.codec == AudioCodec::kOpus
                ? static_cast<int>(std::lround(312.0 * static_cast<double>(item.rate) /
                                               48000.0)) *
                      item.channels
                : 0;
        int best_lag = 0;
        double best_snr = -1e9;
        for (int lag = expected_lag - 4; lag <= expected_lag + 4; ++lag) {
            double snr = 0.0;
            double psnr = 0.0;
            B1Measure(all_input, all_output, lag, &snr, &psnr);
            (void)psnr;
            if (snr > best_snr) {
                best_snr = snr;
                best_lag = lag;
            }
        }
        double snr = 0.0;
        double psnr = 0.0;
        B1Measure(all_input, all_output, best_lag, &snr, &psnr);
        std::printf("       %-16s frames=%zu payload=%llu min_snr=%.2f dB psnr=%.2f dB "
                    "lag=%d expected=%d\n",
                    item.name, decode_ok, static_cast<unsigned long long>(payload_bytes),
                    best_snr, psnr, best_lag, expected_lag);
        if (item.codec == AudioCodec::kPcmS16LE) {
            MEDIA_CHECK_EQ(pcm_exact, frames_per_case);
            MEDIA_CHECK_EQ(std::memcmp(all_input.data(), all_output.data(),
                                       all_input.size() * sizeof(std::int16_t)),
                           0);
        } else {
            MEDIA_CHECK_GE(snr, item.min_snr);
            MEDIA_CHECK_GE(psnr, item.min_snr + 6.0);  // 16bit 满幅 → PSNR 比 SNR 高约 6-20dB。
            MEDIA_CHECK_EQ(non_silent, frames_per_case);
        }
        total_frames += decode_ok;
        total_payload_bytes += payload_bytes;
    }
    // 1e4 帧总量：无 Opus 时 PCM 4 类各 2500 帧仍然凑满 1e4。
    MEDIA_CHECK_EQ(total_frames, std::size_t{10000});
    MEDIA_CHECK_GE(total_payload_bytes, static_cast<std::size_t>(10000) * 320U);
    std::printf("[B1] audio mixed matrix: %zu frames, %zu payload bytes, 4 rate/channel "
                "combinations x PCM/Opus\n",
                total_frames, total_payload_bytes);
}


}  // namespace

int main() {
    TestFormatAndFrame();
    TestG711();
    TestPcmPipeline1e5();
    TestOpus();
    TestAudioSimd();
    TestCodecLatency();
    TestRtpHeader();
    TestPacketizeReassemble();
    TestStandardRtpRoundTrip();
    TestLegacyRtpStillParses();
    TestPayloadTypeDisambiguation();
    TestAudioPayloadBoundaries();
    TestJitterBuffer();
    TestUdpLoopback();
    TestInProcessLatency();
    // 压测：>=1e7 的 µ-law 编解码与 RTP 头编码，>=1e6 的整帧分片。
    TestBench();

    // 真实 PulseAudio（WSLg）：采集/播放 smoke；不可用时 SKIP。
    TestPulseCapture();
    TestPulsePlayback();

    TestSession();
    TestB1MixedMatrix();
    return media_test::Finish("audio");
}
