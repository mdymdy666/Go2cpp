/**
 * @file history.cpp
 * @brief 调用历史的实现：加锁追加、覆盖最旧、脱敏后序列化。
 */

#include "history.hpp"

#include <algorithm>

namespace demo02 {

std::string SourceName(EntrySource source) {
    switch (source) {
        case EntrySource::kStdio:
            return "stdio";
        case EntrySource::kHttp:
            return "http";
        case EntrySource::kUi:
            return "ui";
        case EntrySource::kClient:
            return "client";
    }
    return "unknown";
}

std::string KindName(EntryKind kind) {
    switch (kind) {
        case EntryKind::kInitialize:
            return "initialize";
        case EntryKind::kToolCall:
            return "tool_call";
        case EntryKind::kError:
            return "error";
        case EntryKind::kLifecycle:
            return "lifecycle";
    }
    return "unknown";
}

History::History(std::size_t capacity, std::string secret)
    : capacity_(capacity == 0U ? 1U : capacity), secret_(std::move(secret)) {}

std::string History::Scrub(std::string text) const {
    if (secret_.empty()) {
        return text;
    }
    const std::string masked = MaskKey(secret_);
    std::size_t pos = 0;
    while ((pos = text.find(secret_, pos)) != std::string::npos) {
        text.replace(pos, secret_.size(), masked);
        pos += masked.size();
    }
    return text;
}

void History::Add(HistoryEntry entry) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entry.id = next_id_++;
        entry.unix_ms = NowUnixMs();
        entry.time = NowStamp();
        entry.arguments = Scrub(OneLine(entry.arguments, 512));
        entry.error = Scrub(OneLine(entry.error, 512));
        entry.preview = Scrub(OneLine(entry.preview, 240));
        entries_.push_back(std::move(entry));
        while (entries_.size() > capacity_) {
            entries_.pop_front();
        }
    }
}

std::vector<HistoryEntry> History::Snapshot(std::size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<HistoryEntry> out;
    const std::size_t take =
        (limit == 0U || limit > entries_.size()) ? entries_.size() : limit;
    out.reserve(take);
    const std::size_t begin = entries_.size() - take;
    for (std::size_t i = begin; i < entries_.size(); ++i) {
        out.push_back(entries_[i]);
    }
    return out;
}

json HistoryEntryToJson(const HistoryEntry& entry) {
    json value = json::object();
    value["id"] = entry.id;
    value["unix_ms"] = entry.unix_ms;
    value["time"] = entry.time;
    value["kind"] = KindName(entry.kind);
    value["source"] = SourceName(entry.source);
    value["tool"] = entry.tool;
    value["arguments"] = entry.arguments;
    value["ok"] = entry.ok;
    value["rpc_code"] = entry.rpc_code;
    value["error"] = entry.error;
    value["elapsed_ms"] = entry.elapsed_ms;
    value["preview"] = entry.preview;
    return value;
}

json History::ToJson(std::size_t limit) const {
    json value = json::object();
    value["entries"] = json::array();
    const auto snapshot = Snapshot(limit);
    for (const auto& entry : snapshot) {
        value["entries"].push_back(HistoryEntryToJson(entry));
    }
    value["total"] = snapshot.size();
    value["capacity"] = capacity_;
    value["next_id"] = next_id();
    return value;
}

std::size_t History::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

void History::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

std::uint64_t History::next_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_id_;
}

}  // namespace demo02
