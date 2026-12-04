#pragma once

/**
 * @file cards.hpp
 * @brief 六张实验卡的统一入口。
 *
 * @details 每个 `RunXxxCard` 都在 worker 线程同步执行，通过 `CardSink` 写
 *          日志/指标/表格；返回时要么调用过 `Done()`，要么抛出异常由
 *          DemoState 兜底成 `Fail()`。卡片内部创建的全部 socket / 服务器
 *          都必须在本函数返回前销毁（RAII），避免「一键全跑」时端口泄漏。
 *
 * @author go2cpp demo suite
 * @date 2026-12-04
 * @copyright MIT License
 */

#include "demo_types.hpp"

namespace demo04 {

/// STUN Binding：本地无 NAT 映射 + 模拟 NAT 后的公网映射。
void RunStunCard(CardSink& sink);

/// ICE 候选：host / srflx / relay 三类候选、优先级与信令文本。
void RunCandidateCard(CardSink& sink);

/// P2P 打洞：双 socket 通过 LoopbackSignaling 交换候选，互发 ICE 检查。
void RunPunchCard(CardSink& sink);

/// TURN 中继：Allocate → Send → Data 的完整兜底链路。
void RunTurnCard(CardSink& sink);

/// NAT 探测：四类 NAT 行为分类 + 真实打洞成功率对照。
void RunNatCard(CardSink& sink);

/// 本机网络信息：接口地址 / 路由地址 / 连接目标环境。
void RunNetinfoCard(CardSink& sink);

}  // namespace demo04
