// Go2Cpp 抖音 —— 增量 multipart/form-data 流式解析器（S6.2 / 500MB 上传）。
//
// 为什么需要它：
//   bento::HttpServer 的 RequestHandler 只提供「已完整读入内存的 body」
//   （http::Request::body 是 std::string，Parser 受 max_body_bytes 限制），
//   因此传输层做不到 500MB 单请求。本模块把「解析」做成可以反复 Feed()
//   的增量状态机：每收到一块就立刻把文件字节写进临时文件，内存中只保留
//   ≤ boundary 长度 + 分片头的滚动尾巴（实测常驻 < 1 MiB）。
//
// 接入方式：
//   1. 现在：分片上传（每片 ≤ 8 MiB，落在 bento 32 MiB 限制内）由本解析器
//      处理，或在 complete 阶段用 64 KiB 缓冲拼接分片；
//   2. 将来：若 bento 增加 body chunk 回调，直接把每个 chunk 交给 Feed()
//      即可，无需改动本模块与调用方。
//
// 不变量：
//   - 文件 part 的字节只写盘，不在内存累积；
//   - 文本字段上限 max_field_bytes（默认 64 KiB）；
//   - 单个文件超过 max_file_bytes 立即失败并删除半成品；
//   - Finish() 前必须有完整结束 boundary（`\r\n--boundary--`），否则按截断报错。
#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <string_view>

namespace douyin {

class MultipartStreamParser final {
public:
    struct Options {
        std::string upload_dir;                 ///< 落盘根目录（自动创建 videos/ 子目录）
        std::string file_subdir = "videos";     ///< 相对 upload_dir 的子目录
        std::size_t max_file_bytes = 512ull * 1024 * 1024;  ///< 单文件上限 512 MiB
        std::size_t max_field_bytes = 64ull * 1024;
        std::size_t max_header_bytes = 8ull * 1024;
        std::size_t max_files = 4;
    };

    struct File {
        std::string field;
        std::string filename;
        std::string content_type;
        std::string absolute_path;  ///< 临时落盘路径（成功后可直接 rename/复用）
        std::string relative_path;  ///< 相对 upload_dir，如 videos/ab12.mp4
        std::size_t size = 0;
    };

    struct Output {
        std::map<std::string, std::string> fields;
        std::map<std::string, File> files;
        std::size_t total_bytes = 0;
        std::size_t chunks = 0;  ///< Feed() 调用次数（压测/调试用）
    };

    MultipartStreamParser() = default;
    ~MultipartStreamParser();

    MultipartStreamParser(const MultipartStreamParser&) = delete;
    MultipartStreamParser& operator=(const MultipartStreamParser&) = delete;

    /// @brief 解析 Content-Type 并准备落盘目录；失败返回 false（error 写原因）。
    bool Begin(std::string_view content_type, Options options, std::string* error);

    /// @brief 喂入一块字节；可反复调用。失败后状态为 Failed，需 Abort()。
    bool Feed(std::string_view chunk, std::string* error);

    /// @brief 结束并返回字段/文件；截断或未 Begin() 返回 false。
    bool Finish(Output* output, std::string* error);

    /// @brief 关闭并删除已写出的半成品（幂等）。
    void Abort();

    /// @brief 当前还在内存中的滚动字节数（应为 ≤ 2*boundary+头长度）。
    std::size_t buffered_bytes() const noexcept { return m_buffer.size(); }

    /// @brief 已消费的输入字节数（含 boundary 包装）。
    std::size_t consumed_bytes() const noexcept { return m_consumed; }

private:
    enum class State { Preamble, BoundaryTail, Headers, Body, Done, Failed };

    bool Process(std::string* error);
    bool HandleBoundaryTail(std::string* error);
    bool ParsePartHeaders(std::string* error);
    bool OpenFilePart(std::string* error);
    bool WriteBodyBytes(std::string_view bytes, std::string* error);
    bool CloseFilePart(std::string* error);
    bool Fail(const std::string& message, std::string* error);
    std::string NewFilePath(const std::string& filename);

    Options m_options;
    std::string m_boundary;
    std::string m_buffer;
    std::string m_delimiter;  ///< "\r\n--boundary"
    State m_state = State::Preamble;
    Output m_output;
    std::map<std::string, std::string> m_headers;
    std::string m_field_name;
    std::string m_filename;
    std::string m_content_type;
    std::string m_field_buffer;
    std::ofstream m_file;
    File m_current_file;
    std::size_t m_part_bytes = 0;
    std::size_t m_consumed = 0;
    bool m_begun = false;
    bool m_aborted = false;
};

}  // namespace douyin
