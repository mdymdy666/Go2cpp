// metrics 模块 public API 覆盖补测（工业级验收：100% public 接口参与测试）。
//
// 覆盖此前无直接测试的 9 个 public 符号：
//   TextWriter::Reserve/QuantileHeader/QuantileSample/buffer（const + mutable）、
//   LabelView::From、Endpoint::Matches/options/registry、Metric::Help。
//
// P0/S6 回归：`PrometheusEndpoint::Attach` 的 handler 不得捕获裸 this；
// endpoint 先于 server/registry 销毁后，回调必须返回 503（fallback 版转交
// fallback），ASan 下无 heap-use-after-free。
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "go2cpp/metrics/endpoint.hpp"
#include "go2cpp/metrics/metrics.hpp"
#include "go2cpp/metrics/prometheus.hpp"

namespace {

using go2cpp::http::Method;
using go2cpp::http::Request;
using go2cpp::http::Response;
using go2cpp::http::Status;
using go2cpp::metrics::PrometheusEndpoint;
using go2cpp::metrics::Registry;

/// @brief 最小假服务端：只保存一个 handler，用于脱离真实网络验证生命周期。
struct FakeServer {
    std::function<Response(const Request&)> handler;
    void OnRequest(std::function<Response(const Request&)> next) {
        handler = std::move(next);
    }
};

Request MakeRequest(Method method, std::string target) {
    Request request;
    request.method = method;
    request.target = std::move(target);
    return request;
}

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d\n", what, line);
    }
}
#define CHECK(cond) Check((cond), #cond, __LINE__)

void TestTextWriterAccessors() {
    std::string out;
    go2cpp::metrics::prom::TextWriter writer(out);
    writer.Reserve(512);
    CHECK(out.capacity() >= 512);
    writer.QuantileHeader("latency");
    const go2cpp::metrics::prom::Label labels[] = {{"job", "api"}};
    writer.QuantileSample("latency", go2cpp::metrics::prom::LabelView(labels, 1), 0.5, 1.25);
    CHECK(out.find("latency_quantile") != std::string::npos);
    CHECK(out.find("quantile=\"0.5\"") != std::string::npos);
    CHECK(!writer.buffer().empty());
    writer.buffer() += "# custom\n";
    CHECK(writer.buffer().find("# custom") != std::string::npos);
}

void TestEndpointAccessors() {
    go2cpp::metrics::Registry registry;
    go2cpp::metrics::EndpointOptions options;
    options.path = "/custom";
    go2cpp::metrics::PrometheusEndpoint endpoint(registry, options);
    CHECK(endpoint.Matches("/custom"));
    CHECK(!endpoint.Matches("/other"));
    CHECK(endpoint.options().path == "/custom");
    CHECK(&endpoint.registry() == &registry);
}

void TestMetricMetadata() {
    go2cpp::metrics::Registry registry;
    auto& metric = registry.Register("demo_total", "demo help",
                                     go2cpp::metrics::MetricType::kCounter);
    CHECK(metric.Help() == "demo help");
    CHECK(metric.Name() == "demo_total");
}

void TestLabelViewFrom() {
    // LabelView::From 的 initializer_list 只在完整表达式内有效；必须当场消费
    // （文档 -Winit-list-lifetime 说明），不能跨语句保存视图。
    std::string out;
    go2cpp::metrics::prom::TextWriter writer(out);
    writer.QuantileSample("latency2",
                          go2cpp::metrics::prom::LabelView::From({{"k", "v"}, {"k2", "v2"}}),
                          0.9, 2.0);
    CHECK(out.find("latency2_quantile") != std::string::npos);
    CHECK(out.find(R"(k="v")") != std::string::npos);
    CHECK(out.find(R"(k2="v2")") != std::string::npos);
}

void TestAttachAlive() {
    // 端点存活：handler 正常渲染；非 /metrics 仍是 404。
    Registry registry;
    registry.GetCounter("live_total", "Live.").Inc();
    FakeServer server;
    PrometheusEndpoint endpoint(registry);
    endpoint.Attach(server);
    CHECK(server.handler != nullptr);
    const Response ok = server.handler(MakeRequest(Method::Get, "/metrics"));
    CHECK(ok.status == Status::OK);
    CHECK(ok.body.find("live_total") != std::string::npos);
    const Response missing = server.handler(MakeRequest(Method::Get, "/other"));
    CHECK(missing.status == Status::NotFound);
}

void TestAttachAfterEndpointDestroyed() {
    // S6 核心回归：端点先销毁（堆对象，delete 后内存释放），再回调 handler。
    // 旧实现捕获裸 this，这里会 heap-use-after-free；新实现持 weak_ptr → 503。
    Registry registry;
    registry.GetCounter("dead_total", "Dead.").Inc();
    FakeServer server;
    auto endpoint = std::make_unique<PrometheusEndpoint>(registry);
    endpoint->Attach(server);
    endpoint.reset();
    CHECK(server.handler != nullptr);
    const Response response =
        server.handler(MakeRequest(Method::Get, "/metrics"));
    CHECK(response.status == Status::ServiceUnavailable);
    CHECK(response.body.find("detached") != std::string::npos);
}

void TestAttachAfterRegistryDestroyed() {
    // 端点与注册表都比 handler 先销毁：最后回调仍必须安全返回 503。
    FakeServer server;
    {
        Registry registry;
        auto endpoint = std::make_unique<PrometheusEndpoint>(registry);
        endpoint->Attach(server);
        endpoint.reset();
    }  // registry 在此销毁
    const Response response = server.handler(MakeRequest(Method::Get, "/metrics"));
    CHECK(response.status == Status::ServiceUnavailable);
}

void TestAttachFallbackAfterEndpointDestroyed() {
    // 带 fallback：端点销毁后，请求（含 /metrics）转交 fallback，不访问悬空对象。
    FakeServer server;
    {
        Registry registry;
        auto endpoint = std::make_unique<PrometheusEndpoint>(registry);
        endpoint->Attach(server, [](const Request& request) {
            Response response;
            response.status = Status::OK;
            response.body = "fallback:" + std::string(request.path_view());
            return response;
        });
        endpoint.reset();
    }
    const Response response = server.handler(MakeRequest(Method::Get, "/metrics"));
    CHECK(response.status == Status::OK);
    CHECK(response.body == "fallback:/metrics");
}

void TestEndpointCopyKeepsSharedState() {
    // 端点副本共享同一状态：只剩一个副本存活时，handler 仍正常工作。
    Registry registry;
    registry.GetCounter("copy_total", "Copy.").Inc();
    FakeServer server;
    PrometheusEndpoint endpoint(registry);
    {
        PrometheusEndpoint copy = endpoint;
        copy.Attach(server);
    }  // copy 销毁，endpoint 仍持有共享状态
    const Response response = server.handler(MakeRequest(Method::Get, "/metrics"));
    CHECK(response.status == Status::OK);
    CHECK(response.body.find("copy_total") != std::string::npos);
}

}  // namespace

int main() {
    TestTextWriterAccessors();
    TestEndpointAccessors();
    TestMetricMetadata();
    TestLabelViewFrom();
    TestAttachAlive();
    TestAttachAfterEndpointDestroyed();
    TestAttachAfterRegistryDestroyed();
    TestAttachFallbackAfterEndpointDestroyed();
    TestEndpointCopyKeepsSharedState();
    std::printf("[metrics-api-coverage] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
