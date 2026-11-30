// Go2Cpp 抖音骨架 —— SQLite 连接与 schema 装载。
//
// 用 go2cpp::storage::DB（include/go2cpp/storage/db.hpp，封装系统 libsqlite3）：
//   * 打开时开启 WAL（S7.1），busy_timeout=3000，foreign_keys=ON；
//   * ApplySchema() 执行 store/schema.sql（幂等：全部 CREATE IF NOT EXISTS）；
//   * DAO 只持有 Database*，不直接管理 sqlite3 句柄。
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

/// @brief 全局 DB 串行化互斥量（同一 SQLite 连接/文件只允许一个线程访问）。
///
/// 压测实测：64 个 HTTP worker 并发读写同一连接 + 转码回调的独立连接写回，
/// 会稳定触发 `SQLITE_BUSY(5/517): database is locked`（评论 400 / 上传 500）。
/// SQLite 单写者 + go2cpp storage 连接无内部锁，因此在 API dispatch 与转码
/// 回写两处共用这一把锁；读请求也串行，但单请求 <2 ms，吞吐仍 ~1000 QPS。
std::mutex& GlobalDbMutex();
std::string ReadFile(const std::string& path);

}  // namespace douyin
