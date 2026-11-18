#pragma once

/**
 * @file mux_aux.hpp
 * @brief `MuxSession` 的模块内扩展状态：异步控制帧队列 + 发送线程。
 *
 * @details 为什么状态不放进 `MuxSession`：本模块的公共头
 *          `include/go2cpp/tunnel/mux.hpp` 属于对外 ABI，`MuxSession` 的
 *          成员布局不能为了「接收线程不阻塞」这一个内部需求而改动。因此
 *          把这块状态放进按会话地址索引的注册表，生命周期与会话严格绑定：
 *          构造函数登记、析构函数注销；调用方只要还持有会话的
 *          `shared_ptr`，条目就一定存在，因此 `FindMuxSessionAux` 返回的
 *          裸指针在其调用期间有效。
 *
 * ## 为什么需要异步发送
 *
 * 接收线程（`MuxSession::ReceiveLoop`）原先在 `Dispatch` 里同步回 `PONG`、
 * 同步补发 `CLOSE`。`TcpConn::WriteAll` / `WriteV` 的最长写超时是 30 s，
 * 且写方向与数据面共用同一把 socket 写锁；对端不读（浏览器挂起、慢客户端
 * 塞满接收窗口）时，接收线程会卡在发送上一整个超时周期，期间同一条控制
 * 连接上**所有**流的数据都停止入队——一条慢流因此可以拖死整个会话。
 *
 * 控制帧（PONG / CLOSE）对顺序不敏感、丢失可容忍（PONG 丢失只是晚一个
 * 心跳周期，CLOSE 丢失由对端空闲超时兜底），所以它们适合走「有界队列 +
 * 独立发送线程」：接收线程只做一次入队（不碰网络），写阻塞只影响发送线程。
 *
 * @author go2cpp contributors
 * @date 2026-11-16
 * @copyright MIT License
 */

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace go2cpp {
namespace tunnel {

class MuxSession;

/// 一条待发送的控制帧：帧类型 + 已编码好的载荷。
struct MuxControlFrame {
    int type = 0;
    std::vector<std::uint8_t> payload;
};

/// `MuxSession` 的模块内状态；一个会话一条。
struct MuxSessionAux {
    /// 保护 `control` / `stop_requested`。
    std::mutex mutex;
    /// 唤醒发送线程（有新帧入队或会话要停）。
    std::condition_variable cv;
    /// 待发送控制帧（FIFO，PONG 等可丢失帧）。
    std::deque<MuxControlFrame> control;
    /// 待发送的 CLOSE 帧（FIFO，**不得丢弃**）。独立于 `control`：
    /// 发送线程写阻塞时普通队列会先满，CLOSE 若与 PONG 共用队列会被
    /// 一起丢掉，对端只能等 90 s 空闲超时才发流已关闭。发送线程绝对
    /// 优先取本队列；本队列满时降级为同步发送，见 `QueueControlFrame`。
    std::deque<MuxControlFrame> critical;
    /// 控制帧发送线程；由 `MuxSession::Start` 启动、`Stop` 回收。
    std::thread sender;
    /// 停止请求；受 `mutex` 保护。
    bool stop_requested = false;
};

/// 普通控制帧（PONG）队列上限。小帧，正常流量到不了这个量级；上限只
/// 用来防止「对端持续发 PING 且本地写阻塞」时内存无界增长。满了丢 PONG
/// 可接受（晚一个心跳周期）。
constexpr std::size_t kMaxControlFrames = 1024;

/// CLOSE 专用队列上限。每条流最多产生一条 CLOSE，正常远小于流表上限；
/// 取 4096 只为给「流表异常膨胀」兜底。队列满时 `QueueControlFrame`
/// 降级为同步发送，**不丢 CLOSE**（宁可阻塞调用线程，也不让对端等 90 s）。
constexpr std::size_t kMaxCriticalControlFrames = 4096;

/// @brief 会话构造时登记扩展状态。
/// @param session [in] 会话地址；不可为 nullptr。
void RegisterMuxSessionAux(const MuxSession* session);

/// @brief 会话析构时注销扩展状态（内部会丢弃队列并 join 发送线程）。
/// @param session [in] 会话地址。
void UnregisterMuxSessionAux(const MuxSession* session);

/// @brief 查询扩展状态。
/// @param session [in] 会话地址。
/// @return 已登记返回条目指针；未登记返回 nullptr。
/// @note 调用方必须保证 `session` 仍存活（持有其 `shared_ptr`）。
MuxSessionAux* FindMuxSessionAux(const MuxSession* session);

/// @brief 把一帧控制帧放进出站队列（非阻塞）。
/// @param session [in] 会话；nullptr 返回 false。
/// @param frame_type [in] `FrameType` 的整数值（本头不引入 protocol.hpp）。
/// @param payload [in] 帧载荷（移动进队列）。
/// @return 已入队返回 true；会话已关闭 / 未登记 / 队列满返回 false。
/// @note 只在接收线程与流关闭路径调用；不分配线程、不做系统调用。
bool QueueControlFrame(MuxSession* session, int frame_type,
                       std::vector<std::uint8_t> payload);

/// @brief 控制帧发送线程体。
/// @param session [in] 所属会话；线程存活期间会话由 `Start`/`Stop` 保证。
/// @details 只在会话存活且队列非空时调 `SendPayload`；`SendPayload` 最长
///          阻塞 30 s，但阻塞的是本线程，不反压接收线程。会话关闭时
///          `Shutdown` 会 `shutdown(2)` 打断写并唤醒本线程退出。
void ControlSendLoop(MuxSession* session);

}  // namespace tunnel
}  // namespace go2cpp
