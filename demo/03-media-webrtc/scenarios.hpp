/**
 * @file scenarios.hpp
 * @brief 6 个演示场景的入口声明（实现分文件，见 scenario_*.cpp）。
 *
 * 每个函数在 DemoEngine 的工作线程里同步执行，通过 RunContext 写指标/曲线/
 * 日志；遇到 cancel 应在下一个检查点尽早返回。函数内不读 HTTP 请求、不睡长
 * 觉（总时长控制在 2 秒内，除 P2P 真实 UDP 往返外）。
 */
#pragma once

#include "demo_engine.hpp"

namespace demo03 {

/// @brief 场景 1：RTP 固定头 + CSRC/扩展 + RTCP SR/RR/NACK/REMB。
void RunRtpScenario(RunContext& ctx);

/// @brief 场景 2：SRTP 加密/解密往返、认证失败、重放拒绝。
void RunSrtpScenario(RunContext& ctx);

/// @brief 场景 3：乱序/丢包/抖动下的 JitterBuffer 重排。
void RunJitterScenario(RunContext& ctx);

/// @brief 场景 4：NACK 触发、RtxCache 重传、恢复率统计。
void RunNackScenario(RunContext& ctx);

/// @brief 场景 5：TWCC 反馈 → GCC 目标码率曲线。
void RunTwccScenario(RunContext& ctx);

/// @brief 场景 6：A/B 两个端点经真实 UDP socket 的 P2P 媒体链路。
void RunP2pScenario(RunContext& ctx);

}  // namespace demo03
