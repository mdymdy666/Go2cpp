// SIMDVector<Point> 最小 SoA 原型 A/B（v2：CPU 时间 + 每项 3 次取最小值）。
//   AoS：std::vector<Point>（Point{x,y} 交错，8B/元素）
//   SoA：两个 64B 对齐 MemoryPool<int>（xs/ys 各 4B/元素）
// 批量 add/reduce 按字段池分别走 SIMD 循环；v[i] 走 gather 慢路径。
//
// 编译：g++ -O3 -march=native -fno-tree-vectorize -std=c++17 simdvector_soa_bench_v2.cpp -o soa_bench
// 运行：taskset -c 2 ./soa_bench --n 2097152 --rounds 5
#include <immintrin.h>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
volatile std::uint64_t g_sink = 0;

double CpuNowNs() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) * 1e9 + static_cast<double>(ts.tv_nsec);
}
double Median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
double Cv(const std::vector<double>& v) {
    double m = 0;
    for (double x : v) m += x;
    m /= static_cast<double>(v.size());
    double s = 0;
    for (double x : v) s += (x - m) * (x - m);
    return m == 0 ? 0 : std::sqrt(s / static_cast<double>(v.size())) / m * 100.0;
}

// ---- 64B 对齐字段池；正式实现补 growth/COW/allocator 参数 ----
template <class T>
class MemoryPool {
public:
    MemoryPool() = default;
    ~MemoryPool() { std::free(data_); }
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;
    void Resize(std::size_t n) {
        if (n <= capacity_) { size_ = n; return; }
        void* p = nullptr;
        if (posix_memalign(&p, 64, n * sizeof(T)) != 0) std::abort();
        if (data_ != nullptr) { std::memcpy(p, data_, size_ * sizeof(T)); std::free(data_); }
        data_ = static_cast<T*>(p);
        capacity_ = size_ = n;
    }
    T* data() { return data_; }
    const T* data() const { return data_; }
    std::size_t size() const { return size_; }
    T& operator[](std::size_t i) { return data_[i]; }
    const T& operator[](std::size_t i) const { return data_[i]; }
private:
    T* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t capacity_ = 0;
};

struct Point { int x; int y; };

class SimdVectorPoint {
public:
    void Resize(std::size_t n) { xs_.Resize(n); ys_.Resize(n); }
    std::size_t size() const { return xs_.size(); }
    Point operator[](std::size_t i) const { return Point{xs_[i], ys_[i]}; }  // gather 慢路径
    int* xs() { return xs_.data(); }
    int* ys() { return ys_.data(); }
    const int* xs() const { return xs_.data(); }
    const int* ys() const { return ys_.data(); }
    // 跨 pool zipper 迭代器：operator* 构造 T，属于慢路径。
    class iterator {
    public:
        iterator(const SimdVectorPoint* o, std::size_t i) : owner_(o), index_(i) {}
        Point operator*() const { return (*owner_)[index_]; }
        iterator& operator++() { ++index_; return *this; }
        bool operator!=(const iterator& other) const { return index_ != other.index_; }
    private:
        const SimdVectorPoint* owner_;
        std::size_t index_;
    };
    iterator begin() const { return iterator(this, 0); }
    iterator end() const { return iterator(this, size()); }
private:
    MemoryPool<int> xs_;
    MemoryPool<int> ys_;
};

// ---- 批量 add：每个字段池一个连续循环 ----
void AddScalar(const int* ax, const int* ay, const int* bx, const int* by, int* cx, int* cy,
               std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) { cx[i] = ax[i] + bx[i]; cy[i] = ay[i] + by[i]; }
}
void AddSse2(const int* ax, const int* ay, const int* bx, const int* by, int* cx, int* cy,
             std::size_t n) {
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(cx + i),
                         _mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ax + i)),
                                       _mm_loadu_si128(reinterpret_cast<const __m128i*>(bx + i))));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(cy + i),
                         _mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ay + i)),
                                       _mm_loadu_si128(reinterpret_cast<const __m128i*>(by + i))));
    }
    for (; i < n; ++i) { cx[i] = ax[i] + bx[i]; cy[i] = ay[i] + by[i]; }
}
void AddAvx2(const int* ax, const int* ay, const int* bx, const int* by, int* cx, int* cy,
             std::size_t n) {
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(cx + i),
                            _mm256_add_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ax + i)),
                                             _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bx + i))));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(cy + i),
                            _mm256_add_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(ay + i)),
                                             _mm256_loadu_si256(reinterpret_cast<const __m256i*>(by + i))));
    }
    for (; i < n; ++i) { cx[i] = ax[i] + bx[i]; cy[i] = ay[i] + by[i]; }
}
void AddAvx512(const int* ax, const int* ay, const int* bx, const int* by, int* cx, int* cy,
               std::size_t n) {
    std::size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        _mm512_storeu_si512(cx + i, _mm512_add_epi32(_mm512_loadu_si512(ax + i), _mm512_loadu_si512(bx + i)));
        _mm512_storeu_si512(cy + i, _mm512_add_epi32(_mm512_loadu_si512(ay + i), _mm512_loadu_si512(by + i)));
    }
    for (; i < n; ++i) { cx[i] = ax[i] + bx[i]; cy[i] = ay[i] + by[i]; }
}
void AddAos(const Point* a, const Point* b, Point* c, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) { c[i].x = a[i].x + b[i].x; c[i].y = a[i].y + b[i].y; }
}

// ---- 只读 x 字段：AoS 额外拉入 y，浪费一半 cache line ----
std::int64_t SumXAos(const Point* p, std::size_t n) {
    std::int64_t s = 0;
    for (std::size_t i = 0; i < n; ++i) s += p[i].x;
    return s;
}
std::int64_t SumXSoa(const int* x, std::size_t n) {
    std::int64_t s = 0;
    for (std::size_t i = 0; i < n; ++i) s += x[i];
    return s;
}
std::int64_t SumXSoaAvx2(const int* x, std::size_t n) {
    __m256i acc = _mm256_setzero_si256();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(x + i));
        const __m256i lo = _mm256_cvtepi32_epi64(_mm256_castsi256_si128(v));
        const __m256i hi = _mm256_cvtepi32_epi64(_mm256_extracti128_si256(v, 1));
        acc = _mm256_add_epi64(acc, _mm256_add_epi64(lo, hi));
    }
    alignas(32) std::int64_t lanes[4];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), acc);
    std::int64_t s = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < n; ++i) s += x[i];
    return s;
}
// AoS 的 AVX2 版本必须先解交错（deinterleave），成本明显高于 SoA。
std::int64_t SumXAosAvx2(const Point* p, std::size_t n) {
    __m256i acc = _mm256_setzero_si256();
    const __m256i mask = _mm256_setr_epi8(
        0, 1, 2, 3, 8, 9, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1,
        0, 1, 2, 3, 8, 9, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i));
        const __m256i x = _mm256_shuffle_epi8(v, mask);
        // x 的两路各含 2 个 int32 + 2 个 0；按 32 位累加，最后统一扩展。
        acc = _mm256_add_epi32(acc, x);
    }
    alignas(32) int lanes[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), acc);
    std::int64_t s = 0;
    for (int v : lanes) s += v;
    for (; i < n; ++i) s += p[i].x;
    return s;
}

struct Arrays {
    std::vector<Point> a, b, c;
    SimdVectorPoint sa, sb, sc;
    std::vector<std::uint32_t> idx;
    std::size_t n;
    explicit Arrays(std::size_t size) : n(size) {
        a.resize(n); b.resize(n); c.resize(n);
        sa.Resize(n); sb.Resize(n); sc.Resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            a[i] = Point{static_cast<int>(i * 3 + 1), static_cast<int>(i * 5 + 2)};
            b[i] = Point{static_cast<int>(i * 7 + 3), static_cast<int>(i * 11 + 4)};
            sa.xs()[i] = a[i].x; sa.ys()[i] = a[i].y;
            sb.xs()[i] = b[i].x; sb.ys()[i] = b[i].y;
        }
        idx.resize(1u << 20);
        std::uint64_t st = 0x9E3779B97F4A7C15ULL;
        for (auto& v : idx) {
            st ^= st << 13; st ^= st >> 7; st ^= st << 17;
            v = static_cast<std::uint32_t>(st % n);
        }
    }
};

struct Bench {
    // 每项跑 3 次，取最小 CPU 时间（抗调度干扰）；跨 5 轮取中位 + CV。
    template <class Fn>
    static double Run(std::size_t units, Fn&& fn) {
        double best = 1e300;
        for (int rep = 0; rep < 3; ++rep) {
            const double t0 = CpuNowNs();
            const std::uint64_t check = fn();
            const double t1 = CpuNowNs();
            g_sink = check;
            best = std::min(best, (t1 - t0) / static_cast<double>(units));
        }
        return best;
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::size_t n = 2u << 20;
    int rounds = 5;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--n" && i + 1 < argc) n = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--rounds" && i + 1 < argc) rounds = std::atoi(argv[++i]);
    }
    Arrays arr(n);
    std::printf("n=%zu aos_MiB=%.1f soa_MiB=%.1f align_x=%zu align_y=%zu gather_lookups=%zu\n", n,
                static_cast<double>(n * sizeof(Point)) / (1 << 20),
                static_cast<double>(n * 8) / (1 << 20),
                reinterpret_cast<std::uintptr_t>(arr.sa.xs()) % 64,
                reinterpret_cast<std::uintptr_t>(arr.sa.ys()) % 64, arr.idx.size());

    std::vector<double> aos_add, soa_add, sse2_add, avx2_add, avx512_add;
    std::vector<double> aos_fs, soa_fs, soa_fs_avx2, aos_fs_avx2, aos_g, soa_g;
    for (int r = 0; r < rounds; ++r) {
        const double v1 = Bench::Run(n, [&] {
            AddAos(arr.a.data(), arr.b.data(), arr.c.data(), n);
            std::uint64_t s = 0;
            for (std::size_t i = 0; i < n; i += 1024) s += static_cast<std::uint64_t>(arr.c[i].x);
            return s;
        });
        const double v2 = Bench::Run(n, [&] {
            AddScalar(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
            return static_cast<std::uint64_t>(arr.sc.xs()[0] + arr.sc.ys()[0]);
        });
        const double v3 = Bench::Run(n, [&] {
            AddSse2(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
            return static_cast<std::uint64_t>(arr.sc.xs()[0] + arr.sc.ys()[0]);
        });
        const double v4 = Bench::Run(n, [&] {
            AddAvx2(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
            return static_cast<std::uint64_t>(arr.sc.xs()[0] + arr.sc.ys()[0]);
        });
        const double v5 = Bench::Run(n, [&] {
            AddAvx512(arr.sa.xs(), arr.sa.ys(), arr.sb.xs(), arr.sb.ys(), arr.sc.xs(), arr.sc.ys(), n);
            return static_cast<std::uint64_t>(arr.sc.xs()[0] + arr.sc.ys()[0]);
        });
        const double v6 = Bench::Run(n, [&] { return static_cast<std::uint64_t>(SumXAos(arr.a.data(), n)); });
        const double v7 = Bench::Run(n, [&] { return static_cast<std::uint64_t>(SumXSoa(arr.sa.xs(), n)); });
        const double v8 = Bench::Run(n, [&] { return static_cast<std::uint64_t>(SumXSoaAvx2(arr.sa.xs(), n)); });
        const double v9 = Bench::Run(n, [&] { return static_cast<std::uint64_t>(SumXAosAvx2(arr.a.data(), n)); });
        const double v10 = Bench::Run(arr.idx.size(), [&] {
            std::uint64_t s = 0;
            for (std::uint32_t i : arr.idx) s += static_cast<std::uint64_t>(arr.a[i].x + arr.a[i].y);
            return s;
        });
        const double v11 = Bench::Run(arr.idx.size(), [&] {
            std::uint64_t s = 0;
            for (std::uint32_t i : arr.idx) s += static_cast<std::uint64_t>(arr.sa[i].x + arr.sa[i].y);
            return s;
        });
        aos_add.push_back(v1); soa_add.push_back(v2); sse2_add.push_back(v3);
        avx2_add.push_back(v4); avx512_add.push_back(v5);
        aos_fs.push_back(v6); soa_fs.push_back(v7); soa_fs_avx2.push_back(v8);
        aos_fs_avx2.push_back(v9); aos_g.push_back(v10); soa_g.push_back(v11);
        std::printf("round=%d aos_add=%.3f soa_scalar_add=%.3f soa_sse2=%.3f soa_avx2=%.3f "
                    "soa_avx512=%.3f | aos_fs=%.4f soa_fs=%.4f soa_fs_avx2=%.4f aos_fs_avx2=%.4f "
                    "| aos_g=%.3f soa_g=%.3f\n",
                    r, v1, v2, v3, v4, v5, v6, v7, v8, v9, v10, v11);
    }
    auto report = [](const char* name, const std::vector<double>& v) {
        std::printf("%-16s median=%.3f ns/elem cv=%.2f%%\n", name, Median(v), Cv(v));
    };
    report("aos_add", aos_add); report("soa_scalar_add", soa_add);
    report("soa_sse2_add", sse2_add); report("soa_avx2_add", avx2_add);
    report("soa_avx512_add", avx512_add);
    report("aos_fieldsum", aos_fs); report("soa_fieldsum", soa_fs);
    report("soa_fs_avx2", soa_fs_avx2); report("aos_fs_avx2", aos_fs_avx2);
    report("aos_gather", aos_g); report("soa_gather", soa_g);
    std::printf("sink=%llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
