// Copyright 2026 Go2Cpp Authors. All rights reserved.
//
// 测试通用临时目录：全仓唯一的 mkdtemp / _mktemp_s 收口点。
//
// 为什么需要它（#23）：tests/ 下曾有 13+ 份「printf /tmp/xxx_XXXXXX +
// mkdtemp」的复制粘贴。POSIX 的 mkdtemp 在 Windows CRT 里不存在，于是每个
// 文件要么编不过、要么各写一份 _mktemp_s/_mkdir 变体，语义（唯一性、权限、
// 清理）逐渐漂移。这里用同一个 RAII 类覆盖两平台：
//   - POSIX：mkdtemp("/tmp/go2cpp-<tag>-XXXXXX")，权限 0700；
//   - Windows：GetTempPathA + _mktemp_s + _mkdir，等价唯一目录。
//
// 用法：
//   go2cpp_test::TempDir dir("kv-basic");
//   if (dir.empty()) { ... 失败处理 ... }
//   auto path = dir.path();          // 绝对路径
//   auto file = dir.file("a.log");   // path + 分隔符 + a.log
// 析构时递归删除，测试不落残留。
#ifndef GO2CPP_TESTS_COMMON_TEMP_DIR_HPP_
#define GO2CPP_TESTS_COMMON_TEMP_DIR_HPP_

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <direct.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace go2cpp_test {

/// @brief 创建一个进程内唯一的临时目录，返回绝对路径；失败返回空串。
/// @param tag [in] 目录名前缀的一部分（只传常量标识符；不要含路径分隔符）。
/// @return 绝对路径；空串表示创建失败，调用方必须跳过依赖该目录的用例。
/// @note 本函数是全仓唯一允许出现 mkdtemp 的地方；新增测试不要再复制一份。
inline std::string MakeTempDir(const std::string& tag = "tmp") {
#if defined(_WIN32)
    // step0: 优先 GO2CPP_TEST_TMP。DSH 沙箱把工作区标为 Low 完整性，
    // %TEMP%（Medium）对低 IL 进程不可写（_mkdir errno=13），所以测试允许
    // 显式指定一个可写的临时根目录；未设置时保持原来的 GetTempPathA 行为。
    std::string base;
    if (const char* override_dir = std::getenv("GO2CPP_TEST_TMP")) {
        if (override_dir != nullptr && override_dir[0] != '\0') {
            base.assign(override_dir);
            if (!base.empty() && base.back() != '\\' && base.back() != '/') {
                base.push_back('\\');
            }
        }
    }
    if (base.empty()) {
        // step1b: 回退到当前工作目录（Release 产物所在目录通常在工作区内、
        // 低完整性进程可写）。%TEMP% 在 DSH 沙箱下不可写，所以排在前面。
        char cwd[512];
        const DWORD cwd_length =
            ::GetCurrentDirectoryA(static_cast<DWORD>(sizeof(cwd)), cwd);
        if (cwd_length != 0 && cwd_length < sizeof(cwd)) {
            base.assign(cwd);
            if (!base.empty() && base.back() != '\\' && base.back() != '/') {
                base.push_back('\\');
            }
        }
    }
    if (base.empty()) {
        // step1: 取系统临时目录（返回的路径以反斜杠结尾）。
        char system_base[256];
        const DWORD length =
            ::GetTempPathA(static_cast<DWORD>(sizeof(system_base)), system_base);
        if (length == 0 || length >= sizeof(system_base)) {
            return {};
        }
        base.assign(system_base);
    }
    // step2: _mktemp_s 把末尾 6 个 X 替换成唯一后缀（只生成名字，不建目录）。
    char name[520];
    std::snprintf(name, sizeof(name), "%sgo2cpp-%s-%ld-XXXXXX", base.c_str(),
                  tag.c_str(), static_cast<long>(::_getpid()));
    if (::_mktemp_s(name, sizeof(name)) != 0) {
        return {};
    }
    // step3: 真正建目录；失败（并发抢到同名）交给调用方降级处理。
    if (::_mkdir(name) != 0) {
        return {};
    }
    return std::string(name);
#else
    // step1: mkdtemp 要求可写字符数组、模板末尾 6 个 X。
    std::string pattern = "/tmp/go2cpp-" + tag + "-XXXXXX";
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    // step2: 创建并就地改写模板；返回 nullptr 表示失败。
    char* const created = ::mkdtemp(buffer.data());
    return created != nullptr ? std::string(created) : std::string();
#endif
}

/// @brief RAII 临时目录：构造创建、析构递归删除，禁止复制。
class TempDir final {
public:
    /// @param tag [in] 见 MakeTempDir；为空时用 "tmp"。
    explicit TempDir(const std::string& tag = "tmp")
        : m_path(MakeTempDir(tag.empty() ? "tmp" : tag)) {}

    ~TempDir() {
        if (m_path.empty()) {
            return;
        }
        // 删除失败不影响测试结论（可能有句柄未释放）；错误码吞掉。
        std::error_code ignored;
        std::filesystem::remove_all(m_path, ignored);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    /// @brief 目录是否创建成功；false 时 path() 为空串。
    bool empty() const { return m_path.empty(); }
    /// @brief 绝对路径（空串表示创建失败）。
    const std::string& path() const { return m_path; }
    /// @brief 拼一个子文件/子目录路径（跨平台分隔符交给 filesystem）。
    std::string file(const std::string& name) const {
        if (m_path.empty()) {
            return {};
        }
        return (std::filesystem::path(m_path) / name).string();
    }

private:
    std::string m_path;
};

}  // namespace go2cpp_test

#endif  // GO2CPP_TESTS_COMMON_TEMP_DIR_HPP_
