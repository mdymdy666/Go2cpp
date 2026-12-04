/**
 * @file net_bench.hpp
 * @brief 网络侧基准：HTTP/1.1 并发矩阵、HTTP/2 回环对比、epoll 探针、公网探针。
 *
 * 每个 `Run*` 都是**阻塞**函数，只应由「已拿到 g_busy 的后台线程」调用；
 * 函数内部负责把进度/结果写进 `AppState`（加锁），不负责生命周期与
 * `EndBench`——那是 handlers.cpp 里 `Start*` 包装的职责。
 */

#pragma once

#include "common.hpp"

#include <cstddef>

namespace demo06 {

/**
 * @brief 跑 HTTP/1.1 并发矩阵：每个并发档分别跑 keep-alive 与 close。
 *
 * @param cfg 压测参数快照（URL 已在启动前通过只读护栏校验）。
 * @note 每个 worker 独占一个 `http::Client`（该类不可跨线程共享）；
 *       keep-alive 走同一实例的连接复用，close 走每请求新连接。
 */
void RunHttp1Matrix(NetConfig cfg);

/**
 * @brief HTTP/2 与 HTTP/1.1 的协议栈对比（内存 Transport，同线程回环）。
 *
 * HTTP/2 侧是真实的 `net::http2::Connection` 客户端 + 服务端，
 * 经 `MemoryTransport` 互相喂字节；HTTP/1.1 侧是基座 `http::Parser`
 * + `Request/Response::to_string()` 的内存序列化/解析。
 * 两侧都不含 TCP 往返，只测协议栈自身开销，UI 会如实标注。
 *
 * @param requests 每种协议的请求数（1..20000）。
 * @param streams  多路复用子实验的并发流数（2..16，含 1 条慢流）。
 * @param body_kb  每条快流的响应体大小（1..16 KiB）。
 * @param slow_kb  慢流响应体大小（1..256 KiB）。
 *
 * 除固定请求数的协议栈回环对比外，还会在**同一个** HTTP/2 连接上开
 * `streams` 条流做「多路复用 vs HTTP/1.1 队头阻塞」对照：慢流排在最前，
 * 统计快请求的平均完成时刻；HTTP/1.1 侧是同一条连接串行。两侧都在内存
 * 回环里跑真实协议栈，不含 TCP，结果可复算。
 */
void RunH2Comparison(std::size_t requests, std::size_t streams,
                     std::size_t body_kb, std::size_t slow_kb);

/**
 * @brief epoll 后端探针：真实创建 `io::IOBackend`，注册一对本地 socket。
 *
 * 每轮从 accept 端写 1 字节，记录 `backend->wait()` 返回就绪的延迟。
 * 不在 epoll 可用的平台上会置 `skipped=true` 并写明原因（不伪造数据）。
 *
 * @param rounds 轮数（1..5000）。
 */
void RunIoProbe(std::size_t rounds);

/**
 * @brief 公网只读 TCP 探针：DialTCP(8.148.80.173:30001) 后立即关闭。
 *
 * 只验证 TCP 可达性与连接延迟；**不发送任何应用层字节**。原因：该端口是
 * TLS，而基座 `http::Client` 只有明文 http:// 入口，无法完成只读 GET——
 * 这一点会写进 `PublicProbe::note` 与 README 的「未做项」。
 */
void RunPublicProbe();

}  // namespace demo06
