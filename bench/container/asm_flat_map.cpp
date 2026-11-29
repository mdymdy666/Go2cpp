// objdump 指令数载体：noinline 薄封装，避免内联把调用方一起算进去。
#include "go2cpp/container/flat_map.hpp"

using M = go2cpp::container::flat_map<int, int>;

__attribute__((noinline)) bool AsmFind(M& m, int k) { return m.find(k) != m.end(); }
__attribute__((noinline)) bool AsmInsert(M& m, int k) {
    return m.insert({k, k}).second;
}

int main() {
    M m;
    m.reserve(4096);
    for (int i = 0; i < 2048; ++i) {
        AsmInsert(m, i);
    }
    return AsmFind(m, 1024) ? 0 : 1;
}
