/**
 * @file test_platform_ability.cpp
 * @brief 「平台能力缺失」（`kPlatformUnsupported`）的验收测试。
 *
 * @details 覆盖：
 *  1. 工厂 `PlatformAbilityError()` 的码与消息格式；
 *  2. `ErrorCodeName` / `ErrorCategoryOf` / `IsBuiltinCode` / `kLastBuiltinCode`；
 *  3. 类型链元数据（TypeName/ParentTypeName/Depth/IsA）；
 *  4. `Registry` 预注册、按名创建、按码反查；
 *  5. `LogPlatformAbilityAndShouldContinue()` 的默认失败与 log-only 开关
 *     （含 `setenv`/`unsetenv` 切换与复原）。
 *
 * 运行：见 tests/error/CMakeLists.txt 或 `tests/error/run.sh`。
 *
 * @author go2cpp contributors
 * @date 2026-11-09
 * @copyright MIT License
 */

#include "go2cpp/error/error.hpp"
#include "go2cpp/error/registry.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

std::ostream& operator<<(std::ostream& out, go2cpp::error::ErrorCode code) {
    return out << static_cast<std::int32_t>(code);
}

std::ostream& operator<<(std::ostream& out, go2cpp::error::ErrorCategory category) {
    return out << static_cast<int>(category);
}

namespace {

std::atomic<int> g_failures{0};
std::atomic<int> g_checks{0};

void ReportFailure(const char* expression, const char* file, int line,
                   const std::string& detail) {
    g_failures.fetch_add(1);
    std::cerr << file << ':' << line << ": CHECK failed: " << expression;
    if (!detail.empty()) {
        std::cerr << "  [" << detail << ']';
    }
    std::cerr << '\n';
}

void SetEnvValue(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    ::setenv(name, value, 1);
#endif
}

void UnsetEnvValue(const char* name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    ::unsetenv(name);
#endif
}

} // namespace

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        g_checks.fetch_add(1);                                                                     \
        if (!(condition)) {                                                                        \
            ReportFailure(#condition, __FILE__, __LINE__, std::string());                          \
        }                                                                                          \
    } while (false)

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        g_checks.fetch_add(1);                                                                     \
        const auto check_actual = (actual);                                                        \
        const auto check_expected = (expected);                                                    \
        if (!(check_actual == check_expected)) {                                                   \
            std::ostringstream check_detail;                                                       \
            check_detail << "actual=" << check_actual << " expected=" << check_expected;           \
            ReportFailure(#actual " == " #expected, __FILE__, __LINE__, check_detail.str());       \
        }                                                                                          \
    } while (false)

namespace {

using go2cpp::error::ErrorCategory;
using go2cpp::error::ErrorCategoryOf;
using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorCodeName;
using go2cpp::error::ErrorPtr;
using go2cpp::error::IsA;
using go2cpp::error::IsBuiltinCode;
using go2cpp::error::IsCustomCode;
using go2cpp::error::kLastBuiltinCode;
using go2cpp::error::LogPlatformAbilityAndShouldContinue;
using go2cpp::error::NewError;
using go2cpp::error::PlatformAbilityError;
using go2cpp::error::Registry;

constexpr const char* kSwitchName = "GO2CPP_PLATFORM_ABILITY_LOG_ONLY";

// 1. 工厂：码与消息格式。
void TestFactory() {
    const ErrorPtr error = PlatformAbilityError("dir_fsync", "no API");
    CHECK(error != nullptr);
    CHECK_EQ(error->Code(), ErrorCode::kPlatformUnsupported);
    CHECK_EQ(error->Message(),
             std::string("platform ability 'dir_fsync' unsupported: no API"));
    CHECK(error->Message().find("dir_fsync") != std::string::npos);

    // detail 可空：为空时不追加 ": "。
    const ErrorPtr without_detail = PlatformAbilityError("ld_preload", "");
    CHECK_EQ(without_detail->Code(), ErrorCode::kPlatformUnsupported);
    CHECK_EQ(without_detail->Message(),
             std::string("platform ability 'ld_preload' unsupported"));

    // 类型链：直接派生自根类型，深度 1。
    CHECK_EQ(error->TypeName(), std::string_view("go2cpp.PlatformAbilityError"));
    CHECK_EQ(error->ParentTypeName(), std::string_view("go2cpp.Error"));
    CHECK_EQ(error->InheritanceDepth(), std::uint8_t{1});
    CHECK(IsA(error, "go2cpp.Error"));
    CHECK(IsA(error, "go2cpp.PlatformAbilityError"));
    CHECK(!IsA(error, "go2cpp.IOError"));
}

// 2. 错误码元数据。
void TestCodeMetadata() {
    CHECK_EQ(static_cast<std::int32_t>(ErrorCode::kPlatformUnsupported), 23);
    // 2026-11-11：内置段扩到 [0, 65535]（2^16-1），私有码从 65537 起。
    CHECK_EQ(kLastBuiltinCode, 65535);
    CHECK_EQ(ErrorCodeName(ErrorCode::kPlatformUnsupported),
             std::string_view("PLATFORM_UNSUPPORTED"));
    CHECK_EQ(ErrorCategoryOf(ErrorCode::kPlatformUnsupported), ErrorCategory::kInternal);
    CHECK(IsBuiltinCode(ErrorCode::kPlatformUnsupported));
    CHECK(!IsCustomCode(ErrorCode::kPlatformUnsupported));
    // 23 之后（24）是保留空洞，不属于内置码。
    // 24 现在落在内置段内；段外是 65536（分界空洞）与 65537+（私有码）。
    CHECK(IsBuiltinCode(static_cast<ErrorCode>(24)));
    CHECK(!IsBuiltinCode(static_cast<ErrorCode>(65536)));
}

// 3. Registry 预注册与按名创建。
void TestRegistry() {
    Registry& registry = Registry::Instance();
    CHECK(registry.Has("go2cpp.PlatformAbilityError"));
    CHECK_EQ(registry.ParentName("go2cpp.PlatformAbilityError"),
             std::string_view("go2cpp.Error"));
    CHECK_EQ(registry.Depth("go2cpp.PlatformAbilityError"), std::uint8_t{1});
    CHECK_EQ(registry.CodeOf("go2cpp.PlatformAbilityError"),
             static_cast<std::int32_t>(ErrorCode::kPlatformUnsupported));
    CHECK_EQ(registry.TypeNameOf(static_cast<std::int32_t>(ErrorCode::kPlatformUnsupported)),
             std::string_view("go2cpp.PlatformAbilityError"));

    const ErrorPtr created = registry.Create("go2cpp.PlatformAbilityError");
    CHECK(created != nullptr);
    CHECK_EQ(created->Code(), ErrorCode::kPlatformUnsupported);
    CHECK_EQ(created->TypeName(), std::string_view("go2cpp.PlatformAbilityError"));
}

// 4. 降级开关：默认失败；环境变量只接受明确的 true 语义。
void TestLogPolicy() {
    const ErrorPtr error = PlatformAbilityError("getloadavg", "no API");
    const ErrorPtr other = NewError("not platform", ErrorCode::kInternal);

    UnsetEnvValue(kSwitchName);
    CHECK(!LogPlatformAbilityAndShouldContinue(error));   // 默认：调用方应失败
    CHECK(!LogPlatformAbilityAndShouldContinue(other));   // 非平台能力错误不吞
    CHECK(!LogPlatformAbilityAndShouldContinue(ErrorPtr()));

    SetEnvValue(kSwitchName, "1");
    CHECK(LogPlatformAbilityAndShouldContinue(error));

    SetEnvValue(kSwitchName, "true");
    CHECK(LogPlatformAbilityAndShouldContinue(error));
    SetEnvValue(kSwitchName, "TRUE");
    CHECK(LogPlatformAbilityAndShouldContinue(error));

    SetEnvValue(kSwitchName, "on");
    CHECK(LogPlatformAbilityAndShouldContinue(error));

    SetEnvValue(kSwitchName, "0");
    CHECK(!LogPlatformAbilityAndShouldContinue(error));
    SetEnvValue(kSwitchName, "false");
    CHECK(!LogPlatformAbilityAndShouldContinue(error));
    SetEnvValue(kSwitchName, "garbage");
    CHECK(!LogPlatformAbilityAndShouldContinue(error));

    // 复原：测试结束后不留开关，后续用例/进程看到默认行为。
    UnsetEnvValue(kSwitchName);
    CHECK(!LogPlatformAbilityAndShouldContinue(error));
}

} // namespace

int main() {
    std::cout << "=== go2cpp platform ability tests ===\n";
    std::cout << "[ RUN      ] factory\n";
    TestFactory();
    std::cout << "[ RUN      ] code_metadata\n";
    TestCodeMetadata();
    std::cout << "[ RUN      ] registry\n";
    TestRegistry();
    std::cout << "[ RUN      ] log_policy\n";
    TestLogPolicy();

    const int failures = g_failures.load();
    std::cout << "=== " << (failures == 0 ? "PASSED" : "FAILED") << ": "
              << g_checks.load() << " checks, " << failures << " failures ===\n";
    return failures == 0 ? 0 : 1;
}
