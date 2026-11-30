// Go2Cpp 抖音骨架 —— 路由层 DTO。
//
// 为什么不直接用 go2cpp::http::Request/Response 的成员函数：
// 本轮是「独立构建」的骨架，链接 src/network/http.cpp 会连锁拖入
// socket → FdManager → IOManager → ParkingCondition 整套运行时；而骨架
// 只需要消息字段。这里定义 20 行 DTO，下一轮接入 bento::HttpServer 时用
// 一个适配函数把 http::Request 拷进来即可（字段一一对应，见 README）。
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace douyin {
namespace http {

enum class Method { Delete, Get, Head, Post, Put, Connect, Options, Trace, Patch, Unknown };

inline const char* MethodName(Method method) {
    switch (method) {
        case Method::Delete: return "DELETE";
        case Method::Get: return "GET";
        case Method::Head: return "HEAD";
        case Method::Post: return "POST";
        case Method::Put: return "PUT";
        case Method::Connect: return "CONNECT";
        case Method::Options: return "OPTIONS";
        case Method::Trace: return "TRACE";
        case Method::Patch: return "PATCH";
        default: return "UNKNOWN";
    }
}

inline Method ParseMethod(std::string_view text) {
    if (text == "GET") return Method::Get;
    if (text == "POST") return Method::Post;
    if (text == "PUT") return Method::Put;
    if (text == "DELETE") return Method::Delete;
    if (text == "HEAD") return Method::Head;
    if (text == "OPTIONS") return Method::Options;
    if (text == "PATCH") return Method::Patch;
    return Method::Unknown;
}

enum class Status : int {
    Ok = 200,
    Created = 201,
    Accepted = 202,
    BadRequest = 400,
    Unauthorized = 401,
    Forbidden = 403,
    NotFound = 404,
    InternalError = 500,
    Conflict = 409,
    PayloadTooLarge = 413,
    UnprocessableEntity = 422,
    Locked = 423,
    TooManyRequests = 429,
    ServiceUnavailable = 503,
};

struct Request {
    Method method = Method::Get;
    std::string target = "/";
    std::string body;
    std::map<std::string, std::string> headers;

    std::string_view path_view() const noexcept {
        const auto pos = target.find('?');
        return pos == std::string::npos ? std::string_view(target)
                                        : std::string_view(target.data(), pos);
    }
    std::string path() const { return std::string(path_view()); }
    std::string_view query_view() const noexcept {
        const auto pos = target.find('?');
        return pos == std::string::npos ? std::string_view{}
                                        : std::string_view(target).substr(pos + 1);
    }
    /// @brief 读取查询参数首值（`+` 当空格，支持 %XX 解码）；未命中返回空串。
    std::string query_value(std::string_view key) const;
};

struct Response {
    Status status = Status::Ok;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
    std::map<std::string, std::string> headers;
};

/// @brief 简单 URL 解码（%XX 与 '+'）；非法 % 序列原样保留。
std::string UrlDecode(std::string_view text);

}  // namespace http
}  // namespace douyin
