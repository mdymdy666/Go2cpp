/**
 * @file test_path_api_coverage.cpp
 * @brief public API 覆盖补测：JoinElements 重载、MatchResult、常量与枚举。
 *
 * 背景：scripts/scan_public_api.py 只扫描 class/struct 的 public 区段，
 * 对 namespace 自由函数模块返回 0 条，导致 path 的覆盖矩阵出现盲区。
 * 本文件对矩阵中 tests 直接调用为 0 的 API 做直接调用，目标 100%。
 * 纯 ASCII，不依赖测试框架。
 */
#include "go2cpp/path/filepath.hpp"
#include "go2cpp/path/path.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace path = go2cpp::path;
namespace fp = go2cpp::path::Filepath;

namespace {
int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "[api-coverage] FAILED: %s\n", what);
        ++g_failures;
    }
}
}  // namespace

int main() {
    // path::JoinElements(initializer_list) + 空列表
    Check(path::JoinElements({"a", "b"}) == "a/b", "path::JoinElements(init_list)");
    Check(path::JoinElements({}) == "", "path::JoinElements(empty init_list)");
    // path::JoinElements(vector) / path::Join(vector)
    Check(path::JoinElements(std::vector<std::string>{"a", "b"}) == "a/b",
          "path::JoinElements(vector)");
    Check(path::Join(std::vector<std::string>{"a", "b"}) == "a/b",
          "path::Join(vector)");

    // Filepath 同名重载
    Check(fp::JoinElements({"a", "b"}) == "a/b", "fp::JoinElements(init_list)");
    Check(fp::JoinElements({}) == "", "fp::JoinElements(empty init_list)");
    Check(fp::JoinElements(std::vector<std::string>{"a", "b"}) == "a/b",
          "fp::JoinElements(vector)");
    Check(fp::Join(std::vector<std::string>{"a", "b"}) == "a/b",
          "fp::Join(vector)");

    // 平台常量（Linux 语义）
    Check(fp::Separator == static_cast<char>(47), "Filepath::Separator");
    Check(fp::ListSeparator == static_cast<char>(58), "Filepath::ListSeparator");

    // MatchResult 成员与 explicit operator bool
    const path::MatchResult hit = path::MatchChecked("a*", "abc");
    Check(hit.matched && !hit.bad_pattern, "MatchResult::matched/bad_pattern");
    Check(static_cast<bool>(hit), "MatchResult::operator bool true");
    const path::MatchResult bad = path::MatchChecked("[", "x");
    Check(!bad.matched && bad.bad_pattern, "MatchResult bad_pattern");
    Check(!static_cast<bool>(bad), "MatchResult::operator bool false");
    const path::MatchResult def{};
    Check(!def.matched && !def.bad_pattern, "MatchResult default init");
    // 别名等价性：Filepath::MatchResult 可直接接 path::MatchChecked 结果
    const fp::MatchResult alias = path::MatchChecked("?", "x");
    Check(alias.matched, "Filepath::MatchResult alias");

    // WalkInfo 默认值
    const fp::WalkInfo info{};
    Check(!info.is_dir && !info.is_regular && !info.is_symlink && info.size == 0,
          "WalkInfo default members");
    // WalkAction 枚举数值与 Go 顺序绑定
    Check(static_cast<int>(fp::WalkAction::Continue) == 0 &&
              static_cast<int>(fp::WalkAction::SkipDir) == 1 &&
              static_cast<int>(fp::WalkAction::SkipAll) == 2,
          "WalkAction values");

    std::printf("[api-coverage] %s (%d failures)\n",
                g_failures == 0 ? "all checks passed" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
