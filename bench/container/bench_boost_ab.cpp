// 四档 A/B：boost::unordered_flat_map（FCA 工业实现）vs 我们的 flat_map
// （SwissTable 自研）vs std::unordered_map（链式），key/value 均为 uint64_t。
// 四档 n = 1k/10k/100k/1M；每档固定 20M 次 find，三种查找序：
// - `find`     ：与插入顺序相同的 keys 数组（std 节点按插入序分配，预取红利）；
// - `findshuf` ：另一套固定洗牌排列，节点访问真随机（公平口径）；
// - `miss`     ：不存在的 key。
//
// 空间口径：`--space` 模式下每个容器 fork 独立子进程，插入完成后读
// `/proc/self/statm` RSS 与 mallinfo2 差值，输出
// `SPACE <tag>_<n> sizeof=<B> rss_kb=<KB> heap=<B>`（排除旧堆复用与容器间干扰）。
//
// 可复跑：bash bench/container/run_boost_ab.sh
// 输出：`ROUND <i> load=...` + `RESULT <tag>_<n>_<find|findshuf|miss> <ns>`。
#include <malloc.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include <boost/unordered/unordered_flat_map.hpp>

#include "go2cpp/container/flat_map.hpp"

namespace {

volatile std::uint64_t g_sink = 0;

template <typename F>
double NsPerOp(long long ops, F&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    const auto stop = std::chrono::steady_clock::now();
    const double ns =
        std::chrono::duration<double, std::nano>(stop - start).count();
    return ns / static_cast<double>(ops);
}

std::vector<std::uint64_t> MakeKeys(int n, unsigned seed, std::uint64_t base) {
    std::vector<std::uint64_t> keys(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), base);
    std::mt19937_64 rng(seed);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<std::uint64_t>& KeysFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) cache.resize(idx + 1);
    if (cache[idx].empty()) cache[idx] = MakeKeys(n, 20261129U, 0);
    return cache[idx];
}

const std::vector<std::uint64_t>& ShufFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) cache.resize(idx + 1);
    if (cache[idx].empty()) cache[idx] = MakeKeys(n, 20261130U, 0);
    return cache[idx];
}

const std::vector<std::uint64_t>& MissFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) cache.resize(idx + 1);
    if (cache[idx].empty()) cache[idx] = MakeKeys(n, 20261201U, 1000000000ULL);
    return cache[idx];
}

template <typename Map>
void RunOne(const char* tag, int n) {
    const std::vector<std::uint64_t>& keys = KeysFor(n);
    const std::vector<std::uint64_t>& shuf = ShufFor(n);
    const std::vector<std::uint64_t>& miss = MissFor(n);

    double find_ns = 0, shuf_ns = 0, miss_ns = 0;
    {
        Map map;
        map.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t k : keys) {
            map.insert({k, k});
        }

        const long long ops = 20000000LL;
        const long long reps = ops / n;

        std::uint64_t sum = 0;
        find_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (std::uint64_t k : keys) {
                    auto it = map.find(k);
                    if (it != map.end()) sum += it->second;
                }
            }
        });
        g_sink += sum;

        std::uint64_t ssum = 0;
        shuf_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (std::uint64_t k : shuf) {
                    auto it = map.find(k);
                    if (it != map.end()) ssum += it->second;
                }
            }
        });
        g_sink += ssum;

        std::uint64_t msum = 0;
        miss_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (std::uint64_t k : miss) {
                    auto it = map.find(k);
                    if (it != map.end()) msum += it->second;
                }
            }
        });
        g_sink += msum;
    }

    std::printf("RESULT %s_%d_find %.3f\n", tag, n, find_ns);
    std::printf("RESULT %s_%d_findshuf %.3f\n", tag, n, shuf_ns);
    std::printf("RESULT %s_%d_miss %.3f\n", tag, n, miss_ns);
}

long RssKb() {
    std::FILE* f = std::fopen("/proc/self/statm", "r");
    long pages = 0, resident = 0;
    if (f != nullptr) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

template <typename Map>
void SpaceOne(const char* tag, int n) {
    std::fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        const std::vector<std::uint64_t>& keys = KeysFor(n);
        const long rss0 = RssKb();
        const std::size_t h0 = mallinfo2().uordblks;
        {
            Map map;
            map.reserve(static_cast<std::size_t>(n));
            for (std::uint64_t k : keys) {
                map.insert({k, k});
            }
            const long rss1 = RssKb();
            const std::size_t h1 = mallinfo2().uordblks;
            std::printf("SPACE %s_%d sizeof=%zu rss_kb=%ld heap=%zu\n", tag, n,
                        sizeof(Map), rss1 - rss0, h1 - h0);
        }
        std::fflush(stdout);
        _exit(0);
    }
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--space") == 0) {
        for (int n : {1000, 10000, 100000, 1000000}) {
            SpaceOne<boost::unordered_flat_map<std::uint64_t, std::uint64_t>>(
                "boost", n);
            SpaceOne<go2cpp::container::flat_map<std::uint64_t, std::uint64_t>>(
                "flat", n);
            SpaceOne<std::unordered_map<std::uint64_t, std::uint64_t>>("std", n);
        }
        return 0;
    }

    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<boost::unordered_flat_map<std::uint64_t, std::uint64_t>>(
            "boost", n);
        RunOne<go2cpp::container::flat_map<std::uint64_t, std::uint64_t>>("flat",
                                                                          n);
        RunOne<std::unordered_map<std::uint64_t, std::uint64_t>>("std", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
