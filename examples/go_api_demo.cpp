// Go2Cpp go_api 最小可运行示例（header-only，无需链接任何库）。
//
// 定位：include/go2cpp/go/** 是「Go 风格 API 别名层」——把 Go 标准库的常用
// 名字映射到 go2cpp 既有实现，本身不引入第二套运行时：
//   fmt      -> go2cpp::Sprintf / Fprintf / Appendf      （go2cpp 顶层）
//   strings  -> go2cpp::Split / Join / HasPrefix ...      （go2cpp 顶层）
//               go2cpp::strings::Builder / Map            （go2cpp::strings 别名）
//   atomic   -> go2cpp::go::AddInt64 / LoadInt64 ...      （go2cpp::go 包级函数）
//               go2cpp::go::Int64                         （Go 1.19 atomic.Int64 对应）
//   sort     -> go2cpp::sort::IntSlice                     （go_api 未提供 slices/maps 包）
//
// 编译开关 GO2CPP_WITH_GO_API 只控制 tests/go_api/** 的构建（默认 OFF）；
// 本示例不需要该开关，也不需要链接任何库，只需额外编译 error 层的
// src/error/legacy.cpp（别名层是 header-only，但它依赖的 NewError/Is
// 是非内联符号，定义在该文件里）。
//
// 编译（在仓库根目录，单行命令）：
//   g++ -std=c++17 -O2 -Wall -Wextra -Iinclude examples/go_api_demo.cpp src/error/legacy.cpp -o /tmp/go_api_demo
// 运行：
//   /tmp/go_api_demo
//
// 期望输出：四节样例 + "checks=N failures=0" + "PASS"；任一断言失败返回 1。

#include "go2cpp/go/aliases.hpp"      // fmt/strings/bytes/sort/errors/time/os/io 别名
#include "go2cpp/go/sync_atomic.hpp"  // sync/atomic 包级函数与原子类型

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

void Check(bool condition, const std::string& what) {
    ++checks;
    if (condition) {
        std::cout << "  [ok] " << what << '\n';
    } else {
        ++failures;
        std::cout << "  [FAIL] " << what << '\n';
    }
}

// 1) fmt：对应 Go fmt.Sprintf / Fprintf / Appendf。
void DemoFmt() {
    std::cout << "[fmt] Go 风格格式化\n";
    const std::string line = go2cpp::Sprintf("relay %s listening on :%d", "primary", 9000);
    std::cout << "  Sprintf -> \"" << line << "\"\n";
    Check(line == "relay primary listening on :9000", "Sprintf 输出与 Go 一致");

    go2cpp::bytes::Buffer sink;  // 内存 Writer，代替 Go 的 os.Stdout
    const auto printed = go2cpp::Fprintf(sink, "session=%06d", 42);
    Check(!printed.second && printed.first == sink.String().size(), "Fprintf 返回 (n, err)");
    Check(sink.String() == "session=000042", "Fprintf 写入的目标内容正确");

    Check(go2cpp::Appendf(std::string("id="), "%d", 7) == "id=7", "Appendf 追加格式化文本");
}

// 2) strings：对应 Go strings 包；基础函数在 go2cpp 顶层，Builder/Map 在 go2cpp::strings。
void DemoStrings() {
    std::cout << "[strings] Go 风格字符串处理\n";
    const go2cpp::StringSlice fields = go2cpp::Split("tcp,udp,unix", ",");
    Check(fields.size() == 3, "Split 得到 3 段");
    Check(go2cpp::Join(fields, "|") == "tcp|udp|unix", "Join 用 | 重新拼接");
    Check(go2cpp::HasPrefix("frame:data", "frame:"), "HasPrefix 匹配帧前缀");
    Check(go2cpp::TrimSpace("  :9000 \n") == ":9000", "TrimSpace 去掉两端空白");

    go2cpp::strings::Builder builder;  // 对应 Go strings.Builder
    builder.WriteString("go");
    builder.WriteByte('2');
    builder.WriteString("cpp");
    Check(builder.String() == "go2cpp", "strings.Builder 追加结果正确");

    const std::string title = go2cpp::strings::Map(
        [](char32_t rune) { return (rune >= U'a' && rune <= U'z') ? rune - 32 : rune; },
        "go api");
    Check(title == "GO API", "strings.Map 逐 rune 变换");
}

// 3) sync/atomic：对应 Go atomic.AddInt64 / LoadInt64 / CompareAndSwapInt64。
void DemoAtomic() {
    std::cout << "[atomic] Go 风格原子操作\n";
    std::int64_t counter = 0;  // Go: var counter int64
    Check(go2cpp::go::AddInt64(&counter, 2) == 2, "AddInt64 返回累加后的值");
    Check(go2cpp::go::AddInt64(&counter, 3) == 5, "AddInt64 再次累加");
    Check(go2cpp::go::LoadInt64(&counter) == 5, "LoadInt64 读到 5");
    Check(go2cpp::go::CompareAndSwapInt64(&counter, 5, 8), "CAS 成功把 5 换成 8");
    Check(!go2cpp::go::CompareAndSwapInt64(&counter, 5, 9), "陈旧期望值 CAS 失败");
    Check(go2cpp::go::LoadInt64(&counter) == 8, "CAS 失败不改变值");

    go2cpp::go::Int64 typed;  // 对应 Go 1.19 atomic.Int64 的方法式 API
    typed.Store(7);
    Check(typed.Add(1) == 8 && typed.Load() == 8, "atomic.Int64 方法式 API");
}

// 4) sort：对应 Go sort.IntSlice 的 Sort/Search（go_api 未提供 slices/maps 包）。
void DemoSort() {
    std::cout << "[sort] Go 风格切片排序\n";
    go2cpp::sort::IntSlice nums{3, 1, 2};
    nums.Sort();
    Check(nums.values == std::vector<int>({1, 2, 3}), "IntSlice.Sort 升序");
    Check(nums.Search(2) == 1 && nums.Search(4) == 3, "IntSlice.Search 返回插入点");
    Check(nums.Len() == 3 && nums.Less(0, 2), "Len/Less 与 Go sort.Interface 对齐");
}

}  // namespace

int main() {
    std::cout << "go2cpp go_api demo — 打开就能跑的最小示例\n\n";
    DemoFmt();
    DemoStrings();
    DemoAtomic();
    DemoSort();
    std::cout << "\nchecks=" << checks << " failures=" << failures << '\n';
    if (failures != 0) {
        std::cout << "FAIL: go_api demo 有断言失败\n";
        return 1;
    }
    std::cout << "PASS: go_api 别名层可用（仅编译 src/error/legacy.cpp，未链接任何库）\n";
    return 0;
}
