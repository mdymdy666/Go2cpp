#pragma once

/**
 * @file demo_state.hpp
 * @brief demo 04 的运行状态仓库：卡片注册、单 worker 队列、JSON 快照、公网探测。
 *
 * @details 线程模型：
 *
 *          ```text
 *          HTTP 线程 ──RequestRun()──► 互斥队列 ◄──worker 线程（串行执行卡片）
 *              │                           │
 *              └────SnapshotJson()─────────┘（读锁内拷贝）
 *          ```
 *
 *          - 所有卡片串行执行：NAT 探测与 TURN 都会临时绑定端口，并发跑会
 *            互相抢端口，也会让「一键全跑」的结果难以阅读；
 *          - HTTP 只触发/读取，不执行实验，所以 500 ms 轮询永远不会被
 *            一次 5 秒的探测阻塞；
 *          - 卡片通过 `CardSink` 增量写日志，UI 能看到每一步，而不是等
 *            整张卡跑完才刷新。
 *
 * @author go2cpp demo suite
 * @date 2026-12-04
 * @copyright MIT License
 */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "demo_types.hpp"

namespace demo04 {

class CardSinkImpl;

class DemoState final {
public:
    DemoState();
    ~DemoState();

    DemoState(const DemoState&) = delete;
    DemoState& operator=(const DemoState&) = delete;

    /// 启动 worker 线程（幂等）。
    void Start();
    /// 停止 worker 并 join；幂等。
    void Stop();

    /// HTTP 监听端口（只影响快照中的展示字段）。
    void SetPort(std::uint16_t port);

    /// 静态卡片列表（顺序 = UI 顺序）。
    std::vector<CardDescriptor> Cards() const;

    /// 请求运行一张卡；成功入队返回 true，未知 id / 已在队列返回 false。
    bool RequestRun(const std::string& id, std::string* error);

    /// 一键全跑：把所有未在队列/未运行的卡片按 UI 顺序入队。
    void RequestRunAll();

    /// 清空结果与日志；正在运行的卡片不受影响。
    void Reset();

    /// 对生产 TCP ICE 端口做一次只读连通性探测（同步，最长 2 s）。
    PublicProbeResult RunPublicProbe();

    /// 生成完整状态 JSON（线程安全）。
    std::string SnapshotJson() const;

    /// 当前是否有卡片在运行。
    bool Busy() const;

private:
    friend class CardSinkImpl;

    void WorkerLoop();
    void ExecuteCard(const std::string& id, CardSinkImpl& sink);
    bool EnqueueLocked(const std::string& id, std::string* error);
    CardData* FindLocked(const std::string& id);

    mutable std::mutex m_mutex;
    std::vector<CardData> m_cards;
    std::unordered_map<std::string, std::size_t> m_index;
    std::deque<std::string> m_queue;
    std::condition_variable m_cv;
    std::thread m_worker;
    bool m_started = false;
    bool m_stop = false;
    std::string m_current;
    std::int64_t m_created_ms = 0;
    std::uint16_t m_port = 30304;
    std::uint64_t m_revision = 0;
    /// 「一键全跑」触发次数与最近一次触发时刻（供 UI 汇总表展示）。
    std::uint64_t m_run_all_count = 0;
    std::int64_t m_run_all_at_ms = 0;
    PublicProbeResult m_probe;
};

}  // namespace demo04
