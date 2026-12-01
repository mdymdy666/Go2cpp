// Go2Cpp app 模块最小示例：KvTable 文本解析 + 二进制往返 + 覆盖语义。
/*
 * 编译（仓库根目录，命令写成单行，避免注释行尾的反斜杠触发续行）：
 *   mkdir -p .build-example-app && g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude examples/app/kv_demo.cpp src/app/kv.cpp src/app/frame.cpp -pthread -o .build-example-app/kv_demo
 *   ./.build-example-app/kv_demo
 *
 * 依赖：app 不是 header-only。KvTable 的成员函数实现在 src/app/kv.cpp，而
 * kv.cpp 的二进制 varint/字符串原语调用 src/app/frame.cpp 的
 * PutVarint/GetVarint/PutString/GetString（声明在 include/go2cpp/app/frame.hpp），
 * 所以最小直编必须同时带上这两个 .cpp。其余 app 核心源文件（stream_table/
 * transport/resource/kv_stream/connection/gateway/realtime_room）没有被本示例
 * 引用，链接时不需要；CMake 的 go2cpp_app 会整包编译它们。
 */
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "go2cpp/app/kv.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

// 任一条断言失败就打印 MISMATCH，main 汇总后返回 1。
bool Check(bool condition, const char* what) {
    ++g_checks;
    if (condition) {
        return true;
    }
    ++g_failures;
    std::printf("MISMATCH: %s\n", what);
    return false;
}

// 把条目按 "k1=v1,k2=v2" 拼出来，用于打印顺序；空值原样留空。
std::string EntriesText(const go2cpp::app::KvTable& table) {
    std::string out;
    for (const auto& entry : table.entries()) {
        if (!out.empty()) {
            out += ",";
        }
        out += entry.first;
        out += "=";
        out += entry.second;
    }
    return out;
}

}  // namespace

int main() {
    using go2cpp::app::KvTable;

    bool ok = true;
    std::string error;

    // 1) 文本解析：k1=v1;k2=v2;k3= —— 顺序、空值、不存在的键。
    const std::string text = "k1=v1;k2=v2;k3=";
    KvTable table;
    const bool parsed = KvTable::ParseText(text, &table, &error);
    ok = Check(parsed, "ParseText(k1=v1;k2=v2;k3=) 应成功") && ok;
    if (!parsed) {
        std::printf("parse error: %s\n", error.c_str());
        std::printf("RESULT: FAIL checks=%d failures=%d\n", g_checks, g_failures);
        return 1;
    }
    ok = Check(table.size() == 3, "文本解析后应有 3 行") && ok;
    if (table.size() == 3) {
        ok = Check(table.entries()[0].first == "k1" && table.entries()[1].first == "k2" &&
                       table.entries()[2].first == "k3",
                   "文本解析应保持 k1,k2,k3 的插入顺序") &&
             ok;
    }
    ok = Check(table.Get("k1") == "v1", "k1 的值应为 v1") && ok;
    ok = Check(table.Get("k2") == "v2", "k2 的值应为 v2") && ok;
    ok = Check(table.Find("k3") != nullptr && table.Get("k3").empty(),
               "k3= 应存在且值为空串") &&
         ok;
    ok = Check(table.Find("missing") == nullptr, "不存在的键 Find 应返回 nullptr") && ok;
    std::printf("text: rows=%zu order=[%s] k3_len=%zu\n", table.size(),
                EntriesText(table).c_str(), table.Get("k3").size());

    // 2) 覆盖语义：对已有键 Set 只更新值，行数与位置都不变。
    const bool inserted = table.Set("k2", "v2-updated");
    ok = Check(!inserted, "对已有键 Set 应返回 false（覆盖而非新增）") && ok;
    ok = Check(table.size() == 3, "覆盖后行数应仍为 3") && ok;
    ok = Check(table.Get("k2") == "v2-updated", "覆盖后 k2 的值应更新") && ok;
    if (table.size() == 3) {
        ok = Check(table.entries()[1].first == "k2", "覆盖不应改变 k2 的位置（仍在下标 1）") &&
             ok;
        ok = Check(table.entries()[0].first == "k1" && table.entries()[2].first == "k3",
                   "覆盖不应改变其余键的顺序") &&
             ok;
    }
    ok = Check(table.Set("k4", "v4"), "新键 Set 应返回 true") && ok;
    ok = Check(table.size() == 4 && table.entries()[3].first == "k4",
               "新键应追加到表尾") &&
         ok;
    std::printf("overwrite: rows=%zu order=[%s] inserted_existing=%d k2=%s\n",
                table.size(), EntriesText(table).c_str(), inserted ? 1 : 0,
                table.Get("k2").c_str());

    // 3) 二进制编码 -> 解码往返：键、值、顺序、空值、覆盖值都应保留。
    const std::vector<std::uint8_t> binary = table.ToBinary();
    KvTable decoded;
    error.clear();
    const bool binary_ok =
        KvTable::ParseBinary(binary.data(), binary.size(), &decoded, &error);
    ok = Check(binary_ok, "ParseBinary(ToBinary()) 应成功") && ok;
    if (binary_ok) {
        ok = Check(decoded == table, "二进制往返后键、值、顺序应完全一致") && ok;
        ok = Check(decoded.ToText() == table.ToText(), "二进制往返后文本编码应一致") && ok;
        ok = Check(decoded.Get("k2") == "v2-updated", "往返后覆盖值应保留") && ok;
        ok = Check(decoded.Get("k3").empty(), "往返后空值应保留") && ok;
    }
    std::printf("binary: bytes=%zu roundtrip=%s rows=%zu text=[%s]\n", binary.size(),
                binary_ok && decoded == table ? "ok" : "MISMATCH", decoded.size(),
                decoded.ToText().c_str());

    // 4) 失败路径：空键非法，且给出可读错误。
    KvTable bad;
    error.clear();
    const bool bad_parsed = KvTable::ParseText("=v", &bad, &error);
    ok = Check(!bad_parsed, "空键 =v 应解析失败") && ok;
    ok = Check(!error.empty(), "解析失败应写入可读 error") && ok;
    std::printf("bad-input: parsed=%d error=\"%s\"\n", bad_parsed ? 1 : 0, error.c_str());

    if (!ok || g_failures != 0) {
        std::printf("RESULT: FAIL checks=%d failures=%d\n", g_checks, g_failures);
        return 1;
    }
    std::printf("RESULT: PASS checks=%d failures=0\n", g_checks);
    return 0;
}
