/**
 * @file test_path_filepath.cpp
 * @brief `go2cpp::path::Filepath` 的语义、7 个真实场景与文件系统边界测试。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 *
 * ## 覆盖策略
 *
 * 真实场景（≥5，覆盖全部待验证功能）：
 *  1. 配置文件路径拼接：`Join(base, "conf", "app.ini")` + `Clean`/`Base`/`Dir`/
 *     `Ext`/`Split`/`IsAbs`；
 *  2. 相对路径转绝对：`Abs`（绝对、相对、带 `..`、空串）；
 *  3. 两个路径的相对关系：`Rel`（同路径、子路径、兄弟、跨根、绝对/相对混用、
 *     含前导 `..` 的 base）；
 *  4. 遍历目录树：`Walk`（顺序、深度、`SkipDir`/`SkipAll`、不跟符号链接、
 *     不存在的根、`lstat` 失败）；
 *  5. 通配符展开：`Glob`（单层、跨目录、绝对模式、隐藏文件、无匹配、非法模式）；
 *  6. 静态文件服务器路径解析：`Join`+`Clean`+`Rel`+`Match` 阻断目录穿越；
 *  7. 符号链接解析：`EvalSymlinks`（相对链、绝对链接、悬空链接、自环 255 层上限）。
 *
 * 全部走**真实文件系统**（`/tmp/go2cpp_path_test_<pid>`），不做 mock：
 * 这里验证的正是「和内核语义对不对」。
 */

#include "go2cpp/path/filepath.hpp"
#include "go2cpp/path/path.hpp"

#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>       // unlink 的 POSIX 旧名
#include <process.h>  // getpid
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "[filepath] FAILED: %s\n", what);
        ++g_failures;
    }
}

void CheckEq(const std::string& actual, const std::string& expected,
             const char* what, const std::string& input = {}) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "[filepath] FAILED: %s input=\"%s\" actual=\"%s\" "
                     "expected=\"%s\"\n",
                     what, input.c_str(), actual.c_str(), expected.c_str());
        ++g_failures;
    }
}

std::string Root() {
    // 用系统临时目录：Linux 上是 /tmp，Windows 上是 %TEMP%。
    return (std::filesystem::temp_directory_path() /
            ("go2cpp_path_test_" + std::to_string(::getpid())))
        .string();
}

std::string Under(const std::string& relative) {
    return Root() + "/" + relative;
}

void MakeDir(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    Check(!ec, ("创建目录失败: " + path).c_str());
}

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    Check(out.good(), ("写文件失败: " + path).c_str());
}

/// 简易 UTF-8 合法性检查：只用于断言 Abs 的输出是合法 UTF-8（ANSI 乱码会失败）。
bool IsValidUtf8(const std::string& text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[index]);
        std::size_t extra = 0;
        if (lead < 0x80) {
            ++index;
            continue;
        }
        if ((lead & 0xE0) == 0xC0) {
            extra = 1;
        } else if ((lead & 0xF0) == 0xE0) {
            extra = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            extra = 3;
        } else {
            return false;
        }
        if (index + extra >= text.size()) {
            return false;
        }
        for (std::size_t offset = 1; offset <= extra; ++offset) {
            if ((static_cast<unsigned char>(text[index + offset]) & 0xC0) != 0x80) {
                return false;
            }
        }
        index += extra + 1;
    }
    return true;
}

/// 按 UTF-8 路径写文件：Windows 上 u8path 会转成 UTF-16 再开文件。
void WriteFileUtf8(const std::string& utf8_path, const std::string& content) {
    std::ofstream out(std::filesystem::u8path(utf8_path),
                      std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    Check(out.good(), ("写文件失败（UTF-8 路径）: " + utf8_path).c_str());
}

void MakeSymlink(const std::string& target, const std::string& link) {
    ::unlink(link.c_str());
#if defined(_WIN32)
    // Windows 没有 symlink(2)：std::filesystem::create_symlink 底层走
    // CreateSymbolicLinkW（创建目录符号链接需要开发者模式/管理员权限）。
    std::error_code error;
    std::filesystem::create_symlink(target, link, error);
    Check(!error, ("创建符号链接失败: " + link).c_str());
#else
    Check(::symlink(target.c_str(), link.c_str()) == 0,
          ("创建符号链接失败: " + link).c_str());
#endif
}

/// 测试根目录的规范形式（/tmp 本身可能是符号链接，比较时要先解析）。
std::string CanonicalRoot() {
    std::string out;
    std::string error;
    if (!go2cpp::path::Filepath::EvalSymlinks(Root(), &out, &error)) {
        std::fprintf(stderr, "[filepath] FAILED: EvalSymlinks(root): %s\n",
                     error.c_str());
        ++g_failures;
        return Root();
    }
    return out;
}

// ---------------------------------------------------------------------------
// SplitList / VolumeName / ToSlash / FromSlash / IsLocal / Localize
// ---------------------------------------------------------------------------
void TestSplitListVolumeSlashLocalize() {
    namespace fp = go2cpp::path::Filepath;

    // SplitList：空串 -> 空列表；连续/首尾分隔符产生空段。
    {
        const std::vector<std::string> list = fp::SplitList("/bin:/usr/bin::/opt/x");
        Check(list.size() == 4, "SplitList 段数");
        CheckEq(list[0], "/bin", "SplitList[0]");
        CheckEq(list[1], "/usr/bin", "SplitList[1]");
        CheckEq(list[2], "", "SplitList[2] 空段");
        CheckEq(list[3], "/opt/x", "SplitList[3]");
        Check(fp::SplitList("").empty(), "SplitList 空串应为空列表");
        const std::vector<std::string> single = fp::SplitList("/only");
        Check(single.size() == 1 && single[0] == "/only", "SplitList 单段");
        const std::vector<std::string> two_empty = fp::SplitList(":");
        Check(two_empty.size() == 2 && two_empty[0].empty() &&
                  two_empty[1].empty(),
              "SplitList(':') 应为两个空段");
    }

    // VolumeName：Unix 恒为空。
    CheckEq(fp::VolumeName("/a/b"), "", "VolumeName 绝对路径");
    CheckEq(fp::VolumeName("C:/x"), "", "VolumeName 盘符（Unix 不认）");
    CheckEq(fp::VolumeName(""), "", "VolumeName 空串");

    // ToSlash / FromSlash：Unix 是恒等变换（反斜杠是普通字符）。
    CheckEq(fp::ToSlash("a\\b/c"), "a\\b/c", "ToSlash Unix 恒等");
    CheckEq(fp::FromSlash("a\\b/c"), "a\\b/c", "FromSlash Unix 恒等");
    CheckEq(fp::Localize("/a/b"), "/a/b", "Localize Unix 恒等");
    CheckEq(fp::Localize(""), "", "Localize 空串");

    // IsLocal：与 Go unixIsLocal 的判据逐项对齐。
    Check(!fp::IsLocal(""), "IsLocal 空串为 false");
    Check(!fp::IsLocal("/a"), "IsLocal 绝对路径为 false");
    Check(!fp::IsLocal(".."), "IsLocal('..') 为 false");
    Check(!fp::IsLocal("../a"), "IsLocal('../a') 为 false");
    Check(!fp::IsLocal("a/../../b"), "IsLocal('a/../../b') 为 false");
    Check(fp::IsLocal("."), "IsLocal('.') 为 true");
    Check(fp::IsLocal("a"), "IsLocal('a') 为 true");
    Check(fp::IsLocal("a/b"), "IsLocal('a/b') 为 true");
    Check(fp::IsLocal("./a"), "IsLocal('./a') 为 true");
    Check(fp::IsLocal("a/../b"), "IsLocal('a/../b') 为 true");
    Check(fp::IsLocal("a/b/.."), "IsLocal('a/b/..') 为 true");

    // 真实场景：遍历 PATH 段并判断每个相对项是否可安全 Join 到安装根。
    {
        const std::vector<std::string> entries =
            fp::SplitList("/usr/local/bin:/usr/bin:relative/bin:../escape");
        Check(entries.size() == 4, "PATH 解析段数");
        static const bool kExpected[] = {false, false, true, false};
        for (std::size_t i = 0; i < entries.size(); ++i) {
            Check(fp::IsLocal(entries[i]) == kExpected[i],
                  "PATH 段的 IsLocal 判定");
        }
        CheckEq(fp::Join("/install", "relative/bin"), "/install/relative/bin",
                "IsLocal 的 Join 场景");
    }
}

// ---------------------------------------------------------------------------
// 词法函数：Linux 上与 path 完全一致
// ---------------------------------------------------------------------------

void TestLexicalDelegation() {
    Check(go2cpp::path::Filepath::Separator == '/', "Linux 分隔符应为 /");
    Check(go2cpp::path::Filepath::ListSeparator == ':', "Linux 列表分隔符应为 :");

    static const char* const kPaths[] = {
        "", "/", "a/b", "a//b/./c/../d", "../a", "/a/../../b",
        "目录/文件.txt", "a\\b/c",
    };
    for (const char* p : kPaths) {
        CheckEq(go2cpp::path::Filepath::Clean(p), go2cpp::path::Clean(p),
                "Filepath::Clean 与 path::Clean 不一致", p);
        CheckEq(go2cpp::path::Filepath::Base(p), go2cpp::path::Base(p),
                "Filepath::Base", p);
        CheckEq(go2cpp::path::Filepath::Dir(p), go2cpp::path::Dir(p),
                "Filepath::Dir", p);
        CheckEq(go2cpp::path::Filepath::Ext(p), go2cpp::path::Ext(p),
                "Filepath::Ext", p);
        const auto [fd, ff] = go2cpp::path::Filepath::Split(p);
        const auto [pd, pf] = go2cpp::path::Split(p);
        Check(fd == pd && ff == pf, "Filepath::Split");
        Check(go2cpp::path::Filepath::IsAbs(p) == go2cpp::path::IsAbs(p),
              "Filepath::IsAbs");
    }

    CheckEq(go2cpp::path::Filepath::Join("a", "", "b"), "a/b",
            "Filepath::Join");
    CheckEq(go2cpp::path::Filepath::Join(), "", "Filepath::Join 空参数");
    CheckEq(go2cpp::path::Filepath::Join("", ""), "", "Filepath::Join 全空");
    CheckEq(go2cpp::path::Filepath::Join(std::vector<std::string>{"a", "b"}),
            "a/b", "Filepath::Join vector");

    Check(go2cpp::path::Filepath::Match("*.cpp", "a.cpp"), "Filepath::Match");
    Check(!go2cpp::path::Filepath::Match("a*b", "a/b"),
          "Filepath::Match 不跨分隔符");
    Check(go2cpp::path::Filepath::MatchChecked("[", "a").bad_pattern,
          "Filepath::MatchChecked 非法模式");
}

// ---------------------------------------------------------------------------
// 场景 1：配置文件路径拼接
// ---------------------------------------------------------------------------

void ScenarioConfigPath() {
    namespace fp = go2cpp::path::Filepath;
    const std::string base = "/etc/go2cpp";
    const std::string full = fp::Join(base, "conf", "app.ini");
    CheckEq(full, "/etc/go2cpp/conf/app.ini", "场景1 Join 配置路径");
    CheckEq(fp::Clean(full + "/./"), "/etc/go2cpp/conf/app.ini",
            "场景1 Clean 配置路径");
    CheckEq(fp::Base(full), "app.ini", "场景1 Base");
    CheckEq(fp::Dir(full), "/etc/go2cpp/conf", "场景1 Dir");
    CheckEq(fp::Ext(full), ".ini", "场景1 Ext");
    const auto [dir, file] = fp::Split(full);
    CheckEq(dir, "/etc/go2cpp/conf/", "场景1 Split.dir");
    CheckEq(file, "app.ini", "场景1 Split.file");
    Check(fp::IsAbs(full), "场景1 配置路径应为绝对路径");

    // 相对 base + 空元素 + 重复斜杠 + `..` 回退。
    CheckEq(fp::Join("config", "", "conf//", "../conf/app.ini"),
            "config/conf/app.ini", "场景1 相对 base 拼接");
    CheckEq(fp::Join(base, ""), base, "场景1 空元素被忽略");
    CheckEq(fp::Join("", ""), "", "场景1 全空仍为空串");
}

// ---------------------------------------------------------------------------
// 场景 2：相对路径转绝对
// ---------------------------------------------------------------------------

void ScenarioAbs() {
    namespace fp = go2cpp::path::Filepath;
    std::string out;
    std::string error;

    Check(fp::Abs("/a/./b/../c", &out, &error), "场景2 Abs 绝对路径应成功");
    CheckEq(out, "/a/c", "场景2 Abs 绝对路径 Clean");

    Check(fp::Abs("rel/../x", &out, &error), "场景2 Abs 相对路径应成功");
    std::string cwd;
    {
        std::error_code ec;
        cwd = std::filesystem::current_path(ec).string();
        Check(!ec, "场景2 读取 cwd");
    }
    CheckEq(out, fp::Join(cwd, "x"), "场景2 Abs = Join(cwd, Clean)");

    Check(fp::Abs("", &out, &error), "场景2 Abs 空串应成功");
    CheckEq(out, fp::Clean(cwd), "场景2 Abs 空串 = Clean(cwd)");

    Check(fp::Abs("../a", &out, &error), "场景2 Abs .. 前缀");
    CheckEq(out, fp::Join(cwd, "../a"), "场景2 Abs .. 前缀拼接");
    Check(out.find("/../") == std::string::npos,
          "场景2 Abs 结果必须是规范化的");
}

// ---------------------------------------------------------------------------
// 场景 2b：中文工作目录（Windows 形如 C:\用户\测试，Linux 形如 /home/用户/测试）
// ---------------------------------------------------------------------------
//
// 验收点：Abs 必须用 UTF-16 取 cwd 再转 UTF-8，不能走 ANSI 代码页。否则中文
// 目录名会变成乱码，把这个字符串再交给文件系统就打不开同一个文件。
void ScenarioAbsNonAsciiCwd() {
    namespace fp = go2cpp::path::Filepath;

    const std::string chinese_dir = Root() + "/用户/测试";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(chinese_dir), ec);
    Check(!ec, "场景2b 创建中文目录");
    WriteFileUtf8(chinese_dir + "/文件.txt", "utf8-path");

    // 保存并切换到中文目录；结束时无条件恢复，避免影响后续场景。
    const std::filesystem::path previous = std::filesystem::current_path(ec);
    Check(!ec, "场景2b 保存当前目录");
    std::filesystem::current_path(std::filesystem::u8path(chinese_dir), ec);
    Check(!ec, "场景2b 切换到中文目录");

    std::string out;
    std::string error;
    Check(fp::Abs("文件.txt", &out, &error), "场景2b 中文 cwd 下 Abs 应成功");
    Check(IsValidUtf8(out), "场景2b Abs 输出必须是合法 UTF-8");
    Check(out.find("用户") != std::string::npos,
          "场景2b Abs 输出必须保留中文目录名「用户」");
    Check(out.find("测试") != std::string::npos,
          "场景2b Abs 输出必须保留中文目录名「测试」");
    Check(out.find("文件.txt") != std::string::npos,
          "场景2b Abs 输出必须保留中文文件名");

    // 往返 1：把 Abs 返回的 UTF-8 字节直接交给文件系统，必须能找到刚写的文件。
    std::error_code exists_ec;
    Check(std::filesystem::exists(std::filesystem::u8path(out), exists_ec) &&
              !exists_ec,
          "场景2b Abs 结果必须能按 UTF-8 往返访问");

    // 往返 2：绝对路径再 Abs 一次必须幂等（Clean 后不变）。
    std::string again;
    Check(fp::Abs(out, &again, &error), "场景2b 绝对路径再 Abs 应成功");
    CheckEq(again, out, "场景2b Abs 必须幂等");

    // 往返 3：cwd 本身 + Join 还原同一条路径。
    std::string cwd_abs;
    Check(fp::Abs("", &cwd_abs, &error), "场景2b Abs 空串取中文 cwd");
    CheckEq(fp::Join(cwd_abs, "文件.txt"), out, "场景2b Abs = Join(cwd, name)");
    Check(cwd_abs.find("用户") != std::string::npos, "场景2b cwd 含中文目录名");

    std::filesystem::current_path(previous, ec);
    Check(!ec, "场景2b 恢复原当前目录");
}

// ---------------------------------------------------------------------------
// 场景 2c：非 ASCII 扩展（emoji / 混合编码 / 超长路径，#25）
// ---------------------------------------------------------------------------
//
// 场景 2b 只覆盖中文（3 字节 UTF-8）。这里补三类更严的输入：
//   - emoji（4 字节 UTF-8，最容易被 ANSI / UCS-2 转换截断成乱码）；
//   - 混合编码（中文 + 日文 + 希腊 + 拉丁重音 + emoji 同段）；
//   - 超长路径（>1000 字节，验证 Clean/Abs/Join 不截断）。
void ScenarioAbsNonAsciiExtended() {
    namespace fp = go2cpp::path::Filepath;

    std::error_code ec;
    const std::filesystem::path previous = std::filesystem::current_path(ec);
    Check(!ec, "场景2c 保存当前目录");

    // --- 2c-1：emoji 目录 + 文件名（真实文件系统往返）---
    const std::string emoji_dir = Root() + "/emoji/😀🚀";
    std::filesystem::create_directories(std::filesystem::u8path(emoji_dir), ec);
    Check(!ec, "场景2c 创建 emoji 目录");
    WriteFileUtf8(emoji_dir + "/数据😀.txt", "emoji");

    std::filesystem::current_path(std::filesystem::u8path(emoji_dir), ec);
    Check(!ec, "场景2c 切换到 emoji 目录");

    std::string out;
    std::string error;
    Check(fp::Abs("数据😀.txt", &out, &error), "场景2c emoji cwd 下 Abs 应成功");
    Check(IsValidUtf8(out), "场景2c emoji 路径必须是合法 UTF-8");
    Check(out.find("😀") != std::string::npos,
          "场景2c Abs 必须保留 emoji 目录名");
    Check(out.find("数据😀.txt") != std::string::npos,
          "场景2c Abs 必须保留 emoji 文件名");
    std::error_code emoji_ec;
    const bool emoji_roundtrip =
        std::filesystem::exists(std::filesystem::u8path(out), emoji_ec) &&
        !emoji_ec;
    Check(emoji_roundtrip, "场景2c emoji Abs 结果必须能按 UTF-8 往返访问");

    // 绝对路径再 Abs 幂等（emoji 字节不得被改写）。
    std::string again;
    Check(fp::Abs(out, &again, &error), "场景2c emoji 绝对路径再 Abs 应成功");
    CheckEq(again, out, "场景2c emoji Abs 必须幂等");

    std::filesystem::current_path(previous, ec);
    Check(!ec, "场景2c 恢复原当前目录");

    // --- 2c-2：混合编码同段（中文/日文/希腊/拉丁重音/emoji）---
    const std::string mixed = "中文-日本語-αβγ-naïve-😀";
    const std::string mixed_dir = Root() + "/mixed/" + mixed;
    std::filesystem::create_directories(std::filesystem::u8path(mixed_dir), ec);
    Check(!ec, "场景2c 创建混合编码目录");
    WriteFileUtf8(mixed_dir + "/" + mixed + ".txt", "mixed");

    std::string mixed_abs;
    Check(fp::Abs(mixed_dir + "/" + mixed + ".txt", &mixed_abs, &error),
          "场景2c 混合编码 Abs 应成功");
    Check(IsValidUtf8(mixed_abs), "场景2c 混合编码路径必须是合法 UTF-8");
    // 字节级保真：每个片段都必须原样出现在结果里。
    Check(mixed_abs.find("中文") != std::string::npos, "混合编码保留中文");
    Check(mixed_abs.find("日本語") != std::string::npos, "混合编码保留日文");
    Check(mixed_abs.find("αβγ") != std::string::npos, "混合编码保留希腊字母");
    Check(mixed_abs.find("naïve") != std::string::npos, "混合编码保留重音拉丁");
    Check(mixed_abs.find("😀") != std::string::npos, "混合编码保留 emoji");
    std::error_code mixed_ec;
    const bool mixed_roundtrip =
        std::filesystem::exists(std::filesystem::u8path(mixed_abs), mixed_ec) &&
        !mixed_ec;
    Check(mixed_roundtrip, "场景2c 混合编码路径必须能按 UTF-8 往返访问");

    // Rel 对混合编码必须字节保真（不能做任何编码转换）。
    std::string mixed_rel;
    Check(fp::Rel(Root(), mixed_abs, &mixed_rel, &error),
          "场景2c 混合编码 Rel 应成功");
    CheckEq(mixed_rel, "mixed/" + mixed + "/" + mixed + ".txt",
            "场景2c Rel 保留混合编码字节");

    // --- 2c-3：超长路径（纯字符串算法，>1000 字节）---
    std::string deep_relative;
    for (int i = 0; i < 60; ++i) {
        deep_relative += "目录" + std::to_string(i) + "_";
        deep_relative.append(16, static_cast<char>('a' + (i % 26)));
        deep_relative += "/";
    }
    deep_relative += "leaf.txt";
    std::string deep_abs;
    Check(fp::Abs(deep_relative, &deep_abs, &error),
          "场景2c 超长相对路径 Abs 应成功");
    Check(IsValidUtf8(deep_abs), "场景2c 超长路径必须是合法 UTF-8");
    Check(deep_abs.size() > 1000, "场景2c 超长路径长度应 > 1000 字节");
    Check(deep_abs.size() >= deep_relative.size(),
          "场景2c 超长路径不得被截断");
    Check(fp::Clean(deep_abs).size() == deep_abs.size(),
          "场景2c 超长路径 Clean 不得丢末尾");

#if !defined(_WIN32)
    // Linux 真实文件系统：24 层 × 约 49 字节 ≈ 1.2KB，验证内核写读不截断。
    // Windows 受 MAX_PATH=260 限制，真实目录部分跳过（纯算法部分两平台都跑）。
    std::string deep_real = Root() + "/deep";
    for (int i = 0; i < 24; ++i) {
        deep_real += "/";
        deep_real.append(48, static_cast<char>('a' + (i % 26)));
    }
    std::filesystem::create_directories(std::filesystem::u8path(deep_real), ec);
    Check(!ec, "场景2c 创建超长真实目录");
    if (!ec) {
        WriteFileUtf8(deep_real + "/leaf.txt", "deep");
        std::string real_abs;
        Check(fp::Abs(deep_real + "/leaf.txt", &real_abs, &error),
              "场景2c 超长真实路径 Abs 应成功");
        std::error_code real_ec;
        Check(std::filesystem::exists(std::filesystem::u8path(real_abs),
                                      real_ec) &&
                  !real_ec,
              "场景2c 超长真实路径必须能访问");
    }
#endif

    std::printf(
        "[场景2c] emoji=%s mixed=%s long_len=%zu real_deep=%s\n",
        emoji_roundtrip ? "ok" : "FAIL", mixed_roundtrip ? "ok" : "FAIL",
        deep_abs.size(),
#if defined(_WIN32)
        "skip(MAX_PATH)"
#else
        "ok"
#endif
    );
}

// ---------------------------------------------------------------------------
// 场景 3：两路径的相对关系
// ---------------------------------------------------------------------------

void ScenarioRel() {
    namespace fp = go2cpp::path::Filepath;
    struct RelCase final {
        const char* base;
        const char* target;
        const char* expected;  // nullptr 表示应失败
    };
    static const RelCase kCases[] = {
        {"/a/b", "/a/b", "."},
        {"/a/b", "/a/b/c", "c"},
        {"/a/b", "/a/c", "../c"},
        {"/a/b", "/a", ".."},
        {"/a/b", "/x/y", "../../x/y"},
        {"/", "/a/b", "a/b"},
        {"a/b", "a/b/c", "c"},
        {"a/b", "a/c", "../c"},
        {"a", "a/b", "b"},
        {".", "a/b", "a/b"},
        {"../a", "../a/b", "b"},
        {"/a/b", "/a/b/../c", "../c"},
        {"a/b", "/a/b", nullptr},
        {"../a", "a/b", nullptr},
        {"/a/b", "../a", nullptr},
    };
    for (const RelCase& test : kCases) {
        std::string out;
        std::string error;
        const bool ok = fp::Rel(test.base, test.target, &out, &error);
        if (test.expected == nullptr) {
            Check(!ok, "场景3 Rel 应失败");
            Check(!error.empty(), "场景3 Rel 失败时必须写诊断");
            continue;
        }
        Check(ok, "场景3 Rel 应成功");
        if (!ok) {
            std::fprintf(stderr, "  base=%s target=%s error=%s\n", test.base,
                         test.target, error.c_str());
            continue;
        }
        CheckEq(out, test.expected, "场景3 Rel 结果",
                std::string(test.base) + " -> " + test.target);
        // 核心不变量：Join(base, Rel(base,target)) == Clean(target)
        CheckEq(fp::Join(test.base, out), fp::Clean(test.target),
                "场景3 Rel 拼接不变量");
    }
}

// ---------------------------------------------------------------------------
// 场景 4：遍历目录树
// ---------------------------------------------------------------------------

void ScenarioWalk() {
    namespace fp = go2cpp::path::Filepath;
    const std::string root = Under("walk");
    MakeDir(root + "/a_dir/nested");
    MakeDir(root + "/b_dir");
    WriteFile(root + "/a_dir/a1.txt", "1");
    WriteFile(root + "/a_dir/a2.txt", "22");
    WriteFile(root + "/a_dir/nested/n1.txt", "333");
    WriteFile(root + "/b_dir/b1.txt", "4444");
    WriteFile(root + "/c.txt", "55555");
    MakeSymlink("a_dir", root + "/link_to_a");

    struct Visit final {
        std::string path;
        int depth;
        bool is_dir;
        bool is_link;
        bool is_regular;
        std::uintmax_t size;
        int error_code;
    };
    std::vector<Visit> visits;
    const auto callback = [&visits, &root](const std::string& path,
                                           const fp::WalkInfo& info,
                                           int error_code) {
        int depth = 0;
        if (path.size() > root.size()) {
            for (std::size_t i = root.size(); i < path.size(); ++i) {
                if (path[i] == '/') {
                    ++depth;
                }
            }
        }
        visits.push_back(Visit{path, depth, info.is_dir, info.is_symlink,
                               info.is_regular, info.size, error_code});
        return fp::WalkAction::Continue;
    };

    std::string error;
    Check(fp::Walk(root, callback, &error), "场景4 Walk 应成功");
    Check(visits.size() == 10, "场景4 Walk 条目数应为 10（含根）");

    static const char* const kExpected[] = {
        "",
        "/a_dir",
        "/a_dir/a1.txt",
        "/a_dir/a2.txt",
        "/a_dir/nested",
        "/a_dir/nested/n1.txt",
        "/b_dir",
        "/b_dir/b1.txt",
        "/c.txt",
        "/link_to_a",
    };
    for (std::size_t i = 0; i < visits.size() && i < 10; ++i) {
        CheckEq(visits[i].path, root + kExpected[i], "场景4 Walk 顺序");
        Check(visits[i].error_code == 0, "场景4 Walk 不应有错误");
    }
    if (visits.size() == 10) {
        static const int kDepths[] = {0, 1, 2, 2, 2, 3, 1, 2, 1, 1};
        for (std::size_t i = 0; i < 10; ++i) {
            Check(visits[i].depth == kDepths[i], "场景4 Walk 深度");
        }
        Check(visits[0].is_dir, "场景4 根应为目录");
        Check(visits[2].is_regular && visits[2].size == 1,
              "场景4 a1.txt 应为普通文件且 size=1");
        Check(visits[9].is_link && !visits[9].is_dir,
              "场景4 符号链接应作为链接条目回调、不跟随");
        Check(!visits[6].is_link, "场景4 b_dir 不是链接");
    }
    for (const Visit& visit : visits) {
        Check(visit.path.find("link_to_a/") == std::string::npos,
              "场景4 Walk 不能跟进符号链接");
    }

    // SkipDir：跳过 a_dir 子树。
    std::vector<std::string> skipped;
    fp::Walk(root, [&skipped](const std::string& path, const fp::WalkInfo& info,
                              int) {
        skipped.push_back(path);
        return info.is_dir && path.size() > 0 &&
                       path.substr(path.size() - 5) == "a_dir"
                   ? fp::WalkAction::SkipDir
                   : fp::WalkAction::Continue;
    });
    Check(skipped.size() == 6, "场景4 SkipDir 后条目数应为 6");
    Check(std::find(skipped.begin(), skipped.end(),
                    root + "/a_dir/nested") == skipped.end(),
          "场景4 SkipDir 必须跳过子树");

    // SkipAll：只访问前 3 个条目。
    std::vector<std::string> stopped;
    fp::Walk(root, [&stopped](const std::string& path, const fp::WalkInfo&,
                              int) {
        stopped.push_back(path);
        return stopped.size() >= 3 ? fp::WalkAction::SkipAll
                                   : fp::WalkAction::Continue;
    });
    Check(stopped.size() == 3, "场景4 SkipAll 应立即结束");

    // 不存在的根：回调收到 ENOENT，Walk 本身仍返回 true（Go 语义）。
    int root_error = 0;
    std::size_t calls = 0;
    const bool walk_ok = fp::Walk(Under("no_such_dir"),
                                  [&root_error, &calls](const std::string&,
                                                        const fp::WalkInfo&,
                                                        int code) {
                                      ++calls;
                                      root_error = code;
                                      return fp::WalkAction::Continue;
                                  });
    Check(walk_ok, "场景4 根不存在时 Walk 仍返回 true");
    Check(calls == 1 && root_error == ENOENT,
          "场景4 根不存在时回调应收到 ENOENT");
}

// ---------------------------------------------------------------------------
// 场景 5：Glob 通配符展开
// ---------------------------------------------------------------------------

void ScenarioGlob() {
    namespace fp = go2cpp::path::Filepath;
    const std::string root = Under("glob");
    MakeDir(root + "/sub");
    WriteFile(root + "/main.cpp", "m");
    WriteFile(root + "/util.cpp", "u");
    WriteFile(root + "/notes.txt", "n");
    WriteFile(root + "/.hidden.cpp", "h");
    WriteFile(root + "/sub/impl.cpp", "i");
    WriteFile(root + "/sub/impl.h", "j");

    std::vector<std::string> matches;
    std::string error;
    Check(fp::Glob(root + "/*.cpp", &matches, &error), "场景5 Glob 单层应成功");
    const std::vector<std::string> expected_cpp = {
        root + "/.hidden.cpp", root + "/main.cpp", root + "/util.cpp"};
    Check(matches == expected_cpp, "场景5 Glob 单层结果/顺序");
    Check(matches.empty() || matches.front().find(root) == 0,
          "场景5 Glob 结果是完整路径");

    Check(fp::Glob(root + "/*/*.cpp", &matches, &error),
          "场景5 Glob 跨目录应成功");
    Check(matches == std::vector<std::string>{root + "/sub/impl.cpp"},
          "场景5 Glob 跨目录结果");

    Check(fp::Glob(root + "/sub/*.h", &matches, &error),
          "场景5 Glob 子目录头文件");
    Check(matches == std::vector<std::string>{root + "/sub/impl.h"},
          "场景5 Glob 子目录结果");

    Check(fp::Glob(root + "/nomatch*", &matches, &error),
          "场景5 Glob 无匹配应成功");
    Check(matches.empty(), "场景5 Glob 无匹配返回空列表");

    Check(fp::Glob(root + "/*", &matches, &error), "场景5 Glob *");
    Check(matches.size() == 5, "场景5 Glob * 应有 5 个条目");
    Check(std::is_sorted(matches.begin(), matches.end()),
          "场景5 Glob 结果按词典序");

    Check(!fp::Glob(root + "/[", &matches, &error),
          "场景5 Glob 非法模式应失败");
    Check(!error.empty(), "场景5 Glob 非法模式应写诊断");
    Check(matches.empty(), "场景5 Glob 失败时结果为空");
}

// ---------------------------------------------------------------------------
// 场景 6：静态文件服务器路径解析（目录穿越防护）
// ---------------------------------------------------------------------------

void ScenarioStaticServer() {
    namespace fp = go2cpp::path::Filepath;
    const std::string doc_root = "/srv/www";

    struct Request final {
        const char* raw_path;
        bool expected_allowed;
        const char* expected_path;
    };
    static const Request kRequests[] = {
        {"/index.html", true, "/srv/www/index.html"},
        {"/static/app.js", true, "/srv/www/static/app.js"},
        {"/static/../secret.txt", false, "/srv/www/secret.txt"},
        {"../etc/passwd", false, "/srv/etc/passwd"},
        {"/static//./app.js", true, "/srv/www/static/app.js"},
    };
    for (const Request& request : kRequests) {
        const std::string cleaned = fp::Clean(request.raw_path);
        const std::string joined = fp::Join(doc_root, cleaned);
        std::string relative;
        std::string error;
        bool inside = false;
        if (fp::Rel(doc_root, joined, &relative, &error)) {
            inside = fp::Clean(relative) != ".." &&
                     fp::Clean(relative).rfind("../", 0) != 0;
        }
        // 只允许 .html/.js/.css 等静态资源（对文件名匹配，不是整条路径）。
        const std::string base = fp::Base(joined);
        const bool extension_ok = fp::Match("*.html", base) ||
                                  fp::Match("*.js", base) ||
                                  fp::Match("*.css", base);
        const bool allowed = inside && extension_ok;
        Check(allowed == request.expected_allowed, "场景6 静态资源放行判断");
        CheckEq(joined, request.expected_path, "场景6 解析后的文件路径");
    }

    // 典型穿越：不带前导 / 的 `../etc/passwd` 会把根拼到 /srv/etc/passwd，
    // Rel 给出以 `..` 开头的相对路径，调用方据此拒绝。
    std::string relative;
    std::string error;
    const std::string escaped = fp::Join(doc_root, "../etc/passwd");
    CheckEq(escaped, "/srv/etc/passwd", "场景6 穿越拼接结果");
    Check(fp::Rel(doc_root, escaped, &relative, &error),
          "场景6 Rel 跨根仍可给出相对路径");
    Check(relative == "../etc/passwd", "场景6 跨根相对路径应以 .. 开头");
    Check(relative.rfind("../", 0) == 0, "场景6 穿越必须可被识别");
}

// ---------------------------------------------------------------------------
// 场景 7：EvalSymlinks
// ---------------------------------------------------------------------------

void ScenarioEvalSymlinks() {
    namespace fp = go2cpp::path::Filepath;
    const std::string root = Under("links");
    MakeDir(root + "/real");
    WriteFile(root + "/real/file.txt", "payload");
    MakeSymlink("real", root + "/link1");
    MakeSymlink("link1", root + "/link2");
    MakeSymlink(root + "/real", root + "/abs_link");
    MakeSymlink("missing_target", root + "/dangling");
    MakeSymlink("self_loop", root + "/self_loop");

    const std::string canonical_root = CanonicalRoot() + "/links";
    std::string out;
    std::string error;

    Check(fp::EvalSymlinks(root + "/link2/file.txt", &out, &error),
          "场景7 相对链接链应成功");
    CheckEq(out, canonical_root + "/real/file.txt", "场景7 相对链接链结果");

    Check(fp::EvalSymlinks(root + "/abs_link/file.txt", &out, &error),
          "场景7 绝对链接应成功");
    CheckEq(out, canonical_root + "/real/file.txt", "场景7 绝对链接结果");

    Check(fp::EvalSymlinks(root + "/real/file.txt", &out, &error),
          "场景7 普通路径应成功");
    CheckEq(out, canonical_root + "/real/file.txt", "场景7 普通路径结果");

    Check(!fp::EvalSymlinks(root + "/dangling", &out, &error),
          "场景7 悬空链接应失败");
    Check(!error.empty(), "场景7 悬空链接应写诊断");

    Check(!fp::EvalSymlinks(root + "/self_loop", &out, &error),
          "场景7 自环链接应因超过 255 层失败");
    Check(error.find("255") != std::string::npos,
          "场景7 自环错误信息应提到 255");

    Check(!fp::EvalSymlinks(Under("no/such/file"), &out, &error),
          "场景7 不存在路径应失败");
}

}  // namespace

int main() {
    std::printf("=== go2cpp::path::Filepath 测试 ===\n");

    std::error_code ec;
    std::filesystem::remove_all(Root(), ec);  // 清掉上次异常退出残留
    MakeDir(Root());

    TestLexicalDelegation();
    TestSplitListVolumeSlashLocalize();
    ScenarioConfigPath();
    ScenarioAbs();
    ScenarioAbsNonAsciiCwd();
    ScenarioAbsNonAsciiExtended();
    ScenarioRel();
    ScenarioWalk();
    ScenarioGlob();
    ScenarioStaticServer();
    ScenarioEvalSymlinks();

    std::filesystem::remove_all(Root(), ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "[filepath] failures=%d\n", g_failures);
        return 1;
    }
    std::printf("[filepath] all checks passed\n");
    return 0;
}
