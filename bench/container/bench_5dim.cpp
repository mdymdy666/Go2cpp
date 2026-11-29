// UnifiedMap（Boost FCA 单后端）vs std::unordered_map **五维对标**。
//
// 维度（每档 1k/10k/100k/1M，每轮独立建表，避免互相污染）：
//   1. find_hit   ：命中查找，**洗牌序**（findshuf 公平口径，与 bench_unified 同 key 生成器）；
//   2. find_miss  ：查不存在的 key（1e8+i 洗牌序）；
//   3. insert_res ：reserve(n) 后插入 n 个（只计插入，扩容成本在计时外）；
//   4. insert_grow：不 reserve，从空表插 n 个（**含扩容摊销**）；
//   5. erase_key  ：erase(key) n/2 次（洗牌序前一半）；
//   6. erase_iter ：`it = m.erase(it)` 逐删全表 n 次（返回后继语义）；
//   7. iterate    ：`for (auto& kv : m)` 全表遍历，ns/元素，累计 20M 元素；
//   8. space      ：`--space` 模式，fork 独立子进程，插入 n 个后 RSS 增量 / n（每元素字节）。
//
// 输出（stdout，逐行，供 summarize_5dim.py 汇总 5 轮中位/CV/比值）：
//   RESULT <unified|std>_<n>_<dim> <ns/op>
//   SPACE  <unified|std>_<n> sizeof=<B> rss_kb=<KB> heap=<B> per_elem=<B>
// 可复跑：bash bench/container/run_5dim.sh（5 轮 taskset -c 2，日志 .build-5dim/5dim.log）
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include <malloc.h>
#include <sys/wait.h>
#include <unistd.h>

#include "go2cpp/container/unified_map.hpp"

namespace {

volatile std::uint64_t g_sink = 0;

using Clock = std::chrono::steady_clock;

inline double NsSince(const Clock::time_point& t0, long long ops) {
    const double ns =
        std::chrono::duration<double, std::nano>(Clock::now() - t0).count();
    return ns / static_cast<double>(ops);
}

template <typename F>
double NsPerOp(long long ops, F&& fn) {
    const auto start = Clock::now();
    fn();
    return NsSince(start, ops);
}

// key 生成器与 bench_unified.cpp 完全一致（同种子、同洗牌），保证两套基准同口径。
const std::vector<int>& KeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 0);
    std::mt19937 rng(20261129U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<int>& ShufKeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 0);
    std::mt19937 rng(20261201U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<int>& MissKeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 100000000);
    std::mt19937 rng(20261130U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

void Emit(const char* tag, int n, const char* dim, double ns) {
    std::printf("RESULT %s_%d_%s %.3f\n", tag, n, dim, ns);
    std::fflush(stdout);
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
void RunOne(const char* tag, int n) {
    const std::vector<int>& keys = KeysFor(n);
    const std::vector<int>& shuf = ShufKeysFor(n);
    const std::vector<int>& miss = MissKeysFor(n);
    const long long kFindOps = 20000000LL;
    const long long reps = kFindOps / n;

    std::uint64_t sink = 0;

    // ---- 一张保留到 erase 前的表：find_hit / find_miss / iterate / erase_key ----
    {
        Map m;
        m.reserve(static_cast<std::size_t>(n));
        for (int k : keys) {
            m.insert({k, k});
        }

        // 1) find 未命中（先测，避免建表后的热缓存只利好命中路径）
        const double miss_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (int k : miss) {
                    auto it = m.find(k);
                    if (it != m.end()) sink += static_cast<std::uint64_t>(it->second);
                }
            }
        });
        Emit(tag, n, "find_miss", miss_ns);

        // 2) find 命中：洗牌序（公平口径；与 bench_unified 的 findshuf 同 key 生成器）
        const double hit_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (int k : shuf) {
                    auto it = m.find(k);
                    if (it != m.end()) sink += static_cast<std::uint64_t>(it->second);
                }
            }
        });
        Emit(tag, n, "find_hit", hit_ns);

        // 3) iterate：全表遍历，累计 20M 元素
        const double iter_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (const auto& kv : m) {
                    sink += static_cast<std::uint64_t>(kv.second);
                }
            }
        });
        Emit(tag, n, "iterate", iter_ns);

        // 4) erase(key)：删 n/2 个（洗牌序前一半，命中）
        const int half = n / 2;
        const auto t_erase = Clock::now();
        std::size_t erased = 0;
        for (int i = 0; i < half; ++i) {
            erased += m.erase(shuf[static_cast<std::size_t>(i)]);
        }
        const double erase_key_ns = NsSince(t_erase, half);
        sink += erased;
        Emit(tag, n, "erase_key", erase_key_ns);
    }  // 表析构不计入任何维度

    // ---- 5) insert：reserve 与不 reserve 各建一张空表 ----
    {
        Map m;
        m.reserve(static_cast<std::size_t>(n));
        const auto t0 = Clock::now();
        for (int k : keys) {
            m.insert({k, k});
        }
        const double ns = NsSince(t0, n);
        sink += m.size();
        Emit(tag, n, "insert_res", ns);
    }
    {
        Map m;
        const auto t0 = Clock::now();
        for (int k : keys) {
            m.insert({k, k});
        }
        const double ns = NsSince(t0, n);
        sink += m.size();
        Emit(tag, n, "insert_grow", ns);
    }

    // ---- 6) erase(iterator)：全表逐删，验证返回后继语义 ----
    {
        Map m;
        m.reserve(static_cast<std::size_t>(n));
        for (int k : keys) {
            m.insert({k, k});
        }
        const auto t0 = Clock::now();
        std::size_t erased = 0;
        auto it = m.begin();
        while (it != m.end()) {
            it = m.erase(it);
            ++erased;
        }
        const double ns = NsSince(t0, n);
        sink += erased;
        Emit(tag, n, "erase_iter", ns);
    }

    g_sink += sink;
}

template <typename Map>
void SpaceOne(const char* tag, int n) {
    std::fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        const std::vector<int>& keys = KeysFor(n);
        const long rss0 = RssKb();
        const std::size_t h0 = mallinfo2().uordblks;
        {
            Map map;
            map.reserve(static_cast<std::size_t>(n));
            for (int k : keys) {
                map.insert({k, k});
            }
            const long rss1 = RssKb();
            const std::size_t h1 = mallinfo2().uordblks;
            const long per_elem =
                static_cast<long>((static_cast<long long>(rss1 - rss0) * 1024) / n);
            std::printf(
                "SPACE %s_%d sizeof=%zu rss_kb=%ld heap=%zu per_elem=%ld\n", tag, n,
                sizeof(Map), rss1 - rss0, h1 - h0, per_elem);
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
    // 空间必须**单独进程**测：主模式已把 1M 表的 malloc arena 预热过，同进程 fork
    // 后子进程 RSS 增量会失真（共享页不计入增量，实测 1M 只剩 384 KB）。因此
    // `--space` 只做空间、不做维度，run_5dim.sh 分开调用。
    if (argc > 1 && std::strcmp(argv[1], "--space") == 0) {
        for (int n : {1000, 10000, 100000, 1000000}) {
            SpaceOne<go2cpp::container::UnifiedMap<int, int>>("unified", n);
            SpaceOne<std::unordered_map<int, int>>("std", n);
        }
        return 0;
    }
    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<go2cpp::container::UnifiedMap<int, int>>("unified", n);
        RunOne<std::unordered_map<int, int>>("std", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
