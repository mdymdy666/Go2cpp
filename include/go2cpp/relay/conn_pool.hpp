/**
 * @file conn_pool.hpp
 * @brief 中继上游连接池：按 key 复用空闲连接（上限 + 空闲超时 + 惰性淘汰）。
 *
 * @details 对标 nginx stream keepalive（`ngx_stream_upstream_keepalive_module.c`：
 *          `get_peer` / `save_peer` / `free`）的三要素——**每 key 上限、空闲超时、
 *          取出/归还配对**；不引入健康探测与自动重试（那属于调用方语义）。
 *
 * ## 为什么 header-only
 * 本模块的连接类型由调用方决定（socket、TLS 流、mux 子流都可以），用模板
 * `Conn` + `Factory` 注入比在库里固定一种连接更合适；也不增加新的 CMake 目标。
 *
 * ## 语义
 * - `Acquire(key)`：优先复用该 key 最近归还的连接（LIFO，热连接）；过期、
 *   被 `Reusable` 判死或已被外部关闭的连接**丢弃**并计数；没有可用项时调用
 *   工厂创建（**不持锁调用工厂**，避免工厂回调池方法造成死锁）。
 * - `Release(key, conn)`：`conn` 为空则忽略；超过每 key / 全局上限时丢弃
 *   （调用 `Closer`，未提供则仅释放 `shared_ptr`），否则压入空闲队列。
 * - 空闲超时是**惰性**的：`Acquire` 与 `PurgeExpired` 时检查；没有后台线程。
 * - 线程安全：所有公开方法可并发调用；统计与队列由同一把互斥量保护。
 * - 生命周期：池只持有 `shared_ptr`，不假设 `Conn` 可拷贝；`Closer` 只在
 *   「丢弃」时调用（复用路径不关连接）。
 *
 * @note 与 nginx 的差异：nginx 按 upstream peer 分池、有 `max_cached` 与
 *       `timeout` 两个配置；本实现按业务 key 分池，多一个全局上限
 *       `max_total_idle` 防止「key 爆炸」导致内存无界。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace go2cpp {
namespace relay {

/// `ConnPool` 的可调参数。
struct ConnPoolConfig {
    /// 每个 key 最多保留的空闲连接数；0 表示不保留（等价关闭复用）。
    std::size_t max_idle_per_key = 8;
    /// 全池空闲连接上限；0 表示不保留。
    std::size_t max_total_idle = 64;
    /// 空闲超过该时长的连接不再复用（惰性检查）。
    std::chrono::milliseconds idle_timeout{30000};
};

/// 运行期累计统计；`Stats()` 返回快照。
struct ConnPoolStats {
    /// 命中空闲连接次数（含被 `Reusable` 判死前）。
    std::uint64_t hits = 0;
    /// 无可用空闲连接、需要新建的次数。
    std::uint64_t misses = 0;
    /// 工厂实际创建次数。
    std::uint64_t created = 0;
    /// 因空闲超时被淘汰的次数。
    std::uint64_t expired = 0;
    /// 因 `Reusable` 返回 false 被丢弃的次数。
    std::uint64_t stale = 0;
    /// 因容量上限被丢弃的次数（`Release` 时）。
    std::uint64_t dropped = 0;
};

/**
 * @brief 按 key 复用的通用连接池。
 * @tparam Conn 连接类型；只要求可被 `shared_ptr` 管理。
 */
template <typename Conn>
class ConnPool final {
public:
    using ConnPtr = std::shared_ptr<Conn>;
    using Factory = std::function<ConnPtr(const std::string& key)>;
    using Reusable = std::function<bool(const Conn& conn)>;
    using Closer = std::function<void(ConnPtr conn)>;
    using TimePoint = std::chrono::steady_clock::time_point;
    using NowFn = std::function<TimePoint()>;

    /**
     * @brief 构造。
     * @param cfg     参数；零值按字段注释归一化（上限 0 表示禁用复用）。
     * @param factory 创建新连接；**不得**在内部调用本池的 `Acquire`（会重复建连）。
     * @param reusable 可选存活判断；空表示「未过期即复用」。
     * @param closer  可选丢弃回调；在锁外调用。
     * @param now     可选时钟注入（测试用）；空表示 `steady_clock::now`。
     */
    ConnPool(ConnPoolConfig cfg, Factory factory, Reusable reusable = {},
             Closer closer = {}, NowFn now = {})
        : m_cfg(cfg),
          m_factory(std::move(factory)),
          m_reusable(std::move(reusable)),
          m_closer(std::move(closer)),
          m_now(std::move(now)) {}

    ConnPool(const ConnPool&) = delete;
    ConnPool& operator=(const ConnPool&) = delete;

    /**
     * @brief 取一条该 key 的连接：优先复用，否则新建。
     * @param key 业务 key（如 upstream 地址）；空串合法。
     * @return 连接；工厂返回空时返回空。
     *
     * @note 工厂在锁外调用，因此并发 `Acquire` 同一 key 可能各建一条——这是
     *       有意的取舍（不在锁内阻塞 I/O）；需要严格单飞由调用方加锁。
     */
    ConnPtr Acquire(const std::string& key) {
        const TimePoint now = Now();
        Closer closer;  // 丢弃回调在锁外执行
        std::deque<ConnPtr> to_close;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_stats.misses;
            auto it = m_idle.find(key);
            if (it != m_idle.end()) {
                std::deque<Entry>& queue = it->second;
                while (!queue.empty()) {
                    Entry entry = std::move(queue.back());
                    queue.pop_back();
                    --m_total_idle;
                    const bool expired =
                        m_cfg.idle_timeout.count() > 0 &&
                        now - entry.since >= m_cfg.idle_timeout;
                    if (expired) {
                        ++m_stats.expired;
                        to_close.push_back(std::move(entry.conn));
                        continue;
                    }
                    if (m_reusable && !m_reusable(*entry.conn)) {
                        ++m_stats.stale;
                        to_close.push_back(std::move(entry.conn));
                        continue;
                    }
                    ++m_stats.hits;
                    --m_stats.misses;  // 命中：不算 miss
                    return entry.conn;
                }
                m_idle.erase(it);
            }
        }
        closer = m_closer;
        for (auto& conn : to_close) {
            if (closer) {
                closer(std::move(conn));
            }
        }
        ConnPtr conn = m_factory ? m_factory(key) : ConnPtr();
        if (conn) {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_stats.created;
        }
        return conn;
    }

    /**
     * @brief 归还连接。
     * @param key  与 `Acquire` 相同的 key。
     * @param conn 连接；空指针直接忽略。
     * @note 超过 `max_idle_per_key` 或 `max_total_idle` 时丢弃并调用 `Closer`。
     */
    void Release(const std::string& key, ConnPtr conn) {
        if (!conn) {
            return;
        }
        bool dropped = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            const bool per_key_full =
                m_cfg.max_idle_per_key == 0 ||
                m_idle[key].size() >= m_cfg.max_idle_per_key;
            const bool global_full =
                m_cfg.max_total_idle == 0 || m_total_idle >= m_cfg.max_total_idle;
            if (per_key_full || global_full) {
                ++m_stats.dropped;
                dropped = true;
            } else {
                m_idle[key].push_back(Entry{std::move(conn), Now()});
                ++m_total_idle;
            }
        }
        if (dropped && m_closer) {
            m_closer(std::move(conn));
        }
    }

    /// 显式清理所有超时空闲连接（惰性检查之外的手动入口）。
    void PurgeExpired() {
        const TimePoint now = Now();
        std::deque<ConnPtr> to_close;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_cfg.idle_timeout.count() <= 0) {
                return;
            }
            for (auto it = m_idle.begin(); it != m_idle.end();) {
                std::deque<Entry>& queue = it->second;
                for (auto qit = queue.begin(); qit != queue.end();) {
                    if (now - qit->since >= m_cfg.idle_timeout) {
                        ++m_stats.expired;
                        to_close.push_back(std::move(qit->conn));
                        qit = queue.erase(qit);
                        --m_total_idle;
                    } else {
                        ++qit;
                    }
                }
                if (queue.empty()) {
                    it = m_idle.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (m_closer) {
            for (auto& conn : to_close) {
                m_closer(std::move(conn));
            }
        }
    }

    /// 统计快照（锁内拷贝，避免撕裂）。
    ConnPoolStats Stats() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stats;
    }

    /// 全池空闲连接数。
    std::size_t IdleCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_total_idle;
    }

    /// 指定 key 的空闲连接数。
    std::size_t IdleCount(const std::string& key) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_idle.find(key);
        return it == m_idle.end() ? 0 : it->second.size();
    }

    /// 归一化后的配置。
    const ConnPoolConfig& Config() const noexcept { return m_cfg; }

private:
    struct Entry {
        ConnPtr conn;
        TimePoint since;
    };

    TimePoint Now() const {
        return m_now ? m_now() : std::chrono::steady_clock::now();
    }

    ConnPoolConfig m_cfg;
    Factory m_factory;
    Reusable m_reusable;
    Closer m_closer;
    NowFn m_now;

    mutable std::mutex m_mutex;
    std::unordered_map<std::string, std::deque<Entry>> m_idle;
    std::size_t m_total_idle{0};
    ConnPoolStats m_stats;
};

}  // namespace relay
}  // namespace go2cpp
