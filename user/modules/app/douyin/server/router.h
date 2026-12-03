// Go2Cpp 抖音骨架 —— 极简路由器（方法与 `:param` 路径段）。
//
// 路由层只依赖 server/http_types.h 的 DTO，不链接 go2cpp::http 实现；
// 下一轮接入 bento::HttpServer 时把 http::Request 字段拷入本层 Request。
#pragma once

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/sync.hpp"

#include "server/http_types.h"

namespace douyin {

using PathParams = std::map<std::string, std::string>;
using Handler = std::function<http::Response(const http::Request&, const PathParams&)>;

class Router final {
public:
    void Add(http::Method method, std::string pattern, Handler handler) {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        Route route;
        route.method = method;
        route.pattern = std::move(pattern);
        route.segments = Split(route.pattern);
        route.handler = std::move(handler);
        m_routes.push_back(std::move(route));
    }

    /// @brief 命中则填 response 并返回 true；否则 response 置 404。
    bool Dispatch(const http::Request& request, http::Response* response) const {
        const auto path = Split(request.path_view());
        Handler handler;
        PathParams params;
        {
            std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
            for (const auto& route : m_routes) {
                if (route.method != request.method) {
                    continue;
                }
                if (Match(route.segments, path, &params)) {
                    handler = route.handler;
                    break;
                }
            }
        }
        if (!handler) {
            response->status = http::Status::NotFound;
            response->body = "{\"error\":\"not_found\"}";
            return false;
        }
        *response = handler(request, params);
        return true;
    }

    std::string Describe() const {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        std::string out;
        for (const auto& route : m_routes) {
            out += http::MethodName(route.method);
            out += ' ';
            out += route.pattern;
            out += '\n';
        }
        return out;
    }

    std::size_t size() const {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        return m_routes.size();
    }

private:
    struct Route {
        http::Method method{http::Method::Get};
        std::string pattern;
        std::vector<std::string> segments;
        Handler handler;
    };

    static std::vector<std::string> Split(std::string_view path) {
        std::vector<std::string> out;
        std::size_t begin = 0;
        while (begin <= path.size()) {
            const std::size_t end = path.find('/', begin);
            const std::size_t stop = end == std::string_view::npos ? path.size() : end;
            if (stop > begin) {
                out.emplace_back(path.substr(begin, stop - begin));
            }
            if (end == std::string_view::npos) {
                break;
            }
            begin = end + 1;
        }
        return out;
    }

    static bool Match(const std::vector<std::string>& pattern,
                      const std::vector<std::string>& path, PathParams* params) {
        if (pattern.size() != path.size()) {
            return false;
        }
        PathParams captured;
        for (std::size_t i = 0; i < pattern.size(); ++i) {
            if (!pattern[i].empty() && pattern[i][0] == ':') {
                captured[pattern[i].substr(1)] = path[i];
            } else if (pattern[i] != path[i]) {
                return false;
            }
        }
        *params = std::move(captured);
        return true;
    }

    mutable go2cpp::sync::Mutex m_mutex;
    std::vector<Route> m_routes;
};

}  // namespace douyin
