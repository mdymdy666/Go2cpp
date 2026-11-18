// legacy 错误体系 AddError 功能测试（2026-11-18，大任务 4）。
//
// 覆盖 go2cpp::Error / WrappedError / JoinError 的 AddError 契约：
// 1) WrappedError 链尾追加（空链 + 已有链 + 普通链尾 + nullptr + 所有权移动）；
// 2) JoinError push_back 追加原因；
// 3) 基类 Error 默认实现返回 false 且不改变文本。
//
// 运行方式：ctest --test-dir <build> -R legacy_add_error
#include <cstddef>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "go2cpp/error/legacy.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what);
    }
}

std::shared_ptr<go2cpp::WrappedError> MakeWrapped(
    const char* message, go2cpp::ErrorPtr cause) {
    return std::make_shared<go2cpp::WrappedError>(std::string(message),
                                                  std::move(cause));
}

}  // namespace

int main() {
    // 1) 空 cause 传入：返回 false，链不变。
    {
        auto err = MakeWrapped("outer", nullptr);
        Check(!err->AddError(nullptr), "Wrapped AddError(nullptr) == false");
        Check(err->Message() == "outer", "Wrapped message unchanged");
    }
    // 2) 空链追加：挂到 m_cause，文本展平为 "outer: inner"。
    {
        auto err = MakeWrapped("outer", nullptr);
        auto inner = go2cpp::NewError("inner");
        Check(err->AddError(inner), "Wrapped AddError on empty chain");
        Check(err->Message() == "outer: inner", "Wrapped flattened message");
        Check(err->Unwrap() == inner, "Wrapped Unwrap == appended cause");
    }
    // 3) 已有 Wrapped 链：追加到链尾而不是替换头节点。
    {
        auto outer = MakeWrapped(
            "outer", MakeWrapped("mid", go2cpp::NewError("leaf")));
        Check(outer->Message() == "outer: mid: leaf", "chain message before");
        auto extra = go2cpp::NewError("extra");
        Check(outer->AddError(extra), "append to tail");
        Check(outer->Message() == "outer: mid: leaf: extra",
              "tail append message");
        Check(outer->Unwrap() != extra, "head cause not replaced");
    }
    // 4) 追加走移动语义：传入的 ErrorPtr 被清空。
    {
        auto extra = go2cpp::NewError("once");
        auto outer = MakeWrapped("outer", nullptr);
        Check(outer->AddError(std::move(extra)), "first append");
        Check(!extra, "ownership moved");
        Check(outer->Message() == "outer: once", "message after move");
    }
    // 5) 链尾普通错误：一次性包装后追加成功（回归：曾无限重包返回 false）。
    {
        auto outer = MakeWrapped("outer", go2cpp::NewError("leaf"));
        Check(outer->AddError(go2cpp::NewError("extra")),
              "append after plain tail");
        Check(outer->Message() == "outer: leaf: extra", "plain tail message");
        int nodes = 0;
        const bool walked = go2cpp::WalkErrors(
            outer, [&nodes](const go2cpp::ErrorPtr&) {
                ++nodes;
                return go2cpp::ErrorVisitResult::kContinue;
            });
        Check(walked, "walk ok after plain tail append");
        Check(nodes == 3, "walk node count == 3");
    }
    // 6) JoinError：AddError 以 push_back 追加，文本用换行连接。
    {
        auto join = std::make_shared<go2cpp::JoinError>(
            std::vector<go2cpp::ErrorPtr>{go2cpp::NewError("first")});
        Check(join->Message() == "first", "join initial message");
        auto second = go2cpp::NewError("second");
        Check(join->AddError(second), "join append");
        Check(join->UnwrapAll().size() == 2, "join cause count == 2");
        Check(join->UnwrapAll()[1] == second, "join cause order");
        Check(join->Message() == "first\nsecond", "join newline message");
        Check(!join->AddError(nullptr), "join AddError(nullptr) == false");
        Check(join->UnwrapAll().size() == 2, "join count unchanged");
    }
    // 7) 基类默认实现：非包装错误返回 false 且不改变状态。
    {
        auto plain = std::make_shared<go2cpp::StringError>(std::string("plain"));
        go2cpp::Error& base = *plain;
        Check(!base.AddError(go2cpp::NewError("ignored")),
              "base default AddError == false");
        Check(plain->Message() == "plain", "base message unchanged");
        Check(!base.Unwrap(), "base has no cause");
    }

    std::printf("[legacy-add-error] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
