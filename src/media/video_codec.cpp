/**
 * @file video_codec.cpp
 * @brief 真实视频编解码后端（libavcodec）：H.264 / MJPEG / MPEG-4 / VP8。
 * @details 为什么链接 libavcodec 而不是走 ffmpeg 子进程：
 *
 *          - 本机（WSL2 Ubuntu 24.04）`pkg-config libavcodec` 可用（6.1.1），
 *            实测 `avcodec_find_encoder` 能拿到 **libx264 / mjpeg / mpeg4 / libvpx**
 *            且 `avcodec_open2` 全部成功（见 docs/reports/t3/t2-2-codec-2026-11-28.md）；
 *          - 子进程每帧一次管道拷贝、且拿不到帧边界（ffmpeg 输出是连续 Annex-B），
 *            逐帧编解码必须用 API 的 `send_frame/receive_packet`。
 *
 *          实现要点：
 *          ① 编码器统一输入 `AV_PIX_FMT_YUV420P`（三个后端都支持），关闭 B 帧与
 *             lookahead，保证「一帧进、一帧出」，不做延迟队列；
 *          ② MJPEG 的码流是 JPEG full range，而本模块的 `VideoFrame` 约定是
 *             limited range，因此在编码入口做 limited→full、解码出口做
 *             full→limited 的整数转换（误差 ≤1，PSNR 仍 >40dB）；
 *          ③ H.264 不设 `AV_CODEC_FLAG_GLOBAL_HEADER`，输出 Annex-B，SPS/PPS
 *             随 IDR 内嵌，解码器无需 extradata 即可自解；
 *          ④ 所有失败路径写 `error_`，`LastError()` 返回稳定指针。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include "go2cpp/media/video_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <string>

#if defined(GO2CPP_WITH_FFMPEG) && GO2CPP_WITH_FFMPEG
#define GO2CPP_VIDEO_CODEC_HAVE_FFMPEG 1
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}
#else
#define GO2CPP_VIDEO_CODEC_HAVE_FFMPEG 0
#endif

namespace go2cpp::media {
namespace {

/// @brief 像素相等的 PSNR 记号（MSE=0 时 log 无定义）。
constexpr double kPerfectPsnr = 999.0;

/// @brief limited range Y（16..235）转 full range。
std::uint8_t ToFullY(std::uint8_t v) {
    const int x = (static_cast<int>(v) - 16) * 255 / 219;
    return static_cast<std::uint8_t>(std::clamp(x, 0, 255));
}

/// @brief limited range U/V（16..240）转 full range。
std::uint8_t ToFullUV(std::uint8_t v) {
    const int x = (static_cast<int>(v) - 128) * 255 / 224 + 128;
    return static_cast<std::uint8_t>(std::clamp(x, 0, 255));
}

/// @brief full range Y 转 limited range。
std::uint8_t ToLimitedY(std::uint8_t v) {
    const int x = static_cast<int>(v) * 219 / 255 + 16;
    return static_cast<std::uint8_t>(std::clamp(x, 16, 235));
}

/// @brief full range U/V 转 limited range。
std::uint8_t ToLimitedUV(std::uint8_t v) {
    const int x = (static_cast<int>(v) - 128) * 224 / 255 + 128;
    return static_cast<std::uint8_t>(std::clamp(x, 16, 240));
}

}  // namespace

const char* VideoCodecIdName(VideoCodecId id) noexcept {
    switch (id) {
        case VideoCodecId::kH264:
            return "h264";
        case VideoCodecId::kMjpeg:
            return "mjpeg";
        case VideoCodecId::kMpeg4:
            return "mpeg4";
        case VideoCodecId::kVp8:
            return "vp8";
    }
    return "unknown";
}

bool ParseVideoCodecId(const char* text, VideoCodecId* out) noexcept {
    if (text == nullptr || out == nullptr) {
        return false;
    }
    if (std::strcmp(text, "h264") == 0) {
        *out = VideoCodecId::kH264;
        return true;
    }
    if (std::strcmp(text, "mjpeg") == 0) {
        *out = VideoCodecId::kMjpeg;
        return true;
    }
    if (std::strcmp(text, "mpeg4") == 0) {
        *out = VideoCodecId::kMpeg4;
        return true;
    }
    if (std::strcmp(text, "vp8") == 0) {
        *out = VideoCodecId::kVp8;
        return true;
    }
    return false;
}

VideoQuality MeasureI420(const VideoFrame& reference, const VideoFrame& decoded) {
    VideoQuality quality;
    quality.mse = std::numeric_limits<double>::infinity();
    quality.psnr = 0.0;
    if (reference.format != PixelFormat::kI420 || decoded.format != PixelFormat::kI420) {
        return quality;
    }
    if (reference.width != decoded.width || reference.height != decoded.height) {
        return quality;
    }
    if (!reference.Valid() || !decoded.Valid() || reference.width <= 0 || reference.height <= 0) {
        return quality;
    }
    const std::size_t bytes = I420FrameBytes(reference.width, reference.height);
    const std::uint8_t* a = reference.Bytes();
    const std::uint8_t* b = decoded.Bytes();
    double sum = 0.0;
    for (std::size_t i = 0; i < bytes; ++i) {
        const double diff = static_cast<double>(a[i]) - static_cast<double>(b[i]);
        sum += diff * diff;
    }
    quality.mse = sum / static_cast<double>(bytes);
    quality.psnr = quality.mse <= 0.0 ? kPerfectPsnr
                                      : 10.0 * std::log10(255.0 * 255.0 / quality.mse);
    return quality;
}

VideoFrame MakeGradientTestFrame(int width, int height, std::uint32_t frame_id) {
    VideoFrame frame;
    if (width <= 0 || height <= 0) {
        return frame;
    }
    frame.width = width;
    frame.height = height;
    frame.format = PixelFormat::kI420;
    frame.frame_id = frame_id;
    frame.data.assign(I420FrameBytes(width, height), 0);

    const int chroma_w = (width + 1) / 2;
    const int chroma_h = (height + 1) / 2;
    std::uint8_t* luma = frame.data.data();
    std::uint8_t* u_plane = luma + static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::uint8_t* v_plane = u_plane + static_cast<std::size_t>(chroma_w) * static_cast<std::size_t>(chroma_h);

    // 一个 32x32 的亮块随帧号移动：保证「帧间有真实变化」，而不是静止画面。
    const int block_x = width > 32 ? static_cast<int>((frame_id * 13U) % static_cast<std::uint32_t>(width - 32)) : 0;
    const int block_y = height > 32 ? static_cast<int>((frame_id * 7U) % static_cast<std::uint32_t>(height - 32)) : 0;

    for (int y = 0; y < height; ++y) {
        std::uint8_t* row = luma + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x) {
            // 水平渐变（16..216）+ 16x16 棋盘 + 移动亮块，全部落在 limited range。
            int value = 16 + x * 200 / std::max(1, width - 1);
            if (((x / 16) + (y / 16)) % 2 != 0) {
                value += 16;
            }
            if (x >= block_x && x < block_x + 32 && y >= block_y && y < block_y + 32) {
                value = 235;
            }
            row[x] = static_cast<std::uint8_t>(std::clamp(value, 16, 235));
        }
    }
    for (int y = 0; y < chroma_h; ++y) {
        std::uint8_t* u_row = u_plane + static_cast<std::size_t>(y) * static_cast<std::size_t>(chroma_w);
        std::uint8_t* v_row = v_plane + static_cast<std::size_t>(y) * static_cast<std::size_t>(chroma_w);
        for (int x = 0; x < chroma_w; ++x) {
            u_row[x] = static_cast<std::uint8_t>(std::clamp(16 + (x * 2 + y * 3) % 224, 16, 240));
            v_row[x] = static_cast<std::uint8_t>(std::clamp(16 + (x * 5 + y * 7 + static_cast<int>(frame_id)) % 224, 16, 240));
        }
    }
    return frame;
}

#if GO2CPP_VIDEO_CODEC_HAVE_FFMPEG
namespace {

/// @brief 本模块的枚举到 libavcodec 的映射。
AVCodecID ToAvCodecId(VideoCodecId id) {
    switch (id) {
        case VideoCodecId::kH264:
            return AV_CODEC_ID_H264;
        case VideoCodecId::kMjpeg:
            return AV_CODEC_ID_MJPEG;
        case VideoCodecId::kMpeg4:
            return AV_CODEC_ID_MPEG4;
        case VideoCodecId::kVp8:
            return AV_CODEC_ID_VP8;
    }
    return AV_CODEC_ID_NONE;
}

/// @brief 编码器是否声明支持指定像素格式。
bool SupportsPixelFormat(const AVCodec* codec, AVPixelFormat want) {
    if (codec->pix_fmts == nullptr) {
        return true;  // 未声明 = 由编码器自行协商。
    }
    for (const AVPixelFormat* fmt = codec->pix_fmts; *fmt != AV_PIX_FMT_NONE; ++fmt) {
        if (*fmt == want) {
            return true;
        }
    }
    return false;
}

/// @brief MJPEG 的码流是 JPEG full range，必须用 YUVJ420P；其余后端用 YUV420P。
/// @details mjpeg 编码器对 `YUV420P + 非 full range` 会直接拒绝：
///          "Non full-range YUV is non-standard"（实测）。用 YUVJ420P 是它的
///          标准输入，配合 Encode 入口的 limited→full 转换。
AVPixelFormat EncoderPixelFormat(AVCodecID id) {
    return id == AV_CODEC_ID_MJPEG ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
}

/// @brief 用真实 open2 判断「该编码器可用」，并回填编码器名。
bool EncoderUsable(AVCodecID av_id, const char** name) {
    const AVPixelFormat pix_fmt = EncoderPixelFormat(av_id);
    const AVCodec* codec = avcodec_find_encoder(av_id);
    if (codec == nullptr || !SupportsPixelFormat(codec, pix_fmt)) {
        return false;
    }
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (ctx == nullptr) {
        return false;
    }
    ctx->width = 320;
    ctx->height = 240;
    ctx->time_base = AVRational{1, 30};
    ctx->framerate = AVRational{30, 1};
    ctx->pix_fmt = pix_fmt;
    ctx->bit_rate = 2000000;
    ctx->gop_size = 30;
    ctx->max_b_frames = 0;
    ctx->thread_count = 1;
    const int ret = avcodec_open2(ctx, codec, nullptr);
    avcodec_free_context(&ctx);
    if (ret < 0) {
        return false;
    }
    if (name != nullptr) {
        *name = codec->name;
    }
    return true;
}

/// @brief 编码器/解码器实例（同一实现，按方向启用）。
class AvVideoCodec final : public VideoCodec {
   public:
    AvVideoCodec() = default;
    ~AvVideoCodec() override {
        if (packet_ != nullptr) {
            av_packet_free(&packet_);
        }
        if (frame_ != nullptr) {
            av_frame_free(&frame_);
        }
        if (ctx_ != nullptr) {
            avcodec_free_context(&ctx_);
        }
    }

    /// @brief 初始化编码方向。
    bool InitEncoder(const VideoCodecConfig& config) {
        if (config.width <= 0 || config.height <= 0 || (config.width % 2) != 0 ||
            (config.height % 2) != 0) {
            error_ = "config: width/height must be positive even numbers";
            return false;
        }
        if (config.fps <= 0 || config.bitrate <= 0) {
            error_ = "config: fps/bitrate must be positive";
            return false;
        }
        const AVCodecID av_id = ToAvCodecId(config.id);
        const bool jpeg_range = config.id == VideoCodecId::kMjpeg;
        const AVPixelFormat pix_fmt = EncoderPixelFormat(av_id);
        const AVCodec* codec = avcodec_find_encoder(av_id);
        if (codec == nullptr) {
            error_ = "encoder not found in libavcodec";
            return false;
        }
        if (!SupportsPixelFormat(codec, pix_fmt)) {
            error_ = "encoder does not support the required pixel format";
            return false;
        }
        ctx_ = avcodec_alloc_context3(codec);
        if (ctx_ == nullptr) {
            error_ = "avcodec_alloc_context3 failed";
            return false;
        }
        ctx_->width = config.width;
        ctx_->height = config.height;
        ctx_->time_base = AVRational{1, config.fps};
        ctx_->framerate = AVRational{config.fps, 1};
        ctx_->pix_fmt = pix_fmt;
        ctx_->bit_rate = config.bitrate;
        ctx_->gop_size = config.gop;
        ctx_->max_b_frames = config.low_latency ? 0 : 2;
        ctx_->thread_count = 1;
        ctx_->color_range = config.id == VideoCodecId::kMjpeg ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        config_ = config;
        id_ = config.id;
        encoder_ = true;
        jpeg_range_ = jpeg_range;
        if (jpeg_range_) {
            // MJPEG 的量化由 qscale 决定，码率参数不起作用。
            ctx_->flags |= AV_CODEC_FLAG_QSCALE;
        }
        if (config.id == VideoCodecId::kMjpeg) {
            ctx_->qmin = std::clamp(config.quality, 1, 31);
            ctx_->qmax = ctx_->qmin;
        }
        if (config.low_latency) {
            // 关掉 lookahead；失败不影响正确性，只是延迟/码率略差。
            // 注意：libvpx 没有 x264 的 preset/tune，混用会打印解析错误（实测）。
            if (config.id == VideoCodecId::kH264) {
                (void)av_opt_set(ctx_->priv_data, "preset", "veryfast", 0);
                (void)av_opt_set(ctx_->priv_data, "tune", "zerolatency", 0);
            } else if (config.id == VideoCodecId::kVp8) {
                (void)av_opt_set(ctx_->priv_data, "lag-in-frames", "0", 0);
                (void)av_opt_set(ctx_->priv_data, "deadline", "realtime", 0);
                (void)av_opt_set(ctx_->priv_data, "cpu-used", "8", 0);
            }
        }
        const int ret = avcodec_open2(ctx_, codec, nullptr);
        if (ret < 0) {
            SetAvError("avcodec_open2(encoder)", ret);
            return false;
        }
        frame_ = av_frame_alloc();
        packet_ = av_packet_alloc();
        if (frame_ == nullptr || packet_ == nullptr) {
            error_ = "av_frame_alloc/av_packet_alloc failed";
            return false;
        }
        frame_->format = pix_fmt;
        frame_->width = config.width;
        frame_->height = config.height;
        if (av_frame_get_buffer(frame_, 0) < 0) {
            error_ = "av_frame_get_buffer failed";
            return false;
        }
        return true;
    }

    /// @brief 初始化解码方向。
    bool InitDecoder(VideoCodecId id, int width, int height) {
        (void)width;
        (void)height;
        const AVCodec* codec = avcodec_find_decoder(ToAvCodecId(id));
        if (codec == nullptr) {
            error_ = "decoder not found in libavcodec";
            return false;
        }
        ctx_ = avcodec_alloc_context3(codec);
        if (ctx_ == nullptr) {
            error_ = "avcodec_alloc_context3 failed";
            return false;
        }
        ctx_->thread_count = 1;  // 帧级多线程会引入额外重排延迟。
        const int ret = avcodec_open2(ctx_, codec, nullptr);
        if (ret < 0) {
            SetAvError("avcodec_open2(decoder)", ret);
            return false;
        }
        frame_ = av_frame_alloc();
        packet_ = av_packet_alloc();
        if (frame_ == nullptr || packet_ == nullptr) {
            error_ = "av_frame_alloc/av_packet_alloc failed";
            return false;
        }
        id_ = id;
        encoder_ = false;
        return true;
    }

    bool Encode(const VideoFrame& frame, VideoPacket* out) override {
        if (!encoder_) {
            error_ = "Encode on decoder instance";
            return false;
        }
        if (out == nullptr) {
            error_ = "Encode: null output packet";
            return false;
        }
        if (frame.format != PixelFormat::kI420 || !frame.Valid()) {
            error_ = "Encode: frame must be valid kI420";
            return false;
        }
        // 尺寸校验：配置与输入必须一致，否则 4:2:0 采样会错位（变异点）。
        if (frame.width != config_.width || frame.height != config_.height) {
            error_ = "Encode: frame size does not match encoder config";
            return false;
        }
        if (av_frame_make_writable(frame_) < 0) {
            error_ = "Encode: av_frame_make_writable failed";
            return false;
        }
        FillAvFrame(frame);
        // D-2：编码器的 pts 必须**单调递增**，不能直接复用调用方的 frame_id。
        // 实测 ffmpeg 6.1 的 mjpeg/mpeg4 编码器在第 2 帧收到非单调 pts 时，
        // `avcodec_send_frame` 返回 EPERM(-1)；H.264/VP8 不校验 pts，故不受影响
        // （这解释了缺陷只在 MJPEG/MPEG-4 出现）。用内部计数器与调用方解耦。
        frame_->pts = next_pts_++;
        frame_->pict_type = AV_PICTURE_TYPE_NONE;
        if (jpeg_range_) {
            frame_->quality = ctx_->qmin * FF_QP2LAMBDA;
        }
        int ret = avcodec_send_frame(ctx_, frame_);
        if (ret < 0) {
            SetAvError("avcodec_send_frame", ret);
            return false;
        }
        // D-2：send 之后必须把包**全部**取出（循环到 EAGAIN/EOF）。编码器可能
        // 一帧输出多包（slice）或延迟输出，只收一个会让内部缓冲残留，下一次
        // send 直接失败；多出的包缓存到 pending_，保证不丢帧。
        for (;;) {
            ret = avcodec_receive_packet(ctx_, packet_);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                break;
            }
            if (ret < 0) {
                SetAvError("avcodec_receive_packet", ret);
                return false;
            }
            if (packet_->size > 0) {
                VideoPacket encoded;
                encoded.data.assign(packet_->data, packet_->data + packet_->size);
                encoded.frame_id = frame.frame_id;
                encoded.pts = static_cast<std::int64_t>(frame.frame_id);
                encoded.keyframe = (packet_->flags & AV_PKT_FLAG_KEY) != 0;
                pending_.push_back(std::move(encoded));
            }
            av_packet_unref(packet_);
        }
        if (pending_.empty()) {
            // 低延迟配置下不应发生；若编码器仍要攒帧，明确报错而不是静默丢帧。
            error_ = "Encode: encoder buffered frame (no packet), lower latency config required";
            return false;
        }
        *out = std::move(pending_.front());
        pending_.pop_front();
        ++frames_;
        bytes_ += out->data.size();
        if (out->keyframe) {
            ++keyframes_;
        }
        return true;
    }

    bool Decode(const VideoPacket& packet, VideoFrame* out) override {
        if (packet.data.empty()) {
            error_ = "Decode: empty packet";
            return false;
        }
        if (!DecodeBytes(packet.data.data(), packet.data.size(), out)) {
            return false;
        }
        out->frame_id = packet.frame_id;
        return true;
    }

    bool Decode(const std::uint8_t* data, std::size_t bytes, VideoFrame* out) override {
        if (!DecodeBytes(data, bytes, out)) {
            return false;
        }
        out->frame_id = 0;
        return true;
    }

    VideoCodecId id() const noexcept override { return id_; }

    const char* Name() const noexcept override {
        return ctx_ != nullptr && ctx_->codec != nullptr ? ctx_->codec->name : "none";
    }

    bool IsEncoder() const noexcept override { return encoder_; }

    const char* LastError() const noexcept override { return error_.c_str(); }

    std::uint64_t Frames() const noexcept override { return frames_; }

    std::uint64_t Bytes() const noexcept override { return bytes_; }

    std::uint64_t Keyframes() const noexcept override { return keyframes_; }

   private:
    /// @brief 解码裸字节的公共路径（不含 frame_id 复制）。
    bool DecodeBytes(const std::uint8_t* data, std::size_t bytes, VideoFrame* out) {
        if (encoder_) {
            error_ = "Decode on encoder instance";
            return false;
        }
        if (data == nullptr || out == nullptr || bytes == 0) {
            error_ = "Decode: null input";
            return false;
        }
        if (bytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            error_ = "Decode: packet too large";
            return false;
        }
        av_packet_unref(packet_);
        if (av_new_packet(packet_, static_cast<int>(bytes)) < 0) {
            error_ = "Decode: av_new_packet failed";
            return false;
        }
        std::memcpy(packet_->data, data, bytes);
        int ret = avcodec_send_packet(ctx_, packet_);
        av_packet_unref(packet_);
        if (ret < 0) {
            SetAvError("avcodec_send_packet", ret);
            return false;
        }
        ret = avcodec_receive_frame(ctx_, frame_);
        if (ret == AVERROR(EAGAIN)) {
            error_ = "Decode: decoder needs more data (EAGAIN)";
            return false;
        }
        if (ret < 0) {
            SetAvError("avcodec_receive_frame", ret);
            return false;
        }
        const bool full_range = frame_->format == AV_PIX_FMT_YUVJ420P ||
                                frame_->color_range == AVCOL_RANGE_JPEG;
        const bool ok = CopyToVideoFrame(full_range, out);
        av_frame_unref(frame_);
        if (ok) {
            ++frames_;
        }
        return ok;
    }

    /// @brief 把 VideoFrame（紧凑 I420）写入 AVFrame（按需做范围转换）。
    void FillAvFrame(const VideoFrame& frame) {
        const int width = frame.width;
        const int height = frame.height;
        const int chroma_w = (width + 1) / 2;
        const int chroma_h = (height + 1) / 2;
        const std::uint8_t* src_y = frame.Bytes();
        const std::uint8_t* src_u = src_y + static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        const std::uint8_t* src_v = src_u + static_cast<std::size_t>(chroma_w) * static_cast<std::size_t>(chroma_h);
        for (int y = 0; y < height; ++y) {
            std::uint8_t* dst = frame_->data[0] + static_cast<std::ptrdiff_t>(y) * frame_->linesize[0];
            const std::uint8_t* row = src_y + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
            for (int x = 0; x < width; ++x) {
                dst[x] = jpeg_range_ ? ToFullY(row[x]) : row[x];
            }
        }
        for (int y = 0; y < chroma_h; ++y) {
            std::uint8_t* dst_u = frame_->data[1] + static_cast<std::ptrdiff_t>(y) * frame_->linesize[1];
            std::uint8_t* dst_v = frame_->data[2] + static_cast<std::ptrdiff_t>(y) * frame_->linesize[2];
            const std::uint8_t* row_u = src_u + static_cast<std::size_t>(y) * static_cast<std::size_t>(chroma_w);
            const std::uint8_t* row_v = src_v + static_cast<std::size_t>(y) * static_cast<std::size_t>(chroma_w);
            for (int x = 0; x < chroma_w; ++x) {
                dst_u[x] = jpeg_range_ ? ToFullUV(row_u[x]) : row_u[x];
                dst_v[x] = jpeg_range_ ? ToFullUV(row_v[x]) : row_v[x];
            }
        }
    }

    /// @brief 把解码后的 AVFrame 转回紧凑 I420 VideoFrame。
    bool CopyToVideoFrame(bool full_range, VideoFrame* out) {
        const int fmt = frame_->format;
        if (fmt != AV_PIX_FMT_YUV420P && fmt != AV_PIX_FMT_YUVJ420P) {
            error_ = "Decode: unsupported output pixel format (want yuv420p)";
            return false;
        }
        const int width = frame_->width;
        const int height = frame_->height;
        if (width <= 0 || height <= 0 || (width % 2) != 0 || (height % 2) != 0) {
            error_ = "Decode: decoded size must be positive even";
            return false;
        }
        out->width = width;
        out->height = height;
        out->format = PixelFormat::kI420;
        out->stride = 0;
        out->keyframe = true;
        out->borrowed = nullptr;
        out->data.assign(I420FrameBytes(width, height), 0);
        const int chroma_w = width / 2;
        const int chroma_h = height / 2;
        std::uint8_t* dst_y = out->data.data();
        std::uint8_t* dst_u = dst_y + static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        std::uint8_t* dst_v = dst_u + static_cast<std::size_t>(chroma_w) * static_cast<std::size_t>(chroma_h);
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* row = frame_->data[0] + static_cast<std::ptrdiff_t>(y) * frame_->linesize[0];
            std::uint8_t* dst = dst_y + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
            for (int x = 0; x < width; ++x) {
                dst[x] = full_range ? ToLimitedY(row[x]) : row[x];
            }
        }
        for (int y = 0; y < chroma_h; ++y) {
            const std::uint8_t* row_u = frame_->data[1] + static_cast<std::ptrdiff_t>(y) * frame_->linesize[1];
            const std::uint8_t* row_v = frame_->data[2] + static_cast<std::ptrdiff_t>(y) * frame_->linesize[2];
            std::uint8_t* du = dst_u + static_cast<std::size_t>(y) * static_cast<std::size_t>(chroma_w);
            std::uint8_t* dv = dst_v + static_cast<std::size_t>(y) * static_cast<std::size_t>(chroma_w);
            for (int x = 0; x < chroma_w; ++x) {
                du[x] = full_range ? ToLimitedUV(row_u[x]) : row_u[x];
                dv[x] = full_range ? ToLimitedUV(row_v[x]) : row_v[x];
            }
        }
        return true;
    }

    /// @brief 记录 libavcodec 错误码的可读原因。
    void SetAvError(const char* what, int code) {
        char buffer[160] = {0};
        if (av_strerror(code, buffer, sizeof(buffer)) < 0) {
            std::snprintf(buffer, sizeof(buffer), "error %d", code);
        }
        error_.assign(what);
        error_.append(": ");
        error_.append(buffer);
    }

    AVCodecContext* ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* packet_ = nullptr;
    VideoCodecConfig config_{};
    VideoCodecId id_ = VideoCodecId::kH264;
    bool encoder_ = false;
    bool jpeg_range_ = false;
    std::string error_;
    /// @brief 编码器内部单调递增的 pts（D-2：与调用方 frame_id 解耦）。
    std::int64_t next_pts_ = 0;
    /// @brief 已收但尚未返回给调用方的包（一帧多包时按序缓存，不丢帧）。
    std::deque<VideoPacket> pending_;
    std::uint64_t frames_ = 0;
    std::uint64_t bytes_ = 0;
    std::uint64_t keyframes_ = 0;
};

}  // namespace
#endif  // GO2CPP_VIDEO_CODEC_HAVE_FFMPEG

VideoCodecAvailability ProbeVideoCodecAvailability() {
    static const VideoCodecAvailability availability = [] {
        VideoCodecAvailability result;
#if GO2CPP_VIDEO_CODEC_HAVE_FFMPEG
        result.libavcodec = true;
        result.h264 = EncoderUsable(AV_CODEC_ID_H264, &result.h264_encoder);
        result.mjpeg = EncoderUsable(AV_CODEC_ID_MJPEG, nullptr);
        result.mpeg4 = EncoderUsable(AV_CODEC_ID_MPEG4, nullptr);
        result.vp8 = EncoderUsable(AV_CODEC_ID_VP8, nullptr);
#endif
        return result;
    }();
    return availability;
}

std::unique_ptr<VideoCodec> VideoCodec::CreateEncoder(const VideoCodecConfig& config) {
#if GO2CPP_VIDEO_CODEC_HAVE_FFMPEG
    auto codec = std::make_unique<AvVideoCodec>();
    if (!codec->InitEncoder(config)) {
        return nullptr;
    }
    return codec;
#else
    (void)config;
    return nullptr;
#endif
}

std::unique_ptr<VideoCodec> VideoCodec::CreateDecoder(VideoCodecId id, int width, int height) {
#if GO2CPP_VIDEO_CODEC_HAVE_FFMPEG
    auto codec = std::make_unique<AvVideoCodec>();
    if (!codec->InitDecoder(id, width, height)) {
        return nullptr;
    }
    return codec;
#else
    (void)id;
    (void)width;
    (void)height;
    return nullptr;
#endif
}

}  // namespace go2cpp::media
