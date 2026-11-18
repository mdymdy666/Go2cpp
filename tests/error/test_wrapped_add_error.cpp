// WrappedError::AddError 接口测试（2026-11-18，大任务 4 用户需求）。
#include <cstdio>
#include <memory>
#include <string>

#include "go2cpp/error.hpp"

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

std::shared_ptr<go2cpp::error::WrappedError> Wrap(const char* message,
                                                  go2cpp::error::ErrorPtr cause) {
    return std::make_shared<go2cpp::error::WrappedError>(std::string(message),
                                                         std::move(cause));
}

}  // namespace

int main() {
    // 1) 空 cause：返回 false，链不变。
    {
        auto err = Wrap("outer", nullptr);
        Check(!err->AddError(nullptr), "AddError(nullptr) == false");
        Check(err->Message() == "outer", "message unchanged");
    }
    // 2) 空链追加：展平为 "outer: inner"。
    {
        auto err = Wrap("outer", nullptr);
        Check(err->AddError(Wrap("inner", nullptr)), "AddError on empty chain");
        Check(err->Message() == "outer: inner", "flattened message");
    }
    // 3) 已有因果链：追加到链尾。
    {
        auto outer = Wrap("outer", Wrap("mid", Wrap("leaf", nullptr)));
        Check(outer->AddError(Wrap("extra", nullptr)), "append to tail");
        Check(outer->Message() == "outer: mid: leaf: extra", "tail append message");
    }
    // 4) 所有权移动：追加后原指针为空。
    {
        auto extra = Wrap("once", nullptr);
        auto outer = Wrap("outer", nullptr);
        Check(outer->AddError(std::move(extra)), "first append");
        Check(!extra, "ownership moved");
        Check(outer->Message() == "outer: once", "message after move");
    }

    // 5) 基类默认实现：非包装错误调用 AddError 返回 false 且文本不变。
    {
        auto plain = std::make_shared<go2cpp::error::StringError>(std::string("plain"));
        go2cpp::error::Error& base = *plain;
        Check(!base.AddError(Wrap("ignored", nullptr)), "base default AddError == false");
        Check(plain->Message() == "plain", "base message unchanged");
    }


    // 6) JoinError（Code 同为 kWrappedError）也支持 AddError 追加原因。
    {
        auto join = std::make_shared<go2cpp::error::JoinError>(
            std::vector<go2cpp::error::ErrorPtr>{Wrap("first", nullptr)});
        Check(join->Message() == "first", "join initial message");
        Check(join->AddError(Wrap("second", nullptr)), "join append");
        Check(join->Message() == "first\nsecond", "join message with newline");
        Check(!join->AddError(nullptr), "join AddError(nullptr) == false");
    }


    // 7) 链尾是普通错误（非 WrappedError）：一次性包装，不重复重包。
    {
        auto leaf = std::make_shared<go2cpp::error::StringError>(std::string("leaf"));
        auto outer = Wrap("outer", leaf);
        Check(outer->AddError(Wrap("extra", nullptr)), "append after plain leaf");
        Check(outer->Message() == "outer: leaf: extra", "plain leaf wrapped once");
        Check(outer->UnwrapAll(0).size() == 2, "2 descendants after plain leaf wrap");
    }

    std::printf("[wrapped-add-error] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
