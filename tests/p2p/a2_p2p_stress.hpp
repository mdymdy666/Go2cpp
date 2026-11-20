#pragma once

/**
 * @file a2_p2p_stress.hpp
 * @brief P2P 模块 A2 测试增强：大数据量压测、随机数据压力、多真实场景、混合模拟。
 *
 * @details 本文件只包含测试代码，挂到已有的 `go2cpp_p2p_cross_test` 目标上
 *          （该目标的源文件 test_p2p_cross.cpp 在 main 里调用 `RunAll()`），
 *          因此不需要改任何 CMakeLists —— A2 的授权范围是 tests/p2p/。
 *
 *          覆盖：
 *          1. 大数据量：STUN 编解码 20 万条 + candidate 编解码 20 万条；
 *          2. 随机压力：10 万次随机长度/内容/交错输入，固定种子，失败打印种子；
 *          3. 多场景（4 个真实形态）：
 *             a. 局域网直连（无 NAT，真实 UDP 回环，1000 包数据面）；
 *             b. 对称 NAT 打洞失败 → 自动降级中继（mock_nat + 真实 TURN 服务）；
 *             c. 4G 式抖动/丢包：在线丢包 + 候选对热切换，另加 10 万事件抖动模型；
 *             d. 混合：并发打洞 + 慢对端 + 中途断连恢复 + 部分失败（黑洞/无效候选）；
 *          4. 规模由环境变量 `GO2CPP_TEST_SCALE` 控制（浮点比例，默认 1.0 满额，
 *             0 表示最小规模）。所有大数据用例自带 60s 上限断言。
 *
 *          所有随机源都是固定种子的 splitmix64（不依赖 SecureRandomBytes），
 *          随机压力失败时打印种子与序号，可原样复现。
 *
 *          本文件同时回归两个已修复缺陷：
 *          - 非法 IP 字面量必须被 `Endpoint::Parse`/`Candidate::Parse`/`ParseCandidates`
 *            拒绝（曾返回「有值但 invalid」，序列化成 "<invalid>" 后对端整体解析失败）；
 *          - `turn.hpp` 同 TU 多次包含必须可编译（见 test_p2p_cross.cpp 的显式双包含）。
 *
 * @author go2cpp contributors
 * @date 2026-11-12
 * @copyright MIT License
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"
#include "mock_nat.hpp"
#include "test_support.hpp"

namespace p2p_a2 {

using namespace std::chrono_literals;

using go2cpp::p2p::Candidate;
using go2cpp::p2p::CandidateType;
using go2cpp::p2p::Endpoint;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::IcePairSnapshot;
using go2cpp::p2p::IcePairState;
using go2cpp::p2p::IceSwitchDecision;
using go2cpp::p2p::IceSwitchoverConfig;
using go2cpp::p2p::LoopbackSignaling;
using go2cpp::p2p::P2PChannel;
using go2cpp::p2p::P2PConfig;
using go2cpp::p2p::P2PState;
using go2cpp::p2p::P2PStats;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::StunClass;
using go2cpp::p2p::StunMessage;
using go2cpp::p2p::StunMessageView;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using go2cpp::p2p::test::MockNat;
using go2cpp::p2p::test::NatBehavior;
using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------------------
// 固定种子随机源（splitmix64）：跨平台、可复现，不依赖系统随机。
// ---------------------------------------------------------------------------

/// 随机压力的主种子；失败时原样打印，便于复现。
inline constexpr std::uint64_t kA2Seed = 0x0A2A2A2A5EEDC0DEULL;

/// 简单可复现 RNG；同一 seed 在任何平台产生同一序列。
class Rng {
public:
    explicit Rng(std::uint64_t seed) : m_state(seed) {}

    std::uint64_t Next() {
        m_state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = m_state;
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31U);
    }

    /// 返回 [0, bound)；bound == 0 时返回 0。
    std::uint64_t Below(std::uint64_t bound) { return bound == 0 ? 0 : Next() % bound; }

    /// 返回 [low, high] 闭区间。
    std::uint64_t Between(std::uint64_t low, std::uint64_t high) {
        return low + Below(high - low + 1);
    }

    /// 以百分之一概率返回 true（permille/1000）。
    bool Chance(std::uint64_t permille) { return Below(1000) < permille; }

private:
    std::uint64_t m_state;
};

inline std::vector<std::uint8_t> RandomBytes(Rng* rng, std::size_t length) {
    std::vector<std::uint8_t> bytes(length);
    for (std::size_t index = 0; index < length; ++index) {
        bytes[index] = static_cast<std::uint8_t>(rng->Next());
    }
    return bytes;
}

inline std::array<std::uint8_t, go2cpp::p2p::kStunTransactionIdSize> RandomTransactionId(Rng* rng) {
    std::array<std::uint8_t, go2cpp::p2p::kStunTransactionIdSize> id{};
    for (std::size_t index = 0; index < id.size(); ++index) {
        id[index] = static_cast<std::uint8_t>(rng->Next());
    }
    return id;
}

inline Endpoint RandomEndpoint(Rng* rng) {
    const std::uint16_t port = static_cast<std::uint16_t>(rng->Between(1, 65535));
    if (rng->Chance(300)) {
        std::uint8_t bytes[16];
        for (std::size_t index = 0; index < 16; ++index) {
            bytes[index] = static_cast<std::uint8_t>(rng->Next());
        }
        // 强制成 2001:db8::/32 文档前缀，避免生成奇怪地址。
        bytes[0] = 0x20;
        bytes[1] = 0x01;
        bytes[2] = 0x0d;
        bytes[3] = 0xb8;
        return Endpoint::FromAddressBytes(bytes, 16, port);
    }
    return Endpoint::FromIPv4("10." + std::to_string(rng->Between(0, 255)) + "." +
                                  std::to_string(rng->Between(0, 255)) + "." +
                                  std::to_string(rng->Between(1, 254)),
                              port);
}

inline std::string RandomHex8(Rng* rng) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string text(8, '0');
    for (char& ch : text) {
        ch = kHex[rng->Below(16)];
    }
    return text;
}

/// 把任意字节串转成可打印预览（≤96 字节），用于 Fuzz 失败定位。
inline std::string HexPreview(const std::string& text) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    const std::size_t limit = std::min<std::size_t>(text.size(), 96);
    out.reserve(limit * 3);
    for (std::size_t index = 0; index < limit; ++index) {
        const unsigned char byte = static_cast<unsigned char>(text[index]);
        out.push_back(kHex[byte >> 4U]);
        out.push_back(kHex[byte & 0x0FU]);
        if (index + 1 != limit) {
            out.push_back(' ');
        }
    }
    return out;
}

/// 解析种子/规模的公共入口；解析失败按满额处理（默认满额）。
inline double ReadScale() {
    const char* raw = std::getenv("GO2CPP_TEST_SCALE");
    if (raw == nullptr || raw[0] == '\0') {
        return 1.0;
    }
    char* end = nullptr;
    const double value = std::strtod(raw, &end);
    if (end == raw || value < 0.0) {
        std::fprintf(stderr, "[A2][WARN] GO2CPP_TEST_SCALE=%s 非法，按 1.0 处理\n", raw);
        return 1.0;
    }
    return std::min(value, 1.0);
}

/// 按比例缩放迭代次数；scale=0 时仍保留最小规模（验证代码路径与断言）。
inline std::uint64_t ScaledCount(std::uint64_t full, double scale) {
    const std::uint64_t minimum = 2000;
    const double value = static_cast<double>(full) * scale;
    const auto scaled = static_cast<std::uint64_t>(value);
    return std::max(minimum, scaled);
}

inline double ElapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

// ---------------------------------------------------------------------------
// 1a. STUN 编解码大数据量压测。
// ---------------------------------------------------------------------------

inline void StressStunCodec(std::uint64_t iterations, double scale) {
    std::printf("[A2] STUN 编解码压测：%llu 条（scale=%.2f）\n",
                static_cast<unsigned long long>(iterations), scale);
    Rng rng(kA2Seed ^ 0x51U);
    const Clock::time_point start = Clock::now();
    std::uint64_t parsed_ok = 0;
    std::uint64_t bits_equal = 0;
    std::uint64_t boundary_cases = 0;

    for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
        StunMessage message;
        message.method = static_cast<std::uint16_t>(rng.Below(0x0FFFU));
        message.klass = static_cast<StunClass>(rng.Below(4));
        message.transaction_id = RandomTransactionId(&rng);

        const std::size_t attribute_count = static_cast<std::size_t>(rng.Between(2, 9));
        for (std::size_t index = 0; index < attribute_count; ++index) {
            switch (rng.Below(9)) {
                case 0:
                case 1:
                    message.AddAddress(go2cpp::p2p::kStunAttributeXorMappedAddress,
                                       RandomEndpoint(&rng), true);
                    break;
                case 2:
                    message.AddAddress(go2cpp::p2p::kStunAttributeMappedAddress,
                                       RandomEndpoint(&rng), false);
                    break;
                case 3: {
                    // 长度覆盖 0、1、2、3、4、5、7、8、9、大值：padding 边界。
                    const std::size_t length =
                        static_cast<std::size_t>(rng.Chance(600) ? rng.Below(12)
                                                                 : rng.Below(160));
                    const std::vector<std::uint8_t> value = RandomBytes(&rng, length);
                    message.AddAttribute(go2cpp::p2p::kStunAttributeSoftware, value.data(),
                                         value.size());
                    break;
                }
                case 4: {
                    const std::size_t length = static_cast<std::size_t>(rng.Below(300));
                    const std::vector<std::uint8_t> value = RandomBytes(&rng, length);
                    message.AddAttribute(go2cpp::p2p::kStunAttributeData, value.data(),
                                         value.size());
                    break;
                }
                case 5:
                    message.AddU32(go2cpp::p2p::kStunAttributeLifetime,
                                   static_cast<std::uint32_t>(rng.Next()));
                    break;
                case 6:
                    message.AddString(go2cpp::p2p::kStunAttributeUsername,
                                      std::string(rng.Below(40),
                                                  static_cast<char>('a' + rng.Below(26))));
                    break;
                case 7: {
                    const std::vector<std::uint8_t> value =
                        RandomBytes(&rng, static_cast<std::size_t>(rng.Below(64)));
                    // 未知属性必须原样保留（文档契约）。
                    message.AddAttribute(
                        static_cast<std::uint16_t>(0xC000U + rng.Below(0x3FFFU)),
                        value.data(), value.size());
                    break;
                }
                default:
                    message.AddU32(go2cpp::p2p::kStunAttributeChannelNumber,
                                   static_cast<std::uint32_t>(rng.Next()));
                    break;
            }
        }

        std::string error;
        const std::vector<std::uint8_t> wire = SerializeStunMessage(message, &error);
        if (wire.empty()) {
            P2P_CHECK_MSG(false, ("STUN 序列化失败: " + error).c_str());
            continue;
        }
        if (wire.size() > go2cpp::p2p::kStunMaxMessageSize) {
            P2P_CHECK_MSG(false, "STUN 序列化超过 65535 字节上限");
            continue;
        }
        const std::optional<StunMessage> parsed = go2cpp::p2p::ParseStunMessage(
            wire.data(), wire.size(), &error);
        if (!parsed.has_value()) {
            P2P_CHECK_MSG(false, ("STUN 解析失败: " + error).c_str());
            continue;
        }
        ++parsed_ok;
        bool equal = parsed->method == message.method && parsed->klass == message.klass &&
                     parsed->transaction_id == message.transaction_id &&
                     parsed->attributes.size() == message.attributes.size();
        if (equal) {
            for (std::size_t index = 0; index < message.attributes.size(); ++index) {
                if (parsed->attributes[index].type != message.attributes[index].type ||
                    parsed->attributes[index].value != message.attributes[index].value) {
                    equal = false;
                    break;
                }
            }
        }
        if (!equal) {
            P2P_CHECK_MSG(false, "STUN round-trip 字段不一致");
            continue;
        }
        ++bits_equal;
        // 不变量：再序列化必须与原始线格式逐字节相同（padding 归一化）。
        const std::vector<std::uint8_t> wire_again = SerializeStunMessage(*parsed, &error);
        P2P_CHECK_MSG(wire_again == wire, "STUN 重新序列化与原始线格式不一致");

        // 零拷贝视图必须与 owning 解析给出相同的属性流。
        const std::optional<StunMessageView> view =
            go2cpp::p2p::ParseStunMessageView(wire.data(), wire.size(), &error);
        P2P_CHECK_MSG(view.has_value(), "STUN 视图解析失败");
        if (view.has_value()) {
            P2P_CHECK_MSG(view->attribute_count() == message.attributes.size(),
                          "STUN 视图属性个数与 owning 解析不一致");
            for (std::size_t index = 0; index < message.attributes.size(); ++index) {
                go2cpp::p2p::StunAttributeView attribute;
                if (!view->attribute_at(index, &attribute)) {
                    P2P_CHECK_MSG(false, "STUN 视图 attribute_at 越界");
                    break;
                }
                if (attribute.type != message.attributes[index].type ||
                    attribute.length != message.attributes[index].value.size() ||
                    std::memcmp(attribute.value, message.attributes[index].value.data(),
                                attribute.length) != 0) {
                    P2P_CHECK_MSG(false, "STUN 视图属性与 owning 解析不一致");
                    break;
                }
            }
        }

        // 每 4096 条跑一组边界用例（长度校验回归的高价值样本）。
        if ((iteration & 0xFFFU) == 0) {
            ++boundary_cases;
            // 单属性、值恰好延伸到消息末尾（无 padding）必须被接受。
            std::uint8_t exact[64] = {};
            exact[0] = 0x01;
            exact[1] = 0x01;  // Binding Request
            exact[2] = 0x00;
            exact[3] = 0x08;  // body = 8
            std::memcpy(exact + 4, "\x21\x12\xA4\x42", 4);
            std::memset(exact + 8, 0xAB, 12);
            exact[20] = 0x80;
            exact[21] = 0x22;  // SOFTWARE
            exact[22] = 0x00;
            exact[23] = 0x04;  // length = 4
            std::memset(exact + 24, 0x5A, 4);
            const std::optional<StunMessage> exact_parsed =
                go2cpp::p2p::ParseStunMessage(exact, 28, &error);
            P2P_CHECK_MSG(exact_parsed.has_value() && exact_parsed->attributes.size() == 1,
                          "属性值恰好到消息末尾（无 padding）必须被接受");
            const std::optional<StunMessageView> exact_view =
                go2cpp::p2p::ParseStunMessageView(exact, 28, &error);
            P2P_CHECK_MSG(exact_view.has_value() && exact_view->attribute_count() == 1,
                          "视图解析：属性值恰好到消息末尾必须被接受");

            // 零长度属性作为最后一个属性必须被接受。
            std::uint8_t empty_tail[24] = {};
            empty_tail[0] = 0x01;
            empty_tail[1] = 0x01;
            empty_tail[2] = 0x00;
            empty_tail[3] = 0x04;
            std::memcpy(empty_tail + 4, "\x21\x12\xA4\x42", 4);
            std::memset(empty_tail + 8, 0xCD, 12);
            empty_tail[20] = 0xC0;
            empty_tail[21] = 0x01;
            empty_tail[22] = 0x00;
            empty_tail[23] = 0x00;
            const std::optional<StunMessage> empty_parsed =
                go2cpp::p2p::ParseStunMessage(empty_tail, 24, &error);
            P2P_CHECK_MSG(empty_parsed.has_value() && empty_parsed->attributes.size() == 1,
                          "零长度属性作为最后一个属性必须被接受");

            // 长度字段与真实长度不一致（尾部多 4 字节空属性）必须被拒绝。
            std::uint8_t trailing[32] = {};
            std::memcpy(trailing, empty_tail, 24);
            trailing[24] = 0x00;
            trailing[25] = 0x00;
            trailing[26] = 0x00;
            trailing[27] = 0x00;
            P2P_CHECK_MSG(
                !go2cpp::p2p::ParseStunMessage(trailing, 28, &error).has_value(),
                "length 字段 != 实际长度-20 时必须拒绝（不允许尾部垃圾）");
            P2P_CHECK_MSG(
                !go2cpp::p2p::ParseStunMessageView(trailing, 28, &error).has_value(),
                "视图：length 字段与实际不一致时必须拒绝");
        }
    }

    const double elapsed = ElapsedMs(start);
    std::printf("[A2] STUN 结果：解析成功=%llu 字段一致=%llu 边界组=%llu 耗时=%.1fms (%.2f 万条/s)\n",
                static_cast<unsigned long long>(parsed_ok),
                static_cast<unsigned long long>(bits_equal),
                static_cast<unsigned long long>(boundary_cases), elapsed,
                elapsed > 0.0 ? static_cast<double>(iterations) / elapsed * 1000.0 / 10000.0
                              : 0.0);
    P2P_CHECK_MSG(parsed_ok == iterations, "STUN 压测存在解析失败（见上）");
    P2P_CHECK_MSG(bits_equal == iterations, "STUN 压测存在字段不一致（见上）");
    P2P_CHECK_MSG(elapsed < 60000.0, "STUN 编解码压测超过 60s 上限");
    if (scale >= 1.0) {
        P2P_CHECK_MSG(iterations >= 100000, "STUN 压测条数不足 10 万（满额规模要求）");
    }
}

// ---------------------------------------------------------------------------
// 1b. Candidate 编解码大数据量压测。
// ---------------------------------------------------------------------------

inline void StressCandidateCodec(std::uint64_t iterations, double scale) {
    std::printf("[A2] Candidate 编解码压测：%llu 条（每条 1..8 个候选）\n",
                static_cast<unsigned long long>(iterations));
    Rng rng(kA2Seed ^ 0xC0DEU);
    const Clock::time_point start = Clock::now();
    std::uint64_t total_candidates = 0;
    std::uint64_t lines_ok = 0;

    for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
        std::vector<Candidate> candidates;
        const std::size_t count = static_cast<std::size_t>(rng.Between(1, 8));
        candidates.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            Candidate candidate;
            candidate.type = static_cast<CandidateType>(rng.Below(4));
            candidate.endpoint = RandomEndpoint(&rng);
            candidate.priority = static_cast<std::uint32_t>(rng.Next());
            candidate.component = 1;
            if (rng.Chance(500)) {
                candidate.base = RandomEndpoint(&rng);
            }
            if (rng.Chance(800)) {
                candidate.foundation = RandomHex8(&rng);
            }
            if (!candidate.endpoint.valid()) {
                P2P_CHECK_MSG(false, "随机候选端点无效（测试自身错误）");
                continue;
            }
            candidates.push_back(candidate);
        }
        if (candidates.empty()) {
            continue;
        }
        // 单行 round-trip（信令层实际使用格式）。
        for (const Candidate& candidate : candidates) {
            const std::optional<Candidate> line_parsed =
                Candidate::Parse(candidate.ToLine());
            if (!line_parsed.has_value() || *line_parsed != candidate) {
                P2P_CHECK_MSG(false, "候选单行 round-trip 不一致");
            } else {
                ++lines_ok;
            }
        }

        std::string error;
        const std::string text = go2cpp::p2p::SerializeCandidates(candidates);
        const std::vector<Candidate> parsed =
            go2cpp::p2p::ParseCandidates(text, &error);
        if (parsed.size() != candidates.size()) {
            P2P_CHECK_MSG(false, ("候选列表解析数量不一致: " + error).c_str());
            continue;
        }
        bool equal = true;
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            if (!(parsed[index] == candidates[index])) {
                equal = false;
                break;
            }
        }
        P2P_CHECK_MSG(equal, "候选列表 round-trip 字段不一致");
        // 不变量：重新序列化必须与首次文本逐字节相同。
        P2P_CHECK_MSG(go2cpp::p2p::SerializeCandidates(parsed) == text,
                      "候选列表重新序列化与原始文本不一致");
        total_candidates += candidates.size();
    }

    const double elapsed = ElapsedMs(start);
    std::printf("[A2] Candidate 结果：候选总数=%llu 单行通过=%llu 耗时=%.1fms\n",
                static_cast<unsigned long long>(total_candidates),
                static_cast<unsigned long long>(lines_ok), elapsed);
    P2P_CHECK_MSG(total_candidates >= iterations, "候选总数异常（少于轮数）");
    P2P_CHECK_MSG(elapsed < 60000.0, "Candidate 编解码压测超过 60s 上限");
    if (scale >= 1.0) {
        P2P_CHECK_MSG(iterations >= 100000, "Candidate 压测条数不足 10 万（满额规模要求）");
    }
}

// ---------------------------------------------------------------------------
// 2. 随机数据压力（固定种子，失败打印种子）。
// ---------------------------------------------------------------------------

/// 把合法 STUN 消息截断到 prefix 长度；非完整消息必须被拒绝。
inline void CheckStunTruncation(const std::vector<std::uint8_t>& wire, Rng* rng,
                                std::uint64_t iteration) {
    const std::size_t prefix = static_cast<std::size_t>(rng->Below(wire.size()));
    std::string error;
    const auto parsed = go2cpp::p2p::ParseStunMessage(wire.data(), prefix, &error);
    if (prefix < 20) {
        if (parsed.has_value()) {
            std::fprintf(stderr, "[A2][FUZZ] seed=0x%llX iter=%llu 短头部(%zu)被接受\n",
                         static_cast<unsigned long long>(kA2Seed),
                         static_cast<unsigned long long>(iteration), prefix);
            P2P_CHECK_MSG(false, "短于 20 字节的 STUN 消息必须被拒绝");
        }
        return;
    }
    // 截断后 length 字段仍是原值，与实际长度不一致 → 必须拒绝。
    const std::uint16_t declared = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(wire[2]) << 8U) | wire[3]);
    if (declared != prefix - 20) {
        if (parsed.has_value()) {
            std::fprintf(stderr,
                         "[A2][FUZZ] seed=0x%llX iter=%llu 截断(%zu)被接受 声明=%u\n",
                         static_cast<unsigned long long>(kA2Seed),
                         static_cast<unsigned long long>(iteration), prefix, declared);
            P2P_CHECK_MSG(false, "截断的 STUN 消息必须被拒绝");
        }
    }
}

/// 非法 IP 字面量 / 非法候选必须被拒绝，合法候选必须能往返。
/// @details 回归 bug：Endpoint::Parse 曾对 inet_pton 失败返回「有值但
///          valid()==false」，Candidate::Parse 未校验 valid()，导致候选被收下、
///          ToString() 输出 "<invalid>"，对端 ParseCandidates 整体失败。
inline void CheckEndpointAndCandidateValidation() {
    P2P_CHECK_MSG(!Endpoint::Parse("[2001:db8::zz]:5000").has_value(),
                  "Endpoint::Parse 必须拒绝非法 IPv6 字面量（返回 nullopt）");
    P2P_CHECK_MSG(!Endpoint::Parse("999.1.1.1:80").has_value(),
                  "Endpoint::Parse 必须拒绝非法 IPv4 字面量（返回 nullopt）");
    P2P_CHECK_MSG(!Endpoint::Parse("[::1]:70000").has_value(),
                  "Endpoint::Parse 必须拒绝越界端口");
    P2P_CHECK_MSG(!Candidate::Parse("cand host 1 999.1.1.1:80 - -").has_value(),
                  "Candidate::Parse 必须拒绝非法地址候选");
    P2P_CHECK_MSG(!Candidate::Parse("cand host 1 [2001:db8::zz]:5000 - -").has_value(),
                  "Candidate::Parse 必须拒绝非法 IPv6 候选");
    const std::vector<Candidate> invalid_list = go2cpp::p2p::ParseCandidates(
        "g2p2-candidates/1\ncand host 1 999.1.1.1:80 - -\n", nullptr);
    P2P_CHECK_MSG(invalid_list.empty(),
                  "ParseCandidates 必须整体拒绝含非法地址的列表（不允许半套候选）");

    // 合法候选往返：修复后不应再出现 "<invalid>"。
    Candidate valid;
    valid.type = CandidateType::kHost;
    valid.endpoint = *Endpoint::Parse("192.0.2.7:5000");
    valid.base = valid.endpoint;
    valid.foundation = "0a0b0c0d";
    valid.priority = 2130706431U;
    const std::string wire = go2cpp::p2p::SerializeCandidates({valid});
    const std::vector<Candidate> parsed = go2cpp::p2p::ParseCandidates(wire, nullptr);
    P2P_CHECK_MSG(parsed.size() == 1 && parsed[0] == valid,
                  "合法候选 Serialize→Parse 往返失败");
    P2P_CHECK_MSG(wire.find("<invalid>") == std::string::npos,
                  "合法候选序列化结果不得包含 \"<invalid>\"");
}

/// 随机字节 / 截断 / 篡改 / 交错 / 候选文本变异，共 iterations 次。
inline void StressRandomInputs(std::uint64_t iterations, double scale) {
    std::printf("[A2] 随机压力：%llu 次（seed=0x%llX）\n",
                static_cast<unsigned long long>(iterations),
                static_cast<unsigned long long>(kA2Seed));
    CheckEndpointAndCandidateValidation();
    Rng rng(kA2Seed);
    const Clock::time_point start = Clock::now();
    std::uint64_t accepted = 0;
    std::uint64_t rejected = 0;
    std::uint64_t candidate_ok = 0;
    std::uint64_t candidate_rejected = 0;

    for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
        const std::uint64_t mode = rng.Below(5);
        if (mode == 0) {
            // 纯随机字节，长度 0..2048：绝不能崩溃，成功则必须能再序列化。
            const std::size_t length = static_cast<std::size_t>(rng.Below(2049));
            const std::vector<std::uint8_t> bytes = RandomBytes(&rng, length);
            std::string error;
            const auto parsed =
                go2cpp::p2p::ParseStunMessage(bytes.data(), bytes.size(), &error);
            const auto view = go2cpp::p2p::ParseStunMessageView(
                bytes.data(), bytes.size(), &error);
            if (parsed.has_value() != view.has_value()) {
                P2P_CHECK_MSG(false, "owning 解析与视图解析接受性不一致（随机字节）");
            }
            if (parsed.has_value()) {
                ++accepted;
                const std::vector<std::uint8_t> again =
                    go2cpp::p2p::SerializeStunMessage(*parsed, &error);
                P2P_CHECK_MSG(!again.empty(), "随机输入解析成功后重新序列化失败");
                const auto reparsed = go2cpp::p2p::ParseStunMessage(
                    again.data(), again.size(), &error);
                P2P_CHECK_MSG(reparsed.has_value() &&
                                  reparsed->attributes.size() == parsed->attributes.size(),
                              "随机输入重新序列化后解析不一致");
                // 视图的随机访问不得越界。
                go2cpp::p2p::StunAttributeView attribute;
                (void)view->attribute_at(parsed->attributes.size(), &attribute);
                (void)view->attribute_at(static_cast<std::size_t>(-1), &attribute);
                (void)view->GetMappedAddress();
                (void)view->GetU32(go2cpp::p2p::kStunAttributeLifetime);
                std::uint16_t code = 0;
                std::string reason;
                (void)view->GetErrorCode(&code, &reason);
            } else {
                ++rejected;
            }
        } else if (mode == 1) {
            // 合法消息随机截断 / 追加垃圾：长度校验必须严格。
            StunMessage message;
            message.klass = StunClass::kSuccessResponse;
            message.transaction_id = RandomTransactionId(&rng);
            message.AddAddress(go2cpp::p2p::kStunAttributeXorMappedAddress,
                               RandomEndpoint(&rng), true);
            const std::size_t extra = static_cast<std::size_t>(rng.Below(40));
            const std::vector<std::uint8_t> value = RandomBytes(&rng, extra);
            message.AddAttribute(go2cpp::p2p::kStunAttributeSoftware, value.data(),
                                 value.size());
            std::string error;
            const std::vector<std::uint8_t> wire = SerializeStunMessage(message, &error);
            P2P_CHECK_MSG(!wire.empty(), "模糊基准消息序列化失败");
            if (wire.empty()) {
                continue;
            }
            CheckStunTruncation(wire, &rng, iteration);
            std::vector<std::uint8_t> appended = wire;
            const std::size_t garbage = static_cast<std::size_t>(rng.Between(1, 16));
            for (std::size_t index = 0; index < garbage; ++index) {
                appended.push_back(static_cast<std::uint8_t>(rng.Next()));
            }
            const auto appended_parsed = go2cpp::p2p::ParseStunMessage(
                appended.data(), appended.size(), &error);
            if (appended_parsed.has_value()) {
                std::fprintf(stderr, "[A2][FUZZ] seed=0x%llX iter=%llu 追加 %zu 字节被接受\n",
                             static_cast<unsigned long long>(kA2Seed),
                             static_cast<unsigned long long>(iteration), garbage);
                P2P_CHECK_MSG(false, "追加尾部垃圾的 STUN 消息必须被拒绝");
            }
        } else if (mode == 2) {
            // 单字节/多字节篡改：只要求不崩溃、接受者结构自洽。
            StunMessage message;
            message.method = 1;
            message.klass = StunClass::kRequest;
            message.transaction_id = RandomTransactionId(&rng);
            message.AddString(go2cpp::p2p::kStunAttributeUsername, "alice");
            message.AddU32(go2cpp::p2p::kStunAttributeLifetime, 0xDEADBEEFU);
            std::string error;
            const std::vector<std::uint8_t> wire = SerializeStunMessage(message, &error);
            std::vector<std::uint8_t> mutated = wire;
            const std::size_t flips = static_cast<std::size_t>(rng.Between(1, 4));
            for (std::size_t index = 0; index < flips && !mutated.empty(); ++index) {
                mutated[rng.Below(mutated.size())] ^=
                    static_cast<std::uint8_t>(1U << rng.Below(8));
            }
            const auto parsed =
                go2cpp::p2p::ParseStunMessage(mutated.data(), mutated.size(), &error);
            const auto view = go2cpp::p2p::ParseStunMessageView(
                mutated.data(), mutated.size(), &error);
            if (parsed.has_value() != view.has_value()) {
                P2P_CHECK_MSG(false, "owning/视图对篡改输入接受性不一致");
            }
            if (parsed.has_value()) {
                // 属性总长度不可能超过消息体（否则解析器越界）。
                std::size_t sum = 0;
                for (const auto& attribute : parsed->attributes) {
                    sum += 4 + ((attribute.value.size() + 3U) & ~std::size_t{3});
                }
                P2P_CHECK_MSG(sum <= mutated.size() - 20, "篡改输入解析出越界属性长度");
            }
        } else if (mode == 3) {
            // 交错：两条合法消息拼接 / 头部互换 / 中段交叉。
            StunMessage first;
            first.klass = StunClass::kRequest;
            first.transaction_id = RandomTransactionId(&rng);
            first.AddString(go2cpp::p2p::kStunAttributeSoftware, "first");
            StunMessage second;
            second.klass = StunClass::kIndication;
            second.transaction_id = RandomTransactionId(&rng);
            second.AddAddress(go2cpp::p2p::kStunAttributeMappedAddress,
                              RandomEndpoint(&rng), false);
            std::string error;
            const auto wire_a = SerializeStunMessage(first, &error);
            const auto wire_b = SerializeStunMessage(second, &error);
            std::vector<std::uint8_t> interleaved;
            const std::size_t cut = static_cast<std::size_t>(rng.Below(wire_a.size()));
            interleaved.insert(interleaved.end(), wire_a.begin(), wire_a.begin() + cut);
            interleaved.insert(interleaved.end(), wire_b.begin(), wire_b.end());
            const auto parsed = go2cpp::p2p::ParseStunMessage(
                interleaved.data(), interleaved.size(), &error);
            // 只要接受，后续再序列化必须成功（不允许半解析状态）。
            if (parsed.has_value()) {
                P2P_CHECK_MSG(!go2cpp::p2p::SerializeStunMessage(*parsed, &error).empty(),
                              "交错输入解析后无法重新序列化");
            }
        } else {
            // 候选文本随机变异：失败必须整体返回空（不允许半套候选）。
            Candidate base;
            base.type = static_cast<CandidateType>(rng.Below(4));
            base.endpoint = RandomEndpoint(&rng);
            base.base = RandomEndpoint(&rng);
            base.priority = static_cast<std::uint32_t>(rng.Next());
            base.foundation = RandomHex8(&rng);
            std::vector<Candidate> list = {base};
            if (rng.Chance(500)) {
                Candidate second = base;
                second.endpoint = RandomEndpoint(&rng);
                list.push_back(second);
            }
            std::string text = go2cpp::p2p::SerializeCandidates(list);
            const std::size_t mutations = static_cast<std::size_t>(rng.Between(1, 3));
            for (std::size_t index = 0; index < mutations && !text.empty(); ++index) {
                const std::size_t position = rng.Below(text.size());
                switch (rng.Below(3)) {
                    case 0:
                        text[position] = static_cast<char>(rng.Next());
                        break;
                    case 1:
                        text.erase(position, 1);
                        break;
                    default:
                        text.insert(position, 1, static_cast<char>(rng.Next()));
                        break;
                }
            }
            std::string error;
            const std::vector<Candidate> parsed =
                go2cpp::p2p::ParseCandidates(text, &error);
            if (!parsed.empty()) {
                ++candidate_ok;
                // 不变量：任何被接受的文本都能再次序列化并被解析回来；修复后
                // 非法地址候选不会进入列表，序列化结果也不会出现 "<invalid>"。
                const std::string again = go2cpp::p2p::SerializeCandidates(parsed);
                P2P_CHECK_MSG(again.find("<invalid>") == std::string::npos,
                              "被接受的候选序列化后出现 \"<invalid>\"（非法端点未被拒绝）");
                const std::vector<Candidate> reparsed =
                    go2cpp::p2p::ParseCandidates(again, &error);
                if (reparsed.size() != parsed.size()) {
                    std::fprintf(stderr,
                                 "[A2][FUZZ] seed=0x%llX iter=%llu parsed=%zu reparsed=%zu "
                                 "err=%s text=%s again=%s\n",
                                 static_cast<unsigned long long>(kA2Seed),
                                 static_cast<unsigned long long>(iteration), parsed.size(),
                                 reparsed.size(), error.c_str(), HexPreview(text).c_str(),
                                 HexPreview(again).c_str());
                    P2P_CHECK_MSG(false, "被接受的候选文本重新序列化后数量不一致");
                }
            } else {
                ++candidate_rejected;
            }
        }
    }

    const double elapsed = ElapsedMs(start);
    std::printf("[A2] 随机压力结果：接受=%llu 拒绝=%llu 候选接受=%llu 候选拒绝=%llu 耗时=%.1fms\n",
                static_cast<unsigned long long>(accepted),
                static_cast<unsigned long long>(rejected),
                static_cast<unsigned long long>(candidate_ok),
                static_cast<unsigned long long>(candidate_rejected), elapsed);
    P2P_CHECK_MSG(elapsed < 60000.0, "随机压力超过 60s 上限");
    if (scale >= 1.0) {
        P2P_CHECK_MSG(iterations >= 100000, "随机压力次数不足 10 万（满额规模要求）");
    }
}

// ---------------------------------------------------------------------------
// 3a. 场景一：局域网直连（无 NAT，真实 UDP 回环 + 千包数据面）。
// ---------------------------------------------------------------------------

/// 注入式传输：可丢包、可阻断指定来源、可加抖动延迟（模拟 4G/弱网）。
class ShapeTransport final : public go2cpp::p2p::DatagramTransport {
public:
    explicit ShapeTransport(std::shared_ptr<go2cpp::p2p::DatagramTransport> inner)
        : m_inner(std::move(inner)) {}

    void set_loss_permille(int permille) { m_loss.store(std::max(0, permille)); }
    void set_delay_ms(int delay_ms) { m_delay_ms.store(std::max(0, delay_ms)); }
    void BlockAllInbound(bool block) { m_block_all.store(block); }

    void BlockSource(const Endpoint& source) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (std::find(m_blocked.begin(), m_blocked.end(), source) == m_blocked.end()) {
            m_blocked.push_back(source);
        }
    }

    void ClearBlockedSources() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked.clear();
    }

    std::uint64_t dropped_outbound() const { return m_dropped_out.load(); }
    std::uint64_t dropped_inbound() const { return m_dropped_in.load(); }

    bool SendTo(const Endpoint& destination, const void* data, std::size_t length) override {
        if (m_loss.load() > 0 && NextRandom() % 1000 < static_cast<std::uint64_t>(m_loss.load())) {
            ++m_dropped_out;
            return true;  // 网络丢包：对上层的 SendTo 仍然「成功」。
        }
        return m_inner->SendTo(destination, data, length);
    }

    int RecvFrom(Endpoint* source, void* buffer, std::size_t capacity,
                 std::chrono::milliseconds timeout) override {
        const Clock::time_point deadline = Clock::now() + timeout;
        for (;;) {
            if (m_block_all.load()) {
                // 模拟断连：把内核里已到达的包消费掉并丢弃，避免恢复后读旧包。
                Endpoint scratch_source;
                std::uint8_t scratch[2048];
                (void)m_inner->RecvFrom(&scratch_source, scratch, sizeof(scratch), 1ms);
                ++m_dropped_in;
                return 0;
            }
            const Clock::time_point now = Clock::now();
            if (now >= deadline) {
                return 0;
            }
            std::chrono::milliseconds remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            if (remaining.count() <= 0) {
                remaining = 1ms;
            }
            const int loss = m_loss.load();
            Endpoint received_source;
            const int got = m_inner->RecvFrom(&received_source, buffer, capacity, remaining);
            if (got <= 0) {
                return got;
            }
            if (loss > 0 &&
                NextRandom() % 1000 < static_cast<std::uint64_t>(loss)) {
                ++m_dropped_in;
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (std::find(m_blocked.begin(), m_blocked.end(), received_source) !=
                    m_blocked.end()) {
                    ++m_dropped_in;
                    continue;
                }
            }
            if (source != nullptr) {
                *source = received_source;
            }
            const int delay = m_delay_ms.load();
            if (delay > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(NextRandom() % static_cast<std::uint64_t>(delay + 1)));
            }
            return got;
        }
    }

    Endpoint LocalEndpoint() const override { return m_inner->LocalEndpoint(); }

    bool SetReceiveBufferSize(std::size_t bytes) override {
        return m_inner->SetReceiveBufferSize(bytes);
    }

private:
    std::uint64_t NextRandom() {
        std::lock_guard<std::mutex> lock(m_rng_mutex);
        m_rng_state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = m_rng_state;
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31U);
    }

    std::shared_ptr<go2cpp::p2p::DatagramTransport> m_inner;
    std::atomic<int> m_loss{0};
    std::atomic<int> m_delay_ms{0};
    std::atomic<bool> m_block_all{false};
    std::atomic<std::uint64_t> m_dropped_out{0};
    std::atomic<std::uint64_t> m_dropped_in{0};
    std::mutex m_mutex;
    std::mutex m_rng_mutex;
    std::uint64_t m_rng_state = kA2Seed ^ 0x71U;
    std::vector<Endpoint> m_blocked;
};

struct ChannelPair {
    std::unique_ptr<LoopbackSignaling> sig_a;
    std::unique_ptr<LoopbackSignaling> sig_b;
    std::unique_ptr<P2PChannel> a;
    std::unique_ptr<P2PChannel> b;
    std::size_t local_a = 0;
    std::size_t local_b = 0;

    void Close() {
        a.reset();
        b.reset();
    }
};

struct PairOptions {
    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport_a;
    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport_b;
    Endpoint bind_endpoint = Endpoint::Loopback(0);
    bool gather_host = true;
    bool gather_loopback = true;
    Endpoint stun;
    Endpoint turn;
    bool enable_relay = false;
    bool ice = false;
    std::chrono::milliseconds timeout{4000};
    std::chrono::milliseconds check_interval{50};
    std::chrono::milliseconds keepalive{15000};
    std::chrono::milliseconds peer_timeout{30000};
    std::chrono::milliseconds no_receive{500};
    std::chrono::milliseconds cooldown{600};
    std::chrono::milliseconds probe{100};
};

inline P2PConfig MakeConfig(LoopbackSignaling* signaling,
                            const std::shared_ptr<go2cpp::p2p::DatagramTransport>& transport,
                            const PairOptions& options) {
    P2PConfig config;
    config.bind_endpoint = options.bind_endpoint;
    config.signaling = signaling;
    config.transport = transport;
    config.gather_host_candidates = options.gather_host;
    config.gather_loopback_candidates = options.gather_loopback;
    config.enable_relay = options.enable_relay;
    config.turn_server = options.turn;
    if (options.stun.valid()) {
        config.stun_servers.push_back(options.stun);
    }
    config.connect_timeout = options.timeout;
    config.gather_timeout = 400ms;
    config.check_interval = options.check_interval;
    config.keepalive_interval = options.keepalive;
    config.peer_timeout = options.peer_timeout;
    config.auto_exchange_candidates = true;
    config.ice_switchover.enabled = options.ice;
    config.ice_switchover.no_receive_timeout = options.no_receive;
    config.ice_switchover.switch_cooldown = options.cooldown;
    config.ice_switchover.probe_interval = options.probe;
    return config;
}

inline bool ConnectPair(ChannelPair* pair, const PairOptions& options) {
    auto signaling = LoopbackSignaling::CreatePair();
    pair->sig_a = std::move(signaling.first);
    pair->sig_b = std::move(signaling.second);
    pair->a = std::make_unique<P2PChannel>(
        MakeConfig(pair->sig_a.get(), options.transport_a, options));
    pair->b = std::make_unique<P2PChannel>(
        MakeConfig(pair->sig_b.get(), options.transport_b, options));
    pair->local_a = pair->a->GatherCandidates().size();
    pair->local_b = pair->b->GatherCandidates().size();

    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread thread_a([&]() { ok_a.store(pair->a->Connect(options.timeout)); });
    std::thread thread_b([&]() { ok_b.store(pair->b->Connect(options.timeout)); });
    thread_a.join();
    thread_b.join();
    return ok_a.load() && ok_b.load();
}

inline bool SendRecv(P2PChannel* from, P2PChannel* to, const std::string& message,
                     std::chrono::milliseconds timeout) {
    if (!from->Send(message.data(), message.size())) {
        return false;
    }
    char buffer[1400] = {};
    const Clock::time_point deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        const std::size_t received = to->Recv(buffer, sizeof(buffer), 20ms);
        if (received == message.size() &&
            std::memcmp(buffer, message.data(), message.size()) == 0) {
            return true;
        }
    }
    return false;
}

struct BurstResult {
    std::size_t sent = 0;
    std::size_t received = 0;
    std::size_t corrupt = 0;
    double elapsed_ms = 0.0;
};

/// 发送 count 个带序号+模式校验的包，分批发送+回收，避免超内核 rmem 造成
/// 非网络原因的丢包（WSL 默认 net.core.rmem_max 只有 ~208KB）。
inline BurstResult SendBurst(P2PChannel* from, P2PChannel* to, std::size_t count,
                             std::size_t payload_size,
                             std::chrono::milliseconds collect_timeout) {
    BurstResult result;
    std::vector<std::uint8_t> seen(count, 0);
    std::vector<std::uint8_t> buffer(1400);
    std::size_t received = 0;
    const Clock::time_point start = Clock::now();

    auto collect = [&](std::size_t batch_start, std::size_t batch_count,
                       std::chrono::milliseconds budget) {
        const Clock::time_point deadline = Clock::now() + budget;
        while (Clock::now() < deadline) {
            bool all_arrived = true;
            for (std::size_t index = 0; index < batch_count; ++index) {
                if (seen[batch_start + index] == 0) {
                    all_arrived = false;
                    break;
                }
            }
            if (all_arrived) {
                return;
            }
            const std::size_t got = to->Recv(buffer.data(), buffer.size(), 20ms);
            if (got < 4) {
                if (got > 0) {
                    ++result.corrupt;
                }
                continue;
            }
            const std::size_t sequence =
                (static_cast<std::size_t>(buffer[0]) << 24U) |
                (static_cast<std::size_t>(buffer[1]) << 16U) |
                (static_cast<std::size_t>(buffer[2]) << 8U) |
                static_cast<std::size_t>(buffer[3]);
            if (sequence >= count) {
                ++result.corrupt;
                continue;
            }
            bool pattern_ok = true;
            for (std::size_t index = 4; index < got; ++index) {
                const std::uint8_t expected =
                    static_cast<std::uint8_t>((sequence * 31U + index) & 0xFFU);
                if (buffer[index] != expected) {
                    pattern_ok = false;
                    break;
                }
            }
            if (!pattern_ok) {
                ++result.corrupt;
                continue;
            }
            if (seen[sequence] == 0) {
                seen[sequence] = 1;
                ++received;
            }
        }
    };

    std::size_t sequence = 0;
    while (sequence < count) {
        const std::size_t batch = std::min<std::size_t>(64, count - sequence);
        for (std::size_t index = 0; index < batch; ++index) {
            const std::size_t current = sequence + index;
            std::vector<std::uint8_t> packet(payload_size);
            for (std::size_t offset = 0; offset < packet.size(); ++offset) {
                packet[offset] = static_cast<std::uint8_t>((current * 31U + offset) & 0xFFU);
            }
            packet[0] = static_cast<std::uint8_t>((current >> 24U) & 0xFFU);
            packet[1] = static_cast<std::uint8_t>((current >> 16U) & 0xFFU);
            packet[2] = static_cast<std::uint8_t>((current >> 8U) & 0xFFU);
            packet[3] = static_cast<std::uint8_t>(current & 0xFFU);
            if (from->Send(packet.data(), packet.size())) {
                ++result.sent;
            }
        }
        collect(sequence, batch, std::max<std::chrono::milliseconds>(collect_timeout / 8, 120ms));
        sequence += batch;
    }
    // 收尾：把可能乱序/滞后的剩余包收完。
    collect(0, count, collect_timeout);
    result.received = received;
    result.elapsed_ms = ElapsedMs(start);
    return result;
}

inline void ScenarioLanDirect() {
    std::printf("[A2][场景1] 局域网直连（无 NAT，真实 UDP 回环）\n");
    const Clock::time_point start = Clock::now();
    PairOptions options;
    options.gather_host = true;
    options.gather_loopback = true;
    options.enable_relay = false;
    options.ice = false;
    options.timeout = 4000ms;
    options.keepalive = 100ms;

    ChannelPair pair;
    const bool connected = ConnectPair(&pair, options);
    P2P_CHECK_MSG(connected, ("局域网直连失败: A=" + pair.a->LastError() +
                              " B=" + pair.b->LastError()).c_str());
    if (!connected) {
        pair.Close();
        return;
    }
    P2P_CHECK(pair.a->IsConnected() && pair.b->IsConnected());
    P2P_CHECK(!pair.a->IsRelayed() && !pair.b->IsRelayed());
    P2P_CHECK(pair.a->PeerEndpoint() == pair.b->LocalEndpoint());
    P2P_CHECK(pair.b->PeerEndpoint() == pair.a->LocalEndpoint());
    P2P_CHECK(pair.a->SessionId() != 0 && pair.a->SessionId() == pair.a->SessionId());

    const BurstResult forward = SendBurst(pair.a.get(), pair.b.get(), 1000, 600, 4000ms);
    P2P_CHECK_MSG(forward.corrupt == 0, "局域网直连出现载荷损坏");
    P2P_CHECK_MSG(forward.received * 100 >= forward.sent * 99,
                  "局域网直连到达率低于 99%");
    const BurstResult backward = SendBurst(pair.b.get(), pair.a.get(), 200, 1200, 2000ms);
    P2P_CHECK_MSG(backward.corrupt == 0, "局域网反向出现载荷损坏");
    P2P_CHECK_MSG(backward.received * 100 >= backward.sent * 99,
                  "局域网反向到达率低于 99%");

    // 中途关闭一端：另一端 Send 仍返回（UDP 语义），Recv 不会崩溃且超时返回 0。
    pair.b->Close();
    char buffer[64] = {};
    const std::size_t after_close = pair.a->Recv(buffer, sizeof(buffer), 150ms);
    P2P_CHECK_MSG(after_close == 0, "对端关闭后不应再收到数据");
    std::printf("[A2][场景1] 数据面 %zu/%zu 正向、%zu/%zu 反向，断连后 Recv=0，耗时=%.0fms\n",
                forward.received, forward.sent, backward.received, backward.sent,
                ElapsedMs(start));
    pair.Close();
}

// ---------------------------------------------------------------------------
// 3b. 场景二：对称 NAT 打洞失败 → 中继降级。
// ---------------------------------------------------------------------------

inline void ScenarioSymmetricNatRelay() {
    std::printf("[A2][场景2] 对称 NAT 打洞失败 → 中继降级\n");
    const Clock::time_point start = Clock::now();
    std::string error;
    MockNat nat_a(NatBehavior::kSymmetric);
    MockNat nat_b(NatBehavior::kSymmetric);
    P2P_CHECK_MSG(nat_a.Start(&error), ("NAT A 启动失败: " + error).c_str());
    P2P_CHECK_MSG(nat_b.Start(&error), ("NAT B 启动失败: " + error).c_str());
    auto transport_a = nat_a.CreateClientTransport(&error);
    auto transport_b = nat_b.CreateClientTransport(&error);
    P2P_CHECK_MSG(transport_a != nullptr && transport_b != nullptr,
                  ("NAT 客户端传输创建失败: " + error).c_str());
    if (transport_a == nullptr || transport_b == nullptr) {
        nat_a.Stop();
        nat_b.Stop();
        return;
    }

    StunServerConfig stun_config;
    stun_config.primary = Endpoint::Loopback(0);
    StunServer stun(stun_config);
    P2P_CHECK_MSG(stun.Start(&error), ("STUN 服务启动失败: " + error).c_str());
    RelayServerConfig relay_config;
    relay_config.bind_endpoint = Endpoint::Loopback(0);
    RelayServer relay(relay_config);
    P2P_CHECK_MSG(relay.Start(&error), ("TURN 服务启动失败: " + error).c_str());

    PairOptions options;
    options.transport_a = transport_a;
    options.transport_b = transport_b;
    options.gather_host = false;  // 没有 host 候选，只能 srflx 直连或中继
    options.stun = stun.primary_endpoint();
    options.turn = relay.listen_endpoint();
    options.enable_relay = true;
    options.timeout = 6000ms;
    options.check_interval = 50ms;
    options.keepalive = 100ms;

    ChannelPair pair;
    const bool connected = ConnectPair(&pair, options);
    P2P_CHECK_MSG(connected, ("对称 NAT 未降级到中继: A=" + pair.a->LastError() +
                              " B=" + pair.b->LastError()).c_str());
    if (!connected) {
        relay.Stop();
        stun.Stop();
        nat_a.Stop();
        nat_b.Stop();
        return;
    }
    P2P_CHECK_MSG(pair.a->IsRelayed() && pair.b->IsRelayed(),
                  "对称 NAT 下必须走中继（直连不应成功）");
    P2P_CHECK_MSG(SendRecv(pair.a.get(), pair.b.get(), "relay-a2b-1024", 3000ms),
                  "中继 A→B 数据面不通");
    P2P_CHECK_MSG(SendRecv(pair.b.get(), pair.a.get(), "relay-b2a-1024", 3000ms),
                  "中继 B→A 数据面不通");
    const BurstResult burst = SendBurst(pair.a.get(), pair.b.get(), 100, 900, 4000ms);
    P2P_CHECK_MSG(burst.corrupt == 0, "中继数据面出现载荷损坏");
    P2P_CHECK_MSG(burst.received * 100 >= burst.sent * 95, "中继到达率低于 95%");

    const auto relay_stats = relay.stats();
    P2P_CHECK_MSG(relay_stats.allocations_created >= 2, "中继 allocation 少于 2 个");
    P2P_CHECK_MSG(relay_stats.packets_client_to_peer > 0 &&
                      relay_stats.packets_peer_to_client > 0,
                  "中继双向转发统计为 0");
    std::printf("[A2][场景2] 中继=%d/%d allocations=%llu 转发=%llu/%llu 到达=%zu/%zu 耗时=%.0fms\n",
                pair.a->IsRelayed() ? 1 : 0, pair.b->IsRelayed() ? 1 : 0,
                static_cast<unsigned long long>(relay_stats.allocations_created),
                static_cast<unsigned long long>(relay_stats.packets_client_to_peer),
                static_cast<unsigned long long>(relay_stats.packets_peer_to_client),
                burst.received, burst.sent, ElapsedMs(start));
    pair.Close();
    relay.Stop();
    stun.Stop();
    nat_a.Stop();
    nat_b.Stop();
}

// ---------------------------------------------------------------------------
// 3c. 场景三：4G 式抖动/丢包 + 候选对切换。
// ---------------------------------------------------------------------------

/// 纯逻辑抖动模型：good/bad 马尔可夫链 + 丢包，10 万事件级，确定性可复现。
inline void JitterModelSwitchover(std::uint64_t events) {
    IceSwitchoverConfig config;
    config.no_receive_timeout = 400ms;
    config.switch_cooldown = 500ms;
    config.probe_interval = 100ms;
    IcePairController controller(config);
    const Endpoint primary = Endpoint::FromIPv4("10.0.0.1", 5000);
    const Endpoint backup = Endpoint::FromIPv4("10.0.0.2", 5000);
    P2P_CHECK(controller.AddPair(Endpoint::FromIPv4("192.168.0.2", 6000), primary, 900));
    P2P_CHECK(controller.AddPair(Endpoint::FromIPv4("192.168.0.3", 6000), backup, 500));
    const std::int64_t base_ns = 1'000'000;  // 1ms
    P2P_CHECK(controller.Select(primary, base_ns));

    Rng rng(kA2Seed ^ 0x4A17U);
    std::int64_t now_ns = base_ns;
    bool good = true;
    std::uint64_t switches = 0;
    std::uint64_t cooldown_blocks = 0;
    std::uint64_t no_candidate = 0;
    std::uint64_t receives = 0;
    for (std::uint64_t event = 0; event < events; ++event) {
        now_ns += 20 * 1'000'000;  // 20ms 步长
        // 4G 抖动：good → bad 概率 3%，bad → good 概率 20%。
        if (good && rng.Chance(30)) {
            good = false;
        } else if (!good && rng.Chance(200)) {
            good = true;
        }
        const Endpoint selected_remote = controller.Selected(now_ns).has_value()
                                             ? controller.Selected(now_ns)->remote
                                             : Endpoint();
        // 当前路径的探针结果：good 时 85% 成功，bad 时 10% 成功。
        if (rng.Chance(good ? 850 : 100)) {
            if (selected_remote.valid()) {
                controller.OnCheckSucceeded(selected_remote, now_ns, 12.0);
                controller.OnPacketReceived(selected_remote, now_ns);
                ++receives;
            }
        } else if (selected_remote.valid()) {
            controller.OnCheckFailed(selected_remote, now_ns);
        }
        // 备用路径在 good 时也保活（避免它被判死）。
        if (rng.Chance(500)) {
            const Endpoint other = selected_remote == primary ? backup : primary;
            controller.OnCheckSucceeded(other, now_ns, 25.0);
            controller.OnPacketReceived(other, now_ns);
        }
        const auto event_result = controller.Evaluate(now_ns);
        if (event_result.decision == IceSwitchDecision::kSwitch ||
            event_result.decision == IceSwitchDecision::kSwitchBack) {
            ++switches;
            // 不变量：报告切换后 Selected() 必须等于 event.to。
            const auto selected_now = controller.Selected(now_ns);
            P2P_CHECK_MSG(selected_now.has_value() &&
                              selected_now->remote == event_result.to,
                          "抖动模型：报告切换但选定对未更新");
        } else if (event_result.decision == IceSwitchDecision::kCooldownBlocked) {
            ++cooldown_blocks;
        } else if (event_result.decision == IceSwitchDecision::kNoCandidate) {
            ++no_candidate;
        }
        // 状态机不变量：generation 只增不减。
        if (event % 4096 == 0) {
            const std::uint64_t generation_before = controller.generation();
            (void)controller.Evaluate(now_ns);
            P2P_CHECK(controller.generation() >= generation_before);
        }
    }
    P2P_CHECK_MSG(receives > 0, "抖动模型从未收到包（模型前提错误）");
    // 满额 10 万事件（约 33 分钟模拟）内必须至少切换一次；缩规模时
    // （GO2CPP_TEST_SCALE<1）事件数不足以覆盖一次长 bad 段，只验证其余不变量。
    if (events >= 100000) {
        P2P_CHECK_MSG(switches > 0, "4G 抖动下从未触发候选切换");
    }
    P2P_CHECK_MSG(controller.generation() == switches,
                  "切换代数与切换事件数不一致");
    // 选定对必须始终是已注册对。
    const auto selected = controller.Selected(now_ns);
    P2P_CHECK_MSG(selected.has_value() &&
                      (selected->remote == primary || selected->remote == backup),
                  "抖动模型结束后选定对非法");
    std::printf("[A2][场景3a] 抖动模型：事件=%llu 切换=%llu 冷却阻塞=%llu 无可写=%llu 收包=%llu\n",
                static_cast<unsigned long long>(events),
                static_cast<unsigned long long>(switches),
                static_cast<unsigned long long>(cooldown_blocks),
                static_cast<unsigned long long>(no_candidate),
                static_cast<unsigned long long>(receives));
}

inline void ScenarioMobilityJitter(double scale) {
    std::printf("[A2][场景3] 4G 式抖动/丢包 + 候选切换\n");
    const Clock::time_point start = Clock::now();
    JitterModelSwitchover(ScaledCount(100000, scale));

    std::string error;
    UdpTransportConfig udp;
    udp.bind_endpoint = Endpoint::Wildcard(0);
    auto socket_a = std::make_shared<UdpTransport>(udp);
    auto socket_b = std::make_shared<UdpTransport>(udp);
    if (!socket_a->Start(&error) || !socket_b->Start(&error)) {
        p2p_test::Skip("抖动场景 UDP socket 创建失败: " + error);
        return;
    }
    auto shape_a = std::make_shared<ShapeTransport>(socket_a);
    auto shape_b = std::make_shared<ShapeTransport>(socket_b);
    PairOptions options;
    options.transport_a = shape_a;
    options.transport_b = shape_b;
    options.bind_endpoint = Endpoint::Wildcard(0);
    options.gather_host = true;
    options.gather_loopback = true;
    options.enable_relay = false;
    options.ice = true;
    options.timeout = 5000ms;
    options.keepalive = 100ms;
    options.check_interval = 50ms;
    options.no_receive = 500ms;
    options.cooldown = 500ms;
    options.probe = 100ms;

    ChannelPair pair;
    const bool connected = ConnectPair(&pair, options);
    P2P_CHECK_MSG(connected, ("抖动场景建链失败: A=" + pair.a->LastError() +
                              " B=" + pair.b->LastError()).c_str());
    if (!connected) {
        pair.Close();
        return;
    }
    // 建链后把网络切成 4G 弱网：双向 15% 丢包 + 0..2ms 抖动延迟。
    shape_a->set_loss_permille(150);
    shape_b->set_loss_permille(150);
    shape_a->set_delay_ms(2);
    shape_b->set_delay_ms(2);
    const std::uint64_t session_before = pair.a->SessionId();
    const std::vector<IcePairSnapshot> pairs = pair.a->CandidatePairs();
    P2P_CHECK_MSG(session_before != 0, "抖动场景会话 ID 为 0");

    const BurstResult burst = SendBurst(pair.a.get(), pair.b.get(), 300, 700, 6000ms);
    P2P_CHECK_MSG(burst.corrupt == 0, "抖动场景出现载荷损坏（不只是丢包）");
    P2P_CHECK_MSG(burst.received * 100 >= burst.sent * 70,
                  "15% 丢包下到达率低于 70%（丢包率异常）");
    const P2PStats stats_after_burst = pair.b->Stats();  // 缺口是本端「接收」统计
    P2P_CHECK_MSG(stats_after_burst.sequence_gaps > 0,
                  "弱网下序列号缺口统计应 >0（丢包未被记录）");
    std::printf("[A2][场景3] 弱网数据面 到达=%zu/%zu 缺口=%u 损坏=%zu\n", burst.received,
                burst.sent, stats_after_burst.sequence_gaps, burst.corrupt);

    // 候选切换：环境有 ≥2 条候选对时，阻断当前选定对的入向包。
    if (pairs.size() < 2) {
        p2p_test::Skip("本机只有 1 条候选对，跳过在线切换（逻辑层切换已由 3a 覆盖）");
        std::printf("[A2][场景3] 仅验证弱网数据面，耗时=%.0fms\n", ElapsedMs(start));
        pair.Close();
        return;
    }
    const Endpoint selected_before = pair.a->SelectedPairRemote();
    if (selected_before.valid()) {
        shape_a->BlockSource(selected_before);
    }
    char buffer[256] = {};
    const Clock::time_point switch_deadline = Clock::now() + 10000ms;
    while (Clock::now() < switch_deadline && pair.a->SwitchGeneration() == 0) {
        (void)pair.a->Recv(buffer, sizeof(buffer), 20ms);
        (void)pair.b->Recv(buffer, sizeof(buffer), 20ms);
    }
    P2P_CHECK_MSG(pair.a->SwitchGeneration() >= 1,
                  "4G 抖动场景：切断当前路径后未触发候选切换");
    P2P_CHECK_MSG(pair.a->SessionId() == session_before, "候选切换不应改变会话 ID");
    P2P_CHECK_MSG(pair.a->state() == P2PState::kConnected, "候选切换后状态应保持 kConnected");
    const Endpoint selected_after = pair.a->SelectedPairRemote();
    P2P_CHECK_MSG(selected_after.valid() && selected_after != selected_before,
                  "切换后选定对应指向新路径");

    // 切换后仍能双向通信（丢包仍在，允许重试）。
    // 恢复窗口 15s（60 x 250ms）：候选集中可能包含虚拟网卡（如 Tailscale
    // 100.x）地址，热切换选中该路径时同主机 UDP 有约 4.5s 的队列延迟；
    // 再加上 15% 丢包，5s 窗口会把「恢复」误判成「未恢复」。
    bool recovered = false;
    for (int attempt = 0; attempt < 60 && !recovered; ++attempt) {
        recovered = SendRecv(pair.a.get(), pair.b.get(), "after-switch-a2b-" +
                                                             std::to_string(attempt), 250ms);
    }
    P2P_CHECK_MSG(recovered, "候选切换后 A→B 数据面未恢复");
    // 旧路径的阻断在真实场景里是「网络切走」而不是永久黑洞：解除后验证反向。
    shape_a->ClearBlockedSources();
    // 反向同样按 15s 窗口取（见上面单向恢复的说明）。
    bool recovered_back = false;
    for (int attempt = 0; attempt < 60 && !recovered_back; ++attempt) {
        recovered_back = SendRecv(pair.b.get(), pair.a.get(), "after-switch-b2a-" +
                                                                  std::to_string(attempt), 250ms);
    }
    P2P_CHECK_MSG(recovered_back, "候选切换后 B→A 数据面未恢复");
    std::printf("[A2][场景3] 切换：候选对=%zu %s → %s 代数=%llu 会话不变=%d 耗时=%.0fms\n",
                pairs.size(), selected_before.ToString().c_str(),
                selected_after.ToString().c_str(),
                static_cast<unsigned long long>(pair.a->SwitchGeneration()),
                pair.a->SessionId() == session_before ? 1 : 0, ElapsedMs(start));
    pair.Close();
}

// ---------------------------------------------------------------------------
// 3d. 场景四：混合模拟（并发打洞 + 慢对端 + 中途断连 + 部分失败）。
// ---------------------------------------------------------------------------

inline void ScenarioMixedRealism() {
    std::printf("[A2][场景4] 混合：并发打洞 + 慢对端 + 中途断连 + 部分失败\n");
    const Clock::time_point start = Clock::now();

    // --- 4.1 并发打洞：两对通道 4 个 Connect 同时进行，数据不串台。---
    std::string error;
    UdpTransportConfig udp;
    udp.bind_endpoint = Endpoint::Loopback(0);
    auto inner1a = std::make_shared<UdpTransport>(udp);
    auto inner1b = std::make_shared<UdpTransport>(udp);
    auto inner2a = std::make_shared<UdpTransport>(udp);
    auto inner2b = std::make_shared<UdpTransport>(udp);
    P2P_CHECK(inner1a->Start(&error) && inner1b->Start(&error) &&
              inner2a->Start(&error) && inner2b->Start(&error));
    auto slow_b = std::make_shared<ShapeTransport>(inner1b);
    slow_b->set_delay_ms(5);  // 慢对端：入向处理延迟 0..5ms
    auto shape1a = std::make_shared<ShapeTransport>(inner1a);
    auto shape2a = std::make_shared<ShapeTransport>(inner2a);
    auto shape2b = std::make_shared<ShapeTransport>(inner2b);

    PairOptions first;
    first.transport_a = shape1a;
    first.transport_b = slow_b;
    first.gather_host = true;
    first.enable_relay = false;
    first.keepalive = 100ms;
    first.timeout = 5000ms;
    PairOptions second = first;
    second.transport_a = shape2a;
    second.transport_b = shape2b;

    ChannelPair pair1;
    ChannelPair pair2;
    std::atomic<bool> ok1{false};
    std::atomic<bool> ok2{false};
    std::thread worker1([&]() { ok1.store(ConnectPair(&pair1, first)); });
    std::thread worker2([&]() { ok2.store(ConnectPair(&pair2, second)); });
    worker1.join();
    worker2.join();
    P2P_CHECK_MSG(ok1.load(), ("并发打洞第 1 对失败: " + pair1.a->LastError()).c_str());
    P2P_CHECK_MSG(ok2.load(), ("并发打洞第 2 对失败: " + pair2.a->LastError()).c_str());
    if (ok1.load() && ok2.load()) {
        P2P_CHECK(pair1.a->SessionId() != pair2.a->SessionId());
        P2P_CHECK(SendRecv(pair1.a.get(), pair1.b.get(), "pair1-only", 1500ms));
        P2P_CHECK(SendRecv(pair2.a.get(), pair2.b.get(), "pair2-only", 1500ms));
        // 不串台：向 pair1 发 pair2 的内容后再向 pair2 发，互不影响。
        P2P_CHECK(SendRecv(pair1.b.get(), pair1.a.get(), "cross-check-1", 1500ms));
        P2P_CHECK(SendRecv(pair2.b.get(), pair2.a.get(), "cross-check-2", 1500ms));
    }

    // --- 4.2 中途断连 → 恢复：阻断 A 的入向 1.5s。---
    if (ok1.load()) {
        const std::uint64_t session_before = pair1.a->SessionId();
        char buffer[256] = {};
        shape1a->BlockAllInbound(true);
        const Clock::time_point blackout = Clock::now();
        std::size_t during = 0;
        while (Clock::now() - blackout < 1500ms) {
            (void)pair1.b->Send("blackout-probe", 14);
            during += pair1.a->Recv(buffer, sizeof(buffer), 30ms);
        }
        P2P_CHECK_MSG(during == 0, "断连期间不应收到任何数据");
        P2P_CHECK_MSG(pair1.a->SessionId() == session_before, "断连不应改变会话 ID");
        shape1a->BlockAllInbound(false);
        bool recovered = false;
        for (int attempt = 0; attempt < 30 && !recovered; ++attempt) {
            recovered = SendRecv(pair1.b.get(), pair1.a.get(),
                                 "after-blackout-" + std::to_string(attempt), 150ms);
        }
        P2P_CHECK_MSG(recovered, "断连恢复后数据面未恢复");
        std::printf("[A2][场景4] 断连恢复：黑障期间收到=%zu 会话不变=%d 恢复=%d\n", during,
                    pair1.a->SessionId() == session_before ? 1 : 0, recovered ? 1 : 0);
    }

    // --- 4.3 部分失败：无效/黑洞候选不致命，纯黑洞必须超时失败。---
    {
        // 4.3a 在真实连接里注入无效候选与重复候选：连接仍然成功。
        auto signal_pair = LoopbackSignaling::CreatePair();
        auto good_socket = std::make_shared<UdpTransport>(udp);
        auto peer_socket = std::make_shared<UdpTransport>(udp);
        P2P_CHECK(good_socket->Start(&error) && peer_socket->Start(&error));
        auto good_shape = std::make_shared<ShapeTransport>(good_socket);
        auto peer_shape = std::make_shared<ShapeTransport>(peer_socket);
        P2PConfig good_config = MakeConfig(signal_pair.first.get(), good_shape, first);
        P2PConfig peer_config = MakeConfig(signal_pair.second.get(), peer_shape, first);
        P2PChannel good(std::move(good_config));
        P2PChannel peer(std::move(peer_config));
        good.GatherCandidates();
        peer.GatherCandidates();
        Candidate duplicate;
        duplicate.type = CandidateType::kHost;
        duplicate.endpoint = Endpoint::Loopback(0);  // 端口 0：无效目标
        duplicate.base = duplicate.endpoint;
        go2cpp::p2p::FinalizeCandidate(&duplicate);
        Candidate blackhole;
        blackhole.type = CandidateType::kSrflx;
        blackhole.endpoint = Endpoint::FromIPv4("10.255.255.1", 9);
        blackhole.base = blackhole.endpoint;
        go2cpp::p2p::FinalizeCandidate(&blackhole);
        good.AddRemoteCandidate(duplicate);
        good.AddRemoteCandidate(duplicate);  // 重复添加必须幂等
        good.AddRemoteCandidate(blackhole);
        std::atomic<bool> ok_good{false};
        std::atomic<bool> ok_peer{false};
        std::thread thread_good([&]() { ok_good.store(good.Connect(5000ms)); });
        std::thread thread_peer([&]() { ok_peer.store(peer.Connect(5000ms)); });
        thread_good.join();
        thread_peer.join();
        P2P_CHECK_MSG(ok_good.load() && ok_peer.load(),
                      ("无效/黑洞候选不应阻断真实连接: " + good.LastError()).c_str());
        if (ok_good.load() && ok_peer.load()) {
            P2P_CHECK_MSG(SendRecv(&good, &peer, "despite-bad-candidates", 2000ms),
                          "存在无效候选时数据面不通");
            Candidate before = duplicate;
            const std::size_t remote_count = good.RemoteCandidates().size();
            good.AddRemoteCandidate(before);
            P2P_CHECK_MSG(good.RemoteCandidates().size() == remote_count,
                          "重复候选未被去重");
        }
        good.Close();
        peer.Close();
    }
    {
        // 4.3b 纯黑洞对端：Connect 必须在超时附近返回 false，并给出错误。
        auto signal_pair = LoopbackSignaling::CreatePair();
        auto socket = std::make_shared<UdpTransport>(udp);
        P2P_CHECK(socket->Start(&error));
        auto shape = std::make_shared<ShapeTransport>(socket);
        P2PConfig config = MakeConfig(signal_pair.first.get(), shape, first);
        config.gather_host_candidates = true;
        P2PChannel lonely(std::move(config));
        lonely.GatherCandidates();
        Candidate blackhole;
        blackhole.type = CandidateType::kSrflx;
        blackhole.endpoint = Endpoint::FromIPv4("10.255.255.1", 9);
        blackhole.base = blackhole.endpoint;
        go2cpp::p2p::FinalizeCandidate(&blackhole);
        lonely.AddRemoteCandidate(blackhole);
        const Clock::time_point started = Clock::now();
        const bool connected = lonely.Connect(1200ms);
        const double elapsed = ElapsedMs(started);
        P2P_CHECK_MSG(!connected, "黑洞候选不应连接成功");
        P2P_CHECK_MSG(elapsed < 3000.0, "黑洞连接超时未在 2.5 倍预算内返回");
        P2P_CHECK_MSG(!lonely.LastError().empty(), "黑洞连接失败后 LastError 为空");
        P2P_CHECK_MSG(lonely.state() == P2PState::kFailed, "黑洞连接后状态应为 kFailed");
        std::printf("[A2][场景4] 黑洞失败：耗时=%.0fms 状态=%s 错误=%s\n", elapsed,
                    go2cpp::p2p::P2PStateName(lonely.state()), lonely.LastError().c_str());
        lonely.Close();
    }

    std::printf("[A2][场景4] 完成，耗时=%.0fms\n", ElapsedMs(start));
    if (ok1.load()) {
        pair1.Close();
    }
    if (ok2.load()) {
        pair2.Close();
    }
}

// ---------------------------------------------------------------------------
// 入口：按 GO2CPP_TEST_SCALE 运行全部 A2 用例。
// ---------------------------------------------------------------------------

inline void RunAll() {
    const double scale = ReadScale();
    const std::uint64_t stun_iterations = ScaledCount(200000, scale);
    const std::uint64_t candidate_iterations = ScaledCount(200000, scale);
    const std::uint64_t random_iterations = ScaledCount(100000, scale);
    std::printf("\n=== A2 P2P 测试增强（scale=%.2f：STUN=%llu candidate=%llu random=%llu）===\n",
                scale, static_cast<unsigned long long>(stun_iterations),
                static_cast<unsigned long long>(candidate_iterations),
                static_cast<unsigned long long>(random_iterations));
    const Clock::time_point start = Clock::now();

    StressStunCodec(stun_iterations, scale);
    StressCandidateCodec(candidate_iterations, scale);
    StressRandomInputs(random_iterations, scale);
    ScenarioLanDirect();
    ScenarioSymmetricNatRelay();
    ScenarioMobilityJitter(scale);
    ScenarioMixedRealism();

    const double elapsed = ElapsedMs(start);
    std::printf("[A2] 全部完成：总耗时=%.0fms（硬上限 60000ms/用例）\n", elapsed);
    P2P_CHECK_MSG(elapsed < 180000.0, "A2 总耗时超过 180s（ctest 超时前必须完成）");
}

}  // namespace p2p_a2
