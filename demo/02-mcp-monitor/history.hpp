/**
 * @file history.hpp
 * @brief MCP 调用历史：环形缓冲 + JSON 视图，供 Web UI 的「调用历史表」使用。
 *
 * ## 为什么单独一层
 * MCP server 的审计记录与 Web UI 的历史表是同一份数据：agent 通过 stdio 调用、
 * 浏览器通过 `/api/call` 调用，都必须出现在同一时间线上。把环形缓冲独立出来，
 * 既避免 server/HTTP 各自持有一份，也让「清空历史」只有一个入口。
 *
 * ## 安全边界
 * 历史条目**不保存 API key**：参数在写入前已经过 `RedactJson`，key 字段只留掩码。
 * 这条约束在 `Add` 内再兜底一次，防止调用方忘记脱敏。
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "common.hpp"

namespace demo02 {

/// 历史条目的来源：区分 agent / 浏览器 / 错误演示。
enum class EntrySource : std::uint8_t {
    kStdio = 0,   ///< agent 通过 stdio 调用
    kHttp = 1,    ///< 浏览器 / curl 通过 30302 调用
    kUi = 2,      ///< Web UI 自身的错误演示按钮
    kClient = 3,  ///< demo 自带 agent 客户端（--client 模式）
};

/// 历史条目类型：连接、工具调用、错误。
enum class EntryKind : std::uint8_t {
    kInitialize = 0,  ///< initialize 握手
    kToolCall = 1,    ///< tools/call
    kError = 2,       ///< 被拒绝的请求（错误 key / 白名单 / 未知工具）
    kLifecycle = 3,   ///< 服务启动/停止等生命周期事件
};

/// @brief 把来源枚举转成短字符串（JSON / UI 用）。
std::string SourceName(EntrySource source);

/// @brief 把类型枚举转成短字符串。
std::string KindName(EntryKind kind);

/// @brief 一条历史记录。
struct HistoryEntry {
    std::uint64_t id{0};             ///< 单调递增 id
    std::int64_t unix_ms{0};         ///< Unix 毫秒时间戳
    std::string time;                ///< `HH:MM:SS.mmm`
    EntryKind kind{EntryKind::kToolCall};
    EntrySource source{EntrySource::kHttp};
    std::string tool;                ///< 工具名；initialize 为 "initialize"
    std::string arguments;           ///< 已脱敏的参数摘要（单行，≤512 字符）
    bool ok{false};                  ///< 是否成功
    int rpc_code{0};                 ///< JSON-RPC 错误码；0 表示无错误
    std::string error;               ///< 错误文本（≤512 字符）
    std::int64_t elapsed_ms{0};      ///< 耗时
    std::string preview;             ///< 结果摘要（≤240 字符）
};

/**
 * @brief 线程安全的历史环形缓冲。
 *
 * 容量满后覆盖最旧条目；`Snapshot()` 按时间正序返回（旧→新），UI 自己倒序展示。
 */
class History {
public:
    /// @param capacity 最大保留条数（默认 200，足够 UI 展示与排查）
    /// @param secret 真实 API key；非空时 Add() 会把条目里任何明文 key 替换成掩码
    explicit History(std::size_t capacity = 200, std::string secret = {});

    /// @brief 追加一条；`id` 与 `time` 若为空由本函数补齐，参数自动二次脱敏。
    void Add(HistoryEntry entry);

    /// @brief 取最近 `limit` 条（按时间正序）。limit=0 表示全部。
    std::vector<HistoryEntry> Snapshot(std::size_t limit = 0) const;

    /// @brief 序列化为 `{"entries":[...], "total":N, "capacity":M}`。
    json ToJson(std::size_t limit = 0) const;

    /// @brief 当前条数。
    std::size_t size() const;

    /// @brief 清空。
    void Clear();

    /// @brief 下一个 id（自身也单调递增，清空后继续）。
    std::uint64_t next_id() const;

private:
    /// 把字符串里的明文 key 替换成掩码（防御性兜底）。
    std::string Scrub(std::string text) const;

    mutable std::mutex mutex_;
    std::deque<HistoryEntry> entries_;
    std::size_t capacity_;
    std::string secret_;
    std::uint64_t next_id_{1};
};

/// @brief 单条历史的 JSON 编码（供 ToJson 与审计日志复用）。
json HistoryEntryToJson(const HistoryEntry& entry);

}  // namespace demo02
