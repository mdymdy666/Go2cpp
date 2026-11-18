// compress 三个哨兵错误的直接断言（public API 100% 覆盖补测，2026-11-18）。
//
// 覆盖此前只被间接使用的 ErrHeader / ErrUnexpectedEof / ErrDictionary：
// 非空、文本非空、重复调用保持指针身份（哨兵按地址比较）。
#include <cstdio>

#include "go2cpp/compress/errors.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what);
    }
}

}  // namespace

int main() {
    const auto header = go2cpp::compress::ErrHeader();
    const auto eof = go2cpp::compress::ErrUnexpectedEof();
    const auto dict = go2cpp::compress::ErrDictionary();
    Check(header != nullptr, "ErrHeader non-null");
    Check(eof != nullptr, "ErrUnexpectedEof non-null");
    Check(dict != nullptr, "ErrDictionary non-null");
    Check(go2cpp::compress::ErrHeader() == header, "ErrHeader stable identity");
    Check(go2cpp::compress::ErrUnexpectedEof() == eof, "ErrUnexpectedEof stable identity");
    Check(go2cpp::compress::ErrDictionary() == dict, "ErrDictionary stable identity");
    Check(!header->Message().empty(), "ErrHeader message non-empty");
    Check(!eof->Message().empty(), "ErrUnexpectedEof message non-empty");
    Check(!dict->Message().empty(), "ErrDictionary message non-empty");
    std::printf("[compress-sentinel] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
