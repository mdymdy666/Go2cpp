// Go2Cpp 抖音入口。
//
// 职责：
//   1. --config 读取 config.ini，解析 data_dir / schema_path / static_dir / host / port；
//   2. 打开 SQLite（WAL）、执行 store/schema.sql；
//   3. 注册 server/ 的 13 条 API 路由并打印清单；
//   4. --check 做数据验收（30 用户 / 60 视频 / 全部有声 / 1-5 标签）；
//   5. --serve 启动 HTTP 服务（127.0.0.1:30080）：默认 GmpHttpServer，bento 为回退；
//   6. 默认连接层是 GMP：accept 与每连接都是受管 G，由 Scheduler + hook 承载；
//      --bento 或 DOUYIN_BENTO=1 回退 bento 线程池，--gmp 保留兼容。
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "media/media_pipeline.h"
#include "media/transcode_queue.h"
#include "server/auth.h"
#include "server/bento_adapter.h"
// GMP 连接层：默认连接层；--bento 时回退 bento::HttpServer。
#include "server/gmp_http_server.h"
#include "server/handlers.h"
#include "server/router.h"
#include "store/dao.h"
#include "store/database.h"
#include "store/database_pool.h"

// mcp go2cpp_debug_scheduler 等工具的数据源：DebugServer 的 /debug/* 探针。
#include "go2cpp/debug/debug_server.hpp"

namespace {

struct Config {
    std::string host = "127.0.0.1";
    int port = 30080;
    std::string data_dir = "data";
    std::string schema_path = "store/schema.sql";
    std::string static_dir = "static";
    int workers = 8;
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
    if (values.count("workers") != 0) config.workers = std::stoi(values["workers"]);
    // 相对路径一律相对配置文件所在目录，避免从仓库根启动时找错 data/ 或 static/。
    const std::string base = DirName(path);
    if (!config.data_dir.empty() && config.data_dir.front() != '/' && base != ".") {
        config.data_dir = base + "/" + config.data_dir;
    }
    if (!config.schema_path.empty() && config.schema_path.front() != '/' && base != ".") {
        config.schema_path = base + "/" + config.schema_path;
    }
    if (!config.static_dir.empty() && config.static_dir.front() != '/' && base != ".") {
        config.static_dir = base + "/" + config.static_dir;
    }
    return config;
}

void PrintUsage() {
    std::cout << "用法: douyin [--config <path>] [--data-dir <dir>] [--check] [--serve] "
                 "[--gmp|--bento]\n"
                 "  --config     INI 配置（默认 config.ini）\n"
                 "  --data-dir   覆盖 data 目录\n"
                 "  --check      只做数据验收（SQL 计数 + 音轨标记），不启动服务\n"
                 "  --serve      启动 HTTP 服务（127.0.0.1:30080，Ctrl-C/SIGTERM 退出）\n"
                 "  --gmp        连接层用 GMP（默认；Scheduler + hook），需同时 --serve\n"
                 "  --bento      连接层回退 bento 线程池；--serve 时生效，\n"
                 "               也可用环境变量 DOUYIN_BENTO=1 回退\n";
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
#if defined(__GLIBC__)
    // 压测 RSS 增长主要来自 glibc 每线程 malloc arena（64 worker 线程各自扩堆）。
    // 限制 arena 数量让空闲块集中复用，降低 60s 压测的 RSS 峰值。
    mallopt(M_ARENA_MAX, 4);
#endif
    // 浏览器中止视频/封面连接时，写已关闭 socket 会触发 SIGPIPE（默认 Term，
    // 无 core、无日志）。bento 的 send 已用 MSG_NOSIGNAL，其他写路径仍可能触发；
    // 进程级忽略，让写失败返回 EPIPE 由连接层处理。
    std::signal(SIGPIPE, SIG_IGN);

    // 仅当显式设置 GO2CPP_DEBUG_HTTP_PORT 时启动调试探针（默认 39101；0=禁用）。
    if (std::getenv("GO2CPP_DEBUG_HTTP_PORT") != nullptr) {
        go2cpp::debug::DebugServer::Instance().Start();
    }
    std::string config_path = "config.ini";
    std::string data_override;
    bool check_only = false;
    bool serve = false;
    // 默认连接层是 GMP；--bento 或 DOUYIN_BENTO=1 才回退 bento 线程池。
    bool use_gmp = true;
    [[maybe_unused]] bool gmp_explicit = false;
    if (const char* env = std::getenv("DOUYIN_GMP")) {
        const std::string value = env;
        use_gmp = value == "1" || value == "true" || value == "TRUE";
    }
    if (const char* env = std::getenv("DOUYIN_BENTO")) {
        const std::string value = env;
        if (value == "1" || value == "true" || value == "TRUE") {
            use_gmp = false;
        }
    }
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
        } else if (arg == "--serve") {
            serve = true;
        } else if (arg == "--gmp") {
            use_gmp = true;
            gmp_explicit = true;
        } else if (arg == "--bento") {
            use_gmp = false;
        } else {
            std::cerr << "未知参数: " << arg << '\n';
            PrintUsage();
            return 2;
        }
    }

#if !defined(DOUYIN_HAVE_GMP_HTTP)
    if (gmp_explicit) {
        std::cerr << "本构建未启用 GMP HTTP 连接层（需要 go2cpp_network / go2cpp_io / "
                     "go2cpp_scheduler）\n";
        return 2;
    }
    if (use_gmp) {
        // 默认 GMP 但本构建未编入连接层：回退 bento，保证老构建仍能 --serve。
        std::cerr << "本构建未启用 GMP HTTP 连接层，回退 bento\n";
        use_gmp = false;
    }
#endif

    Config config = LoadConfig(config_path);
    if (!data_override.empty()) {
        config.data_dir = data_override;
    }
    if (config.port <= 0 || config.port > 65535) {
        std::cerr << "端口非法: " << config.port << "（期望 1..65535）\n";
        return 2;
    }
    std::cout << "douyin 骨架: host=" << config.host << " port=" << config.port
              << " data=" << config.data_dir << " schema=" << config.schema_path
              << " static=" << config.static_dir << '\n';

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
    std::string auth_secret = "douyin-dev-secret-change-me";
    if (const char* env = std::getenv("DOUYIN_AUTH_SECRET")) {
        auth_secret = env;
    }
    douyin::AuthService::Options auth_options;
    auth_options.secret = auth_secret;
    douyin::AuthService auth(auth_options);
    // 有界转码队列（S6.3）：独立 SQLite 连接，避免与 HTTP worker 竞争同一连接。
    std::unique_ptr<douyin::TranscodeQueue> transcode_queue;
    std::unique_ptr<douyin::Database> queue_db;
    std::unique_ptr<douyin::Dao> queue_dao;
    std::mutex queue_db_mutex;
#if defined(DOUYIN_HAVE_BENTO_HTTP)
    if (serve) {
        std::string queue_db_error;
        queue_db = douyin::Database::Open(config.data_dir + "/douyin.db", &queue_db_error);
        if (!queue_db) {
            std::cerr << "转码队列独立连接打开失败（回退同步 pending）: "
                      << queue_db_error << '\n';
        } else {
            queue_dao = std::make_unique<douyin::Dao>(*queue_db);
            douyin::TranscodeQueue::Options queue_options;
            queue_options.media_dir = config.data_dir + "/media";
            douyin::Dao* completion_dao = queue_dao.get();
            transcode_queue = std::make_unique<douyin::TranscodeQueue>(
                queue_options,
                [completion_dao, &queue_db_mutex](const douyin::TranscodeJob& job,
                                                  const douyin::TranscodeTask& task) {
                    std::lock_guard<std::mutex> lock(douyin::GlobalDbMutex());
                    // 独立连接与 HTTP 写者可能撞 SQLITE_BUSY：短退避重试。
                    for (int attempt = 0; attempt < 5; ++attempt) {
                        bool ok = true;
                        if (task.state == douyin::TranscodeState::Done) {
                            ok = completion_dao->ApplyTranscodedMedia(
                                job.video_id, "media/" + task.output_relative,
                                "media/" + task.cover_relative, task.duration_ms,
                                task.width, task.height, task.has_audio,
                                task.audio_codec);
                        } else if (task.state == douyin::TranscodeState::Failed) {
                            ok = completion_dao->UpdateVideoTranscode(
                                job.video_id, "failed", task.error);
                        }
                        if (ok) {
                            break;
                        }
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(50 * (attempt + 1)));
                    }
                });
            std::cout << "转码队列: workers=4 max_queued=16（独立 DB 连接）\n";
        }
    }
#endif
    // 读连接池（并发 P1）：GET/HEAD 每请求独占一个独立 sqlite3 连接，
    // WAL 允许多读并发；写请求仍走主连接 + GlobalDbMutex。
    std::unique_ptr<douyin::DatabasePool> pool;
    {
        const std::size_t pool_size =
            config.workers <= 0
                ? 4
                : std::min<std::size_t>(8, std::max<std::size_t>(4, config.workers / 4));
        std::string pool_error;
        pool = douyin::DatabasePool::Open(config.data_dir + "/douyin.db", pool_size,
                                          &pool_error);
        if (pool) {
            std::cout << "读连接池: " << pool->size()
                      << " 条（每连接 WAL + cache 512 KiB）\n";
        } else {
            std::cerr << "读连接池打开失败（读回退全局写锁）: " << pool_error << '\n';
        }
    }
    douyin::Api api(dao, auth, config.data_dir, transcode_queue.get(), pool.get());
    api.Register(router);
    std::cout << "已注册路由 " << router.size() << " 条:\n" << router.Describe();

    if (check_only) {
        const bool ok = CheckData(*db);
        std::cout << (ok ? "结果: PASS" : "结果: FAIL") << '\n';
        return ok ? 0 : 1;
    }

#if defined(DOUYIN_HAVE_BENTO_HTTP) || defined(DOUYIN_HAVE_GMP_HTTP)
    if (serve) {
        douyin::ServerConfig server_config;
        server_config.host = config.host;
        server_config.port = static_cast<std::uint16_t>(config.port);
        server_config.static_dir = config.static_dir;
        server_config.media_dir = config.data_dir + "/media";
        server_config.worker_threads = config.workers > 0
                                           ? static_cast<std::size_t>(config.workers)
                                           : 8;
        server_config.pool = pool.get();
        std::string serve_error;
        int code = 0;
#if defined(DOUYIN_HAVE_GMP_HTTP)
        if (use_gmp) {
            std::cout << "HTTP 连接层: GMP（Scheduler + hook）\n";
            douyin::GmpHttpServer gmp_server(server_config, router);
            code = gmp_server.Serve(&serve_error);
            if (transcode_queue) {
                transcode_queue->Stop();
            }
            if (code != 0) {
                std::cerr << "GMP HTTP 启动失败: " << serve_error << '\n';
            }
            return code;
        }
#endif
#if defined(DOUYIN_HAVE_BENTO_HTTP)
        std::cout << "HTTP 连接层: bento（线程池）\n";
        code = douyin::Serve(server_config, router, &serve_error);
#else
        std::cerr << "本构建未启用 go2cpp_bento_http：请用顶层 "
                     "-DGO2CPP_WITH_BENTO=ON 重新构建（见 README「构建与启动」）\n";
        code = 1;
#endif
        if (transcode_queue) {
            transcode_queue->Stop();
        }
        if (code != 0) {
            std::cerr << "HTTP 启动失败: " << serve_error << '\n';
        }
        return code;
    }
#else
    if (serve) {
        std::cerr << "本构建未启用 HTTP（需要 -DGO2CPP_WITH_BENTO=ON 或 go2cpp_network）\n";
        return 1;
    }
#endif

    std::cout << "HTTP 监听未启用：加 --serve 启动（默认 127.0.0.1:" << config.port
              << "）\n";
    return 0;
}
