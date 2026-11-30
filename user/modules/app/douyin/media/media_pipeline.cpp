#include "media/media_pipeline.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <utility>

namespace douyin {

namespace {

/// @brief 把 argv 逐项转义成 shell 单引号形式（仅用于 popen 的 ffprobe 读取）。
std::string ShellQuote(const std::string& value) {
    std::string out = "'";
    for (const char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out += ch;
        }
    }
    out += '\'';
    return out;
}

}  // namespace

MediaPipeline::MediaPipeline(std::string ffmpeg, std::string ffprobe, std::string font)
    : m_ffmpeg(std::move(ffmpeg)), m_ffprobe(std::move(ffprobe)), m_font(std::move(font)) {}

bool MediaPipeline::Run(const std::vector<std::string>& argv, std::string* error) {
    std::string command;
    for (const auto& part : argv) {
        if (!command.empty()) {
            command += ' ';
        }
        command += ShellQuote(part);
    }
    command += " 2>&1";
    FILE* pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
        if (error != nullptr) {
            *error = "popen 失败";
        }
        return false;
    }
    std::string output;
    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        output += buffer.data();
    }
    const int status = pclose(pipe);
    if (status != 0) {
        if (error != nullptr) {
            *error = "命令失败(status=" + std::to_string(status) + "): " +
                     output.substr(0, 400);
        }
        return false;
    }
    return true;
}

bool MediaPipeline::CommandExists(const std::string& program) {
    const std::string command =
        "command -v " + ShellQuote(program) + " >/dev/null 2>&1";
    return std::system(command.c_str()) == 0;
}

bool MediaPipeline::GenerateSynthetic(const SyntheticClip& clip,
                                      const std::string& video_path,
                                      const std::string& cover_path,
                                      std::string* error) const {
    const std::string duration = std::to_string(clip.duration_seconds);
    const std::string size =
        std::to_string(clip.width) + "x" + std::to_string(clip.height);
    const std::string watermark = "Go2Cpp Douyin #" + std::to_string(clip.index);
    const std::string drawtext =
        "drawtext=fontfile=" + m_font + ":text='" + watermark +
        "':fontcolor=white:fontsize=24:box=1:boxcolor=black@0.45:boxborderw=8:x=24:y=24";
    const std::vector<std::string> argv = {
        m_ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
        "-f", "lavfi", "-i",
        "testsrc2=size=" + size + ":rate=24:duration=" + duration,
        "-f", "lavfi", "-i",
        "sine=frequency=" + std::to_string(clip.frequency_hz) +
            ":sample_rate=44100:duration=" + duration,
        "-vf", drawtext,
        "-c:v", "libx264", "-preset", "veryfast", "-crf", "30", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-b:a", "96k", "-ac", "2",
        "-shortest", "-movflags", "+faststart", video_path,
    };
    if (!Run(argv, error)) {
        return false;
    }
    return ExtractCover(video_path, cover_path, 1.0, error);
}

bool MediaPipeline::ExtractCover(const std::string& video_path,
                                 const std::string& cover_path, double ss_seconds,
                                 std::string* error) const {
    const std::vector<std::string> argv = {
        m_ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
        "-ss", std::to_string(ss_seconds), "-i", video_path,
        "-frames:v", "1", "-q:v", "4", cover_path,
    };
    return Run(argv, error);
}

bool MediaPipeline::Transcode(const std::string& input_path,
                              const std::string& output_path,
                              const std::string& cover_path, std::string* error) const {
    if (!CommandExists(m_ffmpeg)) {
        if (error != nullptr) {
            *error = "ffmpeg 不可用";
        }
        return false;
    }
    const std::vector<std::string> argv = {
        m_ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
        "-i", input_path,
        "-vf",
        "scale=640:360:force_original_aspect_ratio=decrease,"
        "pad=640:360:(ow-iw)/2:(oh-ih)/2,setsar=1",
        "-c:v", "libx264", "-preset", "veryfast", "-crf", "28", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-b:a", "96k", "-ac", "2",
        "-movflags", "+faststart", output_path,
    };
    if (!Run(argv, error)) {
        return false;
    }
    return ExtractCover(output_path, cover_path, 0.5, error);
}

bool MediaPipeline::Probe(const std::string& video_path, MediaProbe* probe,
                          std::string* error) const {
    if (probe == nullptr) {
        if (error != nullptr) {
            *error = "probe 为空";
        }
        return false;
    }
    const std::string command =
        ShellQuote(m_ffprobe) + " -v error -show_entries "
        "stream=codec_type,codec_name,width,height -show_entries format=duration "
        "-of default=noprint_wrappers=1 " + ShellQuote(video_path) + " 2>&1";
    FILE* pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
        if (error != nullptr) {
            *error = "ffprobe popen 失败";
        }
        return false;
    }
    std::string output;
    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        output += buffer.data();
    }
    const int status = pclose(pipe);
    if (status != 0) {
        if (error != nullptr) {
            *error = "ffprobe 失败: " + output.substr(0, 300);
        }
        return false;
    }
    std::istringstream lines(output);
    std::string line;
    std::string stream_type;
    while (std::getline(lines, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "codec_type") {
            stream_type = value;
        } else if (key == "codec_name" && stream_type == "audio") {
            probe->audio_codec = value;
            probe->has_audio = true;
        } else if (key == "duration") {
            probe->duration_seconds = std::strtod(value.c_str(), nullptr);
        } else if (key == "width" && stream_type == "video") {
            probe->width = std::atoi(value.c_str());
        } else if (key == "height" && stream_type == "video") {
            probe->height = std::atoi(value.c_str());
        }
    }
    return true;
}

}  // namespace douyin
