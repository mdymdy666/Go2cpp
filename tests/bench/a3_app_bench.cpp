/**
 * @file a3_app_bench.cpp
 * @brief app 模块 A3 基准：StreamTable 调度热路径 + frame 编解码。
 *
 * @details app 模块没有同名同语义的工业实现（见报告 §「工业对照」），因此：
 *   - `--bench streamtable`：本实现 vs 同进程内「朴素 map + priority_queue 调度器」
 *     （代码级对照，非工业实现），每轮 A/B 交替（同窗口，消除机器漂移）；
 *   - `--bench framecodec`：帧编解码吞吐（无对照，仅记录）；
 *   - `--bench baseline`：单独跑朴素调度器，用于独立进程 RSS 对比。
 *
 * @note 只读使用生产库，不改实现；bench 不注册 ctest。
 * @author go2cpp A3 bench
 * @date 2026-11-14
 * @copyright MIT License
 */

#include "go2cpp/app/frame.hpp"
#include "go2cpp/app/stream_table.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <queue>
#include <string>
#include <vector>

namespace {

using go2cpp::app::FrameProducer;
using go2cpp::app::Stream;
using go2cpp::app::StreamTable;
using go2cpp::app::StreamTableConfig;

using Clock = std::chrono::steady_clock;

constexpr std::uint32_t kPayload = 1024;
constexpr std::uint32_t kMaxFrame = 256 * 1024;

struct Summary {
    double median = 0.0;
    double mean = 0.0;
    double cv = 0.0;
};

Summary Summarize(std::vector<double> values) {
    Summary out;
    if (values.empty()) {
        return out;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    out.median = (n % 2 == 1) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    double sum = 0.0;
    for (double v : values) {
        sum += v;
    }
    out.mean = sum / static_cast<double>(n);
    double var = 0.0;
    for (double v : values) {
        const double d = v - out.mean;
        var += d * d;
    }
    var /= static_cast<double>(n);
    out.cv = (out.mean == 0.0) ? 0.0 : std::sqrt(var) / out.mean * 100.0;
    return out;
}

unsigned long long PeakRssKb() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            (void)std::sscanf(line + 6, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

/// 读 `/proc/self/smaps_rollup` 的 Rss（A3 要求的 RSS 口径）。
unsigned long long SmapsRssKb() {
    FILE* f = std::fopen("/proc/self/smaps_rollup", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "Rss:", 4) == 0) {
            (void)std::sscanf(line + 4, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

void PrintRss(const char* scene) {
    std::printf("APP_META scene=%s vmhwm_kb=%llu smaps_rss_kb=%llu\n", scene, PeakRssKb(),
                SmapsRssKb());
}

/// 无限发送源：每帧固定 1 KB。
class InfiniteProducer : public FrameProducer {
   public:
    bool Produce(std::uint32_t max_payload, go2cpp::app::Frame* out) override {
        const std::uint32_t take = std::min(max_payload, kPayload);
        out->type = go2cpp::app::FrameType::kData;
        out->flags = 0;
        out->payload.assign(take, 0x5A);
        return true;
    }
    bool done() const override { return false; }
    std::uint64_t produced_bytes() const override { return 0; }
};

// ------------------------------------------------------------ 本实现

class StreamTableHarness {
   public:
    explicit StreamTableHarness(std::uint32_t stream_count) {
        StreamTableConfig config;
        config.initial_stream_window = 0x7FFFFFF;
        config.connection_window = 0x7FFFFFF;
        config.max_frame_payload = kMaxFrame;
        config.max_concurrent_streams = 4096;
        table_ = StreamTable(config);
        for (std::uint32_t i = 0; i < stream_count; ++i) {
            streams_.push_back(table_.CreateLocal(go2cpp::app::StreamKind::kResource,
                                                  std::make_unique<InfiniteProducer>(), 16, 0));
        }
    }

    void TopUp(std::uint64_t frames) {
        const auto want = std::min<std::uint64_t>(frames * kPayload, 0x40000000ull);
        const auto inc = static_cast<std::uint32_t>(want);
        table_.OnWindowUpdate(0, inc);
        for (Stream* s : streams_) {
            table_.OnWindowUpdate(s->id, inc);
        }
    }

    std::uint64_t Run(std::uint64_t frames) {
        std::uint64_t done = 0;
        std::uint64_t since_topup = 0;
        while (done < frames) {
            Stream* s = table_.PickNext(kMaxFrame);
            if (s == nullptr) {
                break;
            }
            const std::size_t bytes = s->pending.Size();
            if (s->pending.type == go2cpp::app::FrameType::kData && bytes > 0) {
                table_.ConsumeSend(*s, bytes);
            }
            table_.ConsumePending(*s);
            table_.SendData(*s, bytes, false);
            table_.ChargeFinish(*s, bytes);
            ++done;
            if (++since_topup >= 100000) {
                since_topup = 0;
                TopUp(100000);
            }
        }
        return done;
    }

   private:
    StreamTable table_;
    std::vector<Stream*> streams_;
};

// ------------------------------------------------------------ 朴素对照

/// 朴素调度器：`std::map` 查流 + `std::priority_queue` 选流（每帧 pop/push）。
/// 为与生产实现同口径，每帧同样调用一次 `FrameProducer::Produce`（虚函数 + 1 KB 拷贝）。
class NaiveScheduler {
   public:
    explicit NaiveScheduler(std::uint32_t stream_count) {
        for (std::uint32_t i = 0; i < stream_count; ++i) {
            auto stream = std::make_unique<NaiveStream>();
            stream->producer = std::make_unique<InfiniteProducer>();
            stream->finish = 0;
            const std::uint32_t id = i + 1;
            ready_.push(Entry{stream->finish, id});
            streams_.emplace(id, std::move(stream));
        }
    }

    std::uint64_t Run(std::uint64_t frames) {
        std::uint64_t done = 0;
        go2cpp::app::Frame frame;
        while (done < frames && !ready_.empty()) {
            const Entry top = ready_.top();
            ready_.pop();
            auto it = streams_.find(top.id);
            if (it == streams_.end()) {
                continue;
            }
            NaiveStream* stream = it->second.get();
            if (!stream->producer->Produce(kMaxFrame, &frame)) {
                continue;
            }
            BytesSink += frame.Size();
            // 权重 16：等价于每 KB 记 1/16 的虚拟完成时间。
            stream->finish += (kPayload * 256u) / (16u * 1024u);
            ready_.push(Entry{stream->finish, top.id});
            ++done;
        }
        return done;
    }

   private:
    struct NaiveStream {
        std::unique_ptr<FrameProducer> producer;
        std::uint64_t finish = 0;
    };
    static inline unsigned long long BytesSink = 0;
    struct Entry {
        std::uint64_t finish;
        std::uint32_t id;
        bool operator<(const Entry& other) const { return finish > other.finish; }
    };
    std::map<std::uint32_t, std::unique_ptr<NaiveStream>> streams_;
    std::priority_queue<Entry> ready_;
};

// ------------------------------------------------------------ 模式

int RunStreamTable(int rounds, std::uint64_t frames, std::uint32_t streams) {
    StreamTableHarness app(streams);
    NaiveScheduler naive(streams);
    app.Run(1000);
    naive.Run(1000);

    std::vector<double> app_ns;
    std::vector<double> naive_ns;
    for (int r = 0; r < rounds; ++r) {
        const std::uint64_t block = frames / 5;
        double app_time = 0.0;
        double naive_time = 0.0;
        for (int b = 0; b < 5; ++b) {
            auto t0 = Clock::now();
            const std::uint64_t done_a = app.Run(block);
            app_time += std::chrono::duration<double>(Clock::now() - t0).count();
            if (done_a != block) {
                std::fprintf(stderr, "app: short run %llu/%llu\n",
                             static_cast<unsigned long long>(done_a),
                             static_cast<unsigned long long>(block));
            }
            t0 = Clock::now();
            const std::uint64_t done_n = naive.Run(block);
            naive_time += std::chrono::duration<double>(Clock::now() - t0).count();
            if (done_n != block) {
                std::fprintf(stderr, "naive: short run %llu/%llu\n",
                             static_cast<unsigned long long>(done_n),
                             static_cast<unsigned long long>(block));
            }
        }
        const double a = app_time * 1e9 / static_cast<double>(frames);
        const double n = naive_time * 1e9 / static_cast<double>(frames);
        app_ns.push_back(a);
        naive_ns.push_back(n);
        std::printf("APP round=%d scene=streamtable impl=go2cpp frames=%llu ms=%.1f ns_per_frame=%.2f\n",
                    r + 1, static_cast<unsigned long long>(frames), app_time * 1e3, a);
        std::printf("APP round=%d scene=streamtable impl=naive frames=%llu ms=%.1f ns_per_frame=%.2f\n",
                    r + 1, static_cast<unsigned long long>(frames), naive_time * 1e3, n);
        std::fflush(stdout);
    }
    const Summary a = Summarize(app_ns);
    const Summary n = Summarize(naive_ns);
    std::printf("APP_SUMMARY scene=streamtable impl=go2cpp median_ns=%.2f cv_pct=%.3f\n", a.median,
                a.cv);
    std::printf("APP_SUMMARY scene=streamtable impl=naive median_ns=%.2f cv_pct=%.3f\n", n.median,
                n.cv);
    std::printf("APP_RATIO scene=streamtable go2cpp_over_naive=%.4f rss_kb=%llu\n",
                a.median / n.median, PeakRssKb());
    PrintRss("streamtable");
    return 0;
}

int RunFrameCodec(int rounds, std::uint64_t frames) {
    go2cpp::app::Frame frame;
    frame.stream_id = 1;
    frame.type = go2cpp::app::FrameType::kData;
    frame.payload.assign(1024, 0x33);
    std::vector<std::uint8_t> encoded;
    encoded.reserve(2048);
    std::vector<double> enc_ns;
    std::vector<double> dec_ns;
    for (int r = 0; r < rounds; ++r) {
        auto t0 = Clock::now();
        unsigned long long sink = 0;
        for (std::uint64_t i = 0; i < frames; ++i) {
            encoded.clear();
            go2cpp::app::AppendEncodedFrame(frame, &encoded);
            sink += encoded.size();
        }
        const double e = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(frames);
        enc_ns.push_back(e);
        t0 = Clock::now();
        std::uint64_t decoded = 0;
        for (std::uint64_t i = 0; i < frames; ++i) {
            go2cpp::app::Frame out;
            const auto status = go2cpp::app::DecodeFrameView(encoded.data(), encoded.size(), kMaxFrame,
                                                             &out);
            if (status == go2cpp::app::FrameStatus::kOk) {
                ++decoded;
            }
        }
        const double d = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(frames);
        dec_ns.push_back(d);
        std::printf("APP round=%d scene=framecodec encode_ns=%.2f decode_ns=%.2f decoded=%llu "
                    "bytes=%llu\n",
                    r + 1, e, d, static_cast<unsigned long long>(decoded), sink);
        std::fflush(stdout);
    }
    const Summary e = Summarize(enc_ns);
    const Summary d = Summarize(dec_ns);
    std::printf("APP_SUMMARY scene=framecodec encode_median_ns=%.2f cv_pct=%.3f\n", e.median, e.cv);
    std::printf("APP_SUMMARY scene=framecodec decode_median_ns=%.2f cv_pct=%.3f\n", d.median, d.cv);
    std::printf("APP_META scene=framecodec rss_kb=%llu\n", PeakRssKb());
    PrintRss("framecodec");
    return 0;
}

int RunNaiveOnly(int rounds, std::uint64_t frames, std::uint32_t streams) {
    NaiveScheduler naive(streams);
    naive.Run(1000);
    std::vector<double> ns;
    for (int r = 0; r < rounds; ++r) {
        auto t0 = Clock::now();
        const std::uint64_t done = naive.Run(frames);
        const double per = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                           static_cast<double>(done == 0 ? 1 : done);
        ns.push_back(per);
        std::printf("APP round=%d scene=baseline impl=naive frames=%llu ns_per_frame=%.2f\n", r + 1,
                    static_cast<unsigned long long>(done), per);
    }
    const Summary s = Summarize(ns);
    std::printf("APP_SUMMARY scene=baseline impl=naive median_ns=%.2f cv_pct=%.3f\n", s.median,
                s.cv);
    std::printf("APP_META scene=baseline rss_kb=%llu\n", PeakRssKb());
    PrintRss("baseline");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string bench = "streamtable";
    int rounds = 5;
    std::uint64_t frames = 2000000;
    std::uint32_t streams = 64;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bench") == 0 && i + 1 < argc) {
            bench = argv[++i];
        } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--streams") == 0 && i + 1 < argc) {
            streams = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        }
    }
    if (bench == "streamtable") {
        return RunStreamTable(rounds, frames, streams);
    }
    if (bench == "framecodec") {
        return RunFrameCodec(rounds, frames);
    }
    if (bench == "baseline") {
        return RunNaiveOnly(rounds, frames, streams);
    }
    std::fprintf(stderr, "unknown --bench %s\n", bench.c_str());
    return 2;
}
