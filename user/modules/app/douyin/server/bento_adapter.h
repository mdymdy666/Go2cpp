// Go2Cpp 抖音 —— HTTP 接线：把 douyin::Router 挂到 go2cpp::bento::HttpServer。
//
// 适配层只做三件事：
//   1. go2cpp::http::Request  →  douyin::http::Request（method/target/body/headers）；
//   2. Router::Dispatch       →  douyin::http::Response（status/headers/body）；
//   3. 未命中 API 时回落静态文件（`/` → static/index.html，`/static/**`、`/media/**`）。
//
// 本头文件不包含 bento 头，未启用 go2cpp_bento_http 的构建也能编译 main.cpp；
// 真正调用 Serve() 的代码由 DOUYIN_HAVE_BENTO_HTTP 宏保护。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace douyin {

class Router;

/// @brief HTTP 服务启动参数（来自 config.ini + 命令行）。
struct ServerConfig {
    std::string host = "127.0.0.1";
    std::uint16_t port = 30080;
    std::string static_dir = "static";
    std::string media_dir = "data/media";
    std::size_t worker_threads = 4;
};

/// @brief 阻塞运行 HTTP 服务，直到收到 SIGINT/SIGTERM。
/// @param config  监听地址、端口与静态目录（相对路径已由 main 解析为绝对/工作目录路径）。
/// @param router  已完成 13 条 API 注册的路由表。
/// @param error   失败时写入可读原因（可为空指针）。
/// @return 0 表示优雅退出；非 0 表示监听/启动失败。
int Serve(const ServerConfig& config, Router& router, std::string* error);

}  // namespace douyin
