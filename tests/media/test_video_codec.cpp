/**
 * @file test_video_codec.cpp
 * @brief 真实视频编解码测试：H.264/MJPEG/MPEG-4/VP8 编码 10 帧 → 解码 → PSNR；
 *        尺寸不匹配/方向误用/空包拒绝；可用性探测；无 ffmpeg 时 SKIP。
 * @details 变异点：`video_codec.cpp` 的 `Encode` 尺寸校验
 *          （`frame.width != config_.width`）改坏后，本测试的正常往返用例变红。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <cstdint>
#include <cstdio>
#include <vector>

#include "go2cpp/media/video_codec.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

constexpr int kWidth = 320;
constexpr int kHeight = 240;
constexpr int kFrames = 10;
constexpr double kMinPsnr = 30.0;

/// @brief 一个后端的 10 帧往返：PSNR、关键帧、帧数、码流字节。
void TestRoundTrip(VideoCodecId id) {
    VideoCodecConfig config;
    config.id = id;
    config.width = kWidth;
    config.height = kHeight;
    config.fps = 30;
    config.bitrate = 2'000'000;
    config.gop = 30;

    std::unique_ptr<VideoCodec> encoder = VideoCodec::CreateEncoder(config);
    MEDIA_CHECK(encoder != nullptr);
    if (encoder == nullptr) {
        std::printf("[%s] CreateEncoder failed\n", VideoCodecIdName(id));
        return;
    }
    std::unique_ptr<VideoCodec> decoder = VideoCodec::CreateDecoder(id, kWidth, kHeight);
    MEDIA_CHECK(decoder != nullptr);
    if (decoder == nullptr) {
        std::printf("[%s] CreateDecoder failed\n", VideoCodecIdName(id));
        return;
    }
    MEDIA_CHECK(encoder->IsEncoder());
    MEDIA_CHECK(!decoder->IsEncoder());
    MEDIA_CHECK_EQ(encoder->id(), id);

    double worst_psnr = 1.0e9;
    double worst_mse = 0.0;
    std::uint64_t total_bytes = 0;
    int keyframes = 0;
    for (int i = 0; i < kFrames; ++i) {
        const VideoFrame frame = MakeGradientTestFrame(kWidth, kHeight, static_cast<std::uint32_t>(i + 1));
        VideoPacket packet;
        MEDIA_CHECK(encoder->Encode(frame, &packet));
        MEDIA_CHECK(!packet.data.empty());
        MEDIA_CHECK_EQ(packet.frame_id, static_cast<std::uint32_t>(i + 1));
        total_bytes += packet.data.size();
        if (packet.keyframe) {
            ++keyframes;
        }
        VideoFrame decoded;
        MEDIA_CHECK(decoder->Decode(packet, &decoded));
        const VideoQuality quality = MeasureI420(frame, decoded);
        MEDIA_CHECK_EQ(decoded.width, kWidth);
        MEDIA_CHECK_EQ(decoded.height, kHeight);
        MEDIA_CHECK_EQ(decoded.format, PixelFormat::kI420);
        if (quality.psnr < worst_psnr) {
            worst_psnr = quality.psnr;
            worst_mse = quality.mse;
        }
    }
    MEDIA_CHECK_GE(worst_psnr, kMinPsnr);
    MEDIA_CHECK_GE(keyframes, 1);
    MEDIA_CHECK_EQ(encoder->Frames(), static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(decoder->Frames(), static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(encoder->Bytes(), total_bytes);
    std::printf("[%s] name=%s frames=%d keyframes=%d worst_psnr=%.2f dB worst_mse=%.4f "
                "bytes=%llu avg=%llu B/frame\n",
                VideoCodecIdName(id), encoder->Name(), kFrames, keyframes, worst_psnr, worst_mse,
                static_cast<unsigned long long>(total_bytes),
                static_cast<unsigned long long>(total_bytes / static_cast<std::uint64_t>(kFrames)));
}

/// @brief 拒绝路径：尺寸不匹配、方向误用、空包、空指针输出。
void TestRejects() {
    VideoCodecConfig config;
    config.id = VideoCodecId::kMjpeg;  // MJPEG 是每帧独立的基线，适合做拒绝路径。
    config.width = kWidth;
    config.height = kHeight;
    std::unique_ptr<VideoCodec> encoder = VideoCodec::CreateEncoder(config);
    MEDIA_CHECK(encoder != nullptr);
    if (encoder == nullptr) {
        return;
    }
    std::unique_ptr<VideoCodec> decoder = VideoCodec::CreateDecoder(VideoCodecId::kMjpeg, kWidth, kHeight);
    MEDIA_CHECK(decoder != nullptr);
    if (decoder == nullptr) {
        return;
    }
    const VideoFrame frame = MakeGradientTestFrame(kWidth, kHeight, 1);

    // 配置宽 320，给 322：必须明确拒绝，而不是静默裁一行。
    const VideoFrame mismatched = MakeGradientTestFrame(kWidth + 2, kHeight, 1);
    VideoPacket packet;
    MEDIA_CHECK(!encoder->Encode(mismatched, &packet));
    MEDIA_CHECK(encoder->LastError()[0] != '\0');
    MEDIA_CHECK(!encoder->Encode(frame, nullptr));

    // 方向误用：编码器实例不能解码，解码器实例不能编码。
    VideoFrame decoded;
    MEDIA_CHECK(!encoder->Decode(frame.data.data(), frame.data.size(), &decoded));
    MEDIA_CHECK(!decoder->Encode(frame, &packet));

    // 空包/空指针。
    MEDIA_CHECK(!decoder->Decode(nullptr, 0, &decoded));
    MEDIA_CHECK(!decoder->Decode(nullptr, 8, nullptr));

    // 正常包必须解出来（拒绝路径不能把合法输入一起拒了）。
    MEDIA_CHECK(encoder->Encode(frame, &packet));
    MEDIA_CHECK(decoder->Decode(packet, &decoded));
    MEDIA_CHECK_EQ(decoded.width, kWidth);
    const VideoQuality self = MeasureI420(frame, frame);
    MEDIA_CHECK_GE(self.psnr, 900.0);
}

/// @brief 不依赖后端的纯度量/图案测试（任何构建都应可跑）。
void TestMetricsAndPattern() {
    const VideoFrame a = MakeGradientTestFrame(64, 32, 3);
    MEDIA_CHECK_EQ(a.width, 64);
    MEDIA_CHECK_EQ(a.height, 32);
    MEDIA_CHECK_EQ(a.data.size(), I420FrameBytes(64, 32));
    const VideoQuality same = MeasureI420(a, a);
    MEDIA_CHECK_EQ(same.mse, 0.0);
    MEDIA_CHECK_GE(same.psnr, 900.0);

    const VideoFrame b = MakeGradientTestFrame(64, 32, 4);
    const VideoQuality diff = MeasureI420(a, b);
    MEDIA_CHECK_GE(diff.mse, 0.0);
    MEDIA_CHECK_GE(diff.psnr, 0.0);

    const VideoFrame wrong_size = MakeGradientTestFrame(32, 32, 3);
    const VideoQuality mismatch = MeasureI420(a, wrong_size);
    MEDIA_CHECK(mismatch.mse > 1.0e9);
    MEDIA_CHECK_EQ(mismatch.psnr, 0.0);

    // 图案必须是合法帧且含真实变化（非全零）。
    MEDIA_CHECK(a.Valid());
    MEDIA_CHECK_GE(a.NonZeroRatio(), 0.99);
}

}  // namespace

int main() {
#if defined(GO2CPP_WITH_FFMPEG) && GO2CPP_WITH_FFMPEG
    const VideoCodecAvailability availability = ProbeVideoCodecAvailability();
    std::printf("[video_codec] libavcodec=%d h264=%d(%s) mjpeg=%d mpeg4=%d vp8=%d\n",
                availability.libavcodec ? 1 : 0, availability.h264 ? 1 : 0,
                availability.h264_encoder, availability.mjpeg ? 1 : 0,
                availability.mpeg4 ? 1 : 0, availability.vp8 ? 1 : 0);
    TestMetricsAndPattern();
    struct Backend {
        VideoCodecId id;
        bool available;
    };
    const Backend backends[] = {
        {VideoCodecId::kH264, availability.h264},
        {VideoCodecId::kMjpeg, availability.mjpeg},
        {VideoCodecId::kMpeg4, availability.mpeg4},
        {VideoCodecId::kVp8, availability.vp8},
    };
    for (const Backend& backend : backends) {
        if (!backend.available) {
            media_test::Skip(VideoCodecIdName(backend.id));
            continue;
        }
        TestRoundTrip(backend.id);
    }
    TestRejects();
#else
    media_test::Skip("built without GO2CPP_WITH_FFMPEG (libavcodec not found)");
#endif
    return media_test::Finish("video_codec");
}
