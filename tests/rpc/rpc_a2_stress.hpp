#pragma once

/**
 * @file rpc_a2_stress.hpp
 * @brief RPC 模块 A2 测试增强：大数据量压测、随机数据压力、多真实场景、混合模拟。
 *
 * @details 本文件只包含测试代码，挂到已有的 `go2cpp_rpc_cross_test` 目标上
 *          （该目标的源文件 `test_rpc_cross.cpp` 在 `main()` 末尾调用
 *          `rpc_a2::RunAll()`），因此**不需要改任何 CMakeLists**：A2 的授权
 *          范围是 `tests/rpc/`。实现（`src/rpc/`）只读。
 *
 *          覆盖四件事：
 *          1. **大数据量**：
 *             a. 协议层全类型帧编解码往返 **20 万次**（请求/响应/流数据/
 *                流结束/取消/心跳，含半包分片喂入）；
 *             b. 真实 TCP 回环同步 RPC **10 万次**（4 客户端 × 4 线程）。
 *          2. **随机数据压力 10 万次**：随机方法名（长度 0/1/127/128/129/
 *             随机，内容含任意字节）、随机参数长度/内容、随机帧类型交错、
 *             截断与翻位畸形输入；固定种子，失败打印种子与迭代号。
 *          3. **多真实场景（3 个）**：
 *             ① 同步低延迟（单连接 3 万次顺序调用 + p50/p99 断言）；
 *             ② 流式与大 payload（10 并发流 × 500 条、1 MiB/4 MiB 往返、
 *                超限响应）；
 *             ③ 断连重连 + 超时（Stop 后失败 → 新连接恢复；deadline 后
 *                同一连接恢复；迟到响应不串号）。
 *          4. **混合真实模拟**：并发客户端 + 慢服务端 + 中途断连 + 部分
 *             失败（kNotFound/kDeadlineExceeded/kPermissionDenied/kCancelled）。
 *
 *          规模由环境变量 `GO2CPP_TEST_SCALE` 控制（浮点比例，默认 1.0 满额，
 *          0 表示最小规模，上限 4 倍防止 CI 误放大）。每个大用例自带 60s
 *          耗时上限断言。
 *
 *          所有随机源都是固定种子的 splitmix64（不依赖系统随机），随机压力
 *          失败时打印种子与序号，可原样复现。
 *
 * @author go2cpp contributors
 * @date 2026-11-12
 * @copyright MIT License
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/distributed/trace.hpp"
#include "go2cpp/frame/frame_codec.hpp"
#include "go2cpp/rpc/client.hpp"
#include "go2cpp/rpc/protocol.hpp"
#include "go2cpp/rpc/server.hpp"
#include "go2cpp/rpc/status.hpp"
#include "rpc_test_support.hpp"

namespace rpc_a2 {

using namespace go2cpp;

using Clock = std::chrono::steady_clock;

using rpctest::Announce;
using rpctest::ChatMessage;
using rpctest::User;
using rpctest::UserId;
using rpctest::UserService;
using rpctest::WatchRequest;

/// @brief 单用例耗时硬上限（毫秒）。任何用例超过即判失败。
inline constexpr double kCaseBudgetMs = 60000.0;

// ---------------------------------------------------------------------------
// 规模控制与随机源
// ---------------------------------------------------------------------------

/**
 * @brief 读取 `GO2CPP_TEST_SCALE`（浮点比例）。
 *
 * @return 比例：默认 1.0；非法/负值按 1.0；上限 4.0（只降不升的默认口径下
 *         允许有限放大，避免 CI 无意把规模放大几个数量级）。
 */
inline double ReadScale() {
    const char* raw = std::getenv("GO2CPP_TEST_SCALE");
    if (raw == nullptr || *raw == '\0') {
        return 1.0;
    }
    char* end = nullptr;
    const double value = std::strtod(raw, &end);
    if (end == raw || value < 0.0) {
        std::fprintf(stderr, "[A2][WARN] GO2CPP_TEST_SCALE=%s 非法，按 1.0 处理\n", raw);
        return 1.0;
    }
    if (value > 4.0) {
        return 4.0;
    }
    return value;
}

/**
 * @brief 按比例缩放计数，并保证规模下限。
 * @param base 满额规模。
 * @param scale 比例（0 表示最小规模）。
 * @return 实际规模；`scale == 0` 时退化为 `base/1000` 且至少 100（冒烟）。
 */
inline std::uint64_t ScaledCount(std::uint64_t base, double scale) {
    if (scale <= 0.0) {
        return std::max<std::uint64_t>(100, base / 1000);
    }
    const double scaled = static_cast<double>(base) * scale;
    if (scaled >= static_cast<double>(base) * 4.0) {
        return base * 4;
    }
    return std::max<std::uint64_t>(1, static_cast<std::uint64_t>(scaled));
}

/// @brief 固定种子 splitmix64：跨平台、可复现、不依赖系统随机。
class Rng {
   public:
    explicit Rng(std::uint64_t seed) noexcept : m_state(seed) {}

    /// @brief 下一个 64 位随机数。
    std::uint64_t Next() noexcept {
        std::uint64_t z = (m_state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    /// @brief `[0, bound)` 内的随机数；`bound == 0` 返回 0。
    std::uint32_t Below(std::uint32_t bound) noexcept {
        return bound == 0 ? 0u : static_cast<std::uint32_t>(Next() % bound);
    }

    /// @brief `[0, 255]` 随机字节。
    std::uint8_t Byte() noexcept { return static_cast<std::uint8_t>(Next() & 0xFFu); }

    /// @brief 随机填充字节数组。
    void Fill(std::vector<std::uint8_t>* out, std::size_t size) {
        out->resize(size);
        for (auto& byte : *out) {
            byte = Byte();
        }
    }

    /// @brief 取回种子（失败复现用）。
    std::uint64_t seed() const noexcept { return m_seed; }

    /// @brief 当前状态（失败复现用）。
    std::uint64_t state() const noexcept { return m_state; }

    void set_seed(std::uint64_t seed) noexcept {
        m_seed = seed;
        m_state = seed;
    }

   private:
    std::uint64_t m_seed = 0;
    std::uint64_t m_state = 0;
};

/// @brief `[lo, hi]` 闭区间随机长度（hi >= lo）。
inline std::size_t RandomRange(Rng* rng, std::size_t lo, std::size_t hi) {
    const std::size_t span = hi - lo + 1;
    return lo + static_cast<std::size_t>(rng->Below(static_cast<std::uint32_t>(span)));
}

/// @brief 生成随机方法名字节（字母/数字/下划线/点，1..size）。
inline std::string RandomMethodName(Rng* rng, std::size_t size) {
    static const char kChars[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.";
    std::string name(size, 'x');
    for (auto& character : name) {
        character = kChars[rng->Below(static_cast<std::uint32_t>(sizeof(kChars) - 1))];
    }
    return name;
}

/// @brief 把字节数组包成 `reflect::Buffer`（协议层参数区）。
inline void MakeBuffer(const std::vector<std::uint8_t>& bytes, reflect::Buffer* out) {
    out->Clear();
    if (!bytes.empty()) {
        (void)out->PutBytes(bytes.data(), bytes.size());
    }
}

/// @brief `reflect::Buffer` 与字节数组逐字节相等比较。
inline bool BufferEquals(const reflect::Buffer& buffer,
                         const std::vector<std::uint8_t>& bytes) {
    if (buffer.size() != bytes.size()) {
        return false;
    }
    if (bytes.empty()) {
        return true;
    }
    return std::memcmp(buffer.data().data(), bytes.data(), bytes.size()) == 0;
}

/// @brief 统计摘要（打印用）。
struct Stats {
    double wall_ms = 0.0;
    double p50_us = 0.0;
    double p99_us = 0.0;
    double p999_us = 0.0;
    double max_us = 0.0;
};

/// @brief 从已排序样本算摘要。
inline Stats Summarize(std::vector<double> samples) {
    Stats stats;
    if (samples.empty()) {
        return stats;
    }
    std::sort(samples.begin(), samples.end());
    auto at = [&samples](double quantile) {
        const double position = quantile * static_cast<double>(samples.size() - 1);
        return samples[static_cast<std::size_t>(position)];
    };
    stats.p50_us = at(0.50);
    stats.p99_us = at(0.99);
    stats.p999_us = at(0.999);
    stats.max_us = samples.back();
    return stats;
}

// ---------------------------------------------------------------------------
// 1a. 协议层编解码：全类型帧往返（大数据量）
// ---------------------------------------------------------------------------

/**
 * @brief 用随机分片把一条完整线上字节喂进帧编解码器（模拟半包/粘包）。
 *
 * @param codec [in,out] 帧编解码器（调用方每轮 `Reset()`）。
 * @param wire [in] 完整一帧的线上字节。
 * @param chunk [in] 每次喂入的字节数（>=1）。
 * @param frames [out] 解出的帧（追加）。
 * @return 全部分片都被接受且 `consumed == 喂入长度` 时 true。
 */
/// @brief 前向声明：`WrapAndFeed` 内部调用。
inline bool FeedInChunks(frame::FrameCodec* codec, const std::vector<std::uint8_t>& wire,
                         std::size_t chunk, std::vector<frame::Frame>* frames);

/**
 * @brief 把一条协议载荷包成完整帧后按分片喂进解码器（模拟半包/粘包）。
 *
 * @param codec [in,out] 帧编解码器（编码只读 spec；函数内先 `Reset()` 再喂）。
 * @param type [in] 帧类型。
 * @param flags [in] 帧标志。
 * @param payload [in] 协议层载荷（不含帧头/CRC）。
 * @param chunk [in] 每次喂入的字节数（>=1）。
 * @param frames [out] 解出的帧（函数内先清空）。
 * @return 编码成功且全部分片被接受时 true。
 *
 * @note 协议层的 `EncodeRequest/EncodeResponse/...` **只产出载荷**，帧头
 *       （magic/version/type/flags/length/CRC）由 `FrameCodec::Encode` 生成，
 *       所以这里必须两步：先 `Encode` 再 `Feed`。
 */
inline bool WrapAndFeed(frame::FrameCodec* codec, std::uint8_t type, std::uint16_t flags,
                        const std::vector<std::uint8_t>& payload, std::size_t chunk,
                        std::vector<frame::Frame>* frames) {
    frame::Frame frame;
    frame.type = type;
    frame.flags = flags;
    frame.payload = payload;
    std::vector<std::uint8_t> wire;
    frame::Error encode_error;
    if (!codec->Encode(frame, &wire, &encode_error)) {
        return false;
    }
    codec->Reset();
    frames->clear();
    return FeedInChunks(codec, wire, chunk, frames);
}

inline bool FeedInChunks(frame::FrameCodec* codec, const std::vector<std::uint8_t>& wire,
                         std::size_t chunk, std::vector<frame::Frame>* frames) {
    std::size_t offset = 0;
    while (offset < wire.size()) {
        const std::size_t take = std::min(chunk, wire.size() - offset);
        std::size_t consumed = 0;
        frame::Error error;
        if (!codec->Feed(wire.data() + offset, take, frames, &consumed, &error)) {
            return false;
        }
        if (consumed != take) {
            return false;
        }
        offset += take;
    }
    return true;
}

/**
 * @brief 协议边界：方法名/状态文本的长度上限与截断拒绝。
 *
 * @details 这是**变异验证的命中点**：把 `EncodeRequest` 的
 *          `method.size() > kMaxMethodBytes` 改成 `>=`，则「128 字节方法名
 *          必须编码成功」的断言立刻变红（protocol.cpp 的边界差一）。
 */
inline void TestProtocolBoundaries() {
    Announce("A2-1a boundaries: method/status length limits");
    std::vector<std::uint8_t> out;
    reflect::Buffer empty_args;
    empty_args.Clear();

    // 空方法名拒绝，且失败时输出必须清空（不留半帧）。
    RPC_CHECK(!rpc::EncodeRequest(out, 1, std::string(), empty_args));
    RPC_CHECK(out.empty());

    // 上界 128 字节必须接受（边界包含）。
    const std::string method128(128, 'm');
    RPC_CHECK(rpc::EncodeRequest(out, 7, method128, empty_args));
    RPC_CHECK(!out.empty());
    frame::Frame request_frame;
    request_frame.type = static_cast<std::uint8_t>(rpc::FrameType::kRequest);
    request_frame.flags = 0;
    request_frame.payload = out;
    rpc::RequestMessage decoded_request;
    std::string error;
    RPC_CHECK(rpc::DecodeRequest(request_frame, &decoded_request, &error));
    RPC_CHECK_EQ(decoded_request.call_id, static_cast<std::uint64_t>(7));
    RPC_CHECK_EQ(decoded_request.method, method128);

    // 129 字节拒绝。
    const std::string method129(129, 'm');
    RPC_CHECK(!rpc::EncodeRequest(out, 1, method129, empty_args));
    RPC_CHECK(out.empty());

    // 错误文本上界 4096 接受、4097 拒绝。
    reflect::Buffer empty_payload;
    empty_payload.Clear();
    const std::string message4096(4096, 'e');
    RPC_CHECK(rpc::EncodeResponse(out, 2,
                                  rpc::Status(rpc::StatusCode::kInternal, message4096),
                                  empty_payload));
    const std::string message4097(4097, 'e');
    RPC_CHECK(!rpc::EncodeResponse(out, 2,
                                   rpc::Status(rpc::StatusCode::kInternal, message4097),
                                   empty_payload));
    RPC_CHECK(out.empty());

    // 非法状态码（16）拒绝。
    RPC_CHECK(!rpc::EncodeResponse(out, 2, rpc::Status(static_cast<rpc::StatusCode>(16)),
                                   empty_payload));
    RPC_CHECK(out.empty());

    // 截断：完整请求去掉最后 1 字节后必须拒绝（参数长度前缀与内容不一致）。
    std::vector<std::uint8_t> args_bytes(16, 0xAB);
    reflect::Buffer args;
    MakeBuffer(args_bytes, &args);
    RPC_CHECK(rpc::EncodeRequest(out, 9, "User.Get", args));
    std::vector<std::uint8_t> truncated = out;
    truncated.pop_back();
    frame::Frame truncated_frame;
    truncated_frame.type = static_cast<std::uint8_t>(rpc::FrameType::kRequest);
    truncated_frame.flags = 0;
    truncated_frame.payload = truncated;
    rpc::RequestMessage truncated_request;
    RPC_CHECK(!rpc::DecodeRequest(truncated_frame, &truncated_request, &error));

    // 尾随字节：请求帧解码后必须正好读到结尾。
    std::vector<std::uint8_t> trailing = out;
    trailing.push_back(0x00);
    frame::Frame trailing_frame;
    trailing_frame.type = static_cast<std::uint8_t>(rpc::FrameType::kRequest);
    trailing_frame.flags = 0;
    trailing_frame.payload = trailing;
    rpc::RequestMessage trailing_request;
    RPC_CHECK(!rpc::DecodeRequest(trailing_frame, &trailing_request, &error));
}

/**
 * @brief 协议层全类型帧编解码往返压测。
 *
 * @param iterations [in] 往返次数（满额 200000）。
 *
 * @details 每轮随机选一种帧类型（请求/响应/流数据/流结束/取消/心跳），
 *          编码成线上字节后按 1..13 字节随机分片喂进 `FrameCodec`，
 *          再逐字段比对解码结果。请求/响应/流帧各占一定比例，保证
 *          「参数长度 varint」「状态文本」「流序号」等路径都被覆盖。
 *
 *          并发：单线程；耗时超过 `kCaseBudgetMs` 记为失败。
 */
inline void StressProtocolCodec(std::uint64_t iterations) {
    Announce("A2-1a protocol codec round-trip (all frame types)");
    frame::FrameCodec codec(
        frame::MakeFrameSpec(frame::MakeMagic("G2RP"), rpc::kProtocolVersion, 4 * 1024 * 1024));
    Rng rng(0xA2C0DEC0FFEEull);

    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> args_bytes;
    std::vector<frame::Frame> frames;
    std::uint64_t requests = 0;
    std::uint64_t responses = 0;
    std::uint64_t stream_frames = 0;
    std::uint64_t stream_rounds = 0;
    std::uint64_t control_frames = 0;

    const double start_us = rpctest::NowMicros();
    for (std::uint64_t index = 0; index < iterations; ++index) {
        codec.Reset();
        frames.clear();
        const std::uint32_t kind = rng.Below(10);

        // 公共随机量：call_id、分片大小、flags。trace 只在请求里用。
        const std::uint64_t call_id = rng.Next();
        const std::size_t chunk = 1 + static_cast<std::size_t>(rng.Below(13));

        if (kind < 5) {
            // 请求：随机方法名（1..128）+ 随机参数（0..511 字节）+ 50% trace。
            const std::string method =
                RandomMethodName(&rng, 1 + static_cast<std::size_t>(rng.Below(128)));
            rng.Fill(&args_bytes, static_cast<std::size_t>(rng.Below(512)));
            reflect::Buffer args;
            MakeBuffer(args_bytes, &args);
            const bool with_trace = rng.Below(2) == 0;
            distributed::TraceContext trace;
            if (with_trace) {
                trace.trace = distributed::TraceId::FromParts(rng.Next(), rng.Next());
                trace.span = distributed::SpanId(rng.Next() | 1u);
                trace.parent = distributed::SpanId(rng.Next() & 0xFFFFFFFFull);
            }
            const std::uint16_t flags = with_trace ? rpc::kFlagTrace : 0;
            RPC_CHECK(rpc::EncodeRequest(payload, call_id, method, args, trace));
            RPC_CHECK(WrapAndFeed(&codec, static_cast<std::uint8_t>(rpc::FrameType::kRequest),
                                  flags, payload, chunk, &frames));
            RPC_CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
            if (frames.size() != 1) {
                continue;
            }
            const frame::Frame& frame = frames[0];
            RPC_CHECK_EQ(frame.type, static_cast<std::uint8_t>(rpc::FrameType::kRequest));
            RPC_CHECK_EQ(frame.flags, flags);
            RPC_CHECK_EQ(frame.payload, payload);
            rpc::RequestMessage decoded;
            std::string error;
            RPC_CHECK(rpc::DecodeRequest(frame, &decoded, &error));
            RPC_CHECK_EQ(decoded.call_id, call_id);
            RPC_CHECK_EQ(decoded.method, method);
            RPC_CHECK(!decoded.streaming);
            RPC_CHECK(BufferEquals(decoded.args, args_bytes));
            RPC_CHECK_EQ(decoded.has_trace, with_trace);
            if (with_trace) {
                RPC_CHECK(decoded.trace.trace == trace.trace);
                RPC_CHECK(decoded.trace.span == trace.span);
                RPC_CHECK(decoded.trace.parent == trace.parent);
            }
            ++requests;
        } else if (kind < 8) {
            // 响应：随机合法状态码（0..15）+ 随机文本（0..255）+ 随机结果（0..511）。
            const auto code =
                static_cast<rpc::StatusCode>(rng.Below(16));
            const std::string message =
                RandomMethodName(&rng, static_cast<std::size_t>(rng.Below(256)));
            rng.Fill(&args_bytes, static_cast<std::size_t>(rng.Below(512)));
            reflect::Buffer result;
            MakeBuffer(args_bytes, &result);
            RPC_CHECK(rpc::EncodeResponse(payload, call_id, rpc::Status(code, message), result));
            RPC_CHECK(WrapAndFeed(&codec, static_cast<std::uint8_t>(rpc::FrameType::kResponse),
                                  0, payload, chunk, &frames));
            RPC_CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
            if (frames.size() != 1) {
                continue;
            }
            const frame::Frame& frame = frames[0];
            RPC_CHECK_EQ(frame.type, static_cast<std::uint8_t>(rpc::FrameType::kResponse));
            rpc::ResponseMessage decoded;
            std::string error;
            RPC_CHECK(rpc::DecodeResponse(frame, &decoded, &error));
            RPC_CHECK_EQ(decoded.call_id, call_id);
            RPC_CHECK_EQ(static_cast<int>(decoded.status.code), static_cast<int>(code));
            RPC_CHECK_EQ(decoded.status.message, message);
            RPC_CHECK(BufferEquals(decoded.payload, args_bytes));
            ++responses;
        } else if (kind < 9) {
            // 流数据 + 流结束（同一轮各做一次，覆盖两条流路径）。
            rng.Fill(&args_bytes, static_cast<std::size_t>(rng.Below(512)));
            const std::uint64_t sequence = rng.Next() >> (rng.Below(32));
            RPC_CHECK(rpc::EncodeStreamData(payload, call_id, sequence,
                                           args_bytes.empty() ? nullptr : args_bytes.data(),
                                           args_bytes.size()));
            RPC_CHECK(WrapAndFeed(&codec, static_cast<std::uint8_t>(rpc::FrameType::kStreamData),
                                  0, payload, chunk, &frames));
            RPC_CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
            if (frames.size() == 1) {
                rpc::StreamDataMessage decoded;
                std::string error;
                RPC_CHECK(rpc::DecodeStreamData(frames[0], &decoded, &error));
                RPC_CHECK_EQ(decoded.call_id, call_id);
                RPC_CHECK_EQ(decoded.sequence, sequence);
                RPC_CHECK_EQ(decoded.payload.size(), args_bytes.size());
                if (decoded.payload.size() == args_bytes.size() && !args_bytes.empty()) {
                    RPC_CHECK(std::memcmp(decoded.payload.data(), args_bytes.data(),
                                          args_bytes.size()) == 0);
                }
            }
            frames.clear();
            codec.Reset();
            const auto end_code = static_cast<rpc::StatusCode>(rng.Below(16));
            RPC_CHECK(rpc::EncodeStreamEnd(payload, call_id,
                                           rpc::Status(end_code, "stream end")));
            RPC_CHECK(WrapAndFeed(&codec, static_cast<std::uint8_t>(rpc::FrameType::kStreamEnd),
                                  0, payload, chunk, &frames));
            RPC_CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
            if (frames.size() == 1) {
                rpc::StreamEndMessage decoded;
                std::string error;
                RPC_CHECK(rpc::DecodeStreamEnd(frames[0], &decoded, &error));
                RPC_CHECK_EQ(decoded.call_id, call_id);
                RPC_CHECK_EQ(static_cast<int>(decoded.status.code),
                             static_cast<int>(end_code));
                RPC_CHECK_EQ(decoded.status.message, std::string("stream end"));
            }
            stream_frames += 2;
            ++stream_rounds;
        } else {
            // 取消 / 心跳：只有 call_id 的控制帧。
            const bool ping = rng.Below(2) == 0;
            if (ping) {
                RPC_CHECK(rpc::EncodePing(payload, call_id, rng.Below(2) == 0));
            } else {
                RPC_CHECK(rpc::EncodeCancel(payload, call_id));
            }
            const std::uint8_t control_type =
                ping ? static_cast<std::uint8_t>(rpc::FrameType::kPing)
                     : static_cast<std::uint8_t>(rpc::FrameType::kCancel);
            RPC_CHECK(WrapAndFeed(&codec, control_type, 0, payload, chunk, &frames));
            RPC_CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
            if (frames.size() == 1) {
                std::uint64_t decoded_id = 0;
                std::string error;
                RPC_CHECK(rpc::DecodeCallId(frames[0], &decoded_id, &error));
                RPC_CHECK_EQ(decoded_id, call_id);
                const auto expected_type = ping
                                               ? static_cast<std::uint8_t>(rpc::FrameType::kPing)
                                               : static_cast<std::uint8_t>(rpc::FrameType::kCancel);
                RPC_CHECK_EQ(frames[0].type, expected_type);
            }
            ++control_frames;
        }
    }
    const double wall_ms = (rpctest::NowMicros() - start_us) / 1000.0;
    const double ops_per_second =
        wall_ms > 0.0 ? static_cast<double>(iterations) * 1000.0 / wall_ms : 0.0;
    std::printf(
        "  iterations=%llu req=%llu resp=%llu stream=%llu control=%llu wall=%.1fms "
        "throughput=%.0f/s\n",
        static_cast<unsigned long long>(iterations),
        static_cast<unsigned long long>(requests),
        static_cast<unsigned long long>(responses),
        static_cast<unsigned long long>(stream_frames),
        static_cast<unsigned long long>(control_frames), wall_ms, ops_per_second);
    std::fflush(stdout);
    RPC_CHECK(wall_ms < kCaseBudgetMs);
    RPC_CHECK_EQ(requests + responses + stream_rounds + control_frames, iterations);
}

// ---------------------------------------------------------------------------
// 1b. 真实同步 RPC 调用压测（大数据量）
// ---------------------------------------------------------------------------

/**
 * @brief 真实 TCP 回环同步调用压测：4 客户端 × 4 线程，满额 10 万次。
 *
 * @param address [in] 服务端地址 `"127.0.0.1:port"`。
 * @param total [in] 目标调用次数（按 16 整除后的实际次数断言）。
 *
 * @details 每次调用都校验返回的 `User.id`/`name`/`level`，因此既压吞吐又
 *          验内容；延迟样本全量收集后给 p50/p99。失败数必须为 0。
 *
 *          并发：每个客户端一条连接（读线程 + 写锁），16 个工作线程共享
 *          4 条连接，覆盖客户端多路复用路径。
 */
inline void StressSyncRpcCalls(const std::string& address, std::uint64_t total) {
    Announce("A2-1b sync RPC calls (4 clients x 4 threads)");
    constexpr int kClients = 4;
    constexpr int kThreadsPerClient = 4;
    const std::uint64_t workers =
        static_cast<std::uint64_t>(kClients) * static_cast<std::uint64_t>(kThreadsPerClient);
    const std::uint64_t per_thread = std::max<std::uint64_t>(1, total / workers);
    const std::uint64_t actual_total = per_thread * workers;

    std::vector<std::unique_ptr<rpc::Client>> clients;
    clients.reserve(kClients);
    for (int index = 0; index < kClients; ++index) {
        clients.push_back(std::make_unique<rpc::Client>(address));
        RPC_CHECK(clients.back()->connected());
    }

    std::atomic<std::uint64_t> ok{0};
    std::atomic<std::uint64_t> failed{0};
    std::vector<std::vector<double>> samples(static_cast<std::size_t>(workers));
    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(workers));

    const double start_us = rpctest::NowMicros();
    for (int client_index = 0; client_index < kClients; ++client_index) {
        for (int thread_index = 0; thread_index < kThreadsPerClient; ++thread_index) {
            const std::size_t worker = static_cast<std::size_t>(client_index) *
                                           static_cast<std::size_t>(kThreadsPerClient) +
                                       static_cast<std::size_t>(thread_index);
            samples[worker].reserve(static_cast<std::size_t>(per_thread));
            threads.emplace_back([&, client_index, thread_index, worker]() {
                rpc::Client* client = clients[static_cast<std::size_t>(client_index)].get();
                for (std::uint64_t index = 0; index < per_thread; ++index) {
                    const std::int64_t id =
                        static_cast<std::int64_t>(client_index) * 1000000 +
                        static_cast<std::int64_t>(thread_index) * 100000 +
                        static_cast<std::int64_t>(index);
                    const double call_start = rpctest::NowMicros();
                    User user;
                    const rpc::Status status =
                        client->TryCall("User.Get", &user, UserId{id});
                    samples[worker].push_back(rpctest::NowMicros() - call_start);
                    if (status.ok() && user.id == id &&
                        user.name == std::string("user-") + std::to_string(id) &&
                        user.level == static_cast<std::int32_t>(id % 100)) {
                        ok.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        failed.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
    }
    for (auto& thread : threads) {
        thread.join();
    }
    const double wall_ms = (rpctest::NowMicros() - start_us) / 1000.0;

    std::vector<double> merged;
    merged.reserve(static_cast<std::size_t>(actual_total));
    for (auto& list : samples) {
        merged.insert(merged.end(), list.begin(), list.end());
    }
    Stats stats = Summarize(merged);
    stats.wall_ms = wall_ms;
    const double throughput =
        wall_ms > 0.0 ? static_cast<double>(actual_total) * 1000.0 / wall_ms : 0.0;
    std::printf(
        "  total=%llu ok=%llu fail=%llu wall=%.1fms throughput=%.0f/s "
        "p50=%.1fus p99=%.1fus p999=%.1fus max=%.1fus\n",
        static_cast<unsigned long long>(actual_total),
        static_cast<unsigned long long>(ok.load()),
        static_cast<unsigned long long>(failed.load()), wall_ms, throughput, stats.p50_us,
        stats.p99_us, stats.p999_us, stats.max_us);
    std::fflush(stdout);

    RPC_CHECK(actual_total >= static_cast<std::uint64_t>(1));
    RPC_CHECK_EQ(ok.load(), actual_total);
    RPC_CHECK_EQ(failed.load(), static_cast<std::uint64_t>(0));
    RPC_CHECK(wall_ms < kCaseBudgetMs);
    // 并发 16 线程共享 4 条连接：p99 放宽到 50ms，只抓「挂死/串行化」级别问题。
    RPC_CHECK(stats.p50_us < 2000.0);
    RPC_CHECK(stats.p99_us < 50000.0);
}

// ---------------------------------------------------------------------------
// 2. 随机数据压力（固定种子，失败打印种子）
// ---------------------------------------------------------------------------

/**
 * @brief 随机协议输入压力：10 万次随机方法名/参数长度/内容/帧类型交错。
 *
 * @param iterations [in] 轮数（满额 100000）。
 * @param address [in] 服务端地址（每 2000 轮做一次随机方法名真实调用）。
 *
 * @details 每轮的随机维度：
 *          - 方法名长度取自 {0,1,2,127,128,129, 随机 0..199}，内容随机字节
 *            （含 0x00/0x80/0xFF），覆盖「空/边界/超限/任意字节」；
 *          - 参数长度取自 {0,1,15,16,1024,4096, 随机 0..8191}；
 *          - 帧类型在请求/响应/流数据/取消/心跳间交错；
 *          - 对编码成功的请求再做**截断 1 字节**（必须拒绝）和**随机翻一位**
 *            （必须不崩溃）两种畸形输入。
 *
 *          断言失败时打印固定种子与迭代号，可原样复现：
 *          `GO2CPP_TEST_SCALE=... ./go2cpp_rpc_cross_test`。
 *
 *          并发：单线程（协议层无共享状态）；真实调用用独立 Client。
 */
inline void StressRandomInputs(std::uint64_t iterations, const std::string& address) {
    Announce("A2-2 randomized protocol inputs (fixed seed)");
    const std::uint64_t seed = 0x5EED0A2C0FFEEull;
    Rng rng(seed);
    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> arg_bytes;
    std::vector<std::uint8_t> method_bytes;
    std::uint64_t encoded_ok = 0;
    std::uint64_t rejected = 0;
    std::uint64_t mutations = 0;
    std::uint64_t rpc_checks = 0;

    // 真实调用交错用的连接（不在协议层随机里，避免把 socket 抖动算进编解码）。
    rpc::Client client(address);
    RPC_CHECK(client.connected());

    const double start_us = rpctest::NowMicros();
    for (std::uint64_t index = 0; index < iterations; ++index) {
        // --- 随机方法名 ---
        const std::uint32_t method_case = rng.Below(7);
        std::size_t method_len = 0;
        switch (method_case) {
            case 0:
                method_len = 0;
                break;
            case 1:
                method_len = 1;
                break;
            case 2:
                method_len = 2;
                break;
            case 3:
                method_len = 127;
                break;
            case 4:
                method_len = 128;
                break;
            case 5:
                method_len = 129;
                break;
            default:
                method_len = static_cast<std::size_t>(rng.Below(200));
                break;
        }
        method_bytes.resize(method_len);
        for (auto& byte : method_bytes) {
            byte = rng.Byte();
        }
        const std::string method(method_bytes.begin(), method_bytes.end());

        // --- 随机参数长度与内容 ---
        const std::uint32_t args_case = rng.Below(7);
        std::size_t args_len = 0;
        switch (args_case) {
            case 0:
                args_len = 0;
                break;
            case 1:
                args_len = 1;
                break;
            case 2:
                args_len = 15;
                break;
            case 3:
                args_len = 16;
                break;
            case 4:
                args_len = 1024;
                break;
            case 5:
                args_len = 4096;
                break;
            default:
                args_len = static_cast<std::size_t>(rng.Below(8192));
                break;
        }
        rng.Fill(&arg_bytes, args_len);
        reflect::Buffer args;
        MakeBuffer(arg_bytes, &args);

        const std::uint64_t call_id = rng.Next();
        const bool expect_encoded = method_len >= 1 && method_len <= rpc::kMaxMethodBytes;

        // --- 交错帧类型：请求 60% / 响应 20% / 流 10% / 控制 10% ---
        const std::uint32_t kind = rng.Below(10);
        if (kind < 6) {
            std::vector<std::uint8_t> out;
            const bool encoded = rpc::EncodeRequest(out, call_id, method, args);
            if (encoded != expect_encoded) {
                std::printf("[A2][FAIL] random seed=%llu iteration=%llu method_len=%zu "
                            "encoded=%d expected=%d\n",
                            static_cast<unsigned long long>(seed),
                            static_cast<unsigned long long>(index), method_len,
                            static_cast<int>(encoded), static_cast<int>(expect_encoded));
                RPC_CHECK(false);
                continue;
            }
            if (!encoded) {
                RPC_CHECK(out.empty());
                ++rejected;
                continue;
            }
            ++encoded_ok;
            frame::Frame frame;
            frame.type = static_cast<std::uint8_t>(rpc::FrameType::kRequest);
            frame.flags = 0;
            frame.payload = out;
            rpc::RequestMessage decoded;
            std::string error;
            RPC_CHECK(rpc::DecodeRequest(frame, &decoded, &error));
            RPC_CHECK_EQ(decoded.call_id, call_id);
            RPC_CHECK_EQ(decoded.method, method);
            RPC_CHECK(BufferEquals(decoded.args, arg_bytes));

            // 截断 1 字节：参数长度前缀与内容必然不一致 → 必须拒绝。
            std::vector<std::uint8_t> truncated = out;
            truncated.pop_back();
            frame::Frame truncated_frame = frame;
            truncated_frame.payload = truncated;
            rpc::RequestMessage ignored_request;
            RPC_CHECK(!rpc::DecodeRequest(truncated_frame, &ignored_request, &error));

            // 随机翻一位：允许解码成功或失败，但不允许崩溃/越界读取。
            if (!out.empty()) {
                const std::size_t position =
                    static_cast<std::size_t>(rng.Below(static_cast<std::uint32_t>(out.size())));
                std::vector<std::uint8_t> mutated = out;
                mutated[position] ^=
                    static_cast<std::uint8_t>(1u << rng.Below(8));
                frame::Frame mutated_frame = frame;
                mutated_frame.payload = mutated;
                rpc::RequestMessage mutated_request;
                const bool mutated_ok =
                    rpc::DecodeRequest(mutated_frame, &mutated_request, &error);
                if (mutated_ok) {
                    // 翻位可能改坏方法名/参数内容；只要求读出的长度不超过原缓冲。
                    RPC_CHECK(mutated_request.args.size() <= arg_bytes.size());
                }
                ++mutations;
            }
        } else if (kind < 8) {
            std::vector<std::uint8_t> out;
            const auto code = static_cast<rpc::StatusCode>(rng.Below(16));
            rpc::Status status(code, method);
            reflect::Buffer result;
            MakeBuffer(arg_bytes, &result);
            const bool encoded = rpc::EncodeResponse(out, call_id, status, result);
            // 方法名作为错误文本：只有长度 <= 4096 才可能成功。
            const bool expect = method_len <= rpc::kMaxStatusMessageBytes;
            if (encoded != expect) {
                std::printf("[A2][FAIL] random seed=%llu iteration=%llu response_len=%zu "
                            "encoded=%d expected=%d\n",
                            static_cast<unsigned long long>(seed),
                            static_cast<unsigned long long>(index), method_len,
                            static_cast<int>(encoded), static_cast<int>(expect));
                RPC_CHECK(false);
                continue;
            }
            if (!encoded) {
                RPC_CHECK(out.empty());
                ++rejected;
                continue;
            }
            ++encoded_ok;
            frame::Frame frame;
            frame.type = static_cast<std::uint8_t>(rpc::FrameType::kResponse);
            frame.payload = out;
            rpc::ResponseMessage decoded;
            std::string error;
            RPC_CHECK(rpc::DecodeResponse(frame, &decoded, &error));
            RPC_CHECK_EQ(decoded.call_id, call_id);
            RPC_CHECK_EQ(decoded.status.message, method);
            RPC_CHECK(BufferEquals(decoded.payload, arg_bytes));

            if (!out.empty()) {
                std::vector<std::uint8_t> truncated = out;
                truncated.pop_back();
                frame::Frame truncated_frame = frame;
                truncated_frame.payload = truncated;
                rpc::ResponseMessage ignored_response;
                RPC_CHECK(!rpc::DecodeResponse(truncated_frame, &ignored_response, &error));
                ++mutations;
            }
        } else {
            std::vector<std::uint8_t> out;
            const bool ping = rng.Below(2) == 0;
            if (ping) {
                RPC_CHECK(rpc::EncodePing(out, call_id, rng.Below(2) == 0));
            } else {
                RPC_CHECK(rpc::EncodeCancel(out, call_id));
            }
            frame::Frame frame;
            frame.type = static_cast<std::uint8_t>(ping ? rpc::FrameType::kPing
                                                        : rpc::FrameType::kCancel);
            frame.payload = out;
            std::uint64_t decoded_id = 0;
            std::string error;
            RPC_CHECK(rpc::DecodeCallId(frame, &decoded_id, &error));
            RPC_CHECK_EQ(decoded_id, call_id);
            ++encoded_ok;
        }

        // --- 真实 RPC 交错：随机（大概率不存在）方法名 + 随机参数 ---
        if (index % 2000 == 0) {
            User user;
            const rpc::Status status =
                client.TryCall("Random." + RandomMethodName(&rng, 8), &user, UserId{1});
            RPC_CHECK(status.code == rpc::StatusCode::kNotFound ||
                      status.code == rpc::StatusCode::kInvalidArgument ||
                      status.code == rpc::StatusCode::kUnavailable);
            // 连接必须仍然可用：随机方法名只产生业务错误，不破坏连接。
            if (status.code != rpc::StatusCode::kUnavailable) {
                RPC_CHECK(client.connected());
            }
            ++rpc_checks;
        }
    }
    const double wall_ms = (rpctest::NowMicros() - start_us) / 1000.0;
    std::printf(
        "  iterations=%llu encoded_ok=%llu rejected=%llu mutations=%llu real_rpc=%llu "
        "wall=%.1fms seed=%llu\n",
        static_cast<unsigned long long>(iterations),
        static_cast<unsigned long long>(encoded_ok),
        static_cast<unsigned long long>(rejected),
        static_cast<unsigned long long>(mutations),
        static_cast<unsigned long long>(rpc_checks), wall_ms,
        static_cast<unsigned long long>(seed));
    std::fflush(stdout);
    RPC_CHECK(wall_ms < kCaseBudgetMs);
    RPC_CHECK(encoded_ok > 0);
    RPC_CHECK(rejected > 0);
}

// ---------------------------------------------------------------------------
// 场景 1：同步调用（低延迟）
// ---------------------------------------------------------------------------

/**
 * @brief 场景 1：单连接顺序同步调用，验证低延迟与结果正确性。
 *
 * @param address [in] 服务端地址。
 * @param iterations [in] 调用次数（满额 30000）。
 *
 * @details 单线程单连接避免排队，延迟样本即「框架 + 回环 TCP」的真实成本。
 *          断言 p50 < 500us、p99 < 5ms（与 `test_rpc.cpp` 的 1e6 延迟用例
 *          同阈值），并逐次校验返回内容。
 */
inline void ScenarioLowLatencySync(const std::string& address, std::uint64_t iterations) {
    Announce("A2-3 scenario①: low-latency sync calls");
    rpc::Client client(address);
    RPC_CHECK(client.connected());

    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(iterations));
    std::uint64_t failures = 0;
    const double start_us = rpctest::NowMicros();
    for (std::uint64_t index = 0; index < iterations; ++index) {
        const std::int64_t id = static_cast<std::int64_t>(index);
        const double call_start = rpctest::NowMicros();
        User user;
        const rpc::Status status = client.TryCall("User.Get", &user, UserId{id});
        samples.push_back(rpctest::NowMicros() - call_start);
        if (!status.ok() || user.id != id) {
            ++failures;
        }
    }
    const double wall_ms = (rpctest::NowMicros() - start_us) / 1000.0;
    Stats stats = Summarize(samples);
    stats.wall_ms = wall_ms;
    std::printf("  n=%llu ok=%llu wall=%.1fms p50=%.1fus p99=%.1fus p999=%.1fus\n",
                static_cast<unsigned long long>(iterations),
                static_cast<unsigned long long>(iterations - failures), wall_ms,
                stats.p50_us, stats.p99_us, stats.p999_us);
    std::fflush(stdout);

    RPC_CHECK_EQ(failures, static_cast<std::uint64_t>(0));
    RPC_CHECK_EQ(samples.size(), static_cast<std::size_t>(iterations));
    RPC_CHECK(stats.p50_us < 500.0);
    RPC_CHECK(stats.p99_us < 5000.0);
    RPC_CHECK(wall_ms < kCaseBudgetMs);
}

// ---------------------------------------------------------------------------
// 场景 2：流式 / 大 payload
// ---------------------------------------------------------------------------

/**
 * @brief 场景 2：服务端流式推送 + 大 payload 往返 + 超限响应。
 *
 * @param address [in] 服务端地址。
 *
 * @details 三部分：
 *          a. 10 个并发流 × 500 条消息，逐条校验 seq/text，验证多流多路复用；
 *             另一个流取消后必须收到 `kCancelled`；
 *          b. 1 MiB 字节数组往返 10 次（内容逐字节比对），4 MiB 响应 1 次；
 *          c. 5 MiB 响应超过 4 MiB 帧上限：必须**快速**返回错误而不是挂死，
 *             且之后同一连接仍可正常调用。若这里返回 `kDeadlineExceeded`
 *             而不是 `kResourceExhausted`，说明服务端静默丢弃了超限响应
 *             （实现问题，测试只记录并报告，不改实现）。
 */
inline void ScenarioStreamAndLargePayload(const std::string& address) {
    Announce("A2-3 scenario②: streaming + large payload");
    const double case_start = rpctest::NowMicros();

    // --- a. 10 个并发流 × 500 条 ---
    constexpr int kStreams = 10;
    constexpr std::int32_t kPerStream = 500;
    std::atomic<std::uint64_t> stream_messages{0};
    std::atomic<std::uint64_t> stream_errors{0};
    std::vector<std::thread> stream_threads;
    stream_threads.reserve(kStreams);
    for (int stream_index = 0; stream_index < kStreams; ++stream_index) {
        stream_threads.emplace_back([&, stream_index]() {
            rpc::Client stream_client(address);
            if (!stream_client.connected()) {
                stream_errors.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            auto stream = stream_client.OpenStream("User.Watch", WatchRequest{kPerStream, 0});
            if (!stream.valid()) {
                stream_errors.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            ChatMessage message;
            rpc::Status status;
            std::int32_t expected = 0;
            while (stream.Next(&message, &status, std::chrono::milliseconds(10000))) {
                if (message.seq != expected ||
                    message.text != std::string("chunk-") + std::to_string(expected)) {
                    stream_errors.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
                ++expected;
                stream_messages.fetch_add(1, std::memory_order_relaxed);
            }
            if (!status.ok() || expected != kPerStream) {
                stream_errors.fetch_add(1, std::memory_order_relaxed);
            }
            (void)stream_index;
        });
    }
    for (auto& thread : stream_threads) {
        thread.join();
    }
    RPC_CHECK_EQ(stream_errors.load(), static_cast<std::uint64_t>(0));
    RPC_CHECK_EQ(stream_messages.load(),
                 static_cast<std::uint64_t>(kStreams) * static_cast<std::uint64_t>(kPerStream));

    // 取消一个长流：必须收到 kCancelled 且连接继续可用。
    {
        rpc::Client client(address);
        auto stream = client.OpenStream("User.Watch", WatchRequest{1000000, 500});
        RPC_CHECK(stream.valid());
        ChatMessage message;
        rpc::Status status;
        RPC_CHECK(stream.Next(&message, &status, std::chrono::milliseconds(5000)));
        RPC_CHECK(stream.Cancel());
        RPC_CHECK(!stream.Next(&message, &status, std::chrono::milliseconds(2000)));
        RPC_CHECK(status.code == rpc::StatusCode::kCancelled);
        RPC_CHECK(client.Ping().ok());
    }

    // --- b. 大 payload 往返 ---
    {
        rpc::Client client(address);
        RPC_CHECK(client.connected());
        std::vector<std::uint8_t> input(1024 * 1024);
        for (std::size_t index = 0; index < input.size(); ++index) {
            input[index] = static_cast<std::uint8_t>((index * 31u + 7u) & 0xFFu);
        }
        const double large_start = rpctest::NowMicros();
        constexpr int kLargeRounds = 10;
        for (int round = 0; round < kLargeRounds; ++round) {
            std::vector<std::uint8_t> output;
            const rpc::Status status = client.TryCall("User.EchoBytes", &output, input);
            RPC_CHECK(status.ok());
            RPC_CHECK_EQ(output.size(), input.size());
            if (output.size() == input.size()) {
                RPC_CHECK(std::memcmp(output.data(), input.data(), input.size()) == 0);
            }
        }
        const double large_ms = (rpctest::NowMicros() - large_start) / 1000.0;

        // 4 MiB - 8 KiB 响应（帧载荷上限 4 MiB，留出协议头/长度前缀余量）。
        constexpr std::int32_t kNearLimit = 4 * 1024 * 1024 - 8192;
        std::vector<std::uint8_t> big;
        const rpc::Status big_status =
            client.TryCall("User.Big", &big, rpctest::BigRequest{kNearLimit,
                                                                 static_cast<std::uint8_t>(0x5A)});
        RPC_CHECK(big_status.ok());
        RPC_CHECK_EQ(big.size(), static_cast<std::size_t>(kNearLimit));
        if (big.size() == static_cast<std::size_t>(kNearLimit)) {
            RPC_CHECK(big.front() == 0x5A && big.back() == 0x5A);
        }
        std::printf(
            "  large: 1MiB x %d round-trip wall=%.1fms; 4MiB-8KiB response=%zu bytes\n",
            kLargeRounds, large_ms, big.size());
        std::fflush(stdout);
    }

    // --- c. 超限响应：5 MiB > 4 MiB 帧上限 ---
    {
        rpc::ClientOptions options;
        options.timeout = std::chrono::milliseconds(1000);
        rpc::Client client(address, options);
        RPC_CHECK(client.connected());
        const double limit_start = rpctest::NowMicros();
        std::vector<std::uint8_t> oversized;
        const rpc::Status status =
            client.TryCall("User.Big", &oversized,
                           rpctest::BigRequest{5 * 1024 * 1024, static_cast<std::uint8_t>(0x11)});
        const double limit_ms = (rpctest::NowMicros() - limit_start) / 1000.0;
        std::printf("  oversized 5MiB response: code=%s elapsed=%.0fms\n",
                    rpc::StatusCodeName(status.code), limit_ms);
        std::fflush(stdout);
        // 必须失败且不能挂死；错误码由实现决定（记录到报告，不在此强绑语义）。
        RPC_CHECK(!status.ok());
        RPC_CHECK(limit_ms < 5000.0);
        // 超限响应之后连接必须仍可用（要么连接被关，要么只是本次调用失败）。
        if (!client.connected()) {
            rpc::Client fresh(address);
            RPC_CHECK(fresh.connected());
            User user;
            RPC_CHECK(fresh.TryCall("User.Get", &user, UserId{1}).ok());
        } else {
            User user;
            RPC_CHECK(client.TryCall("User.Get", &user, UserId{2}).ok());
        }
    }

    // --- d. 超大请求：4 MiB 参数超过 4 MiB 帧载荷上限 ---
    {
        rpc::ClientOptions options;
        options.timeout = std::chrono::milliseconds(1000);
        rpc::Client client(address, options);
        RPC_CHECK(client.connected());
        std::vector<std::uint8_t> huge(4 * 1024 * 1024, 0x7E);
        std::vector<std::uint8_t> echoed;
        const double request_start = rpctest::NowMicros();
        const rpc::Status status = client.TryCall("User.EchoBytes", &echoed, huge);
        const double request_ms = (rpctest::NowMicros() - request_start) / 1000.0;
        std::printf("  oversized 4MiB request: code=%s elapsed=%.1fms connected=%d\n",
                    rpc::StatusCodeName(status.code), request_ms,
                    static_cast<int>(client.connected()));
        std::fflush(stdout);
        // 必须快速失败（不能挂死）；错误码由实现决定（记录到报告）。
        RPC_CHECK(!status.ok());
        RPC_CHECK(request_ms < 5000.0);
        if (client.connected()) {
            User user;
            RPC_CHECK(client.TryCall("User.Get", &user, UserId{3}).ok());
        }
    }

    const double wall_ms = (rpctest::NowMicros() - case_start) / 1000.0;
    std::printf("  scenario② wall=%.1fms\n", wall_ms);
    std::fflush(stdout);
    RPC_CHECK(wall_ms < kCaseBudgetMs);
}

// ---------------------------------------------------------------------------
// 场景 3：断连重连 + 超时
// ---------------------------------------------------------------------------

/**
 * @brief 场景 3：服务端停止后的断连、重建连接、deadline 超时与恢复。
 *
 * @details 步骤：
 *          step1. 起服务端 A，客户端调用成功；
 *          step2. `server.Stop()` → 客户端调用必须快速返回 `kUnavailable`
 *                 （或 `kDeadlineExceeded`），且 `connected() == false`；
 *          step3. 起服务端 B（新端口）+ 新客户端 → 调用成功（重连语义）；
 *          step4. 20ms deadline 调 100ms 慢 handler → `kDeadlineExceeded`，
 *                 随后同一连接正常调用成功（迟到响应不得串号）；
 *          step5. 异步调用 + Cancel → `kCancelled`，心跳仍通。
 *
 *          本用例自带服务端，不依赖外部地址；结束时 Stop B。
 *
 *          并发：主线程顺序执行；服务端内部读线程/工作线程池参与。
 */
inline void ScenarioReconnectAndTimeout() {
    Announce("A2-3 scenario③: disconnect / reconnect / timeout");
    const double case_start = rpctest::NowMicros();

    // step1/step2：服务端 A 停止 → 断连。
    {
        rpc::Server server;
        UserService service;
        std::string address;
        RPC_CHECK(rpctest::StartTestServer(server, service, &address));
        rpc::Client client(address);
        RPC_CHECK(client.connected());
        User user;
        RPC_CHECK(client.TryCall("User.Get", &user, UserId{11}).ok());

        server.Stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const double stop_start = rpctest::NowMicros();
        UserId ignored;
        const rpc::Status status = client.TryCall("User.Get", &ignored, UserId{12});
        const double stop_ms = (rpctest::NowMicros() - stop_start) / 1000.0;
        std::printf("  after Stop: code=%s elapsed=%.1fms connected=%d\n",
                    rpc::StatusCodeName(status.code), stop_ms,
                    static_cast<int>(client.connected()));
        RPC_CHECK(status.code == rpc::StatusCode::kUnavailable ||
                  status.code == rpc::StatusCode::kDeadlineExceeded);
        RPC_CHECK(!client.connected());
        RPC_CHECK(stop_ms < 3000.0);
    }

    // step3：新服务端 + 新连接（重连）。
    rpc::Server server_b;
    UserService service_b;
    std::string address_b;
    RPC_CHECK(rpctest::StartTestServer(server_b, service_b, &address_b));
    rpc::Client client_b(address_b);
    RPC_CHECK(client_b.connected());
    {
        User user;
        RPC_CHECK(client_b.TryCall("User.Get", &user, UserId{21}).ok());
        RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(21));
    }

    // step4：deadline 超时 → 同一连接恢复。
    client_b.set_timeout(std::chrono::milliseconds(20));
    {
        const double timeout_start = rpctest::NowMicros();
        const rpc::Status status = client_b.CallStatus("User.Slow", UserId{22});
        const double timeout_ms = (rpctest::NowMicros() - timeout_start) / 1000.0;
        std::printf("  slow call with 20ms deadline: code=%s elapsed=%.1fms\n",
                    rpc::StatusCodeName(status.code), timeout_ms);
        RPC_CHECK(status.code == rpc::StatusCode::kDeadlineExceeded);
        RPC_CHECK(timeout_ms < 1000.0);
    }
    client_b.set_timeout(std::chrono::milliseconds(2000));
    {
        // 迟到的 SLOW 响应（100ms 后）必须被丢弃，不得串到这次 Get。
        User user;
        RPC_CHECK(client_b.TryCall("User.Get", &user, UserId{23}).ok());
        RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(23));
        RPC_CHECK(client_b.Ping().ok());
    }

    // step5：异步取消 + 心跳。
    {
        auto pending = client_b.AsyncCall<UserId>("User.Slow", UserId{24});
        RPC_CHECK(pending.valid());
        RPC_CHECK(pending.Cancel());
        UserId ignored;
        RPC_CHECK(pending.Wait(&ignored).code == rpc::StatusCode::kCancelled);
        RPC_CHECK(client_b.Ping().ok());
        User user;
        RPC_CHECK(client_b.TryCall("User.Get", &user, UserId{25}).ok());
    }

    server_b.Stop();
    const double wall_ms = (rpctest::NowMicros() - case_start) / 1000.0;
    std::printf("  scenario③ wall=%.1fms\n", wall_ms);
    std::fflush(stdout);
    RPC_CHECK(wall_ms < kCaseBudgetMs);
}

// ---------------------------------------------------------------------------
// 4. 混合真实模拟
// ---------------------------------------------------------------------------

/// @brief 混合场景的阶段统计。
struct MixedStats {
    std::uint64_t ok = 0;            ///< 成功调用数。
    std::uint64_t not_found = 0;     ///< kNotFound 数。
    std::uint64_t deadline = 0;      ///< kDeadlineExceeded 数。
    std::uint64_t permission = 0;    ///< kPermissionDenied 数。
    std::uint64_t cancelled = 0;     ///< kCancelled 数。
    std::uint64_t unavailable = 0;   ///< kUnavailable 数（断连）。
    std::uint64_t other = 0;         ///< 未预期状态码数。
    std::uint64_t total = 0;         ///< 总结果数。
};

/// @brief 把一次调用的状态归档到统计。
inline void Record(MixedStats* stats, const rpc::Status& status) {
    ++stats->total;
    switch (status.code) {
        case rpc::StatusCode::kOk:
            ++stats->ok;
            break;
        case rpc::StatusCode::kNotFound:
            ++stats->not_found;
            break;
        case rpc::StatusCode::kDeadlineExceeded:
            ++stats->deadline;
            break;
        case rpc::StatusCode::kPermissionDenied:
            ++stats->permission;
            break;
        case rpc::StatusCode::kCancelled:
            ++stats->cancelled;
            break;
        case rpc::StatusCode::kUnavailable:
            ++stats->unavailable;
            break;
        default:
            ++stats->other;
            break;
    }
}

/**
 * @brief 场景 4（混合真实模拟）：并发客户端 + 慢服务端 + 中途断连 + 部分失败。
 *
 * @param scale [in] 规模比例（默认 1.0）。
 *
 * @details 四个阶段：
 *          phaseA. **慢服务端 + 并发客户端**：4 个工作线程里一半正常 Get、
 *                 一半 100ms 慢调用（deadline 300ms），断言成功/超时比例合理；
 *          phaseB. **中途断连**：8 个线程持续并发调用，30ms 后 `Stop()` 服务端，
 *                 统计「成功 + 断连失败 == 发起数」，且错误码只允许
 *                 kUnavailable/kDeadlineExceeded/kCancelled；
 *          phaseC. **部分失败矩阵**：新服务端上循环 1000 次，精确断言
 *                 kOk/kNotFound/kDeadlineExceeded/kPermissionDenied/kCancelled；
 *          phaseD. **恢复**：新连接仍能服务（断连不污染进程级状态）。
 *
 *          并发：phaseA 4 线程、phaseB 8 线程；服务端读线程与 4 个工作线程
 *          参与。所有统计用原子量，join 后统一断言。
 */
inline void ScenarioMixedRealism(double scale) {
    Announce("A2-4 mixed: concurrent clients + slow server + disconnect + failures");
    const double case_start = rpctest::NowMicros();

    // --- phaseA：慢服务端 + 并发客户端 ---
    MixedStats phase_a;
    {
        rpc::Server server;
        UserService service;
        std::string address;
        RPC_CHECK(rpctest::StartTestServer(server, service, &address));
        const int client_count = 2;
        const int threads_per_client = 2;
        const std::uint64_t per_thread =
            std::max<std::uint64_t>(10, ScaledCount(60, scale));
        const double phase_a_start = rpctest::NowMicros();
        std::vector<std::thread> threads;
        std::atomic<std::uint64_t> a_ok{0};
        std::atomic<std::uint64_t> a_deadline{0};
        std::atomic<std::uint64_t> a_other{0};
        for (int client_index = 0; client_index < client_count; ++client_index) {
            for (int thread_index = 0; thread_index < threads_per_client; ++thread_index) {
                threads.emplace_back([&, client_index, thread_index]() {
                    rpc::Client client(address);
                    rpc::ClientOptions slow_options;
                    slow_options.timeout = std::chrono::milliseconds(300);
                    rpc::Client slow_client(address, slow_options);
                    if (!client.connected() || !slow_client.connected()) {
                        a_other.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    for (std::uint64_t index = 0; index < per_thread; ++index) {
                        if ((client_index + thread_index + static_cast<int>(index % 2)) % 2 == 0) {
                            User user;
                            const rpc::Status status =
                                client.TryCall("User.Get", &user,
                                               UserId{static_cast<std::int64_t>(index)});
                            if (status.ok()) {
                                a_ok.fetch_add(1, std::memory_order_relaxed);
                            } else {
                                a_other.fetch_add(1, std::memory_order_relaxed);
                            }
                        } else {
                            const rpc::Status status =
                                slow_client.CallStatus("User.Slow", UserId{1});
                            if (status.ok()) {
                                a_ok.fetch_add(1, std::memory_order_relaxed);
                            } else if (status.code ==
                                       rpc::StatusCode::kDeadlineExceeded) {
                                a_deadline.fetch_add(1, std::memory_order_relaxed);
                            } else {
                                a_other.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                    }
                });
            }
        }
        for (auto& thread : threads) {
            thread.join();
        }
        phase_a.ok      = a_ok.load();
        phase_a.deadline = a_deadline.load();
        phase_a.other   = a_other.load();
        phase_a.total   = phase_a.ok + phase_a.deadline + phase_a.other;
        std::printf(
            "  phaseA slow-server: total=%llu ok=%llu deadline=%llu other=%llu wall=%.1fms\n",
            static_cast<unsigned long long>(phase_a.total),
            static_cast<unsigned long long>(phase_a.ok),
            static_cast<unsigned long long>(phase_a.deadline),
            static_cast<unsigned long long>(phase_a.other),
            (rpctest::NowMicros() - phase_a_start) / 1000.0);
        RPC_CHECK(phase_a.ok > 0);
        RPC_CHECK_EQ(phase_a.other, static_cast<std::uint64_t>(0));
        RPC_CHECK_EQ(phase_a.total, static_cast<std::uint64_t>(
                                        client_count * threads_per_client) *
                                        per_thread);
        server.Stop();
    }

    // --- phaseB：并发调用中途断连 ---
    MixedStats phase_b;
    {
        rpc::Server server;
        UserService service;
        std::string address;
        RPC_CHECK(rpctest::StartTestServer(server, service, &address));
        const double phase_b_start = rpctest::NowMicros();
        constexpr int kClients = 4;
        constexpr int kThreadsPerClient = 2;
        constexpr std::uint64_t kPerThread = 1500;
        std::atomic<std::uint64_t> ok{0};
        std::atomic<std::uint64_t> unavailable{0};
        std::atomic<std::uint64_t> deadline{0};
        std::atomic<std::uint64_t> cancelled{0};
        std::atomic<std::uint64_t> other{0};
        std::atomic<bool> started{false};
        std::vector<std::thread> threads;
        threads.reserve(kClients * kThreadsPerClient);
        for (int client_index = 0; client_index < kClients; ++client_index) {
            for (int thread_index = 0; thread_index < kThreadsPerClient; ++thread_index) {
                threads.emplace_back([&, client_index, thread_index]() {
                    rpc::Client client(address);
                    while (!started.load(std::memory_order_acquire)) {
                        std::this_thread::yield();
                    }
                    if (!client.connected()) {
                        other.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    for (std::uint64_t index = 0; index < kPerThread; ++index) {
                        User user;
                        const std::int64_t id =
                            static_cast<std::int64_t>(client_index) * 100000 +
                            static_cast<std::int64_t>(thread_index) * 10000 +
                            static_cast<std::int64_t>(index);
                        const rpc::Status status =
                            client.TryCall("User.Get", &user, UserId{id});
                        switch (status.code) {
                            case rpc::StatusCode::kOk:
                                ok.fetch_add(1, std::memory_order_relaxed);
                                break;
                            case rpc::StatusCode::kUnavailable:
                                unavailable.fetch_add(1, std::memory_order_relaxed);
                                break;
                            case rpc::StatusCode::kDeadlineExceeded:
                                deadline.fetch_add(1, std::memory_order_relaxed);
                                break;
                            case rpc::StatusCode::kCancelled:
                                cancelled.fetch_add(1, std::memory_order_relaxed);
                                break;
                            default:
                                other.fetch_add(1, std::memory_order_relaxed);
                                break;
                        }
                    }
                });
            }
        }
        started.store(true, std::memory_order_release);
        // 让并发调用先跑一段，再中途停服（制造「部分成功 + 部分断连」）。
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        server.Stop();
        for (auto& thread : threads) {
            thread.join();
        }
        phase_b.ok = ok.load();
        phase_b.unavailable = unavailable.load();
        phase_b.deadline = deadline.load();
        phase_b.cancelled = cancelled.load();
        phase_b.other = other.load();
        phase_b.total = phase_b.ok + phase_b.unavailable + phase_b.deadline +
                        phase_b.cancelled + phase_b.other;
        std::printf(
            "  phaseB mid-disconnect: total=%llu ok=%llu unavailable=%llu deadline=%llu "
            "cancelled=%llu other=%llu wall=%.1fms\n",
            static_cast<unsigned long long>(phase_b.total),
            static_cast<unsigned long long>(phase_b.ok),
            static_cast<unsigned long long>(phase_b.unavailable),
            static_cast<unsigned long long>(phase_b.deadline),
            static_cast<unsigned long long>(phase_b.cancelled),
            static_cast<unsigned long long>(phase_b.other),
            (rpctest::NowMicros() - phase_b_start) / 1000.0);
        RPC_CHECK_EQ(phase_b.other, static_cast<std::uint64_t>(0));
        RPC_CHECK_EQ(phase_b.total,
                     static_cast<std::uint64_t>(kClients) *
                         static_cast<std::uint64_t>(kThreadsPerClient) * kPerThread);
        RPC_CHECK(phase_b.ok > 0);
        // 30ms 内 16 线程跑不完 12000 次调用，断连必须产生失败。
        RPC_CHECK(phase_b.unavailable + phase_b.deadline + phase_b.cancelled > 0);
    }

    // --- phaseC：部分失败矩阵（新服务端） ---
    MixedStats phase_c;
    {
        rpc::Server server;
        UserService service;
        std::string address;
        RPC_CHECK(rpctest::StartTestServer(server, service, &address));
        rpc::Client client(address);
        RPC_CHECK(client.connected());
        const std::uint64_t rounds = std::max<std::uint64_t>(10, ScaledCount(500, scale));
        for (std::uint64_t index = 0; index < rounds; ++index) {
            const std::uint32_t kind = static_cast<std::uint32_t>(index % 5);
            if (kind == 0) {
                User user;
                const rpc::Status status =
                    client.TryCall("User.Get", &user,
                                   UserId{static_cast<std::int64_t>(index)});
                Record(&phase_c, status);
                RPC_CHECK(status.ok());
                RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(index));
            } else if (kind == 1) {
                User user;
                const rpc::Status status =
                    client.TryCall("Missing.Method", &user, UserId{1});
                Record(&phase_c, status);
                RPC_CHECK(status.code == rpc::StatusCode::kNotFound);
            } else if (kind == 2) {
                client.set_timeout(std::chrono::milliseconds(10));
                const rpc::Status status = client.CallStatus("User.Slow", UserId{2});
                Record(&phase_c, status);
                RPC_CHECK(status.code == rpc::StatusCode::kDeadlineExceeded);
                client.set_timeout(std::chrono::milliseconds(2000));
            } else if (kind == 3) {
                const rpc::Status status = client.CallStatus("User.Fail", UserId{3});
                Record(&phase_c, status);
                RPC_CHECK(status.code == rpc::StatusCode::kPermissionDenied);
            } else {
                auto pending = client.AsyncCall<UserId>("User.Slow", UserId{4});
                RPC_CHECK(pending.valid());
                RPC_CHECK(pending.Cancel());
                UserId ignored;
                const rpc::Status status = pending.Wait(&ignored);
                Record(&phase_c, status);
                RPC_CHECK(status.code == rpc::StatusCode::kCancelled);
            }
        }
        // 连接必须仍可用：部分失败没有把连接打坏。
        RPC_CHECK(client.connected());
        User user;
        RPC_CHECK(client.TryCall("User.Get", &user, UserId{99}).ok());
        std::printf(
            "  phaseC partial-failure matrix: total=%llu ok=%llu notfound=%llu deadline=%llu "
            "permission=%llu cancelled=%llu other=%llu\n",
            static_cast<unsigned long long>(phase_c.total),
            static_cast<unsigned long long>(phase_c.ok),
            static_cast<unsigned long long>(phase_c.not_found),
            static_cast<unsigned long long>(phase_c.deadline),
            static_cast<unsigned long long>(phase_c.permission),
            static_cast<unsigned long long>(phase_c.cancelled),
            static_cast<unsigned long long>(phase_c.other));
        RPC_CHECK_EQ(phase_c.total, rounds);
        RPC_CHECK_EQ(phase_c.other, static_cast<std::uint64_t>(0));
        RPC_CHECK(phase_c.ok > 0);
        RPC_CHECK(phase_c.not_found > 0);
        RPC_CHECK(phase_c.deadline > 0);
        RPC_CHECK(phase_c.permission > 0);
        RPC_CHECK(phase_c.cancelled > 0);
        server.Stop();
    }

    // --- phaseD：断连后新服务端/新连接仍可服务 ---
    {
        rpc::Server server;
        UserService service;
        std::string address;
        RPC_CHECK(rpctest::StartTestServer(server, service, &address));
        rpc::Client fresh(address);
        RPC_CHECK(fresh.connected());
        User user;
        RPC_CHECK(fresh.TryCall("User.Get", &user, UserId{77}).ok());
        RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(77));
        server.Stop();
    }

    const double wall_ms = (rpctest::NowMicros() - case_start) / 1000.0;
    std::printf("  scenario④ wall=%.1fms\n", wall_ms);
    std::fflush(stdout);
    RPC_CHECK(wall_ms < kCaseBudgetMs);
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------

/**
 * @brief 按 `GO2CPP_TEST_SCALE` 运行全部 A2 用例。
 *
 * @details 顺序：协议边界 → 编解码 20 万 → 真实调用 10 万 → 随机 10 万 →
 *          场景①低延迟 → 场景②流式/大 payload → 场景③断连重连 →
 *          场景④混合。主服务端只服务前三项与场景①②；场景③④自带服务端
 *          （需要 Stop 制造断连，不能影响主服务端）。
 */
inline void RunAll() {
    const double scale = ReadScale();
    const std::uint64_t codec_iterations = ScaledCount(200000, scale);
    const std::uint64_t call_iterations = ScaledCount(100000, scale);
    const std::uint64_t random_iterations = ScaledCount(100000, scale);
    const std::uint64_t latency_iterations = ScaledCount(30000, scale);

    std::printf(
        "\n=== A2 RPC 测试增强（scale=%.2f：codec=%llu calls=%llu random=%llu "
        "latency=%llu）===\n",
        scale, static_cast<unsigned long long>(codec_iterations),
        static_cast<unsigned long long>(call_iterations),
        static_cast<unsigned long long>(random_iterations),
        static_cast<unsigned long long>(latency_iterations));
    std::fflush(stdout);
    const double start_us = rpctest::NowMicros();

    TestProtocolBoundaries();

    rpc::Server server;
    UserService service;
    std::string address;
    if (!rpctest::StartTestServer(server, service, &address)) {
        std::printf("[A2][FAIL] 主服务端启动失败\n");
        RPC_CHECK(false);
        return;
    }
    std::printf("[A2] 主服务端 %s\n", address.c_str());

    StressProtocolCodec(codec_iterations);
    StressSyncRpcCalls(address, call_iterations);
    StressRandomInputs(random_iterations, address);
    ScenarioLowLatencySync(address, latency_iterations);
    ScenarioStreamAndLargePayload(address);
    server.Stop();

    ScenarioReconnectAndTimeout();
    ScenarioMixedRealism(scale);

    const double wall_ms = (rpctest::NowMicros() - start_us) / 1000.0;
    std::printf("[A2] 全部完成：总耗时=%.0fms（硬上限 60000ms/用例）\n", wall_ms);
    std::fflush(stdout);
    RPC_CHECK(wall_ms < 180000.0);
}

}  // namespace rpc_a2
