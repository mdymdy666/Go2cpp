// Go2Cpp 抖音骨架 —— SQLite 连接与 schema 装载。
//
// 用 go2cpp::storage::DB（include/go2cpp/storage/db.hpp，封装系统 libsqlite3）：
//   * 打开时开启 WAL（S7.1），busy_timeout=5000，foreign_keys=ON；
//   * 并发优化：synchronous=NORMAL（WAL 下崩溃最多丢最后一个事务，不损坏）、
//     cache_size=-512（每连接 512 KiB，8 连接约 4 MiB，控制 RSS）；
//   * ApplySchema() 执行 store/schema.sql（幂等：全部 CREATE IF NOT EXISTS）；
//   * DAO 只持有 Database*，不直接管理 sqlite3 句柄。
//
// 并发模型见 store/database_pool.h：读请求走连接池（每连接独立 sqlite3*），
// 写请求走主连接 + `GlobalDbMutex`（WAL 单写者）。
#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "go2cpp/storage/db.hpp"

namespace douyin {

class Database final {
public:
    /// @brief 打开（或创建）数据库；失败返回 nullptr 并写 error。
    static std::unique_ptr<Database> Open(const std::string& path, std::string* error);

    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    /// @brief 执行 schema.sql；成功返回 true。
    bool ApplySchema(const std::string& schema_path, std::string* error);

    /// @brief 直接执行一条 SQL（测试/工具用）。
    bool Exec(const std::string& sql, std::string* error);

    go2cpp::storage::DB* raw() { return m_db.get(); }
    const std::string& path() const { return m_path; }

private:
    Database(std::unique_ptr<go2cpp::storage::DB> db, std::string path);

    std::unique_ptr<go2cpp::storage::DB> m_db;
    std::string m_path;
};

/// @brief 读整个文本文件（schema.sql）；失败返回空串。
std::string ReadFile(const std::string& path);

/// @brief 全局 DB 写锁（写请求与转码回写串行化）。
///
/// 改造前这把锁在 API dispatch 外层，读请求也被串行化（压测 P99 774.6 ms）。
/// 现在只在「非 GET/HEAD」的写请求与转码队列回写处持有：WAL 只有一个写者，
/// 单条写事务通常 <1 ms，串行化代价远小于让业务层处理 SQLITE_BUSY。
/// 读请求改走 DatabasePool（store/database_pool.h），不再经过本锁。
std::mutex& GlobalDbMutex();

}  // namespace douyin
