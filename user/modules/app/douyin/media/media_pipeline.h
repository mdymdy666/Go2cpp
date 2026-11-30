// Go2Cpp 抖音骨架 —— 媒体流水线（ffmpeg 封装）。
//
// 本轮只提供「合成测试片 / 抽封面 / 探测音轨 / 上传转码」四个能力，供上传与
// 转码接入时复用；种子数据由 scripts/seed_data.py 直接调用 ffmpeg（同一套 lavfi
// 参数，见 README「媒体真实性」）。所有命令都通过 argv 形式执行，不拼接 shell。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace douyin {

struct SyntheticClip {
    int index = 1;
    int duration_seconds = 10;
    int width = 640;
    int height = 360;
    int frequency_hz = 440;
};

struct MediaProbe {
    bool has_audio = false;
    std::string audio_codec;
    double duration_seconds = 0.0;
    int width = 0;
    int height = 0;
};

class MediaPipeline final {
public:
    MediaPipeline(std::string ffmpeg = "ffmpeg", std::string ffprobe = "ffprobe",
                  std::string font =
                      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf");

    /// @brief 生成 testsrc2 + 正弦波 AAC 的 mp4，并抽第 1 秒封面。
    bool GenerateSynthetic(const SyntheticClip& clip, const std::string& video_path,
                           const std::string& cover_path, std::string* error) const;

    /// @brief 抽帧封面；ss_seconds 为抽帧时间点。
    bool ExtractCover(const std::string& video_path, const std::string& cover_path,
                      double ss_seconds, std::string* error) const;

    /// @brief ffprobe 音轨/时长/分辨率。
    bool Probe(const std::string& video_path, MediaProbe* probe, std::string* error) const;

    /// @brief 上传转码：缩放 640x360、h264+aac、faststart，并抽 0.5s 封面。
    /// @return 成功 true；ffmpeg 不可用/失败返回 false，由调用方标记 pending。
    bool Transcode(const std::string& input_path, const std::string& output_path,
                   const std::string& cover_path, std::string* error) const;

private:
    /// @brief 执行 argv；返回码非 0 时把 stderr 尾部写入 error。
    static bool Run(const std::vector<std::string>& argv, std::string* error);
    static bool CommandExists(const std::string& program);

    std::string m_ffmpeg;
    std::string m_ffprobe;
    std::string m_font;
};

}  // namespace douyin
