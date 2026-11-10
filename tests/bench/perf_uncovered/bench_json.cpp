// json 模块微基准：小对象序列化 / 反序列化 ops/s。
//
// 口径：一个 5 字段小对象（id/name/ok/score/tags）。反序列化 = 一次
// `json::Parser::Parse` 写进 `Document` 扁平池；序列化 = 一次 `JsonBuilder`
// 流式构建。旧的 DOM 版本已随 `tools/json.hpp` 删除。

#include <cstddef>
#include <string>

#include "bench_common.hpp"
#include "go2cpp/json.hpp"

int main() {
    const std::string text =
        R"({"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5,"tags":["a","b","c"]})";

    {
        go2cpp::json::Document document;
        go2cpp::ErrorPtr error;
        if (!go2cpp::json::Parser{}.Parse(text, document, error)) {
            std::printf("json_parse_error=1\n");
            return 1;
        }
    }

    bench::RunAdaptive("json_deserialize", 20000, 150.0, [&](std::size_t n) {
        std::size_t acc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            go2cpp::json::Document document;
            go2cpp::ErrorPtr error;
            if (go2cpp::json::Parser{}.Parse(text, document, error)) {
                acc += document.Root().Size();
            }
        }
        bench::g_sink = acc;
    });

    bench::RunAdaptive("json_serialize", 20000, 150.0, [&](std::size_t n) {
        std::size_t acc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            go2cpp::json::JsonBuilder out;
            out.BeginObject();
            out.Key("id").Int(12345);
            out.Key("name").String("go2cpp-bench");
            out.Key("ok").Bool(true);
            out.Key("score").Double(3.5);
            out.Key("tags").BeginArray();
            out.String("a");
            out.String("b");
            out.String("c");
            out.EndArray();
            out.EndObject();
            acc += out.Take().size();
        }
        bench::g_sink = acc;
    });
    return 0;
}
