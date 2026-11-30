#include "database.h"

#include <fstream>
#include <sstream>
#include <utility>

namespace douyin {

namespace storage = go2cpp::storage;

std::mutex& GlobalDbMutex() {
    static std::mutex mutex;
    return mutex;
}

std::string ReadFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

Database::Database(std::unique_ptr<storage::DB> db, std::string path)
    : m_db(std::move(db)), m_path(std::move(path)) {}

Database::~Database() = default;

std::unique_ptr<Database> Database::Open(const std::string& path, std::string* error) {
    auto opened = storage::DB::Open(path);
    if (!opened) {
        if (error != nullptr) {
            *error = "打开数据库失败: " + opened.Err().ToString();
        }
        return nullptr;
    }
    auto db = std::move(opened).Value();
    if (const auto mode = db->SetJournalMode("WAL"); !mode.ok()) {
        if (error != nullptr) {
            *error = "切换 WAL 失败: " + mode.ToString();
        }
        return nullptr;
    }
    (void)db->Exec("PRAGMA busy_timeout=5000");
    // WAL 下 NORMAL 不需要每次提交 fsync，崩溃最多丢最后几个事务，不会损坏库。
    (void)db->Exec("PRAGMA synchronous=NORMAL");
    // 每连接页缓存 512 KiB（负值 = KiB）；读命中主要靠 OS 页缓存，控制 RSS。
    (void)db->Exec("PRAGMA cache_size=-512");
    if (auto pragma = db->Exec("PRAGMA foreign_keys=ON"); !pragma) {
        if (error != nullptr) {
            *error = "开启 foreign_keys 失败: " + pragma.Err().ToString();
        }
        return nullptr;
    }
    return std::unique_ptr<Database>(new Database(std::move(db), path));
}

bool Database::ApplySchema(const std::string& schema_path, std::string* error) {
    const std::string sql = ReadFile(schema_path);
    if (sql.empty()) {
        if (error != nullptr) {
            *error = "schema 文件为空或不可读: " + schema_path;
        }
        return false;
    }
    if (auto result = m_db->Exec(sql); !result) {
        if (error != nullptr) {
            *error = "执行 schema 失败: " + result.Err().ToString();
        }
        return false;
    }
    return true;
}

bool Database::Exec(const std::string& sql, std::string* error) {
    if (auto result = m_db->Exec(sql); !result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    return true;
}

}  // namespace douyin
