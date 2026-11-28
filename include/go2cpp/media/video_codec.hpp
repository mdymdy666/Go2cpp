#pragma once

/**
 * @file video_codec.hpp
 * @brief 真实视频编解码后端：libavcodec 的 H.264 / MJPEG / MPEG-4 / VP8。
 * @details 解决的问题：`media/codec.hpp` 的 `kDeltaI420` 是自研无损差分，
 *          只适合桌面静止画面；本文件提供**真正的有损视频编解码**（走系统
 *          libavcodec），用于验证「编码 → 解码 → 像素保真」这条真实链路，
 *          而不是合成 PCM/静态帧。
 *
 *          ## 与既有 `VideoEncoder`/`VideoDecoder` 的关系
 *
 *          既有抽象输出「32B MediaHeader + 负载」，绑定 Bento 分片；本模块
 *          只做**裸包**（`VideoPacket`）编解码，不掺线格式，便于独立测试与
 *          在 demo 中替换 PCM 媒体。两者互不影响，既有 codec.cpp 未改动。
 *
 *          ## 像素约定
 *
 *          输入/输出都是 `PixelFormat::kI420`、紧凑布局（无行 padding），
 *          取值范围按 limited range（Y 16..235、U/V 16..240）生成与比较。
 *          MJPEG 内部是 JPEG full range，后端在边界做 limited↔full 转换，
 *          保证 `MeasureI420` 的 PSNR 反映真实编码损失而非范围失配。
 *
 *          ## 可用性
 *
 *          编译期由 `GO2CPP_WITH_FFMPEG=1` 打开（CMake 探测 libavcodec）；
 *          未打开时所有 `Create*` 返回 nullptr、`ProbeVideoCodecAvailability()`
 *          全 false，调用方据此 SKIP 而不是失败。运行期是否真的有某个编码器
 *          由 `ProbeVideoCodecAvailability()` 逐项 `avcodec_find_encoder` +
 *          `avcodec_open2` 实测（本机实测：libx264 / mjpeg / mpeg4 / libvpx 全可用）。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "go2cpp/media/frame.hpp"

namespace go2cpp::media {

/// @brief 后端编码器种类（决定 libavcodec 的 AVCodecID）。
enum class VideoCodecId : std::uint8_t {
    kH264 = 0,  ///< AV_CODEC_ID_H264（本机实测后端为 libx264）。
    kMjpeg = 1, ///< AV_CODEC_ID_MJPEG（每帧独立，最简基线）。
    kMpeg4 = 2, ///< AV_CODEC_ID_MPEG4（Part 2，H.264 不可用时的等价演示）。
    kVp8 = 3,   ///< AV_CODEC_ID_VP8（本机 libavcodec 内建 libvpx，无需 libvpx-dev）。
};

/// @brief 枚举转可读名字（"h264"/"mjpeg"/"mpeg4"/"vp8"）。
const char* VideoCodecIdName(VideoCodecId id) noexcept;

/// @brief 从字符串解析编码器种类（大小写敏感，与 `VideoCodecIdName` 对应）。
bool ParseVideoCodecId(const char* text, VideoCodecId* out) noexcept;

/// @brief 编码器配置。
struct VideoCodecConfig {
    VideoCodecId id = VideoCodecId::kH264; ///< 后端。
    int width = 320;                       ///< 像素宽（必须为偶数，编码器要求 4:2:0）。
    int height = 240;                      ///< 像素高（必须为偶数）。
    int fps = 30;                          ///< 帧率，写入 time_base/framerate。
    int bitrate = 2'000'000;               ///< 目标码率（bit/s）；MJPEG 用 quality 而非码率。
    int gop = 30;                          ///< 关键帧间隔（帧）。
    int quality = 4;                       ///< MJPEG 的 qscale（1 最好、31 最差），其余后端忽略。
    bool low_latency = true;               ///< 关闭 B 帧/lookahead，保证一帧进一帧出。
};

/// @brief 一个编码后的视频包（裸码流，不含本项目线格式头）。
struct VideoPacket {
    std::vector<std::uint8_t> data; ///< 码流字节（H.264 为 Annex-B；MJPEG 为完整 JPEG）。
    std::uint32_t frame_id = 0;     ///< 源帧号（从输入帧复制）。
    std::int64_t pts = 0;           ///< 显示时间戳（帧号）。
    bool keyframe = false;          ///< 是否关键帧（IDR / JPEG）。
};

/// @brief 真实视频编解码器接口：`Encode(frame) -> packet` / `Decode(packet) -> frame`。
/// @details 同一个类既能编码也能解码，但一个实例只承担一个方向：工厂
///          `CreateEncoder` 创建的实例 `Decode` 返回 false（反之亦然），避免
///          误用；`IsEncoder()` 可查询方向。
class VideoCodec {
   public:
    virtual ~VideoCodec() = default;

    VideoCodec(const VideoCodec&) = delete;
    VideoCodec& operator=(const VideoCodec&) = delete;
    VideoCodec(VideoCodec&&) = delete;
    VideoCodec& operator=(VideoCodec&&) = delete;

    /// @brief 创建编码器；后端不可用/配置非法/`avcodec_open2` 失败返回 nullptr。
    static std::unique_ptr<VideoCodec> CreateEncoder(const VideoCodecConfig& config);

    /// @brief 创建解码器；`width/height` 仅作提示，真实尺寸以码流为准。
    static std::unique_ptr<VideoCodec> CreateDecoder(VideoCodecId id, int width, int height);

    /// @brief 编码一帧（必须是 kI420、尺寸与配置一致、长度足够）。
    /// @return 成功 true；方向不对/帧非法/后端错误 false（原因见 LastError）。
    virtual bool Encode(const VideoFrame& frame, VideoPacket* out) = 0;

    /// @brief 解码一个包；输出 kI420 紧凑帧，frame_id 从包复制。
    virtual bool Decode(const VideoPacket& packet, VideoFrame* out) = 0;

    /// @brief 解码裸字节（等价于 `Decode(packet)`，不复制 frame_id）。
    virtual bool Decode(const std::uint8_t* data, std::size_t bytes, VideoFrame* out) = 0;

    /// @brief 后端种类。
    virtual VideoCodecId id() const noexcept = 0;

    /// @brief 可读名称（如 "libx264" / "mjpeg"）。
    virtual const char* Name() const noexcept = 0;

    /// @brief true = 编码器实例；false = 解码器实例。
    virtual bool IsEncoder() const noexcept = 0;

    /// @brief 最近一次失败的静态原因（成功调用不会清空，便于诊断）。
    virtual const char* LastError() const noexcept = 0;

    /// @brief 成功编码/解码的帧数（按实例方向计数，另一方向恒 0）。
    virtual std::uint64_t Frames() const noexcept = 0;

    /// @brief 产出的码流总字节数（编码方向）。
    virtual std::uint64_t Bytes() const noexcept = 0;

    /// @brief 关键帧数（编码方向）。
    virtual std::uint64_t Keyframes() const noexcept = 0;

   protected:
    VideoCodec() = default;
};

/// @brief 后端可用性探测结果。
struct VideoCodecAvailability {
    bool libavcodec = false;      ///< 编译期是否链接了 libavcodec。
    bool h264 = false;            ///< H.264 编码器存在且 open2 成功。
    bool mjpeg = false;           ///< MJPEG 编码器存在且 open2 成功。
    bool mpeg4 = false;           ///< MPEG-4 Part 2 编码器存在且 open2 成功。
    bool vp8 = false;             ///< VP8 编码器存在且 open2 成功。
    const char* h264_encoder = "";///< H.264 实际编码器名（"libx264"/"h264_nvenc"/空）。
};

/// @brief 探测可用编码器（进程内只探测一次；不改变编码器状态）。
VideoCodecAvailability ProbeVideoCodecAvailability();

/// @brief 质量度量结果。
struct VideoQuality {
    double mse = 0.0;   ///< 三平面逐字节均方误差。
    double psnr = 0.0;  ///< 10*log10(255^2/mse)；完全相同时为 999.0。
};

/// @brief 比较两帧 kI420 的 MSE/PSNR；尺寸或格式不同返回 mse=inf、psnr=0。
VideoQuality MeasureI420(const VideoFrame& reference, const VideoFrame& decoded);

/// @brief 生成确定性「真实感」测试帧：Y 渐变 + 棋盘 + 随帧号移动的亮块。
/// @details 只产生 limited range 值（Y 16..235、U/V 16..240），避免 4:2:0
///          编码器对越界值的裁剪干扰 PSNR。宽高必须为正偶数。
VideoFrame MakeGradientTestFrame(int width, int height, std::uint32_t frame_id);

}  // namespace go2cpp::media
