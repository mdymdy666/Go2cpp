// 正确性对拍：AoS/SoA 各 add 变体逐位一致（含尾部 10007 % 16 的尾巴）。
#define main soa_bench_v2_main
#include "simdvector_soa_bench_v2.cpp"
#undef main

int main() {
    constexpr std::size_t n = 10007;
    Arrays arr(n);
    std::vector<Point> aos(n), ref(n);
    AddAos(arr.a.data(), arr.b.data(), aos.data(), n);
    AddScalar(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
    std::size_t bad = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (arr.sc[i].x != aos[i].x || arr.sc[i].y != aos[i].y) ++bad;
    }
    AddSse2(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
    for (std::size_t i = 0; i < n; ++i) {
        if (arr.sc[i].x != aos[i].x || arr.sc[i].y != aos[i].y) ++bad;
    }
    AddAvx2(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
    for (std::size_t i = 0; i < n; ++i) {
        if (arr.sc[i].x != aos[i].x || arr.sc[i].y != aos[i].y) ++bad;
    }
    AddAvx512(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
    for (std::size_t i = 0; i < n; ++i) {
        if (arr.sc[i].x != aos[i].x || arr.sc[i].y != aos[i].y) ++bad;
    }
    // v[i] gather 与池内值一致。
    for (std::size_t i = 0; i < n; ++i) {
        if (arr.sa[i].x != arr.a[i].x || arr.sa[i].y != arr.a[i].y) ++bad;
    }
    std::printf("n=%zu mismatches=%zu\n", n, bad);
    return bad == 0 ? 0 : 1;
}
