/**
 * @file scenario_srtp.cpp
 * @brief 场景 2：SRTP 加解密往返、认证失败、重放拒绝、SRTCP。
 *
 * 全部密码学操作来自 `src/media/srtp.cpp` / `src/media/srtcp.cpp`：
 * - `SrtpSession::SetMasterKey`（RFC 3711 §4.3 初始 KDF）
 * - `SrtpSession::Protect` / `Unprotect`（AES-CM + HMAC-SHA1-80）
 * - `SrtpReceiver`（ROC 推断 + 64 位重放窗口）
 * - `SrtcpSession::Protect` / `Unprotect`（SRTCP 控制包）
 *
 * 演示重点是**失败路径**：翻转 tag、翻转密文、截断 tag 都必须被拒绝；同一个
 * 包第二次到达必须被重放窗口拒绝；乱序但在窗口内的包必须被接受。
 */
#include "scenarios.hpp"

#include "json_util.hpp"
#include "scenario_common.hpp"

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/srtcp.hpp"
#include "go2cpp/media/srtp.hpp"

namespace demo03 {

void RunSrtpScenario(RunContext& ctx) {
    using go2cpp::media::RtcpPacket;
    using go2cpp::media::RtcpSdes;
    using go2cpp::media::RtcpSdesChunk;
    using go2cpp::media::RtcpSdesItem;
    using go2cpp::media::RtcpSenderReport;
    using go2cpp::media::SrtcpSession;
    using go2cpp::media::SrtpReceiver;
    using go2cpp::media::SrtpSession;

    const int packets = static_cast<int>(ctx.Param("packets", 300));
    const DemoKeyMaterial keys = DemoKeys();

    SrtpSession sender;
    SrtpSession receiver;
    if (!sender.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(), keys.salt.size()) ||
        !receiver.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                               keys.salt.size())) {
        ctx.slot->Fail("SrtpSession::SetMasterKey 失败");
        return;
    }

    ctx.Phase("SRTP 往返");
    std::uint64_t roundtrip_ok = 0;
    std::uint64_t roundtrip_fail = 0;
    std::uint64_t tag_rejected = 0;
    std::uint64_t tag_expected = 0;
    std::uint64_t payload_rejected = 0;
    std::uint64_t payload_expected = 0;
    std::uint64_t truncated_rejected = 0;
    std::uint64_t truncated_expected = 0;
    std::uint64_t plain_bytes = 0;
    std::uint64_t protected_bytes = 0;
    std::uint64_t encrypt_ns = 0;
    std::uint64_t decrypt_ns = 0;

    for (int i = 0; i < packets && !ctx.Cancelled(); ++i) {
        const std::uint16_t seq = static_cast<std::uint16_t>(i);
        const std::size_t payload_bytes =
            280U + static_cast<std::size_t>((i * 53) % 900);
        std::vector<std::uint8_t> payload;
        FillPayload(&payload, 0x5100U + static_cast<std::uint64_t>(i), payload_bytes);
        const std::vector<std::uint8_t> plain =
            BuildRtpPacket(seq, static_cast<std::uint32_t>(i) * 3000U, kDemoSsrc, kDemoVideoPt,
                           (i % 3 == 2), payload);
        plain_bytes += plain.size();

        const std::uint64_t t0 = MonotonicNs();
        const std::vector<std::uint8_t> protected_packet = sender.Protect(plain, 0, seq);
        const std::uint64_t t1 = MonotonicNs();
        const std::optional<std::vector<std::uint8_t>> restored = receiver.Unprotect(protected_packet, 0);
        const std::uint64_t t2 = MonotonicNs();
        encrypt_ns += t1 - t0;
        decrypt_ns += t2 - t1;

        if (protected_packet.size() == plain.size() + sender.tag_bytes() && restored.has_value() &&
            *restored == plain) {
            ++roundtrip_ok;
            protected_bytes += protected_packet.size();
        } else {
            ++roundtrip_fail;
        }

        // 认证失败 #1：翻转 tag 的最后一个 bit。必须返回 nullopt，且不能返回明文。
        if (i % 10 == 0) {
            ++tag_expected;
            std::vector<std::uint8_t> tampered = protected_packet;
            if (!tampered.empty()) {
                tampered.back() ^= 0x01U;
            }
            if (!receiver.Unprotect(tampered, 0).has_value()) {
                ++tag_rejected;
            }
        }

        // 认证失败 #2：翻转密文区第一个字节（RTP 头之后）。HMAC 覆盖密文，必须拒绝。
        if (i % 15 == 0 && protected_packet.size() > 13) {
            ++payload_expected;
            std::vector<std::uint8_t> tampered = protected_packet;
            tampered[12] ^= 0x40U;
            if (!receiver.Unprotect(tampered, 0).has_value()) {
                ++payload_rejected;
            }
        }

        // 认证失败 #3：截断一个 tag 字节。长度检查必须拒绝。
        if (i % 20 == 0 && protected_packet.size() > sender.tag_bytes()) {
            ++truncated_expected;
            std::vector<std::uint8_t> truncated = protected_packet;
            truncated.pop_back();
            if (!receiver.Unprotect(truncated, 0).has_value()) {
                ++truncated_rejected;
            }
        }

        if (i % 25 == 0) {
            ctx.Point("每包加密耗时", "us", "#22d3ee", i,
                      static_cast<double>(encrypt_ns) / 1000.0 / std::max(1, i + 1));
            ctx.Point("累计认证失败检出", "次", "#f472b6", i,
                      static_cast<double>(tag_rejected + payload_rejected + truncated_rejected));
            ctx.Metric("roundtrip", "往返成功", std::to_string(roundtrip_ok) + "/" +
                                                      std::to_string(i + 1),
                       "包");
            ctx.Metric("tag_rejected", "篡改拒绝", std::to_string(tag_rejected + payload_rejected),
                       "次", "tag / 密文翻转");
            ctx.Metric("avg_encrypt", "平均加密",
                       FormatDouble(static_cast<double>(encrypt_ns) / 1000.0 /
                                        std::max(1, i + 1),
                                    3),
                       "us/包");
        }
    }

    // ------------------------------------------------------------------
    // 重放窗口：同一个包第二次必须被拒绝（SrtpReceiver，而不是裸 SrtpSession）。
    // ------------------------------------------------------------------
    ctx.Phase("重放与乱序窗口");
    std::uint64_t replay_rejected = 0;
    std::uint64_t replay_expected = 0;
    {
        SrtpSession replay_session;
        replay_session.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                                    keys.salt.size());
        SrtpReceiver replay_receiver(std::move(replay_session));
        for (int i = 0; i < 20; ++i) {
            std::vector<std::uint8_t> payload;
            FillPayload(&payload, 0x7700U + static_cast<std::uint64_t>(i), 256);
            const std::vector<std::uint8_t> plain =
                BuildRtpPacket(static_cast<std::uint16_t>(i), static_cast<std::uint32_t>(i) * 3000U,
                               kDemoSsrc, kDemoVideoPt, false, payload);
            const std::vector<std::uint8_t> protected_packet =
                sender.Protect(plain, 0, static_cast<std::uint16_t>(i));
            const auto first = replay_receiver.Unprotect(protected_packet);
            const auto second = replay_receiver.Unprotect(protected_packet);
            ++replay_expected;
            if (first.has_value() && !second.has_value()) {
                ++replay_rejected;
            }
        }
    }

    // ------------------------------------------------------------------
    // 乱序（仍在重放窗口内）：0,2,1,4,3,6,5,8,7,9 必须全部接受。
    // ------------------------------------------------------------------
    std::uint64_t reorder_accepted = 0;
    std::uint64_t reorder_expected = 0;
    {
        SrtpSession reorder_session;
        reorder_session.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                                     keys.salt.size());
        SrtpReceiver reorder_receiver(std::move(reorder_session));
        std::vector<std::vector<std::uint8_t>> protected_packets;
        protected_packets.reserve(10);
        for (int i = 0; i < 10; ++i) {
            std::vector<std::uint8_t> payload;
            FillPayload(&payload, 0x8800U + static_cast<std::uint64_t>(i), 200);
            const std::vector<std::uint8_t> plain =
                BuildRtpPacket(static_cast<std::uint16_t>(i), static_cast<std::uint32_t>(i) * 3000U,
                               kDemoSsrc, kDemoVideoPt, false, payload);
            protected_packets.push_back(
                sender.Protect(plain, 0, static_cast<std::uint16_t>(i)));
        }
        const int order[10] = {0, 2, 1, 4, 3, 6, 5, 8, 7, 9};
        for (const int index : order) {
            ++reorder_expected;
            if (reorder_receiver.Unprotect(protected_packets[static_cast<std::size_t>(index)])
                    .has_value()) {
                ++reorder_accepted;
            }
        }
    }

    // ------------------------------------------------------------------
    // SRTCP：把真实的 RTCP 复合包（SR + SDES）加密再解开。
    // ------------------------------------------------------------------
    ctx.Phase("SRTCP 控制包");
    std::uint64_t srtcp_ok = 0;
    {
        RtcpSenderReport sr;
        sr.sender_ssrc = kDemoSsrc;
        sr.ntp_seconds = 3900001234U;
        sr.ntp_fractions = 0x12345678U;
        sr.rtp_timestamp = 90000U;
        sr.packet_count = 300;
        sr.octet_count = 180000;
        RtcpSdes sdes;
        RtcpSdesChunk chunk;
        chunk.ssrc = kDemoSsrc;
        RtcpSdesItem cname;
        cname.item_type = go2cpp::media::kRtcpSdesCnameItemType;
        cname.value = "demo03-srtp";
        chunk.items.push_back(cname);
        sdes.chunks.push_back(chunk);
        const std::vector<std::uint8_t> rtcp = go2cpp::media::EncodeCompound(
            {RtcpPacket{sr}, RtcpPacket{sdes}});

        SrtcpSession srtcp_sender;
        SrtcpSession srtcp_receiver;
        if (srtcp_sender.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                                      keys.salt.size()) &&
            srtcp_receiver.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                                        keys.salt.size())) {
            const std::vector<std::uint8_t> protected_rtcp = srtcp_sender.Protect(rtcp, 1, true);
            std::vector<std::uint8_t> restored;
            std::uint32_t index = 0;
            bool encrypted = false;
            if (!protected_rtcp.empty() &&
                srtcp_receiver.Unprotect(protected_rtcp, &restored, &index, &encrypted) &&
                restored == rtcp && index == 1 && encrypted) {
                ++srtcp_ok;
                ctx.Log("ok", "SRTCP 往返通过：明文 " + std::to_string(rtcp.size()) +
                                  "B → 密文 " + std::to_string(protected_rtcp.size()) +
                                  "B，index=" + std::to_string(index));
            } else {
                ctx.Log("error", "SRTCP 往返失败");
            }
            // SRTCP 篡改也必须被拒绝。
            if (!protected_rtcp.empty()) {
                std::vector<std::uint8_t> tampered = protected_rtcp;
                tampered.back() ^= 0x80U;
                std::vector<std::uint8_t> ignored;
                if (!srtcp_receiver.Unprotect(tampered, &ignored)) {
                    ctx.Log("ok", "SRTCP 篡改被认证拒绝");
                } else {
                    ctx.Log("error", "SRTCP 篡改未被拒绝");
                }
            }
        }
    }

    const double total_crypto_us =
        static_cast<double>(encrypt_ns + decrypt_ns) / 1000.0;
    const double throughput_mb_s =
        total_crypto_us > 0.0
            ? (static_cast<double>(plain_bytes) / (1024.0 * 1024.0)) / (total_crypto_us / 1e6)
            : 0.0;

    ctx.Metric("roundtrip", "往返成功", std::to_string(roundtrip_ok) + "/" +
                                              std::to_string(packets),
               "包", "Protect → Unprotect 逐字节一致");
    ctx.Metric("avg_encrypt", "平均加密",
               FormatDouble(static_cast<double>(encrypt_ns) / 1000.0 / packets, 3), "us/包");
    ctx.Metric("plain_bytes", "明文字节", std::to_string(plain_bytes), "B");
    ctx.Metric("protected_bytes", "密文字节", std::to_string(protected_bytes), "B",
               "每包 +10B tag");
    ctx.Metric("tag_rejected", "篡改拒绝", std::to_string(tag_rejected + payload_rejected), "次",
               "HMAC 优先于解密");
    ctx.Metric("truncated", "截断拒绝", std::to_string(truncated_rejected), "次");
    ctx.Metric("replay", "重放拒绝", std::to_string(replay_rejected) + "/" +
                                          std::to_string(replay_expected),
               "包", "SrtpReceiver 64 位窗口");
    ctx.Metric("reorder", "乱序接受", std::to_string(reorder_accepted) + "/" +
                                          std::to_string(reorder_expected),
               "包", "窗口内乱序不算重放");
    ctx.Metric("avg_decrypt", "平均解密",
               FormatDouble(static_cast<double>(decrypt_ns) / 1000.0 / packets, 3), "us/包");
    ctx.Metric("throughput", "加解密吞吐", FormatDouble(throughput_mb_s, 1), "MiB/s",
               "单线程，含 HMAC-SHA1");
    ctx.Metric("srtcp", "SRTCP 往返", std::to_string(srtcp_ok), "次");

    ctx.Point("每包解密耗时", "us", "#a78bfa", packets - 1,
              static_cast<double>(decrypt_ns) / 1000.0 / packets);

    ctx.Log("info", "SRTP: " + std::to_string(roundtrip_ok) + "/" + std::to_string(packets) +
                        " 往返成功，tag " + std::to_string(tag_rejected) + "/" +
                        std::to_string(tag_expected) + "、密文 " +
                        std::to_string(payload_rejected) + "/" + std::to_string(payload_expected) +
                        "、截断 " + std::to_string(truncated_rejected) + "/" +
                        std::to_string(truncated_expected) + " 全部被拒绝");
    ctx.Log("info", "重放拒绝 " + std::to_string(replay_rejected) + "/" +
                        std::to_string(replay_expected) + "，窗口内乱序接受 " +
                        std::to_string(reorder_accepted) + "/" + std::to_string(reorder_expected));

    if (roundtrip_fail != 0 || roundtrip_ok != static_cast<std::uint64_t>(packets)) {
        ctx.slot->Fail("SRTP 往返失败 " + std::to_string(roundtrip_fail) + " 包");
        return;
    }
    if (tag_rejected != tag_expected || payload_rejected != payload_expected ||
        truncated_rejected != truncated_expected) {
        ctx.slot->Fail("认证失败路径未全部拒绝（tag=" + std::to_string(tag_rejected) + "/" +
                       std::to_string(tag_expected) + ", payload=" +
                       std::to_string(payload_rejected) + "/" +
                       std::to_string(payload_expected) + ", trunc=" +
                       std::to_string(truncated_rejected) + "/" +
                       std::to_string(truncated_expected) + "）");
        return;
    }
    if (replay_rejected != replay_expected) {
        ctx.slot->Fail("重放未被全部拒绝");
        return;
    }
    if (srtcp_ok != 1) {
        ctx.slot->Fail("SRTCP 往返失败");
        return;
    }
    ctx.slot->Finish("SRTP " + std::to_string(packets) + " 包往返全部一致；" +
                     std::to_string(tag_expected) + " 次 tag 篡改、" +
                     std::to_string(payload_expected) + " 次密文篡改、" +
                     std::to_string(truncated_expected) + " 次截断全部被拒绝；重放 " +
                     std::to_string(replay_expected) + " 次全部拒绝，SRTCP 往返通过");
}

}  // namespace demo03
