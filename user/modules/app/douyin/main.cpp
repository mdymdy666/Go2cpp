// Go2Cpp 抖音骨架入口。
//
// 本轮（骨架 + 数据）职责：
//   1. --config 读取 config.ini，解析 data_dir / schema / host / port；
//   2. 打开 SQLite（WAL）、执行 store/schema.sql；
//   3. 注册 server/ 的路由并打印清单；
//   4. --check 做数据验收（30 用户 / 60 视频 / 全部有声 / 1-5 标签）。
// HTTP 监听在下一轮接入 go2cpp::bento::HttpServer（见 README「接入 HTTP」），
// 本轮不启动端口，避免「看起来在跑、实际没接线」的假象。
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "media/media_pipeline.h"
#include "server/handlers.h"
#include "server/router.h"
#include "store/dao.h"
#include "store/database.h"

namespace {

struct Config {
    std::string host = "127.0.0.1";
    int port = 30080;
    std::string data_dir = "data";
    std::string schema_path = "store/schema.sql";
    std::string static_dir = "static";
};

std::string Trim(std::string text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

std::string DirName(const std::string& path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

Config LoadConfig(const std::string& path) {
    Config config;
    std::ifstream input(path);
    if (!input) {
        std::cerr << "配置不可读，使用默认值: " << path << '\n';
        return config;
    }
    std::map<std::string, std::string> values;
    std::string line;
    while (std::getline(input, line)) {
        line = Trim(line);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        values[Trim(line.substr(0, eq))] = Trim(line.substr(eq + 1));
    }
    if (values.count("host") != 0) config.host = values["host"];
    if (values.count("port") != 0) config.port = std::stoi(values["port"]);
    if (values.count("data_dir") != 0) config.data_dir = values["data_dir"];
    if (values.count("schema_path") != 0) config.schema_path = values["schema_path"];
    if (values.count("static_dir") != 0) config.static_dir = values["static_dir"];
    // 相对路径一律相对配置文件所在目录，避免从仓库根启动时找错 data/。
    const std::string base = DirName(path);
    if (!config.data_dir.empty() && config.data_dir.front() != '/' && base != ".") {
        config.data_dir = base + "/" + config.data_dir;
    }
    if (!config.schema_path.empty() && config.schema_path.front() != '/' && base != ".") {
        config.schema_path = base + "/" + config.schema_path;
    }
    return config;
}

void PrintUsage() {
    std::cout << "用法: douyin [--config <path>] [--data-dir <dir>] [--check]\n"
                 "  --config     INI 配置（默认 config.ini）\n"
                 "  --data-dir   覆盖 data 目录\n"
                 "  --check      只做数据验收（SQL 计数 + 音轨标记），不启动服务\n";
}

bool CheckData(douyin::Database& db) {
    using go2cpp::storage::Rows;
    bool ok = true;
    struct Check {
        const char* sql;
        std::int64_t expect;
        const char* label;
    };
    const Check checks[] = {
        {"SELECT COUNT(*) FROM users", 30, "users=30"},
        {"SELECT COUNT(*) FROM videos", 60, "videos=60"},
        {"SELECT COUNT(*) FROM videos WHERE has_audio=1 AND audio_codec='aac'", 60,
         "60 视频全部 AAC 音轨"},
        {"SELECT COUNT(*) FROM tags", 20, "tags>=20"},  // 用 >= 在下方单独判断
    };
    for (std::size_t i = 0; i < 4; ++i) {
        auto result = db.raw()->Query(checks[i].sql);
        if (!result) {
            std::cout << "FAIL " << checks[i].label << ": " << result.Err().ToString() << '\n';
            ok = false;
            continue;
        }
        auto rows = std::move(result).Value();
        const std::int64_t value = rows.Next() ? rows.Int64(0) : 0;
        const bool pass = (i == 3) ? value >= checks[i].expect : value == checks[i].expect;
        std::cout << (pass ? "PASS " : "FAIL ") << checks[i].label << " => " << value << '\n';
        ok = ok && pass;
    }
    auto bad = db.raw()->Query(
        "SELECT COUNT(*) FROM (SELECT v.id FROM videos v LEFT JOIN video_tags vt "
        "ON vt.video_id=v.id GROUP BY v.id HAVING COUNT(vt.tag_id) < 1 "
        "OR COUNT(vt.tag_id) > 5)");
    if (!bad) {
        std::cout << "FAIL 标签数检查: " << bad.Err().ToString() << '\n';
        ok = false;
    } else {
        auto rows = std::move(bad).Value();
        const std::int64_t value = rows.Next() ? rows.Int64(0) : 0;
        std::cout << (value == 0 ? "PASS " : "FAIL ") << "视频标签数 1..5 => 越界 "
                  << value << '\n';
        ok = ok && value == 0;
    }
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    std::string config_path = "config.ini";
    std::string data_override;
    bool check_only = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        }
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--data-dir" && i + 1 < argc) {
            data_override = argv[++i];
        } else if (arg == "--check") {
            check_only = true;
        } else {
            std::cerr << "未知参数: " << arg << '\n';
            PrintUsage();
            return 2;
        }
    }

    Config config = LoadConfig(config_path);
    if (!data_override.empty()) {
        config.data_dir = data_override;
    }
    std::cout << "douyin 骨架: host=" << config.host << " port=" << config.port
              << " data=" << config.data_dir << " schema=" << config.schema_path << '\n';

    std::string error;
    auto db = douyin::Database::Open(config.data_dir + "/douyin.db", &error);
    if (!db) {
        std::cerr << "启动失败: " << error << '\n';
        return 1;
    }
    if (!db->ApplySchema(config.schema_path, &error)) {
        std::cerr << "应用 schema 失败: " << error << '\n';
        return 1;
    }

    douyin::Dao dao(*db);
    const douyin::Counts counts = dao.Stats();
    if (!dao.LastError().empty()) {
        std::cerr << "统计查询失败: " << dao.LastError() << '\n';
    }
    std::cout << "数据: users=" << counts.users << " videos=" << counts.videos
              << " tags=" << counts.tags << " likes=" << counts.likes
              << " comments=" << counts.comments << '\n';

    douyin::Router router;
    douyin::Api api(dao, config.data_dir);
    api.Register(router);
    std::cout << "已注册路由 " << router.size() << " 条:\n" << router.Describe();

    if (check_only) {
        const bool ok = CheckData(*db);
        std::cout << (ok ? "结果: PASS" : "结果: FAIL") << '\n';
        return ok ? 0 : 1;
    }

    std::cout << "HTTP 监听未启用：本轮为数据/路由骨架，接入方式见 README「接入 HTTP」\n";
    return 0;
}
