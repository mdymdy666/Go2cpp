// Go2Cpp 抖音 —— 增量 multipart 解析器实现（见头文件的不变量说明）。
#include "server/stream_multipart.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <utility>

#include "server/multipart.h"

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

std::string TrimAscii(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
        return {};
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(begin, end - begin + 1));
}

/// @brief 从 `name="x"; filename="y"` 里取引号内的值。
std::string QuotedValue(std::string_view line, std::string_view key) {
    const auto pos = line.find(key);
    if (pos == std::string_view::npos) {
        return {};
    }
    std::size_t begin = pos + key.size();
    if (begin >= line.size() || line[begin] != '"') {
        return {};
    }
    ++begin;
    const auto end = line.find('"', begin);
    if (end == std::string_view::npos) {
        return {};
    }
    return std::string(line.substr(begin, end - begin));
}

std::string SafeFileExtension(const std::string& filename) {
    const auto dot = filename.find_last_of('.');
    if (dot == std::string::npos) {
        return ".bin";
    }
    const std::string ext = LowerAscii(std::string_view(filename).substr(dot));
    if (ext == ".mp4" || ext == ".mov" || ext == ".m4v" || ext == ".jpg" ||
        ext == ".jpeg" || ext == ".png" || ext == ".webm" || ext == ".mkv") {
        return ext;
    }
    return ".bin";
}

std::string RandomToken() {
    static std::atomic<std::uint64_t> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::uint64_t value =
        static_cast<std::uint64_t>(now) ^ (counter.fetch_add(1) << 32);
    static const char* hex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = hex[(value >> ((15 - i) * 4)) & 0xF];
    }
    return out;
}

constexpr std::size_t kPreambleTail = 128;

}  // namespace

MultipartStreamParser::~MultipartStreamParser() {
    if (m_begun) {
        Abort();
    }
}

bool MultipartStreamParser::Fail(const std::string& message, std::string* error) {
    if (error != nullptr) {
        *error = message;
    }
    m_state = State::Failed;
    if (m_file.is_open()) {
        m_file.close();
    }
    return false;
}

bool MultipartStreamParser::Begin(std::string_view content_type, Options options,
                                   std::string* error) {
    if (m_begun) {
        if (error != nullptr) {
            *error = "parser 已经 Begin()";
        }
        return false;
    }
    m_boundary = ExtractBoundary(content_type);
    if (m_boundary.empty()) {
        if (error != nullptr) {
            *error = "缺少 multipart boundary";
        }
        return false;
    }
    if (m_boundary.size() > 200) {
        if (error != nullptr) {
            *error = "boundary 过长";
        }
        return false;
    }
    if (options.upload_dir.empty()) {
        if (error != nullptr) {
            *error = "upload_dir 为空";
        }
        return false;
    }
    m_options = std::move(options);
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(m_options.upload_dir) / m_options.file_subdir, ec);
    if (ec) {
        if (error != nullptr) {
            *error = "创建落盘目录失败: " + ec.message();
        }
        return false;
    }
    m_delimiter = "\r\n--" + m_boundary;
    m_state = State::Preamble;
    m_begun = true;
    m_aborted = false;
    m_buffer.clear();
    m_output = Output{};
    return true;
}

bool MultipartStreamParser::Feed(std::string_view chunk, std::string* error) {
    if (!m_begun || m_state == State::Failed) {
        if (error != nullptr) {
            *error = "parser 未就绪或已失败";
        }
        return false;
    }
    if (m_state == State::Done) {
        return true;
    }
    ++m_output.chunks;
    m_consumed += chunk.size();
    m_buffer.append(chunk.data(), chunk.size());
    return Process(error);
}

bool MultipartStreamParser::Process(std::string* error) {
    for (;;) {
        switch (m_state) {
            case State::Preamble: {
                const std::string marker = "--" + m_boundary;
                const auto pos = m_buffer.find(marker);
                if (pos == std::string::npos) {
                    // 丢弃前导字节，只留可能跨块的 marker 尾巴。
                    if (m_buffer.size() > marker.size() + kPreambleTail) {
                        m_buffer.erase(0, m_buffer.size() - (marker.size() + kPreambleTail));
                    }
                    return true;
                }
                m_buffer.erase(0, pos + marker.size());
                m_state = State::BoundaryTail;
                break;
            }
            case State::BoundaryTail:
                if (m_buffer.size() < 2) {
                    return true;
                }
                if (!HandleBoundaryTail(error)) {
                    return false;
                }
                break;
            case State::Headers:
                if (!ParsePartHeaders(error)) {
                    return false;
                }
                if (m_state == State::Headers) {
                    return true;  // 分段头还没收全
                }
                break;
            case State::Body: {
                const auto pos = m_buffer.find(m_delimiter);
                if (pos == std::string::npos) {
                    const std::size_t keep = m_delimiter.size();
                    if (m_buffer.size() > keep) {
                        const std::size_t write_bytes = m_buffer.size() - keep;
                        if (!WriteBodyBytes(
                                std::string_view(m_buffer.data(), write_bytes), error)) {
                            return false;
                        }
                        m_buffer.erase(0, write_bytes);
                    }
                    return true;
                }
                if (!WriteBodyBytes(std::string_view(m_buffer.data(), pos), error)) {
                    return false;
                }
                m_buffer.erase(0, pos + m_delimiter.size());
                if (!CloseFilePart(error)) {
                    return false;
                }
                m_state = State::BoundaryTail;
                break;
            }
            case State::Done:
                return true;
            case State::Failed:
                return false;
        }
    }
}

bool MultipartStreamParser::HandleBoundaryTail(std::string* error) {
    if (m_buffer[0] == '-' && m_buffer[1] == '-') {
        m_buffer.erase(0, 2);
        m_state = State::Done;
        return true;
    }
    if (m_buffer[0] == '\r' && m_buffer[1] == '\n') {
        m_buffer.erase(0, 2);
        m_state = State::Headers;
        return true;
    }
    return Fail("boundary 后缺少 CRLF 或 --", error);
}

bool MultipartStreamParser::ParsePartHeaders(std::string* error) {
    const auto header_end = m_buffer.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        if (m_buffer.size() > m_options.max_header_bytes) {
            return Fail("分段头超过上限", error);
        }
        return true;
    }
    const std::string block = m_buffer.substr(0, header_end);
    m_buffer.erase(0, header_end + 4);

    m_headers.clear();
    std::size_t begin = 0;
    while (begin <= block.size()) {
        const auto eol = block.find("\r\n", begin);
        const std::size_t stop = eol == std::string::npos ? block.size() : eol;
        const std::string_view line(block.data() + begin, stop - begin);
        const auto colon = line.find(':');
        if (colon != std::string_view::npos) {
            m_headers[LowerAscii(TrimAscii(line.substr(0, colon)))] =
                TrimAscii(line.substr(colon + 1));
        }
        if (eol == std::string::npos) {
            break;
        }
        begin = eol + 2;
    }

    const auto disposition = m_headers.find("content-disposition");
    if (disposition == m_headers.end()) {
        return Fail("分段缺少 Content-Disposition", error);
    }
    m_field_name = QuotedValue(disposition->second, "name=");
    m_filename = QuotedValue(disposition->second, "filename=");
    if (m_field_name.empty()) {
        return Fail("分段缺少 name", error);
    }
    const auto type = m_headers.find("content-type");
    m_content_type = type == m_headers.end() ? std::string() : type->second;
    m_part_bytes = 0;
    if (m_filename.empty()) {
        m_field_buffer.clear();
        m_state = State::Body;
        return true;
    }
    if (!OpenFilePart(error)) {
        return false;
    }
    m_state = State::Body;
    return true;
}

bool MultipartStreamParser::OpenFilePart(std::string* error) {
    if (m_output.files.size() >= m_options.max_files) {
        return Fail("文件分段数量超过上限", error);
    }
    const std::string path = NewFilePath(m_filename);
    m_file.open(path, std::ios::binary | std::ios::trunc);
    if (!m_file.is_open()) {
        return Fail("无法写临时文件: " + path, error);
    }
    m_current_file = File{};
    m_current_file.field = m_field_name;
    m_current_file.filename = m_filename;
    m_current_file.content_type = m_content_type;
    m_current_file.absolute_path = path;
    m_current_file.relative_path =
        (std::filesystem::path(m_options.file_subdir) /
         std::filesystem::path(path).filename())
            .string();
    m_current_file.size = 0;
    return true;
}

bool MultipartStreamParser::WriteBodyBytes(std::string_view bytes, std::string* error) {
    if (bytes.empty()) {
        return true;
    }
    m_part_bytes += bytes.size();
    if (m_file.is_open()) {
        if (m_part_bytes > m_options.max_file_bytes) {
            return Fail("文件超过 max_file_bytes 上限", error);
        }
        m_file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!m_file) {
            return Fail("写临时文件失败（磁盘满或权限不足）", error);
        }
        return true;
    }
    if (m_field_buffer.size() + bytes.size() > m_options.max_field_bytes) {
        return Fail("文本字段超过 max_field_bytes 上限", error);
    }
    m_field_buffer.append(bytes.data(), bytes.size());
    return true;
}

bool MultipartStreamParser::CloseFilePart(std::string* error) {
    if (m_file.is_open()) {
        m_file.close();
        if (!m_file) {
            return Fail("关闭临时文件失败", error);
        }
        if (m_part_bytes == 0) {
            std::error_code ec;
            std::filesystem::remove(m_current_file.absolute_path, ec);
            return Fail("文件分段为空", error);
        }
        m_current_file.size = m_part_bytes;
        m_output.total_bytes += m_part_bytes;
        m_output.files[m_current_file.field] = m_current_file;
        return true;
    }
    // 文本字段：以 boundary 结束，写入结果（同名字段后者覆盖，与既有解析器一致）。
    m_output.fields[m_field_name] = m_field_buffer;
    m_field_buffer.clear();
    return true;
}

bool MultipartStreamParser::Finish(Output* output, std::string* error) {
    if (!m_begun || m_state == State::Failed) {
        if (error != nullptr) {
            *error = "parser 未就绪或已失败";
        }
        return false;
    }
    if (m_state != State::Done) {
        return Fail("multipart 请求体被截断（缺少结束 boundary）", error);
    }
    if (output != nullptr) {
        *output = m_output;
    }
    m_begun = false;
    m_buffer.clear();
    return true;
}

void MultipartStreamParser::Abort() {
    if (m_aborted) {
        return;
    }
    m_aborted = true;
    if (m_file.is_open()) {
        m_file.close();
    }
    std::error_code ec;
    if (!m_current_file.absolute_path.empty()) {
        std::filesystem::remove(m_current_file.absolute_path, ec);
    }
    for (const auto& entry : m_output.files) {
        std::filesystem::remove(entry.second.absolute_path, ec);
    }
    m_output.files.clear();
    m_state = State::Failed;
    m_begun = false;
    m_buffer.clear();
}

std::string MultipartStreamParser::NewFilePath(const std::string& filename) {
    const std::string ext = SafeFileExtension(filename);
    return (std::filesystem::path(m_options.upload_dir) / m_options.file_subdir /
            (RandomToken() + ext))
        .string();
}

}  // namespace douyin
