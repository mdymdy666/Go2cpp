#include <algorithm>
#include "server/multipart.h"

#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "server/security.h"

namespace douyin {

namespace {

std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string TrimAscii(std::string text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

/// @brief 解析 `form-data; name="x"; filename="y"` 形式的分段头。
void ParseDisposition(std::string_view value, std::string* name, std::string* filename) {
    constexpr std::string_view kName = "name=";
    constexpr std::string_view kFilename = "filename=";
    auto extract = [value](std::string_view key) -> std::string {
        const auto pos = value.find(key);
        if (pos == std::string_view::npos) {
            return {};
        }
        std::size_t begin = pos + key.size();
        if (begin >= value.size() || value[begin] != '"') {
            return {};
        }
        ++begin;
        const auto end = value.find('"', begin);
        if (end == std::string_view::npos) {
            return {};
        }
        return std::string(value.substr(begin, end - begin));
    };
    *name = extract(kName);
    *filename = extract(kFilename);
    // `filename*=` 的 RFC 5987 形式不在演示范围；空文件名按文本字段处理。
}

std::string SafeExtension(const std::string& filename) {
    const auto dot = filename.find_last_of('.');
    if (dot == std::string::npos) {
        return ".mp4";
    }
    std::string ext = LowerAscii(filename.substr(dot));
    if (ext == ".mov" || ext == ".m4v" || ext == ".jpg" || ext == ".jpeg" ||
        ext == ".png") {
        return ext;
    }
    return ".mp4";
}

std::string SafeImageExtension(const std::string& filename) {
    const auto dot = filename.find_last_of('.');
    if (dot != std::string::npos) {
        const std::string ext = LowerAscii(filename.substr(dot));
        if (ext == ".jpg" || ext == ".jpeg" || ext == ".png") {
            return ext;
        }
    }
    return ".jpg";
}

bool LooksLikeImage(std::string_view head) {
    if (head.size() >= 3 && static_cast<unsigned char>(head[0]) == 0xFF &&
        static_cast<unsigned char>(head[1]) == 0xD8 &&
        static_cast<unsigned char>(head[2]) == 0xFF) {
        return true;
    }
    return head.size() >= 8 &&
           head.substr(0, 8) == std::string_view("\x89PNG\r\n\x1a\n", 8);
}

}  // namespace

std::string ExtractBoundary(std::string_view content_type) {
    const std::string lowered = LowerAscii(content_type);
    constexpr std::string_view kKey = "boundary=";
    const auto pos = lowered.find(kKey);
    if (pos == std::string::npos) {
        return {};
    }
    std::size_t begin = pos + kKey.size();
    std::string boundary;
    if (begin < content_type.size() && content_type[begin] == '"') {
        ++begin;
        const auto end = content_type.find('"', begin);
        if (end == std::string_view::npos) {
            return {};
        }
        boundary = std::string(content_type.substr(begin, end - begin));
    } else {
        const auto end = content_type.find_first_of("; \t\r\n", begin);
        boundary = std::string(content_type.substr(
            begin, end == std::string_view::npos ? std::string_view::npos : end - begin));
    }
    if (boundary.empty() || boundary.size() > 200) {
        return {};
    }
    return boundary;
}

bool LooksLikeMp4(std::string_view head) {
    // ISO BMFF: [size:4][ftyp][brand...]；有些文件前面有 free/skip，放宽到前 64 字节。
    const std::size_t limit = head.size() < 64 ? head.size() : 64;
    for (std::size_t i = 0; i + 4 <= limit; ++i) {
        if (head.substr(i, 4) == "ftyp") {
            return true;
        }
    }
    return false;
}

bool ParseMultipart(const std::string& body, std::string_view content_type,
                    const MultipartOptions& options, MultipartForm* form,
                    std::string* error) {
    auto fail = [error](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (form == nullptr) {
        return fail("form 为空");
    }
    if (options.upload_dir.empty()) {
        return fail("upload_dir 为空");
    }
    const std::string boundary = ExtractBoundary(content_type);
    if (boundary.empty()) {
        return fail("缺少 multipart boundary");
    }
    if (body.empty()) {
        return fail("请求体为空");
    }
    const std::string delimiter = "--" + boundary;
    const std::string part_delimiter = "\r\n" + delimiter;
    std::size_t cursor = body.find(delimiter);
    if (cursor == std::string::npos) {
        return fail("未找到 multipart 起始 boundary");
    }
    if (body.compare(cursor + delimiter.size(), 2, "--") == 0) {
        return fail("multipart 无有效分段");
    }
    cursor += delimiter.size();
    if (body.compare(cursor, 2, "\r\n") == 0) {
        cursor += 2;
    }

    std::error_code fs_error;
    std::filesystem::create_directories(options.upload_dir, fs_error);
    if (fs_error) {
        return fail("创建上传目录失败: " + fs_error.message());
    }

    while (cursor < body.size()) {
        const std::size_t header_end = body.find("\r\n\r\n", cursor);
        if (header_end == std::string::npos) {
            return fail("分段头未结束");
        }
        const std::string_view header_block(body.data() + cursor, header_end - cursor);
        std::string name;
        std::string filename;
        std::string part_type;
        std::size_t line_begin = 0;
        while (line_begin <= header_block.size()) {
            const auto line_end = header_block.find("\r\n", line_begin);
            const auto stop = line_end == std::string_view::npos ? header_block.size()
                                                                 : line_end;
            const std::string_view line = header_block.substr(line_begin, stop - line_begin);
            const auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string key = LowerAscii(TrimAscii(std::string(line.substr(0, colon))));
                const std::string value = TrimAscii(std::string(line.substr(colon + 1)));
                if (key == "content-disposition") {
                    ParseDisposition(value, &name, &filename);
                } else if (key == "content-type") {
                    part_type = value;
                }
            }
            if (line_end == std::string_view::npos) {
                break;
            }
            line_begin = line_end + 2;
        }
        if (name.empty()) {
            return fail("分段缺少 name");
        }
        const std::size_t data_begin = header_end + 4;
        const std::size_t next = body.find(part_delimiter, data_begin);
        if (next == std::string::npos) {
            return fail("分段数据未找到结束 boundary");
        }
        const std::size_t data_size = next - data_begin;
        const char* data = body.data() + data_begin;

        if (filename.empty()) {
            if (data_size > options.max_field_bytes) {
                return fail("文本字段超限: " + name);
            }
            form->fields[name] = std::string(data, data_size);
        } else {
            if (data_size > options.max_file_bytes) {
                return fail("文件超过上限: " + name);
            }
            const bool is_video_field = (name == "video" || name == "file");
            const std::string_view magic_head(data,
                std::min<std::size_t>(16, data_size));
            const bool magic_ok = (data_size >= 12) &&
                (is_video_field ? LooksLikeMp4(magic_head) : LooksLikeImage(magic_head));
            if (!magic_ok) {
                return fail(is_video_field
                                ? "文件魔数不是 mp4/mov（拒绝伪装扩展名）"
                                : "封面魔数不是 jpg/png（拒绝伪装扩展名）");
            }
            MultipartFile file;
            file.field = name;
            file.filename = filename;
            file.content_type = part_type.empty() ? "application/octet-stream" : part_type;
            file.size = data_size;
            const std::string relative =
                (is_video_field ? "videos/" : "covers/") + RandomHex(8) +
                (is_video_field ? SafeExtension(filename)
                                : SafeImageExtension(filename));
            const std::filesystem::path target =
                std::filesystem::path(options.upload_dir) / relative;
            std::filesystem::create_directories(target.parent_path(), fs_error);
            if (fs_error) {
                return fail("创建文件目录失败: " + fs_error.message());
            }
            std::ofstream output(target, std::ios::binary | std::ios::trunc);
            if (!output) {
                return fail("打开上传文件失败: " + target.string());
            }
            // 关键：直接写 body 视图，不构造第二份整文件副本（S6.2 解析层流式）。
            constexpr std::size_t kChunk = 256 * 1024;
            std::size_t written = 0;
            while (written < data_size) {
                const std::size_t step = std::min(kChunk, data_size - written);
                output.write(data + written, static_cast<std::streamsize>(step));
                if (!output) {
                    return fail("写入上传文件失败: " + target.string());
                }
                written += step;
            }
            output.close();
            file.saved_path = relative;
            form->files[name] = std::move(file);
        }

        cursor = next + part_delimiter.size();
        if (body.compare(cursor, 2, "--") == 0) {
            return true;
        }
        if (body.compare(cursor, 2, "\r\n") == 0) {
            cursor += 2;
        }
    }
    return true;
}

}  // namespace douyin
