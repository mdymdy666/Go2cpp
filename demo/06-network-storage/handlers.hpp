/**
 * @file handlers.hpp
 * @brief demo 06 的 HTTP 路由与后台任务启动器。
 *
 * 分层：
 * - `RegisterRoutes()`：把 `/`、`/healthz`、`/api/…` 挂到基座
 *   `http::Server` 的 Router 上；
 * - `Start*()`：校验参数/只读护栏 → `TryBeginBench()` 抢执行权 →
 *   detach 后台线程跑 `net_bench` / `storage_bench` 的阻塞函数。
 *
 * 所有 API 都是 GET（浏览器地址栏可直接复现），返回 `application/json`；
 * 启动失败用 4xx + `{"ok":false,"error":"..."}`，不抛异常。
 */

#pragma once

#include "common.hpp"

namespace go2cpp {
namespace http {
class Server;
}  // namespace http
}  // namespace go2cpp

namespace demo06 {

/// @brief 把 demo 06 的全部路由注册到 server（含 fallback 404）。
void RegisterRoutes(go2cpp::http::Server& server);

/// @brief 启动 HTTP/1.1 并发矩阵（后台线程；已有基准时拒绝）。
bool StartHttp1Matrix(const NetConfig& config);

/// @brief 启动 HTTP/2 回环对比（含多路复用 / 队头阻塞子实验）。
bool StartH2Comparison(std::size_t requests, std::size_t streams,
                       std::size_t body_kb, std::size_t slow_kb);

/// @brief 启动 epoll 探针。
bool StartIoProbe(std::size_t rounds);

/// @brief 启动 SQLite 基准。
bool StartSqliteBench(std::size_t rows);

/// @brief 启动 KV 基准。
bool StartKvBench(std::size_t keys);

/// @brief 启动公网 TCP 探针。
bool StartPublicProbe();

/// @brief 一键全跑：HTTP/1.1 → HTTP/2 → epoll → SQLite → KV。
bool StartRunAll(const NetConfig& config);

/// @brief 清空全部结果与日志；基准运行中拒绝。
bool ResetAll(std::string* error);

}  // namespace demo06
