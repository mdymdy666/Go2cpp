/**
 * @file http_api.hpp
 * @brief demo 03 的 HTTP 路由注册。
 *
 * 同时注册根路径与 `/demo/03/` 前缀两套路由：公网反向代理即使不剥离前缀，
 * UI 里的相对路径 `./api/...` 也能命中。
 */
#pragma once

#include <string>

#include "go2cpp/network/http.hpp"

namespace demo03 {

class DemoEngine;

/**
 * @brief 注册全部路由。
 * @param server [in] 已构造的 HTTP Server。
 * @param engine [out] 场景引擎；生命周期必须长于 server 的请求处理。
 * @param prefix [in] 路由前缀，空串表示根路径；`/demo/03` 表示带前缀。
 */
void RegisterHttpRoutes(go2cpp::http::Server& server, DemoEngine* engine, const std::string& prefix);

/// @brief 统一的 no-store JSON 响应。
go2cpp::http::Response JsonResponse(int status, std::string body);

/// @brief 统一的 no-store HTML 响应。
go2cpp::http::Response HtmlResponse(std::string body);

}  // namespace demo03
