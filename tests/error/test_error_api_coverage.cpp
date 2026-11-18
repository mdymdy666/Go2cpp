// tests/error/test_error_api_coverage.cpp
// 目的：补齐 public API 覆盖矩阵中缺失的直接调用（见
// docs/reports/t3/module/error.md 第 5 节）：
//   - Error::ErrorString()（类型链层与 legacy 层）
//   - GO2CPP_ERROR_TYPE 生成的 ErrorTypeName/ErrorParentTypeName/
//     ErrorDepth/StaticIsA 静态元数据
//   - Registry::RegisterRoot()
//   - Registry::RegisterBuiltins()（幂等）
// 纯 ASCII，C++17，-Wall -Wextra -Wpedantic -Werror 零警告。
#include "go2cpp/error.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expression);
    ++g_failures;
}

#define CHECK(condition) Check((condition), #condition, __FILE__, __LINE__)

using go2cpp::error::ErrorCode;
using go2cpp::error::Registry;
using go2cpp::error::StringError;

// 1. Error::ErrorString() 是 Message() 的 Go 风格别名。
void TestErrorStringAlias() {
    const auto leaf = go2cpp::error::NewError("boom", ErrorCode::kInternal);
    CHECK(leaf->ErrorString() == "boom");
    CHECK(leaf->ErrorString() == leaf->Message());

    const auto wrapped = go2cpp::error::Wrap(leaf, "outer");
    CHECK(wrapped->ErrorString() == "outer: boom");
}

// 2. 宏生成的静态元数据与虚函数返回值一致。
void TestMacroStaticMetadata() {
    CHECK(StringError::ErrorTypeName() == std::string_view("go2cpp.StringError"));
    CHECK(StringError::ErrorParentTypeName() == std::string_view("go2cpp.Error"));
    CHECK(StringError::ErrorDepth() == 1U);
    CHECK(StringError::StaticIsA("go2cpp.StringError"));
    CHECK(StringError::StaticIsA("go2cpp.Error"));
    CHECK(!StringError::StaticIsA("go2cpp.IOError"));

    // 多级链：FileNotFoundError -> NotFoundError -> IOError -> Error。
    CHECK(go2cpp::error::FileNotFoundError::ErrorDepth() == 3U);
    CHECK(go2cpp::error::FileNotFoundError::StaticIsA("go2cpp.NotFoundError"));
    CHECK(go2cpp::error::FileNotFoundError::StaticIsA("go2cpp.IOError"));
    CHECK(go2cpp::error::FileNotFoundError::StaticIsA("go2cpp.Error"));
    CHECK(!go2cpp::error::FileNotFoundError::StaticIsA("go2cpp.TimeoutError"));
}

// 3. Registry::RegisterRoot() 注册根类型；非法参数返回 false。
void TestRegisterRoot() {
    Registry& registry = Registry::Instance();
    CHECK(registry.RegisterRoot("demo.RootType"));
    CHECK(registry.Has("demo.RootType"));
    CHECK(registry.ParentName("demo.RootType").empty());
    CHECK(registry.Depth("demo.RootType") == 0U);
    // 空名必须被拒绝。
    CHECK(!registry.RegisterRoot(""));
}

// 4. Registry::RegisterBuiltins() 可重复调用且幂等；调用后内置类型可用。
void TestRegisterBuiltinsIdempotent() {
    Registry& registry = Registry::Instance();
    registry.RegisterBuiltins();
    registry.RegisterBuiltins();
    CHECK(registry.Has(go2cpp::error::kErrorRootTypeName));
    CHECK(registry.Has("go2cpp.StringError"));
    CHECK(registry.Has("go2cpp.PlatformAbilityError"));
    const auto created = registry.Create("go2cpp.StringError");
    CHECK(created != nullptr);
    CHECK(created->IsA("go2cpp.Error"));
}

}  // namespace

int main() {
    TestErrorStringAlias();
    TestMacroStaticMetadata();
    TestRegisterRoot();
    TestRegisterBuiltinsIdempotent();
    if (g_failures != 0) {
        std::fprintf(stderr, "error_api_coverage: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("error_api_coverage: all checks passed\n");
    return EXIT_SUCCESS;
}
