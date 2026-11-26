#pragma once

/**
 * @file go2cpp/distributed/fencing.hpp
 * @brief Fencing token 统一原语（分布式锁 / 选主 / workerId / 对象版本的共同基础）。
 *
 * ## 定位
 *
 * `FencingGuard` 解决分布式系统里一个反复出现的问题：**锁服务给出了「唯一持有者」的承诺，但资源方（下游存储/服务）无法
 * 验证这个承诺**——持有者可能因为 GC 停顿、网络延迟、租约到期被抢占后仍继续写。**fencing token** 是对该问题的标准答案：
 *
 * - **锁服务**在每次授予时分配一个**单调递增** token（`Issue()`）；
 * - **资源方**记住见过的最高 token（`high_water()`），**拒绝任何更小或相等的 token**（`Validate()`）；
 * - 于是「旧持有者拿着过期 token 写入」会被资源方直接拒绝——**不依赖锁服务的时钟/脑裂假设**。
 *
 * 参考：Martin Kleppmann, *How to do distributed locking*（2016）对 RedLock 的分析，以及 Chubby / etcd / ZooKeeper 的
 * fencing 实践。
 *
 * ## 设计
 *
 * - **64 位单调计数器**：`Issue()` 返回 `1, 2, 3, ...`（不重复、不回退）；
 * - **线程安全**：`Issue()`/`Validate()` 用 `std::atomic`（`fetch_add` / CAS）；
 * - **资源方无锁**：`Validate()` 只在「token 更大」时 CAS 更新 `high_water`，失败则返回 false；
 * - **不持久化**：本类只提供进程内原语；跨重启的单调性需由调用方持久化 `high_water`（etcd/ZooKeeper/DB 行）。
 *
 * ## 用法
 *
 * @code
 *   go2cpp::distributed::FencingGuard guard;      // 锁服务侧
 *   auto token = guard.Issue();                    // 授予持有者
 *   // ... 持有者把 token 随每次写请求发给资源方 ...
 *   if (!guard.Validate(token)) {                  // 资源方侧（同一实例或另一实例）
 *     // 过期持有者：拒绝写入
 *   }
 * @endcode
 *
 * ## 与 `DistributedLock` 的关系
 *
 * `distributed::DistributedLock`（若存在）在授予时调用 `Issue()` 并把 token 随租约一起下发；资源方用 `Validate()` 守门。
 * 本类**不依赖**任何具体锁实现——这正是它作为「统一原语」的价值。
 */

#include <atomic>
#include <cstdint>
#include <limits>

namespace go2cpp {
namespace distributed {

/// @brief 单调递增的 fencing token（64 位；0 保留为「无 token」）。
using FencingToken = std::uint64_t;

/// @brief fencing token 的无效值（0 表示「从未授予」）。
inline constexpr FencingToken kNoFencingToken = 0;

/**
 * @brief Fencing token 的分配与校验（同进程内线程安全）。
 *
 * @details
 * - 锁服务侧：`Issue()` 返回严格递增的 token；
 * - 资源方侧：`Validate(token)` 仅当 `token > high_water()` 时接受并推进高水位；
 * - **跨进程/跨重启**：调用方需把 `high_water()` 持久化并在启动时恢复（`SetHighWater()`）。
 */
class FencingGuard {
 public:
  FencingGuard() = default;

  /**
   * @brief 分配一个新的 fencing token（严格递增，从 1 开始）。
   * @return 新 token；**永不返回 `kNoFencingToken`**。
   * @note 线程安全；溢出时回绕到 1 并**不**重置高水位（调用方应保证 token 空间足够）。
   */
  FencingToken Issue() noexcept {
    FencingToken next = m_next.fetch_add(1, std::memory_order_relaxed);
    if (next == kNoFencingToken) {
      // 回绕：跳过 0，重新从 1 开始（高水位保持不变，旧 token 仍被拒绝）。
      next = m_next.fetch_add(1, std::memory_order_relaxed);
    }
    return next;
  }

  /**
   * @brief 资源方校验：token 必须**严格大于**当前高水位才接受。
   * @param token 持有者携带的 token。
   * @return true = 接受（并已把高水位推进到 `token`）；false = 拒绝（过期/重复/无效 token）。
   * @note 线程安全；并发 validate 同一个更大 token 时只有一个返回 true（CAS 语义）。
   */
  bool Validate(FencingToken token) noexcept {
    if (token == kNoFencingToken) {
      return false;
    }
    FencingToken high = m_high_water.load(std::memory_order_acquire);
    while (token > high) {
      if (m_high_water.compare_exchange_weak(high, token, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        return true;
      }
      // high 已被其他线程推进；重试（若 token 仍更大则继续，否则退出循环返回 false）。
    }
    return false;
  }

  /// @brief 当前高水位（资源方已接受的最大 token；0 = 尚未接受过）。
  FencingToken high_water() const noexcept {
    return m_high_water.load(std::memory_order_acquire);
  }

  /**
   * @brief 恢复高水位（启动时从持久化存储读回；或测试注入）。
   * @param token 已接受的最高 token；**只允许单调前进**（小于当前值时忽略）。
   * @return true = 高水位被推进；false = 参数更小（未改变）。
   */
  bool SetHighWater(FencingToken token) noexcept {
    FencingToken high = m_high_water.load(std::memory_order_acquire);
    while (token > high) {
      if (m_high_water.compare_exchange_weak(high, token, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        return true;
      }
    }
    return false;
  }

 private:
  std::atomic<FencingToken> m_next{1};        ///< 下一个待分配的 token。
  std::atomic<FencingToken> m_high_water{0};  ///< 资源方已接受的最高 token。
};

}  // namespace distributed
}  // namespace go2cpp
