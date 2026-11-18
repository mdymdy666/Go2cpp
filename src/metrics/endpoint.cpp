/**
 * @file endpoint.cpp
 * @brief `PrometheusEndpoint` 的实现：路由判定、响应头拼装与共享状态生命周期。
 *
 * ## 实现顺序
 * step1. 构造：把 registry 指针 + EndpointOptions 固化进不可变共享状态 `State`；
 * step2. `State::Handle`：路径匹配 -> 方法判定 -> 渲染指标 + 响应头；
 * step3. `State::Render`：委托 `prom::Exporter`；
 * step4. `DetachedResponse`：端点销毁后 handler 的 503 兜底响应。
 *
 * ## 生命周期（P0/S6 UAF 修复）
 * `Attach` 注册的 handler 只持有 `weak_ptr<const State>`，**不捕获 `this`**；
 * `DetachedResponse` 是静态函数，不读任何成员。因此端点先于 server 销毁时，
 * 回调仍可安全执行（返回 503），不会解引用已释放的 `PrometheusEndpoint`。
 * 共享状态由端点副本共同持有，最后一个副本销毁时才释放。
 *
 * ## 边界
 * - 404 / 405 / 503 的 body 是纯文本单行，便于 curl / 浏览器直接看；
 * - `HEAD` 返回完整 body：由 HTTP 层按 HEAD 语义只发头（Content-Length 仍
 *   是 GET 的长度），端点不在这里裁剪 body，避免重复渲染或长度对不上。
 */

#include "go2cpp/metrics/endpoint.hpp"

#include <utility>

namespace go2cpp {
namespace metrics {

PrometheusEndpoint::State::State(const Registry& registry_ref,
                                 EndpointOptions endpoint_options)
    : registry(&registry_ref),
      options(std::move(endpoint_options)),
      exporter(registry_ref) {}

std::string PrometheusEndpoint::State::Render() const {
    return exporter.Render(options.exporter);
}

http::Response PrometheusEndpoint::State::Handle(
    const http::Request& request) const {
    http::Response response;
    if (!Matches(request.path_view())) {
        response.status = http::Status::NotFound;
        response.header.set("Content-Type", "text/plain; charset=utf-8");
        response.body = "404 page not found\n";
        return response;
    }
    if (request.method != http::Method::Get &&
        request.method != http::Method::Head) {
        response.status = http::Status::MethodNotAllowed;
        response.header.set("Allow", "GET, HEAD");
        response.header.set("Content-Type", "text/plain; charset=utf-8");
        response.body = "405 method not allowed\n";
        return response;
    }

    response.status = http::Status::OK;
    response.header.set("Content-Type", options.content_type);
    response.header.set("Cache-Control", "no-cache");
    response.header.set("X-Content-Type-Options", "nosniff");
    response.body = exporter.Render(options.exporter);
    return response;
}

http::Response PrometheusEndpoint::DetachedResponse() {
    http::Response response;
    response.status = http::Status::ServiceUnavailable;
    response.header.set("Content-Type", "text/plain; charset=utf-8");
    response.header.set("Cache-Control", "no-cache");
    response.body = "503 metrics endpoint detached\n";
    return response;
}

PrometheusEndpoint::PrometheusEndpoint(const Registry& registry)
    : m_state(std::make_shared<State>(registry, EndpointOptions{})) {}

PrometheusEndpoint::PrometheusEndpoint(const Registry& registry,
                                       EndpointOptions options)
    : m_state(std::make_shared<State>(registry, std::move(options))) {}

bool PrometheusEndpoint::Matches(std::string_view path) const noexcept {
    return m_state->Matches(path);
}

std::string PrometheusEndpoint::Render() const {
    return m_state->Render();
}

http::Response PrometheusEndpoint::Handle(const http::Request& request) const {
    return m_state->Handle(request);
}

}  // namespace metrics
}  // namespace go2cpp
