/**
 * @file bench_frame.cpp
 * @brief `go2cpp::frame::FrameCodec` 独立基准：64 B / 4 KiB 载荷 Encode→Feed 往返。
 * 背景：`docs/reports/t3/five-dim-app-bento-frame.md` §2 指出 frame 无独立 bench，
 * 性能只有 `test_frame_codec.cpp` 自报的 1e6 帧压测。本目标把往返拆成独立可执行：
 * 每轮 `frames` 帧，每帧 Encode 到复用缓冲，按 1000 帧一批拼流后单次 `Feed`（粘包
 * 快路径），再校验序号（type/flags 低 8/16 位）、载荷长度与首尾字节；主行
 * `median/min ns/frame bad=`，`#` 行给出每轮样本与 CV。计时含校验、不含分配
 * （wire 预热、codec 跨轮复用）；不注册 ctest（bench 需独占机器），复现命令见
 * `docs/modules/frame-codec.md` §6。参数：argv[1] 每轮帧数（默认 200000），argv[2] 轮数（默认 5）。
 */

#include "go2cpp/frame/frame_codec.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using namespace go2cpp::frame;

/// @brief 每批帧数：与 `TestStressMillionFrames` 的批次大小一致。
constexpr std::size_t kBatchFrames = 1000;

inline void Escape(std::uint64_t value) {
  static volatile std::uint64_t sink = 0;
  sink = sink + value;
}

struct Samples {
  std::vector<double> values;

  void Add(double value) { values.push_back(value); }
  double Min() const { return *std::min_element(values.begin(), values.end()); }
  double Median() const {
    std::vector<double> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    return sorted[sorted.size() / 2];
  }

  /// @brief 样本 CV（总体标准差 / 均值 × 100%）；少于 2 个样本时返回 0。
  double Cv() const {
    if (values.size() < 2) {
      return 0.0;
    }
    double sum = 0.0;
    for (const double value : values) {
      sum += value;
    }
    const double mean = sum / static_cast<double>(values.size());
    if (mean == 0.0) {
      return 0.0;
    }
    double squared = 0.0;
    for (const double value : values) {
      const double delta = value - mean;
      squared += delta * delta;
    }
    const double stddev =
        std::sqrt(squared / static_cast<double>(values.size()));
    return stddev / mean * 100.0;
  }
};

/// @brief 主行格式与 `go2cpp_fiber_channel_bench` 一致。
void PrintRow(const char* label, const Samples& samples, std::uint64_t bad) {
  std::printf("%s  median %8.2f  min %8.2f  ns/frame  bad=%llu\n", label,
              samples.Median(), samples.Min(),
              static_cast<unsigned long long>(bad));
  std::printf("  # samples ns/frame:");
  for (const double value : samples.values) {
    std::printf(" %.2f", value);
  }
  std::printf("  CV %.1f%% (n=%zu)\n", samples.Cv(), samples.values.size());
  std::fflush(stdout);
}

/// @brief 一轮往返：`frames` 帧 Encode 拼批 → 单次 Feed → 逐帧校验。
/// @param codec 复用实例（缓冲容量保留；每轮开始前 `BufferedBytes()` 应为 0）。
/// @param payload 固定载荷模板（所有帧共用，避免把构造成本计入）。
/// @param bad 出错/校验失败帧数累加（可为 0）。
/// @return 平均每帧纳秒数。
double RunRound(FrameCodec* codec, const std::vector<std::uint8_t>& payload,
                std::size_t frames, std::uint64_t* bad) {
  std::vector<std::uint8_t> wire;
  std::vector<std::uint8_t> one;
  std::vector<Frame> decoded;
  wire.reserve(kBatchFrames * (payload.size() + 16));
  one.reserve(payload.size() + 16);
  decoded.reserve(kBatchFrames);

  Frame frame;
  frame.payload = payload;  // 每轮只拷贝一次，后续帧复用同一载荷。

  std::uint64_t local_bad = 0;
  std::uint64_t sink = 0;
  std::size_t sent = 0;
  const auto start = Clock::now();
  while (sent < frames) {
    const std::size_t batch_start = sent;
    const std::size_t batch = std::min(kBatchFrames, frames - sent);
    wire.clear();
    decoded.clear();
    for (std::size_t k = 0; k < batch; ++k, ++sent) {
      // 用 type/flags 承载序号低 8/16 位，解码后据此校验顺序。
      frame.type = static_cast<std::uint8_t>(sent & 0xFFu);
      frame.flags = static_cast<std::uint16_t>(sent & 0xFFFFu);
      one.clear();
      Error error;
      if (!codec->Encode(frame, &one, &error)) {
        ++local_bad;
        continue;
      }
      wire.insert(wire.end(), one.begin(), one.end());
    }
    std::size_t consumed = 0;
    Error error;
    if (!codec->Feed(wire.data(), wire.size(), &decoded, &consumed, &error) ||
        consumed != wire.size() || decoded.size() != batch) {
      ++local_bad;
      continue;
    }
    for (std::size_t k = 0; k < decoded.size(); ++k) {
      const std::size_t seq = batch_start + k;
      const Frame& got = decoded[k];
      if (got.type != static_cast<std::uint8_t>(seq & 0xFFu) ||
          got.flags != static_cast<std::uint16_t>(seq & 0xFFFFu) ||
          got.payload.size() != payload.size() ||
          got.payload.front() != payload.front() ||
          got.payload.back() != payload.back()) {
        ++local_bad;
      }
      sink += got.payload.front();
    }
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      Clock::now() - start);
  Escape(sink);
  if (bad != nullptr) {
    *bad += local_bad;
  }
  return static_cast<double>(elapsed.count()) / static_cast<double>(frames);
}

/// @brief 单场景：预热 → reps 轮采样 → 打印主行 + 样本/CV。
void BenchOne(std::size_t payload_bytes, std::size_t frames, int reps,
              std::uint64_t* total_bad) {
  std::vector<std::uint8_t> payload(payload_bytes);
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>((i * 131u + 17u) & 0xFFu);
  }

  // max_payload=64 KiB：两种场景共用同一 spec，帧格式与 RDRL 一致。
  FrameCodec codec{MakeFrameSpec(MakeMagic("RDRL"), 1, 65536)};
  std::uint64_t warmup_bad = 0;
  (void)RunRound(&codec, payload, 2000, &warmup_bad);  // 预热，不计入样本。

  char label[32];
  std::snprintf(label, sizeof(label), "frame-codec-%zuB", payload_bytes);
  Samples samples;
  std::uint64_t bad = 0;
  for (int r = 0; r < reps; ++r) {
    samples.Add(RunRound(&codec, payload, frames, &bad));
  }
  PrintRow(label, samples, bad);
  *total_bad += bad;
}

}  // namespace

int main(int argc, char** argv) {
  const std::size_t frames =
      argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200000;
  const int reps = argc > 2 ? std::atoi(argv[2]) : 5;
  if (frames == 0 || reps <= 0) {
    std::fprintf(stderr, "usage: %s [frames-per-round=200000] [reps=5]\n",
                 argv[0]);
    return 2;
  }
  std::printf("=== frame-codec bench: frames=%zu reps=%d "
              "(Encode->Feed, CRC-32, 64B/4096B) ===\n",
              frames, reps);

  std::uint64_t total_bad = 0;
  BenchOne(64, frames, reps, &total_bad);
  BenchOne(4096, frames, reps, &total_bad);

  std::printf("[汇总] bad=%llu\n",
              static_cast<unsigned long long>(total_bad));
  return total_bad == 0 ? 0 : 1;
}
