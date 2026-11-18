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

#include "../common/temp_dir.hpp"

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

/// 平台路径分隔符（Linux `/`，Windows `\`），与 `Filepath::Separator` 同源。
constexpr char kSep = go2cpp::path::Filepath::Separator;

/// 把按 POSIX 写法（`/`）书写的路径/期望值转成当前平台形式。
///
/// @details Windows 上 `Filepath` 的分隔符是 `\`（Go `path/filepath` 亦然），
///          因此测试里的**期望值**必须经本函数转换；**不能**反过来把实现
///          统一成 `/`，那是在制造跨平台差异。
std::string Nat(std::string text) {
#if defined(_WIN32)
    for (char& c : text) {
        if (c == '/') {
            c = kSep;
        }
    }
#endif
    return text;
}

/// 当前平台的根前缀：Windows 形如 `E:`，Linux 为空串。
std::string Drive() {
#if defined(_WIN32)
    static const std::string drive = [] {
        std::error_code ec;
        const auto root = std::filesystem::current_path(ec).root_name();
        return ec ? std::string{} : root.string();
    }();
    return drive;
#else
    return {};
#endif
}

/// 把 POSIX 绝对路径（`/etc/x`）变成当前平台的绝对路径（Windows 补盘符）。
std::string WithDrive(const std::string& posix_abs) {
    return Drive() + posix_abs;
}

/// 测试根目录：进程内唯一、且**可写**的临时目录。
///
/// @details 走 `go2cpp_test::MakeTempDir` 的回退链（GO2CPP_TEST_TMP → 当前
///          目录 → GetTempPathA）：DSH 沙箱把 %TEMP%（Medium 完整性）对低
///          完整性进程设为不可写，直接拼系统临时目录 API 会让后续
///          mkdir / chdir 全部 EACCES。空串表示三条回退都不可写，调用方
///          必须打印 `[skip]` 并跳过依赖文件系统的用例，不得继续断言。
///          static 保证整个进程只创建一次（多次调用返回同一路径）。
const std::string& Root() {
    static const std::string root = go2cpp_test::MakeTempDir("filepath");
    return root;
}

std::string Under(const std::string& relative) {
    return Nat(Root() + "/" + relative);
}

/// 环境不可用（临时目录/子目录创建或 chdir 失败）时打印 `[skip]`。
///
/// @details 这些失败来自沙箱/文件系统能力，不是被测逻辑；用 Check 记成
///          FAILED 等于把环境问题伪装成逻辑失败。调用方打印后必须跳过
///          当前用例，不得拿空路径/失败路径继续断言。
void Skip(const char* scenario, const char* reason) {
    std::printf("[skip] %s: %s\n", scenario, reason);
    std::fflush(stdout);
}

/// 创建目录树；失败返回 false（调用方 Skip 后跳过用例）。
/// @param path [in] 可能是 UTF-8 中文/emoji 路径，统一走 u8path。
bool TryMakeDirs(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path native = std::filesystem::u8path(path);
    std::filesystem::create_directories(native, ec);
    return !ec || std::filesystem::is_directory(native);
}

/// 写文件；失败返回 false（调用方 Skip 后跳过用例）。
bool TryWriteFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    return out.good();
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
/// @return false 表示写失败（调用方 Skip 后跳过用例）。
bool TryWriteFileUtf8(const std::string& utf8_path,
                      const std::string& content) {
    std::ofstream out(std::filesystem::u8path(utf8_path),
                      std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    return out.good();
}

/// 创建符号链接；失败返回 false（调用方 Skip 后跳过用例）。
bool TryMakeSymlink(const std::string& target, const std::string& link) {
#if defined(_WIN32)
    // Windows 没有 symlink(2)：std::filesystem::create_symlink 底层走
    // CreateSymbolicLinkW（创建目录符号链接需要开发者模式/管理员权限）。
    // _unlink 是 MSVC 的 POSIX 旧名，避免 C4996 警告。
    ::_unlink(link.c_str());
    std::error_code error;
    std::filesystem::create_symlink(target, link, error);
    return !error;
#else
    ::unlink(link.c_str());
    return ::symlink(target.c_str(), link.c_str()) == 0;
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

/// 当前平台的列表分隔符（Linux `:`，Windows `;`）。
std::string ListSep() {
    return std::string(1, go2cpp::path::Filepath::ListSeparator);
}

void TestSplitListVolumeSlashLocalize() {
    namespace fp = go2cpp::path::Filepath;

    // SplitList：按**平台**列表分隔符拆分（Windows `;`，Linux `:`）。
    // 注意：先检查 size 再索引——此前直接写 list[1]/list[3]，在 Windows 上
    // 只拆出 1 段时是越界读（UB），实测会把进程打成 0xC0000005。
    {
        const std::string ls = ListSep();
        const std::vector<std::string> list =
            fp::SplitList("/bin" + ls + "/usr/bin" + ls + ls + "/opt/x");
        Check(list.size() == 4, "SplitList 段数");
        if (list.size() == 4) {
            CheckEq(list[0], "/bin", "SplitList[0]");
            CheckEq(list[1], "/usr/bin", "SplitList[1]");
            CheckEq(list[2], "", "SplitList[2] 空段");
            CheckEq(list[3], "/opt/x", "SplitList[3]");
        }
        Check(fp::SplitList("").empty(), "SplitList 空串应为空列表");
        const std::vector<std::string> single = fp::SplitList("/only");
        Check(single.size() == 1 && single[0] == "/only", "SplitList 单段");
        const std::vector<std::string> two_empty = fp::SplitList(ls);
        Check(two_empty.size() == 2, "SplitList(单分隔符) 应为两个空段");
        if (two_empty.size() == 2) {
            Check(two_empty[0].empty() && two_empty[1].empty(),
                  "SplitList(单分隔符) 两段都为空");
        }
        // 平台对照：另一个平台的列表分隔符只是普通字符，不能拆开。
        const char foreign = (fp::ListSeparator == ':') ? ';' : ':';
        const std::string foreign_input = std::string("/a") + foreign + "/b";
        const std::vector<std::string> foreign_list =
            fp::SplitList(foreign_input);
        Check(foreign_list.size() == 1, "非本平台列表分隔符不应拆分");
        if (foreign_list.size() == 1) {
            CheckEq(foreign_list[0], foreign_input,
                    "非本平台列表分隔符应原样保留");
        }
    }

    // VolumeName：Windows 认盘符/UNC，Unix 恒为空。
#if defined(_WIN32)
    CheckEq(fp::VolumeName("C:/x"), "C:", "VolumeName 盘符");
    CheckEq(fp::VolumeName("C:\\x"), "C:", "VolumeName 盘符（反斜杠）");
    CheckEq(fp::VolumeName("\\\\host\\share\\x"), "\\\\host\\share",
            "VolumeName UNC");
    CheckEq(fp::VolumeName("a/b"), "", "VolumeName 相对路径");
#else
    CheckEq(fp::VolumeName("/a/b"), "", "VolumeName 绝对路径");
    CheckEq(fp::VolumeName("C:/x"), "", "VolumeName 盘符（Unix 不认）");
#endif
    CheckEq(fp::VolumeName(""), "", "VolumeName 空串");

    // ToSlash / FromSlash / Localize：按平台语义。
#if defined(_WIN32)
    CheckEq(fp::ToSlash("a\\b/c"), "a/b/c", "ToSlash Windows");
    CheckEq(fp::FromSlash("a/b\\c"), "a\\b\\c", "FromSlash Windows");
    CheckEq(fp::Localize("C:\\x\\y"), "\\x\\y", "Localize Windows 去盘符");
#else
    CheckEq(fp::ToSlash("a\\b/c"), "a\\b/c", "ToSlash Unix 恒等");
    CheckEq(fp::FromSlash("a\\b/c"), "a\\b/c", "FromSlash Unix 恒等");
    CheckEq(fp::Localize("/a/b"), "/a/b", "Localize Unix 恒等");
#endif
    CheckEq(fp::Localize(""), "", "Localize 空串");

    // IsLocal：与 Go 的 `unixIsLocal` 判据逐项对齐；Windows 上 IsAbs 另有一套
    // 语义（无盘符的 `/a` 不算绝对），因此单列。
    Check(!fp::IsLocal(""), "IsLocal 空串为 false");
#if defined(_WIN32)
    Check(fp::IsLocal("/a"), "Windows 上无盘符 /a 不是绝对路径，IsLocal 为 true");
#else
    Check(!fp::IsLocal("/a"), "IsLocal 绝对路径为 false");
#endif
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
        const std::string ls = ListSep();
        const std::vector<std::string> entries = fp::SplitList(
            "/usr/local/bin" + ls + "/usr/bin" + ls + "relative/bin" + ls +
            "../escape");
        Check(entries.size() == 4, "PATH 解析段数");
#if defined(_WIN32)
        // Windows 上 `/usr/...` 没有盘符，IsAbs 为 false → IsLocal 为 true。
        static const bool kExpected[] = {true, true, true, false};
#else
        static const bool kExpected[] = {false, false, true, false};
#endif
        for (std::size_t i = 0; i < entries.size() && i < 4; ++i) {
            Check(fp::IsLocal(entries[i]) == kExpected[i],
                  "PATH 段的 IsLocal 判定");
        }
        const std::string install = WithDrive("/install");
        CheckEq(fp::Join(install, "relative/bin"),
                Nat(WithDrive("/install/relative/bin")),
                "IsLocal 的 Join 场景");
    }
}

// ---------------------------------------------------------------------------
// 词法函数：Linux 与 path 完全一致；Windows 用 filepath 自己的语义
// ---------------------------------------------------------------------------

void TestLexicalDelegation() {
    namespace fp = go2cpp::path::Filepath;
    Check(fp::Separator == kSep, "路径分隔符应为平台值");
#if defined(_WIN32)
    Check(fp::ListSeparator == ';', "列表分隔符应为 ;");
#else
    Check(fp::ListSeparator == ':', "列表分隔符应为 :");
#endif

    static const char* const kPaths[] = {
        "", "/", "a/b", "a//b/./c/../d", "../a", "/a/../../b",
        "目录/文件.txt", "a\\b/c",
    };
#if defined(_WIN32)
    // Windows：`filepath` 的分隔符是 `\`，与 `path` 的 `/` **有意不同**
    // （Go 在 Windows 上也是这样，不是缺陷）。这里按 Go `filepath` 语义
    // 写死期望值，并额外验证 Clean 的幂等性与「不产生重复分隔符」。
    struct WinCase final {
        const char* input;
        const char* clean;
        const char* base;
        const char* dir;
    };
    static const WinCase kWins[] = {
        {"", ".", ".", "."},
        {"/", "\\", "\\", "\\"},
        {"a/b", "a\\b", "b", "a"},
        {"a//b/./c/../d", "a\\b\\d", "d", "a\\b"},
        {"../a", "..\\a", "a", ".."},
        {"/a/../../b", "\\b", "b", "\\"},
        {"目录/文件.txt", "目录\\文件.txt", "文件.txt", "目录"},
        {"a\\b/c", "a\\b\\c", "c", "a\\b"},
    };
    for (const WinCase& c : kWins) {
        CheckEq(fp::Clean(c.input), c.clean, "Windows Clean 语义", c.input);
        CheckEq(fp::Base(c.input), c.base, "Windows Base", c.input);
        CheckEq(fp::Dir(c.input), c.dir, "Windows Dir", c.input);
        const std::string once = fp::Clean(c.input);
        CheckEq(fp::Clean(once), once, "Windows Clean 必须幂等", c.input);
        Check(once.find("\\\\") == std::string::npos,
              "Windows Clean 不得留下重复分隔符");
    }
    Check(fp::IsAbs("C:/x"), "Windows IsAbs('C:/x')");
    Check(!fp::IsAbs("/x"),
          "Windows 无盘符 rooted 路径按 Go 语义不算绝对路径");
#else
    // Linux：`filepath` 转发 `path`，两者必须逐字节一致。
    for (const char* p : kPaths) {
        CheckEq(fp::Clean(p), go2cpp::path::Clean(p),
                "Filepath::Clean 与 path::Clean 不一致", p);
        CheckEq(fp::Base(p), go2cpp::path::Base(p), "Filepath::Base", p);
        CheckEq(fp::Dir(p), go2cpp::path::Dir(p), "Filepath::Dir", p);
        CheckEq(fp::Ext(p), go2cpp::path::Ext(p), "Filepath::Ext", p);
        const auto [fd, ff] = fp::Split(p);
        const auto [pd, pf] = go2cpp::path::Split(p);
        Check(fd == pd && ff == pf, "Filepath::Split");
        Check(fp::IsAbs(p) == go2cpp::path::IsAbs(p), "Filepath::IsAbs");
    }
#endif

    // Join：按平台分隔符拼接并 Clean；全空返回空串（不是 `.`）。
    CheckEq(fp::Join("a", "", "b"), Nat("a/b"), "Filepath::Join");
    CheckEq(fp::Join(), "", "Filepath::Join 空参数");
    CheckEq(fp::Join("", ""), "", "Filepath::Join 全空");
    CheckEq(fp::Join(std::vector<std::string>{"a", "b"}), Nat("a/b"),
            "Filepath::Join vector");
    CheckEq(fp::Join("a", "b", "c"), Nat("a/b/c"), "Filepath::Join 多段");
    // 不变量：Join 的结果等于「用平台分隔符拼起来再 Clean」。
    CheckEq(fp::Join("a", "..", "b"),
            fp::Clean(std::string("a") + kSep + ".." + kSep + "b"),
            "Filepath::Join 必须 Clean");

    // Match：`*` 不跨平台路径分隔符（Windows 上 `/` 不是 filepath 分隔符）。
    Check(fp::Match("*.cpp", "a.cpp"), "Filepath::Match");
    Check(!fp::Match("a*b", std::string("a") + kSep + "b"),
          "Filepath::Match 不跨分隔符");
#if defined(_WIN32)
    Check(fp::Match("a*b", "a/b"),
          "Windows 上 / 不是 filepath 分隔符，* 可以跨过");
#else
    Check(!fp::Match("a*b", "a/b"), "Unix 上 / 是分隔符");
#endif
    Check(fp::MatchChecked("[", "a").bad_pattern,
          "Filepath::MatchChecked 非法模式");
}

// ---------------------------------------------------------------------------
// 场景 1：配置文件路径拼接
// ---------------------------------------------------------------------------

void ScenarioConfigPath() {
    namespace fp = go2cpp::path::Filepath;
    const std::string base = WithDrive("/etc/go2cpp");
    const std::string full = fp::Join(base, "conf", "app.ini");
    CheckEq(full, Nat(WithDrive("/etc/go2cpp/conf/app.ini")),
            "场景1 Join 配置路径");
    CheckEq(fp::Clean(full + "/./"), Nat(WithDrive("/etc/go2cpp/conf/app.ini")),
            "场景1 Clean 配置路径");
    CheckEq(fp::Base(full), "app.ini", "场景1 Base");
    CheckEq(fp::Dir(full), Nat(WithDrive("/etc/go2cpp/conf")), "场景1 Dir");
    CheckEq(fp::Ext(full), ".ini", "场景1 Ext");
    const auto [dir, file] = fp::Split(full);
    CheckEq(dir, Nat(WithDrive("/etc/go2cpp/conf/")), "场景1 Split.dir");
    CheckEq(file, "app.ini", "场景1 Split.file");
    Check(fp::IsAbs(full), "场景1 配置路径应为绝对路径");

    // 相对 base + 空元素 + 重复斜杠 + `..` 回退。
    CheckEq(fp::Join("config", "", "conf//", "../conf/app.ini"),
            Nat("config/conf/app.ini"), "场景1 相对 base 拼接");
    // Join 会对结果做 Clean：Windows 上 base 里的 `/` 会变成 `\`，
    // 所以期望值必须过 Nat()，不能直接拿未 Clean 的 base 比。
    CheckEq(fp::Join(base, ""), Nat(base), "场景1 空元素被忽略");
    CheckEq(fp::Join("", ""), "", "场景1 全空仍为空串");
}

// ---------------------------------------------------------------------------
// 场景 2：相对路径转绝对
// ---------------------------------------------------------------------------

void ScenarioAbs() {
    namespace fp = go2cpp::path::Filepath;
    std::string out;
    std::string error;

    Check(fp::Abs(WithDrive("/a/./b/../c"), &out, &error),
          "场景2 Abs 绝对路径应成功");
    CheckEq(out, Nat(WithDrive("/a/c")), "场景2 Abs 绝对路径 Clean");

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
    Check(out.find(Nat("/../")) == std::string::npos,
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
    static const char* const kCase = "场景2b 中文 cwd";

    if (Root().empty()) {
        Skip(kCase, "临时根目录不可用（GO2CPP_TEST_TMP/当前目录/%TEMP%）");
        return;
    }
    const std::string chinese_dir = Root() + "/用户/测试";
    if (!TryMakeDirs(chinese_dir)) {
        Skip(kCase, "创建中文目录失败");
        return;
    }
    if (!TryWriteFileUtf8(chinese_dir + "/文件.txt", "utf8-path")) {
        Skip(kCase, "写 UTF-8 文件失败");
        return;
    }

    // 保存并切换到中文目录；环境失败时打印 [skip] 并跳过用例，
    // 不能拿一个没切换成功的 cwd 继续断言。
    std::error_code ec;
    const std::filesystem::path previous = std::filesystem::current_path(ec);
    if (ec) {
        Skip(kCase, "读取当前目录失败");
        return;
    }
    std::filesystem::current_path(std::filesystem::u8path(chinese_dir), ec);
    if (ec) {
        Skip(kCase, "切换到中文目录失败");
        std::error_code restore_ec;
        std::filesystem::current_path(previous, restore_ec);
        return;
    }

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
    if (ec) {
        Skip(kCase, "恢复原当前目录失败");
    }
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
    static const char* const kCase = "场景2c 非 ASCII 扩展";

    if (Root().empty()) {
        Skip(kCase, "临时根目录不可用（GO2CPP_TEST_TMP/当前目录/%TEMP%）");
        return;
    }
    std::error_code ec;
    const std::filesystem::path previous = std::filesystem::current_path(ec);
    if (ec) {
        Skip(kCase, "读取当前目录失败");
        return;
    }

    bool emoji_roundtrip = false;
    bool mixed_roundtrip = false;

    // --- 2c-1：emoji 目录 + 文件名（真实文件系统往返）---
    const std::string emoji_dir = Root() + "/emoji/😀🚀";
    if (!TryMakeDirs(emoji_dir)) {
        Skip("场景2c emoji", "创建 emoji 目录失败");
    } else if (!TryWriteFileUtf8(emoji_dir + "/数据😀.txt", "emoji")) {
        Skip("场景2c emoji", "写 emoji 文件失败");
    } else {
        std::filesystem::current_path(std::filesystem::u8path(emoji_dir), ec);
        if (ec) {
            Skip("场景2c emoji", "切换到 emoji 目录失败");
        } else {
            std::string out;
            std::string error;
            Check(fp::Abs("数据😀.txt", &out, &error),
                  "场景2c emoji cwd 下 Abs 应成功");
            Check(IsValidUtf8(out), "场景2c emoji 路径必须是合法 UTF-8");
            Check(out.find("😀") != std::string::npos,
                  "场景2c Abs 必须保留 emoji 目录名");
            Check(out.find("数据😀.txt") != std::string::npos,
                  "场景2c Abs 必须保留 emoji 文件名");
            std::error_code emoji_ec;
            emoji_roundtrip =
                std::filesystem::exists(std::filesystem::u8path(out),
                                        emoji_ec) &&
                !emoji_ec;
            Check(emoji_roundtrip,
                  "场景2c emoji Abs 结果必须能按 UTF-8 往返访问");

            // 绝对路径再 Abs 幂等（emoji 字节不得被改写）。
            std::string again;
            Check(fp::Abs(out, &again, &error),
                  "场景2c emoji 绝对路径再 Abs 应成功");
            CheckEq(again, out, "场景2c emoji Abs 必须幂等");

            std::filesystem::current_path(previous, ec);
            if (ec) {
                Skip("场景2c emoji", "恢复原当前目录失败");
            }
        }
    }

    // --- 2c-2：混合编码同段（中文/日文/希腊/拉丁重音/emoji）---
    const std::string mixed = "中文-日本語-αβγ-naïve-😀";
    const std::string mixed_dir = Root() + "/mixed/" + mixed;
    if (!TryMakeDirs(mixed_dir)) {
        Skip("场景2c 混合编码", "创建混合编码目录失败");
    } else if (!TryWriteFileUtf8(mixed_dir + "/" + mixed + ".txt", "mixed")) {
        Skip("场景2c 混合编码", "写混合编码文件失败");
    } else {
        std::string error;
        std::string mixed_abs;
        Check(fp::Abs(mixed_dir + "/" + mixed + ".txt", &mixed_abs, &error),
              "场景2c 混合编码 Abs 应成功");
        Check(IsValidUtf8(mixed_abs), "场景2c 混合编码路径必须是合法 UTF-8");
        // 字节级保真：每个片段都必须原样出现在结果里。
        Check(mixed_abs.find("中文") != std::string::npos, "混合编码保留中文");
        Check(mixed_abs.find("日本語") != std::string::npos,
              "混合编码保留日文");
        Check(mixed_abs.find("αβγ") != std::string::npos,
              "混合编码保留希腊字母");
        Check(mixed_abs.find("naïve") != std::string::npos,
              "混合编码保留重音拉丁");
        Check(mixed_abs.find("😀") != std::string::npos, "混合编码保留 emoji");
        std::error_code mixed_ec;
        mixed_roundtrip =
            std::filesystem::exists(std::filesystem::u8path(mixed_abs),
                                    mixed_ec) &&
            !mixed_ec;
        Check(mixed_roundtrip,
              "场景2c 混合编码路径必须能按 UTF-8 往返访问");

        // Rel 对混合编码必须字节保真（不能做任何编码转换）。
        std::string mixed_rel;
        Check(fp::Rel(Root(), mixed_abs, &mixed_rel, &error),
              "场景2c 混合编码 Rel 应成功");
        CheckEq(mixed_rel, Nat("mixed/" + mixed + "/" + mixed + ".txt"),
                "场景2c Rel 保留混合编码字节");
    }

    // --- 2c-3：超长路径（纯字符串算法，>1000 字节）---
    std::string deep_relative;
    for (int i = 0; i < 60; ++i) {
        deep_relative += "目录" + std::to_string(i) + "_";
        deep_relative.append(16, static_cast<char>('a' + (i % 26)));
        deep_relative += "/";
    }
    deep_relative += "leaf.txt";
    std::string deep_abs;
    std::string error;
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
    bool deep_real_ok = false;
    std::string deep_real = Root() + "/deep";
    for (int i = 0; i < 24; ++i) {
        deep_real += "/";
        deep_real.append(48, static_cast<char>('a' + (i % 26)));
    }
    if (!TryMakeDirs(deep_real)) {
        Skip("场景2c 超长真实路径", "创建超长目录失败");
    } else if (!TryWriteFileUtf8(deep_real + "/leaf.txt", "deep")) {
        Skip("场景2c 超长真实路径", "写超长路径文件失败");
    } else {
        std::string real_abs;
        Check(fp::Abs(deep_real + "/leaf.txt", &real_abs, &error),
              "场景2c 超长真实路径 Abs 应成功");
        std::error_code real_ec;
        deep_real_ok = std::filesystem::exists(
                           std::filesystem::u8path(real_abs), real_ec) &&
                       !real_ec;
        Check(deep_real_ok, "场景2c 超长真实路径必须能访问");
    }
#endif

    std::printf(
        "[场景2c] emoji=%s mixed=%s long_len=%zu real_deep=%s\n",
        emoji_roundtrip ? "ok" : "skip", mixed_roundtrip ? "ok" : "skip",
        deep_abs.size(),
#if defined(_WIN32)
        "skip(MAX_PATH)"
#else
        deep_real_ok ? "ok" : "skip"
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
        // 以 `/` 开头的字面量是 POSIX 绝对路径；Windows 上要补盘符才是
        // 绝对路径（否则 `/a/b` 是 root-relative，Rel 语义完全不同）。
        const std::string base = test.base[0] == '/'
                                     ? WithDrive(test.base)
                                     : std::string(test.base);
        const std::string target = test.target[0] == '/'
                                       ? WithDrive(test.target)
                                       : std::string(test.target);
        std::string out;
        std::string error;
        const bool ok = fp::Rel(base, target, &out, &error);
        if (test.expected == nullptr) {
            Check(!ok, "场景3 Rel 应失败");
            Check(!error.empty(), "场景3 Rel 失败时必须写诊断");
            continue;
        }
        Check(ok, "场景3 Rel 应成功");
        if (!ok) {
            std::fprintf(stderr, "  base=%s target=%s error=%s\n",
                         base.c_str(), target.c_str(), error.c_str());
            continue;
        }
        CheckEq(out, Nat(test.expected), "场景3 Rel 结果",
                base + " -> " + target);
        // 核心不变量：Join(base, Rel(base,target)) == Clean(target)
        CheckEq(fp::Join(base, out), fp::Clean(target),
                "场景3 Rel 拼接不变量");
    }
}

// ---------------------------------------------------------------------------
// 场景 4：遍历目录树
// ---------------------------------------------------------------------------

void ScenarioWalk() {
    namespace fp = go2cpp::path::Filepath;
    static const char* const kCase = "场景4 Walk";
    if (Root().empty()) {
        Skip(kCase, "临时根目录不可用");
        return;
    }
    const std::string root = Under("walk");
    if (!TryMakeDirs(root + "/a_dir/nested") ||
        !TryMakeDirs(root + "/b_dir") ||
        !TryWriteFile(root + "/a_dir/a1.txt", "1") ||
        !TryWriteFile(root + "/a_dir/a2.txt", "22") ||
        !TryWriteFile(root + "/a_dir/nested/n1.txt", "333") ||
        !TryWriteFile(root + "/b_dir/b1.txt", "4444") ||
        !TryWriteFile(root + "/c.txt", "55555")) {
        Skip(kCase, "准备目录树失败");
        return;
    }
#if defined(_WIN32)
    // Windows 创建符号链接需要管理员/开发者模式，测试进程没有该权限；
    // 链接语义由 Linux 分支覆盖（本平台跳过，不是放宽断言）。
    std::printf("[场景4] symlink=skip(需要开发者模式)\n");
#else
    if (!TryMakeSymlink("a_dir", root + "/link_to_a")) {
        Skip(kCase, "创建符号链接失败");
        return;
    }
#endif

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
                if (path[i] == kSep) {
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
    static const int kDepths[] = {0, 1, 2, 2, 2, 3, 1, 2, 1, 1};
    // Windows 没有 link_to_a（无法创建符号链接），条目数少 1。
#if defined(_WIN32)
    const std::size_t expected_count = 9U;
#else
    const std::size_t expected_count = 10U;
#endif
    Check(visits.size() == expected_count, "场景4 Walk 条目数");
    for (std::size_t i = 0; i < visits.size() && i < expected_count; ++i) {
        CheckEq(visits[i].path, Nat(root + kExpected[i]), "场景4 Walk 顺序");
        Check(visits[i].error_code == 0, "场景4 Walk 不应有错误");
    }
    if (visits.size() == expected_count) {
        for (std::size_t i = 0; i < expected_count; ++i) {
            Check(visits[i].depth == kDepths[i], "场景4 Walk 深度");
        }
        Check(visits[0].is_dir, "场景4 根应为目录");
        Check(visits[2].is_regular && visits[2].size == 1,
              "场景4 a1.txt 应为普通文件且 size=1");
        Check(!visits[6].is_link, "场景4 b_dir 不是链接");
#if !defined(_WIN32)
        Check(visits[9].is_link && !visits[9].is_dir,
              "场景4 符号链接应作为链接条目回调、不跟随");
#endif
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
#if defined(_WIN32)
    const std::size_t skipped_expected = 5U;
#else
    const std::size_t skipped_expected = 6U;
#endif
    Check(skipped.size() == skipped_expected, "场景4 SkipDir 后条目数");
    Check(std::find(skipped.begin(), skipped.end(),
                    root + Nat("/a_dir/nested")) == skipped.end(),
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
    static const char* const kCase = "场景5 Glob";
    if (Root().empty()) {
        Skip(kCase, "临时根目录不可用");
        return;
    }
    const std::string root = Under("glob");
    if (!TryMakeDirs(root + "/sub") ||
        !TryWriteFile(root + "/main.cpp", "m") ||
        !TryWriteFile(root + "/util.cpp", "u") ||
        !TryWriteFile(root + "/notes.txt", "n") ||
        !TryWriteFile(root + "/.hidden.cpp", "h") ||
        !TryWriteFile(root + "/sub/impl.cpp", "i") ||
        !TryWriteFile(root + "/sub/impl.h", "j")) {
        Skip(kCase, "准备目录树失败");
        return;
    }

    std::vector<std::string> matches;
    std::string error;
    Check(fp::Glob(root + Nat("/*.cpp"), &matches, &error),
          "场景5 Glob 单层应成功");
    const std::vector<std::string> expected_cpp = {
        Nat(root + "/.hidden.cpp"), Nat(root + "/main.cpp"),
        Nat(root + "/util.cpp")};
    Check(matches == expected_cpp, "场景5 Glob 单层结果/顺序");
    Check(matches.empty() || matches.front().find(root) == 0,
          "场景5 Glob 结果是完整路径");

    Check(fp::Glob(root + Nat("/*/*.cpp"), &matches, &error),
          "场景5 Glob 跨目录应成功");
    Check(matches == std::vector<std::string>{Nat(root + "/sub/impl.cpp")},
          "场景5 Glob 跨目录结果");

    Check(fp::Glob(root + Nat("/sub/*.h"), &matches, &error),
          "场景5 Glob 子目录头文件");
    Check(matches == std::vector<std::string>{Nat(root + "/sub/impl.h")},
          "场景5 Glob 子目录结果");

    Check(fp::Glob(root + Nat("/nomatch*"), &matches, &error),
          "场景5 Glob 无匹配应成功");
    Check(matches.empty(), "场景5 Glob 无匹配返回空列表");

    Check(fp::Glob(root + Nat("/*"), &matches, &error), "场景5 Glob *");
    Check(matches.size() == 5, "场景5 Glob * 应有 5 个条目");
    Check(std::is_sorted(matches.begin(), matches.end()),
          "场景5 Glob 结果按词典序");

    Check(!fp::Glob(root + Nat("/["), &matches, &error),
          "场景5 Glob 非法模式应失败");
    Check(!error.empty(), "场景5 Glob 非法模式应写诊断");
    Check(matches.empty(), "场景5 Glob 失败时结果为空");
}

// ---------------------------------------------------------------------------
// 场景 6：静态文件服务器路径解析（目录穿越防护）
// ---------------------------------------------------------------------------

void ScenarioStaticServer() {
    namespace fp = go2cpp::path::Filepath;
    const std::string doc_root = WithDrive("/srv/www");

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
                     fp::Clean(relative).rfind(Nat("../"), 0) != 0;
        }
        // 只允许 .html/.js/.css 等静态资源（对文件名匹配，不是整条路径）。
        const std::string base = fp::Base(joined);
        const bool extension_ok = fp::Match("*.html", base) ||
                                  fp::Match("*.js", base) ||
                                  fp::Match("*.css", base);
        const bool allowed = inside && extension_ok;
        Check(allowed == request.expected_allowed, "场景6 静态资源放行判断");
        CheckEq(joined, Nat(WithDrive(request.expected_path)),
                "场景6 解析后的文件路径");
    }

    // 典型穿越：不带前导 / 的 `../etc/passwd` 会把根拼到 /srv/etc/passwd，
    // Rel 给出以 `..` 开头的相对路径，调用方据此拒绝。
    std::string relative;
    std::string error;
    const std::string escaped = fp::Join(doc_root, "../etc/passwd");
    CheckEq(escaped, Nat(WithDrive("/srv/etc/passwd")), "场景6 穿越拼接结果");
    Check(fp::Rel(doc_root, escaped, &relative, &error),
          "场景6 Rel 跨根仍可给出相对路径");
    CheckEq(relative, Nat("../etc/passwd"), "场景6 跨根相对路径应以 .. 开头");
    Check(relative.rfind(Nat("../"), 0) == 0, "场景6 穿越必须可被识别");
}

// ---------------------------------------------------------------------------
// 场景 7：EvalSymlinks
// ---------------------------------------------------------------------------

void ScenarioEvalSymlinks() {
    namespace fp = go2cpp::path::Filepath;
#if defined(_WIN32)
    // Windows 创建符号链接需要管理员/开发者模式；本用例的链接解析语义
    // 只在 Linux 上验证（不是放宽断言，见 TryMakeSymlink 注释）。
    std::printf("[场景7] EvalSymlinks=skip(Windows 无创建符号链接权限)\n");
#else
    static const char* const kCase = "场景7 EvalSymlinks";
    if (Root().empty()) {
        Skip(kCase, "临时根目录不可用");
        return;
    }
    const std::string root = Under("links");
    if (!TryMakeDirs(root + "/real") ||
        !TryWriteFile(root + "/real/file.txt", "payload") ||
        !TryMakeSymlink("real", root + "/link1") ||
        !TryMakeSymlink("link1", root + "/link2") ||
        !TryMakeSymlink(root + "/real", root + "/abs_link") ||
        !TryMakeSymlink("missing_target", root + "/dangling") ||
        !TryMakeSymlink("self_loop", root + "/self_loop")) {
        Skip(kCase, "准备符号链接环境失败");
        return;
    }

    const std::string canonical_root = CanonicalRoot() + "/links";
    std::string out;
    std::string error;

    Check(fp::EvalSymlinks(root + "/link2/file.txt", &out, &error),
          "场景7 相对链接链应成功");
    CheckEq(out, Nat(canonical_root + "/real/file.txt"), "场景7 相对链接链结果");

    Check(fp::EvalSymlinks(root + "/abs_link/file.txt", &out, &error),
          "场景7 绝对链接应成功");
    CheckEq(out, Nat(canonical_root + "/real/file.txt"), "场景7 绝对链接结果");

    Check(fp::EvalSymlinks(root + "/real/file.txt", &out, &error),
          "场景7 普通路径应成功");
    CheckEq(out, Nat(canonical_root + "/real/file.txt"), "场景7 普通路径结果");

    Check(!fp::EvalSymlinks(root + "/dangling", &out, &error),
          "场景7 悬空链接应失败");
    Check(!error.empty(), "场景7 悬空链接应写诊断");

    Check(!fp::EvalSymlinks(root + "/self_loop", &out, &error),
          "场景7 自环链接应因超过 255 层失败");
    Check(error.find("255") != std::string::npos,
          "场景7 自环错误信息应提到 255");

    Check(!fp::EvalSymlinks(Under("no/such/file"), &out, &error),
          "场景7 不存在路径应失败");

    // P2/D1 回归：相对输入经**绝对符号链接**跳到 "/" 后，vol/vol_len 必须
    // 随根一起重置。修复前 `..` 仍按空串边界回退，结果会变成 "../../.."，
    // 即相对输入可以把解析结果带出根。
    if (!TryMakeSymlink("/", root + "/up") ||
        !TryMakeDirs(root + "/rel_plain/sub")) {
        Skip(kCase, "准备绝对根链接/相对目录失败");
    } else {
        // 相对输入依赖进程 cwd；RAII 保证用例结束后恢复。
        struct CwdGuard {
            std::string saved;
            bool active = false;

            bool Change(const std::string& dir) {
                char buffer[4096];
                if (::getcwd(buffer, sizeof(buffer)) == nullptr) {
                    return false;
                }
                saved = buffer;
                if (::chdir(dir.c_str()) != 0) {
                    return false;
                }
                active = true;
                return true;
            }
            ~CwdGuard() {
                if (active && ::chdir(saved.c_str()) != 0) {
                    std::fprintf(stderr,
                                 "[filepath] WARN: 恢复 cwd 失败\n");
                }
            }
        } cwd;
        if (!cwd.Change(root)) {
            Skip(kCase, "chdir 到 links 失败");
        } else {
            std::string rel_out;
            std::string rel_error;
            Check(fp::EvalSymlinks("up/../../../../..", &rel_out, &rel_error),
                  "场景7 相对输入+绝对链接应成功");
            CheckEq(rel_out, Nat("/"),
                    "场景7 相对输入经绝对链接后必须停在根");
            Check(!rel_out.empty() && rel_out.front() == kSep,
                  "场景7 相对输入经绝对链接后应是绝对根");

            // 回归 1：普通相对路径保持相对形式，不受根重置影响。
            Check(fp::EvalSymlinks("rel_plain/sub/..", &rel_out, &rel_error),
                  "场景7 普通相对路径应成功");
            CheckEq(rel_out, Nat("rel_plain"), "场景7 普通相对路径结果");

            // 回归 2：绝对输入经同一绝对链接后仍停在根。
            const std::string abs_escape = root + "/up/../../../../..";
            Check(fp::EvalSymlinks(abs_escape, &rel_out, &rel_error),
                  "场景7 绝对输入+绝对链接应成功");
            CheckEq(rel_out, Nat("/"),
                    "场景7 绝对输入经绝对链接后仍须停在根");
        }
    }
#endif
}

}  // namespace

int main() {
    std::printf("=== go2cpp::path::Filepath 测试 ===\n");

    // MakeTempDir 已创建唯一目录；空串表示沙箱/文件系统不可写，
    // 依赖文件系统的用例各自打印 [skip]，不把环境失败记成逻辑失败。
    if (Root().empty()) {
        Skip("main",
             "临时根目录不可用（GO2CPP_TEST_TMP/当前目录/%TEMP%）；"
             "依赖文件系统的用例将逐个 [skip]");
    }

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

    if (!Root().empty()) {
        std::error_code ec;
        std::filesystem::remove_all(Root(), ec);
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "[filepath] failures=%d\n", g_failures);
        return 1;
    }
    std::printf("[filepath] all checks passed\n");
    return 0;
}
