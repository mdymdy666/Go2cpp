/**
 * @file test_parse_view.cpp
 * @brief `ParseJsonView`（只读 fast path）的契约测试。
 *
 * @details 覆盖 6 个契约：
 *          1. 成功路径：约 1 KB 输入能解析，`Root()` 可遍历且字段值正确；
 *          2. 大输入：约 1 MB 输入同样能解析（不依赖树转换）；
 *          3. 深度超限：`max_depth=8` + 10 层嵌套 → 失败，错误文本含「深度」，
 *             且默认上限下同一输入仍能解析（证明上限参数真的生效）；
 *          4. 语法错误：`{"a":}` → 失败且不抛异常；
 *          5. 与 `ParseJson` 一致：同一输入顶层 size / 数组元素数相同；
 *          6. 生命周期：输入缓冲先于 `Document` 销毁时析构不崩（不遍历）。
 *
 * 为什么独立成文件：`ParseJsonView` 是新增的只读入口，不改 `ParseJson`；
 * 回归必须证明「新旧入口结果一致」，否则调用方无法安全迁移。
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "go2cpp/json.hpp"

namespace {

int g_failures = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        if (!(condition)) {                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,      \
                         #condition);                                         \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

using go2cpp::JsonViewResult;
using go2cpp::ParseJsonView;
using go2cpp::json::Value;

/// @brief 迭代统计节点总数（含容器与标量）；不用递归，深嵌套输入也安全。
std::size_t CountNodes(const Value& root) {
    std::size_t count = 0;
    std::vector<Value> pending;
    pending.push_back(root);
    while (!pending.empty()) {
        const Value current = pending.back();
        pending.pop_back();
        ++count;
        if (!current.IsArray() && !current.IsObject()) {
            continue;
        }
        for (std::size_t i = 0; i < current.Size(); ++i) {
            pending.push_back(current.At(i));
        }
    }
    return count;
}

/// @brief 生成 `records` 条记录的 JSON（1 KB / 1 MB 场景共用，不依赖外部文件）。
std::string MakeRecordsJson(std::size_t records) {
    std::string out;
    out.reserve(records * 70 + 80);
    out += "{\"meta\":{\"name\":\"parse-view\",\"version\":3,\"ok\":true},";
    out += "\"records\":[";
    for (std::size_t i = 0; i < records; ++i) {
        if (i != 0) {
            out += ',';
        }
        out += "{\"id\":";
        out += std::to_string(i);
        out += ",\"name\":\"record-";
        out += std::to_string(i);
        out += "\",\"active\":true,\"score\":1.5,\"tags\":[\"alpha\",\"beta\"]}";
    }
    out += "]}";
    return out;
}

/// @brief 场景 1：约 1 KB 输入能解析、能遍历、字段值正确。
void TestSmallSuccess() {
    std::printf("\n[1] 1 KB success path...\n");
    const std::string text = MakeRecordsJson(16);
    CHECK(text.size() >= 1024u);
    const JsonViewResult view = ParseJsonView(text);
    CHECK(view.ok());
    const Value& root = view.document().Root();
    CHECK(root.IsObject());
    CHECK(root.Size() == 2u);
    const Value meta = root.Find("meta");
    CHECK(meta.IsObject());
    CHECK(meta.Size() == 3u);
    std::string name;
    CHECK(meta.Find("name").As(name));
    CHECK(name == "parse-view");
    const Value records = root.Find("records");
    CHECK(records.IsArray());
    CHECK(records.Size() == 16u);
    CHECK(records.At(0).Find("name").AsText() == "record-0");
    CHECK(records.At(15).Find("id").As<std::int64_t>() == 15);
    CHECK(CountNodes(root) > 60u);
}

/// @brief 场景 2：约 1 MB 输入（大输入路径不依赖树转换）。
void TestLargeSuccess() {
    std::printf("\n[2] 1 MB success path...\n");
    const std::string text = MakeRecordsJson(18000);
    CHECK(text.size() >= 1000000u);
    const JsonViewResult view = ParseJsonView(text);
    CHECK(view.ok());
    const Value& root = view.document().Root();
    CHECK(root.Size() == 2u);
    const Value records = root.Find("records");
    CHECK(records.IsArray());
    CHECK(records.Size() == 18000u);
    CHECK(records.At(17999).Find("id").As<std::int64_t>() == 17999);
    CHECK(CountNodes(root) > 100000u);
}

/// @brief 场景 3：深度超限返回错误，文本含「深度」，身份可识别。
void TestDepthLimit() {
    std::printf("\n[3] depth limit...\n");
    std::string text;
    for (int i = 0; i < 10; ++i) {
        text += '[';
    }
    text += '1';
    for (int i = 0; i < 10; ++i) {
        text += ']';
    }
    const JsonViewResult limited = ParseJsonView(text, 8);
    CHECK(!limited.ok());
    CHECK(limited.error() != nullptr);
    const std::string message = go2cpp::ErrorMessage(limited.error());
    CHECK(message.find("深度") != std::string::npos);
    CHECK(go2cpp::Is(limited.error(), go2cpp::JsonDepthExceededError()));
    // 默认上限 64：同一输入必须成功，证明失败来自 max_depth 参数。
    const JsonViewResult unlimited = ParseJsonView(text);
    CHECK(unlimited.ok());
    CHECK(unlimited.document().Root().Size() == 1u);
}

/// @brief 场景 4：语法错误返回错误，不抛异常。
void TestSyntaxError() {
    std::printf("\n[4] syntax error...\n");
    const JsonViewResult view = ParseJsonView(R"({"a":})");
    CHECK(!view.ok());
    CHECK(view.error() != nullptr);
    const std::string message = go2cpp::ErrorMessage(view.error());
    CHECK(message.find("JSON 解析失败") != std::string::npos);
}

/// @brief 场景 5：与裸 `json::Parser` 的结果一致（同一输入、同一顶层语义）。
void TestConsistentWithParser() {
    std::printf("\n[5] consistency with raw Parser...\n");
    const std::string text = MakeRecordsJson(16);
    const JsonViewResult view = ParseJsonView(text);
    go2cpp::json::Document raw_document;
    go2cpp::ErrorPtr raw_error;
    const bool raw_ok =
        go2cpp::json::Parser{}.Parse(text, raw_document, raw_error);
    CHECK(view.ok());
    CHECK(raw_ok);
    const Value& root = view.document().Root();
    const Value& raw_root = raw_document.Root();
    // size() 语义两边一致：对象返回成员数、数组返回元素数。
    CHECK(root.Size() == raw_root.Size());
    CHECK(root.Find("records").Size() == raw_root.Find("records").Size());
    CHECK(root.Find("meta").Find("name").AsText() == "parse-view");
    CHECK(root.Find("records").At(0).Find("id").As<std::int64_t>() == 0);
    CHECK(raw_root.Find("meta").Find("name").AsText() == "parse-view");
    CHECK(raw_root.Find("records").At(0).Find("id").As<std::int64_t>() == 0);
}

/// @brief 场景 6：输入先于 Document 失效时析构不崩（契约的边界）。
void TestLifetime() {
    std::printf("\n[6] lifetime...\n");
    // 正确顺序：text 比 Document 活得久，遍历安全。
    {
        std::string text = R"({"k":"v"})";
        const JsonViewResult view = ParseJsonView(text);
        CHECK(view.ok());
        CHECK(view.document().Root().Find("k").AsText() == "v");
    }
    // 反顺序：text 先销毁、Document 后销毁。契约要求「输入比 Document 久」；
    // 这里只验证**析构**不触碰输入（不做任何字符串遍历），因此不崩。
    std::unique_ptr<JsonViewResult> holder;
    {
        std::string text = R"({"k":"v"})";
        holder = std::make_unique<JsonViewResult>(ParseJsonView(text));
        CHECK(holder->ok());
    }
    CHECK(holder->document().Root().IsObject());  // 只读类型标签，不碰字符串
    holder.reset();
}

}  // namespace

int main() {
    std::printf("=== ParseJsonView contract tests ===\n");
    TestSmallSuccess();
    TestLargeSuccess();
    TestDepthLimit();
    TestSyntaxError();
    TestConsistentWithParser();
    TestLifetime();

    if (g_failures == 0) {
        std::printf("\nALL TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
