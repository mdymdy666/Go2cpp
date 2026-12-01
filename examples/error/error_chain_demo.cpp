// Go2Cpp error 模块最小示例：NewError 建错误值 → Wrap 成链 → Is 身份匹配 → UnwrapAll 逐层展开。
//
// 编译（仓库根目录）：
//   mkdir -p .build-example-error && g++ -std=c++17 -O2 -Iinclude \
//     examples/error/error_chain_demo.cpp src/error/legacy.cpp \
//     -pthread -o .build-example-error/error_chain_demo
//   ./.build-example-error/error_chain_demo
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "go2cpp/error/legacy.hpp"

namespace {

// 期望值集中在这里，变异时只改这一处（README 的「变异」用它演示红绿）。
constexpr std::size_t kExpectedDepth = 3;
constexpr bool kExpectIsSentinel = true;
constexpr bool kExpectIsSameText = false;
constexpr char kExpectedMessage[] =
    "connect upstream: dial tcp 127.0.0.1:8080: connection refused";

// 逐层展开错误链。
// 关键点：go2cpp::UnwrapAll(err) 返回的是**直接**原因（单层，与 Go 的 errors.Unwrap
// 同粒度），不是整条链；整链要自己迭代，或者用 WalkErrors 遍历错误图。
std::vector<go2cpp::ErrorPtr> UnwrapChain(const go2cpp::ErrorPtr& error) {
    std::vector<go2cpp::ErrorPtr> levels;
    for (go2cpp::ErrorPtr current = error; current;) {
        levels.push_back(current);
        const auto causes = go2cpp::UnwrapAll(current);
        current = causes.empty() ? go2cpp::ErrorPtr{} : causes.front();
    }
    return levels;
}

// 任一条断言失败就打印 MISMATCH，main 汇总后返回 1。
bool Check(bool condition, const char* what) {
    if (condition) {
        return true;
    }
    std::printf("MISMATCH: %s\n", what);
    return false;
}

}  // namespace

int main() {
    // 1) 两条 NewError：一条做链底「哨兵」，另一条文本完全相同、但身份不同（负例）。
    const go2cpp::ErrorPtr sentinel = go2cpp::NewError("connection refused");
    const go2cpp::ErrorPtr same_text = go2cpp::NewError("connection refused");

    // 2) 两层 Wrap 组成链：connect upstream → dial tcp … → connection refused。
    //    第一个参数是被包装的原因，第二个参数是当前层描述。
    const go2cpp::ErrorPtr chain =
        go2cpp::Wrap(go2cpp::Wrap(sentinel, "dial tcp 127.0.0.1:8080"),
                     "connect upstream");

    // 3) Message() 把同类型 WrappedError 链展平成 "a: b: c"，一次拿到面向用户的全文。
    const std::string message = go2cpp::ErrorMessage(chain);

    // 4) 用 UnwrapAll 逐层展开，并打印每一层的 Message()。
    //    levels[0] 的文本就是整链展平结果，与 message 相同。
    const std::vector<go2cpp::ErrorPtr> levels = UnwrapChain(chain);
    for (std::size_t i = 0; i < levels.size(); ++i) {
        std::printf("unwrap[%zu] = %s\n", i,
                    go2cpp::ErrorMessage(levels[i]).c_str());
    }
    std::printf("depth = %zu\n", levels.size());

    // 5) Is 按错误值身份（对象地址）匹配，不是文本比较。
    const bool is_sentinel = go2cpp::Is(chain, sentinel);
    const bool is_same_text = go2cpp::Is(chain, same_text);
    std::printf("Is(chain, sentinel) = %s\n", is_sentinel ? "true" : "false");
    std::printf("Is(chain, same-text new error) = %s\n",
                is_same_text ? "true" : "false");

    // 6) 断言：与 README「期望输出」逐行对应。
    bool ok = true;
    ok = Check(message == kExpectedMessage, "chain 展平文本与期望不一致") && ok;
    ok = Check(levels.size() == kExpectedDepth, "链深度与期望不一致") && ok;
    ok = Check(is_sentinel == kExpectIsSentinel,
               "Is(chain, sentinel) 与期望不一致") &&
         ok;
    ok = Check(is_same_text == kExpectIsSameText,
               "Is(chain, same-text new error) 与期望不一致") &&
         ok;
    if (!ok) {
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
