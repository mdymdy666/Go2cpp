// Go2Cpp 抖音骨架 —— SQLite 读连接池（并发优化 P1）。
//
// 背景：改造前所有 API（含 GET 读）都在 server/bento_adapter.cpp 的
// `GlobalDbMutex` 下串行执行，60s 压测 P99 774.6 ms、QPS 上限 ~2700。
// SQLite 的 WAL 模式允许「一写多读」并发：每个 `sqlite3*` 连接独立，
// 读事务不阻塞写事务。因此把读请求分流到 N 个独立连接（本池），写请求
// 仍走主连接 + 全局写锁（WAL 只有一个写者）。
//
// 线程模型：
//   * 池内每个 Slot 同一时刻只被一个线程持有（Acquire/Release RAII）；
//   * Dao 不是线程安全对象（LastError 成员），每 Slot 一个独立 Dao；
//   * 请求线程通过 `Scope` 把当前 Slot 的 Dao 绑定到 thread_local，
//     Api::dao() 据此选择连接；Dispatcher 退出时析构自动解绑。
#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "go2cpp/sync.hpp"

#include "store/dao.h"

namespace douyin {

class Database;

/// @brief 固定大小的读连接池（每连接一个 Database + Dao）。
class DatabasePool final {
public:
    /// @brief 打开 size 个独立连接；全部成功才返回，否则销毁已开连接并写 error。
    static std::unique_ptr<DatabasePool> Open(const std::string& path, std::size_t size,
                                              std::string* error);

    ~DatabasePool();

    DatabasePool(const DatabasePool&) = delete;
    DatabasePool& operator=(const DatabasePool&) = delete;

    /// @brief 借出一个连接（池空时阻塞等待）；返回的 Lease 析构时自动归还。
    class Lease final {
    public:
        Lease() = default;
        Lease(DatabasePool* pool, std::size_t index, Dao* dao)
            : m_pool(pool), m_index(index), m_dao(dao) {}
        ~Lease() { Release(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept
            : m_pool(other.m_pool), m_index(other.m_index), m_dao(other.m_dao) {
            other.m_pool = nullptr;
            other.m_dao = nullptr;
        }
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                Release();
                m_pool = other.m_pool;
                m_index = other.m_index;
                m_dao = other.m_dao;
                other.m_pool = nullptr;
                other.m_dao = nullptr;
            }
            return *this;
        }

        Dao* dao() const { return m_dao; }
        explicit operator bool() const { return m_dao != nullptr; }

    private:
        void Release();

        DatabasePool* m_pool = nullptr;
        std::size_t m_index = 0;
        Dao* m_dao = nullptr;
    };

    /// @brief 把 Lease 的 Dao 绑定到当前线程，析构时恢复原绑定。
    class Scope final {
    public:
        explicit Scope(const Lease& lease);
        ~Scope();

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        Dao* m_previous = nullptr;
    };

    /// @brief 当前线程绑定的池 Dao；未绑定时返回 nullptr。
    static Dao* Current();

    /// @brief 借出连接；池空时阻塞等待。
    Lease Acquire();

    std::size_t size() const { return m_slots.size(); }

private:
    struct Slot {
        std::unique_ptr<Database> db;
        std::unique_ptr<Dao> dao;
    };

    DatabasePool() = default;
    void Return(std::size_t index);

    // 基座并发原语：G 在池空等待时 park（不占 M），普通线程阻塞等待；
    // std::mutex 的等待者是不可 park 的 OS 线程，G 持锁 park 会死锁。
    go2cpp::sync::Mutex m_mutex;
    go2cpp::sync::ConditionVariable m_cv;
    std::vector<std::unique_ptr<Slot>> m_slots;
    std::vector<std::size_t> m_free;
};

}  // namespace douyin
