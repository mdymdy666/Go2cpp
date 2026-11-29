// rd::net 可靠传输通用骨架：回绕安全序号、RFC 6298 RTT 估算、deadline 重传队列、拥塞控制纯虚接口。
// 契约：本文件只提供容器与公式，不假设任何协议语义（序号含义、重传次数、RTO 策略、拥塞算法均由上层决定）。
#ifndef RD_NET_RELIABILITY_HPP
#define RD_NET_RELIABILITY_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rd {
namespace net {

// 无符号回绕安全序号。
// 判据：令 forward = other - this（模 2^N），当且仅当 0 < forward < 2^(N-1) 时 this 在 other 之前。
// 序号的具体含义（字节偏移、报文号、从几开始、是否复用）完全由上层定义，本类只做比较与递增。
template <typename Seq>
class SeqNum {
public:
    static_assert(std::is_unsigned<Seq>::value, "SeqNum 的 Seq 必须是无符号整数类型");

    using value_type = Seq;
    using signed_type = typename std::make_signed<Seq>::type;

    /// @brief 构造序号，默认为 0。
    ///
    /// @param v [in] 初始序号值；具体语义（字节偏移/报文号/起点）由上层定义。
    explicit SeqNum(Seq v = 0) : value_(v) {}

    /// @brief 取出底层无符号原值。
    ///
    /// @return 当前序号原值；只用于日志/序列化/与固定值比较，**不要**直接拿它
    ///         做 < 比较（回绕问题请用 LessThan）。
    Seq value() const { return value_; }

    /// @brief 回绕安全比较：本序号是否严格早于 other。
    ///
    /// @param other [in] 待比较序号（须在同一模 2^N 空间）。
    /// @return true 表示 this 在 other 之前（0 < other-this < 2^(N-1)）；相等或
    ///         other 在前时 false。调用方**不要**用原始值 < 判断先后。
    bool LessThan(const SeqNum& other) const {
        const Seq forward = static_cast<Seq>(other.value_ - value_);
        return forward != 0 && forward < half_range();
    }

    /// @brief 下一个序号（+1，模 2^N 自然回绕）。
    ///
    /// @return 新序号对象；不修改自身。
    SeqNum Next() const { return SeqNum(static_cast<Seq>(value_ + 1)); }

    // this 到 other 的有符号距离；跨回绕时返回小整数，而不是巨大的无符号值。
    /// @brief 本序号到 other 的有符号距离（跨回绕时返回小整数）。
    ///
    /// @param other [in] 目标序号（须在同一模 2^N 空间）。
    /// @return 有符号差值：正表示 other 在前方、负表示在后方；调用方可用它算
    ///         窗口/偏移量。
    signed_type Distance(const SeqNum& other) const {
        return static_cast<signed_type>(static_cast<Seq>(other.value_ - value_));
    }

private:
    static Seq half_range() {
        return static_cast<Seq>(Seq(1) << (std::numeric_limits<Seq>::digits - 1));
    }

    Seq value_;
};

// RFC 6298 第 2 节的默认参数，不是任何具体协议的常量；上层可整体覆盖。
struct RttParams {
    std::chrono::milliseconds initial_rto{1000};  // RFC 6298 2.1：初始 RTO 为 1 秒
    std::chrono::milliseconds max_rto{60000};     // RFC 6298 2.4：上限不低于 60 秒
};

// RFC 6298 第 2.2 节的公式实现：首个样本 srtt=R、rttvar=R/2；之后
// rttvar = 3/4*rttvar + 1/4*|srtt-R|，srtt = 7/8*srtt + 1/8*R，RTO = srtt + 4*rttvar。
// 结果夹在 [initial_rto, max_rto]。毫秒整数运算，除法向零截断。
class RttEstimator {
public:
    /// @brief 用 RFC 6298 默认参数构造估计器。
    ///
    /// @param params [in] 初始/最大 RTO 参数；默认 1s/60s，可整体覆盖。
    explicit RttEstimator(const RttParams& params = RttParams{})
        : params_(params), srtt_(0), rttvar_(0), rto_(params.initial_rto) {}

    /// @brief 输入一个 RTT 样本并按 RFC 6298 2.2 更新 srtt/rttvar/RTO。
    ///
    /// @param rtt [in] 本次往返时延（毫秒，>=0）；负值（时钟回拨/误传）被**忽略**：
    ///        不更新 srtt/rttvar/rto，也不置 has_sample（实现首行过滤）。
    void OnSample(std::chrono::milliseconds rtt) {
        // 负 RTT 只可能来自时钟回拨或调用方误传。必须「忽略」而不是 clamp 到 0：
        // clamp 会把非法样本当成零延迟，把 srtt 往下拉、RTO 算小 → 重传风暴。
        // 与 KCP ikcp_update_ack 的 rtt>=0 过滤同构；忽略后状态与调用前一致。
        if (rtt < std::chrono::milliseconds::zero()) {
            return;
        }
        if (!has_sample_) {
            srtt_ = rtt;
            rttvar_ = rtt / 2;
            has_sample_ = true;
        } else {
            const std::chrono::milliseconds delta = srtt_ > rtt ? srtt_ - rtt : rtt - srtt_;
            rttvar_ = (3 * rttvar_ + delta) / 4;
            srtt_ = (7 * srtt_ + rtt) / 8;
        }
        std::chrono::milliseconds rto = srtt_ + 4 * rttvar_;
        if (rto < params_.initial_rto) rto = params_.initial_rto;
        if (rto > params_.max_rto) rto = params_.max_rto;
        rto_ = rto;
    }

    /// @brief 平滑往返时延。
    ///
    /// @return srtt（毫秒）；尚无样本时为 0。
    std::chrono::milliseconds srtt() const { return srtt_; }
    /// @brief RTT 偏差。
    ///
    /// @return rttvar（毫秒）；尚无样本时为 0。
    std::chrono::milliseconds rttvar() const { return rttvar_; }
    /// @brief 当前重传超时。
    ///
    /// @return RTO（毫秒），已夹在 [initial_rto, max_rto]；无样本时等于 initial_rto。
    std::chrono::milliseconds rto() const { return rto_; }
    /// @brief 是否已有 RTT 样本。
    ///
    /// @return true 表示 OnSample 至少调用过一次；此时 srtt/rttvar 才有意义。
    bool has_sample() const { return has_sample_; }
    /// @brief 当前参数快照。
    ///
    /// @return 构造时传入参数的常量引用；生命周期同本对象，可直接读取。
    const RttParams& params() const { return params_; }

private:
    RttParams params_;
    std::chrono::milliseconds srtt_;
    std::chrono::milliseconds rttvar_;
    std::chrono::milliseconds rto_;
    bool has_sample_ = false;
};

// 按 deadline 有序的重传队列：只负责存，不决定重传次数、不计算 RTO。
// 同 token 再次 Push 视为替换；PopDue 返回即移除，保证同一项不会被取出两次。
// data 由队列以 std::vector<std::uint8_t> 持有（容器语义，不承诺零拷贝）。
class RetransmitQueue {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    struct Entry {
        std::uint64_t token = 0;
        TimePoint deadline{};
        std::vector<std::uint8_t> data;
    };

    /// @brief 按拷贝插入/替换一项（同 token 覆盖旧项）。
    ///
    /// @param token [in] 调用方定义的唯一键（重传标识）；同 token 再次 Push 视为替换。
    /// @param data [in] 待重传字节，拷贝入队；队列持有所有权。
    /// @param deadline [in] 绝对到期时间（steady_clock）；PopDue(now>=deadline) 取出。
    void Push(std::uint64_t token, const std::vector<std::uint8_t>& data, TimePoint deadline) {
        Push(token, std::vector<std::uint8_t>(data), deadline);
    }

    /// @brief 按移动插入/替换一项（同 token 覆盖旧项）。
    ///
    /// @param token [in] 调用方定义的唯一键（重传标识）；同 token 再次 Push 视为替换。
    /// @param data [in] 待重传字节，所有权移交给队列（移动后调用方不得再读）。
    /// @param deadline [in] 绝对到期时间（steady_clock）；PopDue(now>=deadline) 取出。
    void Push(std::uint64_t token, std::vector<std::uint8_t>&& data, TimePoint deadline) {
        auto it = index_.find(token);
        if (it != index_.end()) {
            by_deadline_.erase(it->second);
            index_.erase(it);
        }
        auto pos = by_deadline_.emplace(deadline, Entry{token, deadline, std::move(data)});
        index_.emplace(token, pos);
    }

    // 返回所有 deadline <= now 的项，并全部移除；下一次调用不会再返回它们。
    /// @brief 取出所有 deadline <= now 的项并从队列移除。
    ///
    /// @param now [in] 当前时间（steady_clock）；比较为 <=。
    /// @return 到期项数组（按 deadline 升序）；同批项已移除，下次调用不会再返回。
    std::vector<Entry> PopDue(TimePoint now) {
        std::vector<Entry> due;
        auto it = by_deadline_.begin();
        while (it != by_deadline_.end() && it->first <= now) {
            index_.erase(it->second.token);
            due.push_back(std::move(it->second));
            it = by_deadline_.erase(it);
        }
        return due;
    }

    // 已确认：移除该项。返回 false 表示 token 不在队列中（幂等 no-op）。
    /// @brief 确认一项（Remove 的别名）。
    ///
    /// @param token [in] 要移除的键。
    /// @return true 表示确实移除；false 表示 token 不存在（幂等 no-op）。
    bool Ack(std::uint64_t token) { return Remove(token); }

    /// @brief 移除一项。
    ///
    /// @param token [in] 要移除的键。
    /// @return true 表示移除成功；false 表示不存在（幂等 no-op）。
    bool Remove(std::uint64_t token) {
        auto it = index_.find(token);
        if (it == index_.end()) {
            return false;
        }
        by_deadline_.erase(it->second);
        index_.erase(it);
        return true;
    }

    /// @brief 查找一项（不移除）。
    ///
    /// @param token [in] 要查找的键。
    /// @return 指向内部 Entry 的指针；不存在返回 nullptr。指针在下次 Push/Remove/
    ///         PopDue 后可能失效，调用方**不要**长期保存。
    const Entry* Find(std::uint64_t token) const {
        auto it = index_.find(token);
        if (it == index_.end()) {
            return nullptr;
        }
        return &it->second->second;
    }

    /// @brief 当前队列项数。
    ///
    /// @return 不同 token 的项数，范围 [0, 已 Push 的不同 token 数]。
    std::size_t size() const { return index_.size(); }
    /// @brief 队列是否为空。
    ///
    /// @return true 表示没有任何待重传项。
    bool empty() const { return index_.empty(); }

private:
    std::multimap<TimePoint, Entry> by_deadline_;
    std::unordered_map<std::uint64_t, std::multimap<TimePoint, Entry>::iterator> index_;
};

// 拥塞控制纯虚接口：无默认实现，算法（AIMD、CUBIC 或其它）由上层提供。
class CongestionController {
public:
    /// @brief 虚析构：允许通过基类指针销毁具体算法。
    virtual ~CongestionController() = default;
    /// @brief 收到确认后调整窗口。
    ///
    /// @param bytes [in] 本次被确认的字节数；0 表示仅 ACK 无数据，算法可忽略。
    virtual void OnAck(std::size_t bytes) = 0;
    /// @brief 检测到丢包后收缩窗口（具体策略由算法决定）。
    virtual void OnLoss() = 0;
    /// @brief 当前拥塞窗口。
    ///
    /// @return 允许在途的字节数（>=0）；0 表示暂停发送。
    virtual std::size_t Window() const = 0;
};

}  // namespace net
}  // namespace rd

#endif  // RD_NET_RELIABILITY_HPP
