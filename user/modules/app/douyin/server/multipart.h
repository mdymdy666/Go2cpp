// Go2Cpp 抖音 —— multipart/form-data 解析与**边扫描边落盘**（S6.2）。
//
// 重要边界（如实说明）：bento::HttpServer 的 Request::body 是「已完整读取的
// 有限缓冲」（框架能力上限 16 MiB），因此**传输层**无法做到 500 MB 流式接收。
// 本模块保证的是**解析层不复制整文件**：文件 part 按 boundary 分段直接
// std::ofstream::write 写盘，内存里只保留原始 body 一份；文本字段限制 64 KiB。
// 真正的流式接收需要框架提供 body stream 回调，属后续轮次（README 已标注）。
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace douyin {

struct MultipartFile {
    std::string field;
    std::string filename;
    std::string content_type;
    std::string saved_path;  ///< 相对 upload_dir 的文件路径（如 videos/ab12.mp4）
    std::size_t size = 0;
};

struct MultipartForm {
    std::map<std::string, std::string> fields;
    std::map<std::string, MultipartFile> files;
};

struct MultipartOptions {
    std::string upload_dir;              ///< 落盘根目录（不存在则创建）
    std::size_t max_file_bytes = 32ull * 1024 * 1024;
    std::size_t max_field_bytes = 64ull * 1024;
};

/// @brief 解析 multipart；成功返回 true。
/// @param body 请求体（由框架完整提供）
/// @param content_type `multipart/form-data; boundary=...`
/// @param options 落盘目录与大小上限
/// @param form 输出：字段 + 已落盘文件
/// @param error 失败原因（含非法 boundary/超限/魔数不符）
bool ParseMultipart(const std::string& body, std::string_view content_type,
                    const MultipartOptions& options, MultipartForm* form,
                    std::string* error);

/// @brief 从 Content-Type 提取 boundary；失败返回空串。
std::string ExtractBoundary(std::string_view content_type);

/// @brief 校验文件头是否为 ISO BMFF（mp4/mov 的 `ftyp`）；不做深度解码。
bool LooksLikeMp4(std::string_view head);

}  // namespace douyin
