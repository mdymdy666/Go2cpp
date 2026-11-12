// 单操作 cache-miss 计数：perf stat 包住整个进程，none 作为初始化基线。
// 用法：taskset -c 2 perf stat -e cache-misses,cache-references,instructions,cycles \
//          ./cache_probe --op soa_fieldsum --n 2097152 --rounds 5
#define main soa_bench_v2_main
#include "simdvector_soa_bench_v2.cpp"
#undef main

int main(int argc, char** argv) {
    std::string op = "none";
    std::size_t n = 2u << 20;
    int rounds = 5;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--op" && i + 1 < argc) op = argv[++i];
        else if (a == "--n" && i + 1 < argc) n = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--rounds" && i + 1 < argc) rounds = std::atoi(argv[++i]);
    }
    Arrays arr(n);  // 初始化与 op 无关，作为基线
    std::uint64_t sink = 0;
    for (int r = 0; r < rounds; ++r) {
        if (op == "aos_add") {
            AddAos(arr.a.data(), arr.b.data(), arr.c.data(), n);
            sink += static_cast<std::uint64_t>(arr.c[0].x);
        } else if (op == "soa_add") {
            AddScalar(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
            sink += static_cast<std::uint64_t>(arr.sc.xs()[0]);
        } else if (op == "aos_fieldsum") {
            sink += static_cast<std::uint64_t>(SumXAos(arr.a.data(), n));
        } else if (op == "soa_fieldsum") {
            sink += static_cast<std::uint64_t>(SumXSoa(arr.sa.xs(), n));
        } else if (op == "soa_fieldsum_avx2") {
            sink += static_cast<std::uint64_t>(SumXSoaAvx2(arr.sa.xs(), n));
        } else if (op == "aos_fieldsum_avx2") {
            sink += static_cast<std::uint64_t>(SumXAosAvx2(arr.a.data(), n));
        } else if (op == "aos_gather") {
            for (std::uint32_t i : arr.idx) sink += static_cast<std::uint64_t>(arr.a[i].x + arr.a[i].y);
        } else if (op == "soa_gather") {
            for (std::uint32_t i : arr.idx) sink += static_cast<std::uint64_t>(arr.sa[i].x + arr.sa[i].y);
        }
    }
    g_sink = sink;
    const std::size_t units = (op.find("gather") != std::string::npos) ? arr.idx.size() : n;
    std::printf("op=%s n=%zu rounds=%d units_total=%zu sink=%llu\n", op.c_str(), n, rounds,
                units * static_cast<std::size_t>(rounds), static_cast<unsigned long long>(sink));
    return 0;
}
