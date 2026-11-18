// metrics 模块 public API 覆盖补测（工业级验收：100% public 接口参与测试）。
//
// 覆盖此前无直接测试的 9 个 public 符号：
//   TextWriter::Reserve/QuantileHeader/QuantileSample/buffer（const + mutable）、
//   LabelView::From、Endpoint::Matches/options/registry、Metric::Help。
#include <cstdio>
#include <string>
#include <string_view>

#include "go2cpp/metrics/endpoint.hpp"
#include "go2cpp/metrics/metrics.hpp"
#include "go2cpp/metrics/prometheus.hpp"

namespace {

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

}  // namespace

int main() {
    TestTextWriterAccessors();
    TestEndpointAccessors();
    TestMetricMetadata();
    TestLabelViewFrom();
    std::printf("[metrics-api-coverage] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
