/**
 * @file nat_card.cpp
 * @brief 卡片 5：四类 NAT 行为分类 + 真实打洞成功率对照。
 *
 * @details 本卡不是「查表」，而是把 NAT 行为做成真实 socket 路径：
 *
 *          1. `NatSimulator` 在 loopback 上给客户端分配外部 socket，按
 *             FullCone/Restricted/PortRestricted/Symmetric 做映射与过滤；
 *          2. 客户端跑基座 `NatTypeDetector`，向同一个真实 `StunServer`
 *             （primary=127.0.0.1，alternate=127.0.0.2）发 Test I–IV；
 *          3. 再把「两个该类型 NAT 后面的客户端」放在一起，让它们先经
 *             STUN 学映射，再互发 UDP 探测，统计真实成功率。
 *
 *          预期结果（也是本卡的自检条件）：
 *          - 四种行为都被 `NatTypeDetector` 正确分类；
 *          - 三种锥形 NAT 直连成功率 > 0；
 *          - Symmetric 直连成功率为 0（必须 TURN 兜底）。
 *
 * @copyright MIT License
 */

#include "cards.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <string>

#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "nat_sim.hpp"

namespace demo04 {
namespace {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::NatType;
using go2cpp::p2p::NatTypeName;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using namespace std::chrono_literals;

const NatBehavior kBehaviors[] = {NatBehavior::kFullCone, NatBehavior::kRestricted,
                                  NatBehavior::kPortRestricted, NatBehavior::kSymmetric};

}  // namespace

void RunNatCard(CardSink& sink) {
    sink.Metric("RFC", "3489 §10.1 / 4787");
    sink.Metric("探测方式", "真实 UDP + 四类 NAT 模拟");
    sink.SetColumns({"NAT 行为", "映射地址", "备用映射", "Change IP", "Change Port", "检测结果",
                     "期望", "判定", "耗时"});

    StunServerConfig config;
    config.primary = Endpoint::Loopback(0);
    config.alternate = Endpoint::Parse("127.0.0.2:0").value_or(Endpoint());
    config.software = "go2cpp-demo04-nat/1.0";
    config.support_change_request = true;
    StunServer server(config);
    std::string error;
    if (!server.Start(&error)) {
        sink.Log("带 alternate 的 STUN 服务器启动失败: " + error);
        config.alternate = Endpoint();
        error.clear();
        if (!server.Start(&error)) {
            sink.Fail("STUN 服务器启动失败: " + error);
            return;
        }
        sink.Fail("STUN 服务器缺少 alternate（127.0.0.2 不可绑），无法完成 NAT 分类");
        server.Stop();
        return;
    }
    const Endpoint primary = server.primary_endpoint();
    const Endpoint alternate = server.alternate_endpoint();
    sink.Log("STUN 服务器：primary=" + primary.ToString() + " alternate=" + alternate.ToString());
    sink.Metric("STUN primary", primary.ToString());

    // ---- 1. 四类 NAT 分类 -------------------------------------------------
    int matched = 0;
    int classified = 0;
    NatProbeOutcome probes[4];
    for (int i = 0; i < 4; ++i) {
        const NatBehavior behavior = kBehaviors[i];
        NatProbeOutcome outcome = ProbeNatBehavior(behavior, server, 400ms);
        probes[i] = outcome;
        if (!outcome.ok) {
            sink.Log(std::string(NatBehaviorLabel(behavior)) + " 分类失败: " + outcome.error);
        } else {
            ++classified;
            if (outcome.matches) {
                ++matched;
            }
        }
        const std::string mapped = outcome.mapped.valid() ? outcome.mapped.ToString() : "—";
        const std::string alternate_mapped =
            outcome.alternate_mapped.valid() ? outcome.alternate_mapped.ToString() : "—";
        sink.AddRow({NatBehaviorLabel(behavior), mapped, alternate_mapped,
                     outcome.change_ip_ok ? "有响应" : "无响应",
                     outcome.change_port_ok ? "有响应" : "无响应",
                     outcome.ok ? NatTypeName(outcome.detected) : "失败",
                     NatTypeName(outcome.expected),
                     outcome.matches ? "一致" : "不一致",
                     std::to_string(outcome.elapsed_ms) + " ms"});
        sink.Log(std::string(NatBehaviorName(behavior)) + " → " +
                 (outcome.ok ? NatTypeName(outcome.detected) : "失败") +
                 (outcome.matches ? "（与期望一致）" : "（与期望不一致）") + "；" +
                 outcome.detail);
    }
    sink.Metric("分类一致", std::to_string(matched) + " / 4");
    sink.Metric("NAT 检测耗时", std::to_string(probes[0].elapsed_ms + probes[1].elapsed_ms +
                                               probes[2].elapsed_ms + probes[3].elapsed_ms) +
                                     " ms");

    // ---- 2. 真实打洞成功率 ------------------------------------------------
    sink.Log("开始逐类 NAT 打洞实验（每类 3 次尝试，每次 5 轮双向探测）");
    int cone_success = 0;
    int symmetric_success = 0;
    NatPunchOutcome punches[4];
    for (int i = 0; i < 4; ++i) {
        const NatBehavior behavior = kBehaviors[i];
        NatPunchOutcome outcome =
            MeasureNatPunch(behavior, primary, 3, 5, std::chrono::milliseconds(25));
        punches[i] = outcome;
        for (const std::string& line : outcome.per_attempt) {
            sink.Log(std::string(NatBehaviorName(behavior)) + " " + line);
        }
        const std::string rate = Fmt(outcome.success_rate * 100.0, 0) + "%";
        sink.Log(std::string(NatBehaviorName(behavior)) + " 直连成功率 " + rate + "；" +
                 outcome.detail);
    }

    sink.SetColumns({"NAT 行为", "尝试次数", "直连成功", "成功率", "结论 / 兜底建议"});
    for (int i = 0; i < 4; ++i) {
        const NatPunchOutcome& outcome = punches[i];
        const std::string rate = Fmt(outcome.success_rate * 100.0, 0) + "%";
        std::string advice;
        if (outcome.behavior == NatBehavior::kSymmetric) {
            advice = "直连不可用 → TURN 中继兜底（见 TURN 卡）";
        } else if (outcome.succeeded == outcome.attempts) {
            advice = "可直连；先尝试 host/srflx 候选";
        } else if (outcome.succeeded == 0) {
            advice = "本机实验异常；检查 loopback/超时";
        } else {
            advice = "部分成功；建议保留 relay 候选作为降级";
        }
        sink.AddRow({NatBehaviorLabel(outcome.behavior), std::to_string(outcome.attempts),
                     std::to_string(outcome.succeeded), rate, advice});
    }
    cone_success = punches[0].succeeded + punches[1].succeeded + punches[2].succeeded;
    symmetric_success = punches[3].succeeded;
    sink.Metric("锥形直连成功", std::to_string(cone_success) + " / 9");
    sink.Metric("对称型直连成功", std::to_string(symmetric_success) + " / 3");
    sink.Metric("TURN 兜底建议", symmetric_success == 0 ? "Symmetric 必须走中继" : "需复测");

    server.Stop();

    // ---- 3. 自检 ----------------------------------------------------------
    if (classified != 4 || matched != 4) {
        sink.Fail("NAT 分类未全部通过：classified=" + std::to_string(classified) +
                  " matched=" + std::to_string(matched));
        return;
    }
    if (cone_success == 0) {
        sink.Fail("三种锥形 NAT 的直连全部失败，打洞实验异常");
        return;
    }
    if (symmetric_success != 0) {
        sink.Fail("Symmetric NAT 出现了直连成功，说明映射隔离未生效");
        return;
    }
    sink.Done("四类 NAT 分类全部一致；锥形直连 " + std::to_string(cone_success) +
              "/9 成功，Symmetric 直连 0/3（必须 TURN 兜底）");
}

}  // namespace demo04
