// cache 层次带宽/延迟实测（本机口径）。
// 编译：g++ -O2 -march=native -std=c++17 bw_probe_v2.cpp -o bw_probe
// 运行：taskset -c 2 ./bw_probe
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

double Median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

volatile std::uint64_t g_sink = 0;

// 顺序读：整块求和（编译器可向量化），测流式读带宽。
double ReadBandwidth(std::size_t bytes, int rounds) {
    std::vector<std::uint64_t> buf(bytes / 8);
    for (std::size_t i = 0; i < buf.size(); ++i) buf[i] = i * 0x9E3779B97F4A7C15ULL;
    const std::size_t passes = std::max<std::size_t>(1, (512ULL << 20) / bytes);
    std::vector<double> bw;
    for (int r = 0; r < rounds; ++r) {
        std::uint64_t sum = 0;
        const auto t0 = Clock::now();
        for (std::size_t p = 0; p < passes; ++p) {
            for (std::size_t i = 0; i < buf.size(); ++i) sum += buf[i];
        }
        const auto t1 = Clock::now();
        g_sink = sum;
        const double sec = std::chrono::duration<double>(t1 - t0).count();
        bw.push_back(static_cast<double>(bytes * passes) / sec / 1e9);
    }
    return Median(bw);
}

// 拷贝：先 memset 目标缓冲，避免把缺页算进计时。
double CopyBandwidth(std::size_t bytes, int rounds) {
    std::vector<std::uint64_t> src(bytes / 8), dst(bytes / 8);
    for (std::size_t i = 0; i < src.size(); ++i) src[i] = i;
    std::memset(dst.data(), 0, bytes);
    const std::size_t passes = std::max<std::size_t>(1, (256ULL << 20) / bytes);
    std::vector<double> bw;
    for (int r = 0; r < rounds; ++r) {
        const auto t0 = Clock::now();
        for (std::size_t p = 0; p < passes; ++p) {
            std::memcpy(dst.data(), src.data(), bytes);
        }
        const auto t1 = Clock::now();
        g_sink = dst[static_cast<std::size_t>(r) % dst.size()];
        const double sec = std::chrono::duration<double>(t1 - t0).count();
        bw.push_back(static_cast<double>(bytes * passes) / sec / 1e9);
    }
    return Median(bw);
}

// 指针追逐：每 64B 一个节点，next 指向随机节点；测依赖加载延迟。
double PointerChaseNs(std::size_t bytes) {
    const std::size_t n = bytes / 64;
    std::vector<std::uint32_t> perm(n);
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    for (std::size_t i = 0; i < n; ++i) perm[i] = static_cast<std::uint32_t>(i);
    for (std::size_t i = n - 1; i > 0; --i) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        const std::size_t j = static_cast<std::size_t>(state % (i + 1));
        std::swap(perm[i], perm[j]);
    }
    std::vector<std::uint32_t> link(n);
    for (std::size_t i = 0; i < n; ++i) link[perm[i]] = perm[(i + 1) % n];
    const std::size_t steps = 20u << 20;
    std::uint32_t cur = 0;
    const auto t0 = Clock::now();
    for (std::size_t s = 0; s < steps; ++s) cur = link[cur];
    const auto t1 = Clock::now();
    g_sink = cur;
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / steps;
}
}  // namespace

int main() {
    const std::size_t sizes[] = {16u << 10, 256u << 10, 8u << 20, 256u << 20};
    const char* names[] = {"16KB", "256KB", "8MB", "256MB"};
    std::printf("工作集,读 GB/s,拷贝 GB/s,指针追逐 ns\n");
    for (int i = 0; i < 4; ++i) {
        const double rd = ReadBandwidth(sizes[i], 5);
        const double cp = CopyBandwidth(sizes[i], 5);
        const double lat = PointerChaseNs(sizes[i]);
        std::printf("%s,%.2f,%.2f,%.2f\n", names[i], rd, cp, lat);
    }
    return 0;
}
