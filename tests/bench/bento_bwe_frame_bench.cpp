/**
 * @file bento_bwe_frame_bench.cpp
 * @brief bento C 类补做基准：BWE 单次反馈成本、帧编解码 ns/帧，附同模块对照。
 * @details 三个指标都跑 1e6 次迭代，外部用 `taskset -c 2` 绑核、跑 5 轮取
 *          中位与 CV（脚本见 docs/reports/t3/bento-bc-2026-11-28.md §C）。
 *
 *          对照（工业/同模块）：
 *          - BWE 每次反馈 vs 同模块 `CongestionController`（BBR）每次 ACK；
 *          - 帧编码/解码 vs 1 KiB `memcpy`（纯内存下界）与既有 protobuf
 *            对照数字（`c45-cv-2026-11-28.md`，2.68×/2.52×）。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "go2cpp/bento/net/bwe_gcc.hpp"
#include "go2cpp/bento/net/congestion.hpp"
#include "go2cpp/bento/net/frame.hpp"

namespace {

using go2cpp::bento::BweGcc;
using go2cpp::bento::CongestionAlgorithm;
using go2cpp::bento::CongestionConfig;
using go2cpp::bento::CongestionController;
using go2cpp::bento::net::DecodeView;
using go2cpp::bento::net::EncodeInto;
using go2cpp::bento::net::Frame;
using go2cpp::bento::net::FrameView;

constexpr int kIterations = 1000000;

/// 便于外部脚本解析：每行一个 `RESULT key=value`。
void Emit(const char* key, double value) {
    std::printf("RESULT %s=%.3f\n", key, value);
}

}  // namespace

int main() {
    volatile std::uint64_t sink = 0;

    // --- BWE：预生成 1e6 条反馈时间戳，只计 OnPacketFeedback 自身成本 ------
    std::vector<std::uint64_t> send_ms(kIterations);
    std::vector<std::uint64_t> arrival_ms(kIterations);
    std::uint64_t send = 0;
    std::uint64_t arrival = 40;
    for (int i = 0; i < kIterations; ++i) {
        send += 5;
        arrival += (i % 50 < 10) ? 6 : 5;  // 周期性排队增长 → 触发 GCC 判定
        send_ms[i] = send;
        arrival_ms[i] = arrival;
    }

    BweGcc bwe;
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kIterations; ++i) {
        bwe.OnPacketFeedback(send_ms[i], arrival_ms[i], 1200);
    }
    auto end = std::chrono::steady_clock::now();
    const double bwe_ns =
        static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
        kIterations;
    Emit("bwe_update_ns_per_op", bwe_ns);
    std::printf("DETAIL bwe_final_rate=%llu overuse=%llu decreases=%llu samples=%llu\n",
                static_cast<unsigned long long>(bwe.TargetBitrate()),
                static_cast<unsigned long long>(bwe.stats().overuse_events),
                static_cast<unsigned long long>(bwe.stats().decreases),
                static_cast<unsigned long long>(bwe.stats().trend_samples));

    // --- 同模块对照：BBR 拥塞控制每次 ACK --------------------------------
    CongestionConfig cc;
    cc.algorithm = CongestionAlgorithm::kBbr;
    CongestionController controller(cc);
    start = std::chrono::steady_clock::now();
    for (int i = 0; i < kIterations; ++i) {
        controller.OnAck(1, 40, static_cast<std::uint64_t>(i) * 5);
    }
    end = std::chrono::steady_clock::now();
    Emit("bbr_onack_ns_per_op",
         static_cast<double>(
             std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
             kIterations);

    // --- 帧编解码（1 KiB 载荷）-------------------------------------------
    Frame frame;
    frame.type = 7;
    frame.payload.assign(1024, 0x5A);
    std::vector<std::uint8_t> encoded(go2cpp::bento::net::kMaxEncodedFrameBytes);
    std::size_t written = 0;
    start = std::chrono::steady_clock::now();
    for (int i = 0; i < kIterations; ++i) {
        if (!EncodeInto(frame, encoded.data(), encoded.size(), &written)) {
            return 2;
        }
    }
    end = std::chrono::steady_clock::now();
    Emit("frame_encode_1k_ns_per_frame",
         static_cast<double>(
             std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
             kIterations);
    (void)written;

    FrameView view;
    start = std::chrono::steady_clock::now();
    for (int i = 0; i < kIterations; ++i) {
        if (DecodeView(encoded.data(), written, &view) !=
            go2cpp::bento::net::FrameStatus::kOk) {
            return 3;
        }
        sink += view.payload_bytes;
    }
    end = std::chrono::steady_clock::now();
    Emit("frame_decode_1k_ns_per_frame",
         static_cast<double>(
             std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
             kIterations);

    // --- 纯内存下界：1 KiB memcpy -----------------------------------------
    std::vector<std::uint8_t> src(1024, 0x33);
    std::vector<std::uint8_t> dst(1024, 0);
    start = std::chrono::steady_clock::now();
    for (int i = 0; i < kIterations; ++i) {
        std::memcpy(dst.data(), src.data(), 1024);
        sink += dst[static_cast<std::size_t>(i) & 1023u];
    }
    end = std::chrono::steady_clock::now();
    Emit("memcpy_1k_ns_per_op",
         static_cast<double>(
             std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()) /
             kIterations);

    std::printf("DETAIL sink=%llu\n", static_cast<unsigned long long>(sink));
    return 0;
}
