#include "store/database_pool.h"

#include <utility>

#include "store/database.h"

namespace douyin {

namespace {
thread_local Dao* t_bound_dao = nullptr;
}  // namespace

DatabasePool::Lease DatabasePool::Acquire() {
    m_mutex.Lock();
    while (m_free.empty()) {
        // Wait 释放 mutex 并等待；受管 G park、普通线程阻塞；返回时已重新持有。
        m_cv.Wait(m_mutex);
    }
    const std::size_t index = m_free.back();
    m_free.pop_back();
    m_mutex.Unlock();
    Slot& slot = *m_slots[index];
    return Lease(this, index, slot.dao.get());
}

void DatabasePool::Return(std::size_t index) {
    m_mutex.Lock();
    m_free.push_back(index);
    m_mutex.Unlock();
    m_cv.NotifyOne();
}

void DatabasePool::Lease::Release() {
    if (m_pool == nullptr) {
        return;
    }
    DatabasePool* pool = m_pool;
    const std::size_t index = m_index;
    m_pool = nullptr;
    m_dao = nullptr;
    pool->Return(index);
}

DatabasePool::Scope::Scope(const Lease& lease) : m_previous(t_bound_dao) {
    t_bound_dao = lease.dao();
}

DatabasePool::Scope::~Scope() {
    t_bound_dao = m_previous;
}

Dao* DatabasePool::Current() {
    return t_bound_dao;
}

std::unique_ptr<DatabasePool> DatabasePool::Open(const std::string& path, std::size_t size,
                                                 std::string* error) {
    if (size == 0) {
        size = 1;
    }
    std::unique_ptr<DatabasePool> pool(new DatabasePool());
    pool->m_slots.reserve(size);
    pool->m_free.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        std::string open_error;
        auto db = Database::Open(path, &open_error);
        if (!db) {
            if (error != nullptr) {
                *error = "连接池第 " + std::to_string(i) + " 个连接打开失败: " + open_error;
            }
            return nullptr;
        }
        auto slot = std::make_unique<Slot>();
        slot->db = std::move(db);
        slot->dao = std::make_unique<Dao>(*slot->db);
        pool->m_slots.push_back(std::move(slot));
        pool->m_free.push_back(i);
    }
    return pool;
}

DatabasePool::~DatabasePool() = default;

}  // namespace douyin
