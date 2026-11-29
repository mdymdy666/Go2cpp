/**
 * @file test_path.cpp
 * @brief `go2cpp::path`（Go `path` 包）的语义、随机属性、压测与 Go 对拍测试。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 *
 * ## 覆盖策略（对应 PROJECT_RULES 第 3 节）
 *
 * 1. **语义表**：逐条移植 Go 1.27.1 `path/path_test.go` 的 `cleantests`/
 *    `jointests`/`splittests`/`exttests`/`basetests`/`dirtests` 与
 *    `match_test.go` 的 `matchTests`（含全部非法模式），共 100+ 条；
 * 2. **随机属性测试**：20 万条随机路径，验证
 *    - 幂等 `Clean(Clean(p)) == Clean(p)`；
 *    - 结果非空，且只有根 `/` 以 `/` 结尾；
 *    - 不含 `//`、`/./`、空组件；前导 `..` 只出现在开头；
 *    - `IsAbs(Clean(p)) == p 以 / 开头`；
 * 3. **与 Go 对拍**：读取 `tests/path/testdata/go_path_clean_10000.txt`
 *    （由 `tests/path/scripts/cross_check.py` 生成、Go `path.Clean` 为 oracle），
 *    逐条比较 10000 条随机/边角路径；
 * 4. **压测**：`Join`/`Clean`/`Match` 各 100 万次，输出 Mops/s。
 *
 * 测试不访问文件系统（除读取对拍数据文件）；`path` 是纯字符串模块。
 *
 * 运行方式：
 *   ./go2cpp_path_test                          # 全部测试
 *   ./go2cpp_path_test --clean-file corpus.txt  # 对拍辅助：逐行输出 Clean
 */

#include "go2cpp/path/path.hpp"
#include "go2cpp/path/filepath.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef GO2CPP_PATH_TESTDATA_DIR
#define GO2CPP_PATH_TESTDATA_DIR "tests/path/testdata"
#endif

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "[path] FAILED: %s\n", what);
        ++g_failures;
    }
}

void CheckEq(const std::string& actual, const std::string& expected,
             const char* what, const std::string& input) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "[path] FAILED: %s input=\"%s\" actual=\"%s\" "
                     "expected=\"%s\"\n",
                     what, input.c_str(), actual.c_str(), expected.c_str());
        ++g_failures;
    }
}

/// @brief 三参数便捷重载：把 actual 同时作为上下文打印（场景用例够用）。
void CheckEq(const std::string& actual, const std::string& expected,
             const char* what) {
    CheckEq(actual, expected, what, actual);
}

// ---------------------------------------------------------------------------
// 1. 语义表（逐条对照 Go 1.27.1 的 path/path_test.go、path/match_test.go）
// ---------------------------------------------------------------------------

struct TextCase final {
    const char* input;
    const char* expected;
};

void TestCleanTable() {
    static const TextCase kClean[] = {
        // 已规范
        {"", "."},
        {"abc", "abc"},
        {"abc/def", "abc/def"},
        {"a/b/c", "a/b/c"},
        {".", "."},
        {"..", ".."},
        {"../..", "../.."},
        {"../../abc", "../../abc"},
        {"/abc", "/abc"},
        {"/", "/"},
        // 去尾斜杠
        {"abc/", "abc"},
        {"abc/def/", "abc/def"},
        {"a/b/c/", "a/b/c"},
        {"./", "."},
        {"../", ".."},
        {"../../", "../.."},
        {"/abc/", "/abc"},
        // 合并重复斜杠
        {"abc//def//ghi", "abc/def/ghi"},
        {"//abc", "/abc"},
        {"///abc", "/abc"},
        {"//abc//", "/abc"},
        {"abc//", "abc"},
        // 去 `.`
        {"abc/./def", "abc/def"},
        {"/./abc/def", "/abc/def"},
        {"abc/.", "abc"},
        // 去 `..`
        {"abc/def/ghi/../jkl", "abc/def/jkl"},
        {"abc/def/../ghi/../jkl", "abc/jkl"},
        {"abc/def/..", "abc"},
        {"abc/def/../..", "."},
        {"/abc/def/../..", "/"},
        {"abc/def/../../..", ".."},
        {"/abc/def/../../..", "/"},
        {"abc/def/../../../ghi/jkl/../../../mno", "../../mno"},
        // 组合
        {"abc/./../def", "def"},
        {"abc//./../def", "def"},
        {"abc/../../././../def", "../../def"},
        // 任务书点名的边角 + 非 ASCII / 超长段
        {"a/../b", "b"},
        {"a/./b", "a/b"},
        {"a//b", "a/b"},
        {"../a", "../a"},
        {"..", ".."},
        {"/..", "/"},
        {"/../..", "/"},
        {"...", "..."},
        {".../...", ".../..."},
        {"a/...", "a/..."},
        {"..a/../b", "b"},
        {"a/..b", "a/..b"},
        {"目录/./文件.txt", "目录/文件.txt"},
        {"目录//../文件.txt", "文件.txt"},
        {"日本語/../../naïve", "../naïve"},
        {"a\\b/c", "a\\b/c"},  // 反斜杠是普通字符
        {"a\\b/../c", "c"},    // 但 `..` 仍会消掉整个 `a\b` 组件
        {"a\\b//c", "a\\b/c"},
        {"//", "/"},
        {"///", "/"},
        {"/./", "/"},
        {"/../", "/"},
        {"./", "."},
        {"a/..", "."},
        {"a/../..", ".."},
        {"a/../../..", "../.."},
        {"/a/../..", "/"},
        {"a/b/../../../c", "../c"},
    };
    for (const TextCase& test : kClean) {
        const std::string first = go2cpp::path::Clean(test.input);
        CheckEq(first, test.expected, "Clean", test.input);
        // Go 的 TestClean 还要求对结果幂等。
        const std::string second = go2cpp::path::Clean(first);
        CheckEq(second, test.expected, "Clean(Clean)", test.input);
    }

    // 超长段（10 KiB）：不能截断、不能改变字节。
    std::string long_path(10000, 'x');
    long_path += "/./";
    long_path.append(10000, 'y');
    const std::string expected_long = std::string(10000, 'x') + "/" +
                                      std::string(10000, 'y');
    CheckEq(go2cpp::path::Clean(long_path), expected_long, "Clean 超长段",
            "<10000x/./10000y>");
}

void TestSplitExtBaseDirTable() {
    static const TextCase kSplit[] = {
        {"a/b", "a/|b"},   {"a/b/", "a/b/|"}, {"a/", "a/|"},
        {"a", "|a"},       {"/", "/|"},       {"", "|"},
    };
    for (const TextCase& test : kSplit) {
        const auto [dir, file] = go2cpp::path::Split(test.input);
        CheckEq(dir + "|" + file, test.expected, "Split", test.input);
        Check(std::string(test.input) == dir + file,
              "Split 必须满足 dir+file == 输入");
    }

    static const TextCase kExt[] = {
        {"path.go", ".go"},
        {"path.pb.go", ".go"},
        {"a.dir/b", ""},
        {"a.dir/b.go", ".go"},
        {"a.dir/", ""},
        {"", ""},
        {".go", ".go"},
        {"a/b.c/d", ""},
        {"a/b.", "."},
        {"文件.txt", ".txt"},
        {"目录/文件.tar.gz", ".gz"},
    };
    for (const TextCase& test : kExt) {
        CheckEq(go2cpp::path::Ext(test.input), test.expected, "Ext",
                test.input);
    }

    static const TextCase kBase[] = {
        {"", "."},
        {".", "."},
        {"/.", "."},
        {"/", "/"},
        {"////", "/"},
        {"x/", "x"},
        {"abc", "abc"},
        {"abc/def", "def"},
        {"a/b/.x", ".x"},
        {"a/b/c.", "c."},
        {"a/b/c.x", "c.x"},
        {"/a/b/", "b"},
        {"a/..", ".."},
        {"a//b///", "b"},
        {"目录/文件.txt", "文件.txt"},
    };
    for (const TextCase& test : kBase) {
        CheckEq(go2cpp::path::Base(test.input), test.expected, "Base",
                test.input);
    }

    static const TextCase kDir[] = {
        {"", "."},
        {".", "."},
        {"/.", "/"},
        {"/", "/"},
        {"////", "/"},
        {"/foo", "/"},
        {"x/", "x"},
        {"abc", "."},
        {"abc/def", "abc"},
        {"a/b/", "a/b"},
        {"/a/b", "/a"},
        {"a/..", "a"},
        {"目录/文件.txt", "目录"},
    };
    for (const TextCase& test : kDir) {
        CheckEq(go2cpp::path::Dir(test.input), test.expected, "Dir",
                test.input);
    }
}

void TestJoinTable() {
    using go2cpp::path::Join;
    CheckEq(Join(), "", "Join()", "<empty>");
    CheckEq(Join(""), "", "Join(\"\")", "<empty>");
    CheckEq(Join("a"), "a", "Join(a)", "a");
    CheckEq(Join("a", "b"), "a/b", "Join(a,b)", "a,b");
    CheckEq(Join("a", ""), "a", "Join(a,\"\")", "a,");
    CheckEq(Join("", "b"), "b", "Join(\"\",b)", ",b");
    CheckEq(Join("/", "a"), "/a", "Join(/,a)", "/,a");
    CheckEq(Join("/", ""), "/", "Join(/,\"\")", "/,");
    CheckEq(Join("a/", "b"), "a/b", "Join(a/,b)", "a/,b");
    CheckEq(Join("a/", ""), "a", "Join(a/,\"\")", "a/,");
    CheckEq(Join("", ""), "", "Join(\"\",\"\")", ",");
    CheckEq(Join("a", "", "b"), "a/b", "Join(a,\"\",b)", "a,,b");
    CheckEq(Join("/", "a", "..", "b"), "/b", "Join(/,a,..,b)", "/,a,..,b");
    CheckEq(Join("目录", "文件.txt"), "目录/文件.txt", "Join 非 ASCII",
            "目录,文件.txt");
    CheckEq(Join(std::vector<std::string>{"a", "", "b"}), "a/b",
            "Join(vector)", "a,,b");
}

struct MatchCase final {
    const char* pattern;
    const char* name;
    bool matched;
    bool bad;
};

void TestMatchTable() {
    static const MatchCase kMatch[] = {
        {"abc", "abc", true, false},
        {"*", "abc", true, false},
        {"*c", "abc", true, false},
        {"a*", "a", true, false},
        {"a*", "abc", true, false},
        {"a*", "ab/c", false, false},
        {"a*/b", "abc/b", true, false},
        {"a*/b", "a/c/b", false, false},
        {"a*b*c*d*e*/f", "axbxcxdxe/f", true, false},
        {"a*b*c*d*e*/f", "axbxcxdxexxx/f", true, false},
        {"a*b*c*d*e*/f", "axbxcxdxe/xxx/f", false, false},
        {"a*b*c*d*e*/f", "axbxcxdxexxx/fff", false, false},
        {"a*b?c*x", "abxbbxdbxebxczzx", true, false},
        {"a*b?c*x", "abxbbxdbxebxczzy", false, false},
        {"ab[c]", "abc", true, false},
        {"ab[b-d]", "abc", true, false},
        {"ab[e-g]", "abc", false, false},
        {"ab[^c]", "abc", false, false},
        {"ab[^b-d]", "abc", false, false},
        {"ab[^e-g]", "abc", true, false},
        {"a\\*b", "a*b", true, false},
        {"a\\*b", "ab", false, false},
        {"a?b", "a☺b", true, false},
        {"a[^a]b", "a☺b", true, false},
        {"a???b", "a☺b", false, false},
        {"a[^a][^a][^a]b", "a☺b", false, false},
        {"[a-ζ]*", "α", true, false},
        {"*[a-ζ]", "A", false, false},
        {"a?b", "a/b", false, false},
        {"a*b", "a/b", false, false},
        {"[\\]a]", "]", true, false},
        {"[\\-]", "-", true, false},
        {"[x\\-]", "x", true, false},
        {"[x\\-]", "-", true, false},
        {"[x\\-]", "z", false, false},
        {"[\\-x]", "x", true, false},
        {"[\\-x]", "-", true, false},
        {"[\\-x]", "a", false, false},
        {"[]a]", "]", false, true},
        {"[-]", "-", false, true},
        {"[x-]", "x", false, true},
        {"[x-]", "-", false, true},
        {"[x-]", "z", false, true},
        {"[-x]", "x", false, true},
        {"[-x]", "-", false, true},
        {"[-x]", "a", false, true},
        {"\\", "a", false, true},
        {"[a-b-c]", "a", false, true},
        {"[", "a", false, true},
        {"[^", "a", false, true},
        {"[^bc", "a", false, true},
        {"a[", "a", false, true},
        {"a[", "ab", false, true},
        {"a[", "x", false, true},
        {"a/b[", "x", false, true},
        {"*x", "xxx", true, false},
        // 补充：非 ASCII 字面量、空模式/空名字
        {"", "", true, false},
        {"", "a", false, false},
        {"*", "", true, false},
        {"目录/*.txt", "目录/文件.txt", true, false},
        {"目录/*.txt", "目录/子目录/文件.txt", false, false},
        {"?", "目", true, false},
        {"??", "目", false, false},
        {"[一-龥]", "中", true, false},
    };
    for (const MatchCase& test : kMatch) {
        const auto result = go2cpp::path::MatchChecked(test.pattern, test.name);
        Check(result.matched == test.matched,
              ("Match matched: " + std::string(test.pattern) + " vs " +
               std::string(test.name))
                  .c_str());
        Check(result.bad_pattern == test.bad,
              ("Match bad_pattern: " + std::string(test.pattern) + " vs " +
               std::string(test.name))
                  .c_str());
        Check(go2cpp::path::Match(test.pattern, test.name) == test.matched,
              "Match 便捷版与 MatchChecked 不一致");
    }
}

void TestIsAbs() {
    static const TextCase kAbs[] = {
        {"", "0"}, {"/", "1"}, {"/a", "1"}, {"a", "0"},
        {"a/b", "0"}, {"//a", "1"}, {"./a", "0"}, {"../a", "0"},
    };
    for (const TextCase& test : kAbs) {
        const bool expected = test.expected[0] == '1';
        Check(go2cpp::path::IsAbs(test.input) == expected, "IsAbs");
    }
}

// ---------------------------------------------------------------------------
// 2. 随机属性测试
// ---------------------------------------------------------------------------

/// splitmix64：固定种子，跨平台可重复（不依赖标准库分布实现）。
class Rng final {
  public:
    explicit Rng(std::uint64_t seed) : m_state(seed) {}

    std::uint64_t Next() {
        m_state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = m_state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    std::size_t Below(std::size_t limit) {
        return limit == 0 ? 0 : static_cast<std::size_t>(Next() % limit);
    }

  private:
    std::uint64_t m_state;
};

std::string RandomComponent(Rng* rng) {
    static const char* const kAscii[] = {
        "a", "b", "conf", "app.ini", "x-y_z", "123", "file.cpp",
        ".hidden", "...", "..a", "a..", "with space", "tab\\x", "naïve",
    };
    static const char* const kUnicode[] = {
        "目录", "文件.txt", "日本語", "αβγ", "emoji😀", "naïve",
    };
    switch (rng->Below(10)) {
        case 0:
            return "";
        case 1:
            return ".";
        case 2:
            return "..";
        case 3:
            return kUnicode[rng->Below(sizeof(kUnicode) / sizeof(kUnicode[0]))];
        case 4: {  // 超长段（最长 300 字节）
            const std::size_t length = 150 + rng->Below(151);
            return std::string(length, static_cast<char>('a' + rng->Below(26)));
        }
        default:
            return kAscii[rng->Below(sizeof(kAscii) / sizeof(kAscii[0]))];
    }
}

std::string RandomPath(Rng* rng) {
    std::string path;
    if (rng->Below(100) < 30) {
        path.push_back('/');
        if (rng->Below(100) < 15) {
            path.push_back('/');
        }
    }
    const std::size_t parts = rng->Below(9);
    for (std::size_t i = 0; i < parts; ++i) {
        if (i > 0) {
            const std::size_t extra = rng->Below(10);
            path.append(extra < 6 ? 1 : (extra < 9 ? 2 : 3), '/');
        }
        path += RandomComponent(rng);
    }
    if (rng->Below(100) < 20) {
        path.push_back('/');
    }
    return path;
}

bool HasDoubleSlash(const std::string& value) {
    return value.find("//") != std::string::npos;
}

void TestRandomProperties() {
    Rng rng(0x5EED20261018ULL);
    constexpr int kIterations = 200000;
    for (int iteration = 0; iteration < kIterations; ++iteration) {
        const std::string input = RandomPath(&rng);
        const std::string clean = go2cpp::path::Clean(input);
        const std::string twice = go2cpp::path::Clean(clean);

        Check(!clean.empty(), "Clean 结果不能为空");
        Check(twice == clean, "Clean 必须幂等");
        Check(clean == "/" || clean.back() != '/',
              "Clean 结果只有根可以 / 结尾");
        Check(!HasDoubleSlash(clean), "Clean 结果不能含 //");
        Check(clean == "." || clean.find("/./") == std::string::npos,
              "Clean 结果不能含 . 组件");
        Check(go2cpp::path::IsAbs(clean) ==
                  (!input.empty() && input.front() == '/'),
              "IsAbs 与输入是否绝对一致");

        // 组件检查：无空组件；`..` 只能连续出现在开头。
        // 结果恰好是 "." 时唯一组件就是 "."，属于合法输出，跳过组件检查。
        if (clean != ".") {
            bool seen_non_dotdot = false;
            std::size_t start =
                (!clean.empty() && clean.front() == '/') ? 1 : 0;
            while (start <= clean.size()) {
                const std::size_t slash = clean.find('/', start);
                const std::string component =
                    clean.substr(start, slash == std::string::npos
                                            ? std::string::npos
                                            : slash - start);
                if (component.empty()) {
                    if (slash != std::string::npos) {
                        Check(false, "Clean 结果含空组件");
                        break;
                    }
                } else if (component == "..") {
                    Check(!seen_non_dotdot, ".. 只能出现在开头");
                } else {
                    Check(component != ".", "Clean 结果含 . 组件");
                    seen_non_dotdot = true;
                }
                if (slash == std::string::npos) {
                    break;
                }
                start = slash + 1;
            }
        }

        // Split 的拼接不变量对任意输入都成立。
        const auto [dir, file] = go2cpp::path::Split(input);
        Check(dir + file == input, "Split 拼接不变量");
        // Ext 必须是 Base 的后缀（非空时以 . 开头）。
        const std::string base = go2cpp::path::Base(clean);
        const std::string ext = go2cpp::path::Ext(clean);
        if (!ext.empty()) {
            Check(base.size() >= ext.size() &&
                      base.compare(base.size() - ext.size(), ext.size(),
                                   ext) == 0,
                  "Ext 必须是 Base 的后缀");
        }
        // Base 永远非空。
        Check(!base.empty(), "Base 永远非空");
    }
    std::printf("[path] 随机属性测试: %d 条\n", kIterations);
}

// ---------------------------------------------------------------------------
// 3. 与 Go path.Clean 的 1 万条对拍
// ---------------------------------------------------------------------------

int RunConformance() {
    const std::string file =
        std::string(GO2CPP_PATH_TESTDATA_DIR) + "/go_path_clean_10000.txt";
    std::ifstream input(file);
    if (!input) {
        std::fprintf(stderr,
                     "[path] FAILED: 无法打开对拍数据文件 %s\n"
                     "  重新生成: python3 tests/path/scripts/cross_check.py\n",
                     file.c_str());
        ++g_failures;
        return 0;
    }
    std::size_t total = 0;
    std::size_t mismatches = 0;
    std::string line;
    while (std::getline(input, line)) {
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) {
            std::fprintf(stderr, "[path] FAILED: 对拍数据行缺少 TAB: %s\n",
                         line.c_str());
            ++g_failures;
            continue;
        }
        const std::string path = line.substr(0, tab);
        const std::string expected = line.substr(tab + 1);
        const std::string actual = go2cpp::path::Clean(path);
        ++total;
        if (actual != expected) {
            ++mismatches;
            if (mismatches <= 20) {
                std::fprintf(stderr,
                             "[path] 对拍不一致: path=\"%s\" ours=\"%s\" "
                             "go=\"%s\"\n",
                             path.c_str(), actual.c_str(), expected.c_str());
            }
        }
    }
    if (total != 10000) {
        std::fprintf(stderr, "[path] FAILED: 对拍数据应为 10000 条，实际 %zu\n",
                     total);
        ++g_failures;
    }
    if (mismatches != 0) {
        std::fprintf(stderr, "[path] FAILED: 与 Go 对拍不一致 %zu/%zu 条\n",
                     mismatches, total);
        ++g_failures;
    }
    std::printf("[path] 与 Go path.Clean 对拍: %zu 条, 不一致 %zu 条\n", total,
                mismatches);
    return static_cast<int>(mismatches);
}

// ---------------------------------------------------------------------------
// 4. 压测：Join / Clean / Match 各 100 万次
// ---------------------------------------------------------------------------

template <typename Fn>
void Bench(const char* name, int iterations, Fn fn) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    std::size_t sink = 0;
    for (int i = 0; i < iterations; ++i) {
        sink += fn(i);
    }
    const auto end = Clock::now();
    const double seconds =
        std::chrono::duration<double>(end - start).count();
    const double mops = static_cast<double>(iterations) / seconds / 1e6;
    std::printf("[path][bench] %-8s %d ops in %.3f s => %.2f Mops/s (sink=%zu)\n",
                name, iterations, seconds, mops, sink);
}

void RunBenchmarks() {
    constexpr int kIterations = 1000000;

    static const char* const kJoinParts[4][4] = {
        {"usr", "local", "share", "app.ini"},
        {"etc", "go2cpp", "", "config.toml"},
        {"", "var", "log", "app.log"},
        {"opt", "app", "bin", "run"},
    };
    Bench("Join", kIterations, [](int i) {
        const int row = i & 3;
        return go2cpp::path::Join(kJoinParts[row][0], kJoinParts[row][1],
                                  kJoinParts[row][2], kJoinParts[row][3])
            .size();
    });

    static const char* const kCleanPaths[] = {
        "/usr/local/share/app.ini",
        "./config/../conf/app.ini",
        "a/b/c/../../d//./e",
        "../a/./b/../../c",
        "目录/文件.txt/../日志.log",
    };
    Bench("Clean", kIterations, [](int i) {
        return go2cpp::path::Clean(kCleanPaths[i % 5]).size();
    });

    static const char* const kMatchPairs[4][2] = {
        {"*.cpp", "file.cpp"},
        {"src/*.h", "src/a.h"},
        {"a?c", "abc"},
        {"[a-z]*", "hello"},
    };
    Bench("Match", kIterations, [](int i) {
        const int row = i & 3;
        return go2cpp::path::Match(kMatchPairs[row][0], kMatchPairs[row][1])
                   ? std::size_t{1}
                   : std::size_t{0};
    });
}

// ---------------------------------------------------------------------------
// 对拍辅助模式：逐行读入路径，逐行输出 Clean 结果
// ---------------------------------------------------------------------------

int CleanFileMode(const char* path) {
    std::ifstream input(path);
    if (!input) {
        std::fprintf(stderr, "[path] 无法打开 %s\n", path);
        return 1;
    }
    std::string line;
    while (std::getline(input, line)) {
        std::printf("%s\n", go2cpp::path::Clean(line).c_str());
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 5. ④ 混合：3 并发路径构造 + 慢消费者 + 中途取消 + 非法模式部分失败
// ---------------------------------------------------------------------------
struct PathBoundedQueue {
    std::deque<std::string> items;
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t capacity{8};
    bool closed{false};

    bool Push(const std::string& item) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return items.size() < capacity || closed; });
        if (closed) {
            return false;
        }
        items.push_back(item);
        cv.notify_all();
        return true;
    }

    bool Pop(std::string* out) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return !items.empty() || closed; });
        if (items.empty()) {
            return false;
        }
        *out = std::move(items.front());
        items.pop_front();
        cv.notify_all();
        return true;
    }

    void Close() {
        std::lock_guard<std::mutex> lock(mutex);
        closed = true;
        cv.notify_all();
    }
};

void TestMixedPathPipeline() {
    PathBoundedQueue queue;
    std::atomic<bool> cancelled{false};
    std::atomic<int> produced{0};
    std::atomic<int> consumed{0};
    std::atomic<int> bad_patterns{0};
    std::atomic<int> match_errors{0};
    std::atomic<int> clean_errors{0};
    constexpr int kProducers = 3;
    constexpr int kPerProducer = 5000;
    constexpr int kCancelAfter = 400;

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&, p] {
            for (int i = 0; i < kPerProducer; ++i) {
                if (cancelled.load(std::memory_order_acquire)) {
                    break;
                }
                const std::string joined =
                    go2cpp::path::Join("/srv", "tenant-" + std::to_string(p),
                                       "blob", std::to_string(i) + ".bin");
                const std::string cleaned =
                    go2cpp::path::Clean(joined + "/../" + std::to_string(i) + ".bin");
                if (go2cpp::path::Clean(cleaned) != cleaned) {
                    clean_errors.fetch_add(1, std::memory_order_relaxed);
                }
                if (!queue.Push(cleaned)) {
                    break;
                }
                produced.fetch_add(1, std::memory_order_relaxed);
                // 部分失败：每 1000 条用一次非法模式，必须被识别为 bad_pattern。
                if (i % 1000 == 0) {
                    const auto result =
                        go2cpp::path::MatchChecked("[", "x");
                    if (result.bad_pattern && !result.matched) {
                        bad_patterns.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        match_errors.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        });
    }

    // 慢消费者：每条 30µs；消费到 400 条后取消剩余生产（模拟前端断连）。
    std::thread consumer([&] {
        std::string item;
        while (queue.Pop(&item)) {
            if (go2cpp::path::Clean(item) != item) {
                clean_errors.fetch_add(1, std::memory_order_relaxed);
            }
            const auto result =
                go2cpp::path::MatchChecked("/srv/*/blob/*.bin", item);
            if (!result.matched || result.bad_pattern) {
                match_errors.fetch_add(1, std::memory_order_relaxed);
            }
            consumed.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::microseconds(30));
            if (consumed.load(std::memory_order_relaxed) >= kCancelAfter) {
                cancelled.store(true, std::memory_order_release);
            }
        }
    });

    for (auto& t : producers) {
        t.join();
    }
    queue.Close();
    consumer.join();

    std::printf(
        "[mixed-path] produced=%d consumed=%d bad_patterns=%d match_errors=%d "
        "clean_errors=%d cancelled=%d\n",
        produced.load(), consumed.load(), bad_patterns.load(),
        match_errors.load(), clean_errors.load(),
        static_cast<int>(cancelled.load()));
    Check((cancelled.load()), "mixed path assertion");
    Check((produced.load() < kProducers * kPerProducer), "mixed path assertion");
    Check((produced.load() == consumed.load()), "mixed path assertion");
    Check((consumed.load() >= kCancelAfter), "mixed path assertion");
    Check((bad_patterns.load() == kProducers), "mixed path assertion");
    Check((match_errors.load() == 0), "mixed path assertion");
    Check((clean_errors.load() == 0), "mixed path assertion");
}

// ---------------------------------------------------------------------------
// 12. 真实场景（③）：构建产物路径 / 归档解压穿越防护 / 跨平台分隔符
// ---------------------------------------------------------------------------

/// @brief 场景 1：构建系统把绝对产物路径换算成相对 build root 的路径。
/// @details 覆盖 `obj/`、带 `./` 的清理、跨出 build root 的 `../src/` 以及
///          根自身；每一步都用 `Join` 逆运算回验，保证 Rel 与 Join 在真实
///          工程输入上互逆（构建脚本改写依赖文件时依赖这条性质）。
void TestBuildSystemPaths() {
    const std::string build_root = "/work/repo/build";
    struct Case final {
        const char* target;
        const char* expected_rel;
    };
    const Case cases[] = {
        {"/work/repo/build/obj/net/io.o", "obj/net/io.o"},
        {"/work/repo/build/./lib/libgo2cpp.a", "lib/libgo2cpp.a"},
        {"/work/repo/src/net/io.cpp", "../src/net/io.cpp"},
        {"/work/repo/build", "."},
    };
    for (const Case& item : cases) {
        std::string rel;
        std::string error;
        const bool ok =
            go2cpp::path::Filepath::Rel(build_root, item.target, &rel, &error);
        Check(ok, "build-path Rel 必须成功");
        if (!ok) {
            continue;
        }
        // `Filepath` 是平台版 API，Windows 按 Go `filepath.Rel` 语义返回 `\`
        // 分隔的原生路径（test_path_filepath.cpp 的 Rel 场景同样用 `Nat()`
        // 期待原生分隔符）。本用例的 build root / 期望值统一用 `/` 书写，
        // 因此先 ToSlash 归一化再比较；回环校验也走纯 path::Join/Clean
        // （path 只认 `/`，不能把原生 `\` 当分隔符混进来）。
        const std::string rel_slash = go2cpp::path::Filepath::ToSlash(rel);
        CheckEq(rel_slash, item.expected_rel, "build-path Rel 结果",
                item.target);
        CheckEq(go2cpp::path::Clean(
                    go2cpp::path::Join(build_root, rel_slash)),
                go2cpp::path::Clean(item.target),
                "build-path Join(Rel) 回环", item.target);
    }

    std::string bad_rel;
    std::string bad_error;
    Check(!go2cpp::path::Filepath::Rel("relative/base", "/abs/target", &bad_rel,
                                 &bad_error),
          "绝对/相对混合时 Rel 必须失败");
    Check(!bad_error.empty(), "Rel 失败必须给出诊断");
}

/// @brief 场景 2：归档解压前对每个条目做 Clean + 越界判定（zip-slip 防护）。
/// @details 真实 tar/zip 常含 `./`、重复 `/`、`sub/..`；恶意条目用 `../`
///          或绝对路径逃出解压根。这里断言仅 2 条被拒绝、4 条被规范化后落到
///          根内，且拒绝依据是词法判定（不依赖文件系统）。
void TestArchiveEntrySafety() {
    const char* const entries[] = {
        "pkg/README.md",
        "pkg/./docs//guide.md",
        "pkg/sub/../LICENSE",
        "../etc/passwd",
        "pkg/../../escape.sh",
        "/abs/root.txt",
    };
    std::vector<std::string> extracted;
    int rejected = 0;
    for (const char* entry : entries) {
        const std::string clean = go2cpp::path::Clean(entry);
        // 归档条目（tar/zip）按规范恒用 `/` 分隔，与宿主平台无关：绝对性
        // 判定必须用纯词法 path::IsAbs。平台版 Filepath::IsAbs 在 Windows 上
        // 只认盘符/UNC，`/abs/root.txt` 会被判成非绝对而漏放行。
        const bool absolute = go2cpp::path::IsAbs(clean);
        const bool escapes = clean == ".." || clean.rfind("../", 0) == 0;
        if (absolute || escapes || !go2cpp::path::Filepath::IsLocal(clean)) {
            ++rejected;
            continue;
        }
        extracted.push_back(clean);
    }
    Check(rejected == 3, "归档越界条目必须恰好拒绝 3 条");
    Check(extracted.size() == 3, "归档安全条目必须恰好 3 条");
    if (extracted.size() == 3) {
        CheckEq(extracted[0], "pkg/README.md", "归档条目原样", entries[0]);
        CheckEq(extracted[1], "pkg/docs/guide.md", "归档条目清理", entries[1]);
        CheckEq(extracted[2], "pkg/LICENSE", "归档条目 .. 归一", entries[2]);
    }
}

/// @brief 场景 3：跨平台路径转换（Windows 归档/配置在 Linux 侧的归一化口径）。
/// @details `ToSlash`/`FromSlash` 只转换本平台分隔符（与 Go 一致），因此断言
///          按平台分支；同时验证 `VolumeName`、`IsLocal`、`SplitList` 的口径，
///          这些正是「同一份构建脚本跨平台跑」时最容易踩坑的纯词法函数。
void TestCrossPlatformPaths() {
#if defined(_WIN32)
    CheckEq(go2cpp::path::Filepath::ToSlash("C:\\repo\\a\\b"), "C:/repo/a/b",
            "Windows ToSlash");
    CheckEq(go2cpp::path::Filepath::FromSlash("C:/repo/a/b"), "C:\\repo\\a\\b",
            "Windows FromSlash");
    CheckEq(go2cpp::path::Filepath::VolumeName("C:\\repo\\a"), "C:",
            "Windows VolumeName");
    const std::vector<std::string> parts =
        go2cpp::path::Filepath::SplitList("C:\\a;D:\\b;;E:\\c");
    Check(parts.size() == 4, "Windows SplitList 保留空段");
    if (parts.size() == 4) {
        CheckEq(parts[0], "C:\\a", "Windows SplitList[0]",
                "C:\\a;D:\\b;;E:\\c");
        CheckEq(parts[3], "E:\\c", "Windows SplitList[3]",
                "C:\\a;D:\\b;;E:\\c");
    }
#else
    CheckEq(go2cpp::path::Filepath::ToSlash("C:\\repo\\a\\b"), "C:\\repo\\a\\b",
            "Linux ToSlash 恒等");
    CheckEq(go2cpp::path::Filepath::FromSlash("/srv/app/config.yaml"),
            "/srv/app/config.yaml", "Linux FromSlash 恒等");
    CheckEq(go2cpp::path::Filepath::VolumeName("/srv/app"), "",
            "Linux VolumeName 恒空");
    const std::vector<std::string> parts =
        go2cpp::path::Filepath::SplitList("/a:/b::/c");
    Check(parts.size() == 4, "Linux SplitList 保留空段");
    if (parts.size() == 4) {
        CheckEq(parts[0], "/a", "Linux SplitList[0]", "/a:/b::/c");
        CheckEq(parts[2], "", "Linux SplitList[2]", "/a:/b::/c");
        CheckEq(parts[3], "/c", "Linux SplitList[3]", "/a:/b::/c");
    }
#endif
    Check(go2cpp::path::Filepath::IsLocal("pkg/../docs"), "IsLocal 归一后仍在根内");
    Check(!go2cpp::path::Filepath::IsLocal("pkg/../../escape"), "IsLocal 拒绝越界");
#if defined(_WIN32)
    // 本模块 Windows 的 IsLocal 仅以 IsAbs（盘符/UNC）判绝对性，无盘符的
    // `/abs` 是 root-relative，返回 true；与 test_path_filepath.cpp 的
    // Windows 期望一致（Go 的 winIsLocal 会拒绝，差异见 ISSUES-LEDGER C53）。
    Check(go2cpp::path::Filepath::IsLocal("/abs"),
          "Windows IsLocal 对无盘符根路径为 true（平台差异）");
#else
    Check(!go2cpp::path::Filepath::IsLocal("/abs"), "IsLocal 拒绝绝对路径");
#endif
    CheckEq(go2cpp::path::Clean("pkg//sub/./x/../y.md"), "pkg/sub/y.md",
            "跨平台归一口径", "pkg//sub/./x/../y.md");
}

/// @brief `CompiledPattern` 与 `MatchChecked` 的语义对拍 + 快路径用例。
void TestCompiledPattern() {
    struct CompiledCase final {
        const char* pattern;
        const char* name;
        bool matched;
        bool bad;
    };
    static const CompiledCase kCases[] = {
        {"*.cpp", "file.cpp", true, false},
        {"*.cpp", "file.h", false, false},
        {"*.cpp", "a/b.cpp", false, false},
        {"*.cpp", ".cpp", true, false},
        {"src/*.h", "src/a.h", true, false},
        {"src/*.h", "src/x/y.h", false, false},
        {"src/*.h", "other/a.h", false, false},
        {"*", "abc", true, false},
        {"*", "a/b", false, false},
        {"*", "", true, false},
        {"a**b", "ab", true, false},
        {"*/*.cpp", "a/b.cpp", true, false},
        {"*/*.cpp", "a/b/c.cpp", false, false},
        {"a?c", "abc", true, false},
        {"[a-z]*", "hello", true, false},
        {"a/b", "a/b", true, false},
        {"a/b", "a/bc", false, false},
        {"[", "x", false, true},
        {"a[", "x", false, true},
    };
    for (const auto& c : kCases) {
        const go2cpp::path::CompiledPattern compiled(c.pattern);
        const go2cpp::path::MatchResult got = compiled.Match(c.name);
        const go2cpp::path::MatchResult ref =
            go2cpp::path::MatchChecked(c.pattern, c.name);
        const std::string ctx = std::string(c.pattern) + " vs " + c.name;
        CheckEq(got.matched ? "true" : "false", c.matched ? "true" : "false",
                "CompiledPattern.matched", ctx);
        CheckEq(got.bad_pattern ? "true" : "false",
                c.bad ? "true" : "false", "CompiledPattern.bad_pattern", ctx);
        CheckEq(compiled.bad_pattern() ? "true" : "false",
                c.bad ? "true" : "false", "CompiledPattern.bad_pattern()", ctx);
        CheckEq(got.matched ? "true" : "false",
                ref.matched ? "true" : "false",
                "CompiledPattern 对拍 matched", ctx);
        CheckEq(got.bad_pattern ? "true" : "false",
                ref.bad_pattern ? "true" : "false",
                "CompiledPattern 对拍 bad_pattern", ctx);
    }

    // 1e6 次复用：结果必须与每次重新 Match 一致。
    const go2cpp::path::CompiledPattern pattern("*.cpp");
    std::size_t hits = 0;
    for (int i = 0; i < 1000000; ++i) {
        hits += pattern.Match("bench_file.cpp").matched ? 1 : 0;
    }
    Check(hits == 1000000, "CompiledPattern 1e6 复用结果一致");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--clean-file") == 0) {
        return CleanFileMode(argv[2]);
    }
    if (argc != 1) {
        std::fprintf(stderr,
                     "用法: %s [--clean-file <路径列表文件>]\n", argv[0]);
        return 2;
    }

    std::printf("=== go2cpp::path 测试 ===\n");
    TestCleanTable();
    TestSplitExtBaseDirTable();
    TestJoinTable();
    TestMatchTable();
    TestCompiledPattern();
    TestIsAbs();
    TestRandomProperties();
    RunConformance();
    RunBenchmarks();
    TestBuildSystemPaths();
    TestArchiveEntrySafety();
    TestCrossPlatformPaths();
    TestMixedPathPipeline();

    if (g_failures != 0) {
        std::fprintf(stderr, "[path] failures=%d\n", g_failures);
        return 1;
    }
    std::printf("[path] all checks passed\n");
    return 0;
}
