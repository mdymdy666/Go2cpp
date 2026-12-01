// Go2Cpp 抖音骨架 —— 数据模型与 JSON 序列化。
//
// 字段与 store/schema.sql 一一对应；JSON 输出给 server/handlers.cpp 直接拼响应。
// 不依赖 reflect 库：手写转义 + 固定字段顺序，便于 UI 与测试断言。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace douyin {

struct User {
    std::int64_t id = 0;
    std::string username;
    std::string nickname;
    std::string avatar_path;
    std::string bio;
    std::int64_t created_at = 0;
    std::string status = "active";
};

// ---------------- 视频时长策略（2026-11-30） ----------------
// 真实抖音（调研见 README「视频时长策略」）：普通用户短视频 15–60 秒；
// 创作者长视频 1–15 分钟（部分 30 分钟）；PC 创作平台最长 60 分钟。
// 本实现采取「短视频 ≤60 秒，长视频 1–60 分钟，超过 60 分钟拒绝上传」的简化规则：
//   * 上限是硬拒绝（HTTP 400 video_too_long），不是截断/转码；
//   * 分类只做展示标签，不改变播放与转码流程。
constexpr std::int64_t MAX_VIDEO_DURATION_MS = 60LL * 60 * 1000;  // 60 分钟
constexpr std::int64_t SHORT_VIDEO_MAX_MS = 60LL * 1000;          // 60 秒

/// @brief 按时长归类：≤60 秒 = "short"，其余 = "long"。
/// 调用方保证 duration_ms 已通过 MAX_VIDEO_DURATION_MS 校验。
inline std::string VideoKindForDuration(std::int64_t duration_ms) {
    return duration_ms <= SHORT_VIDEO_MAX_MS ? "short" : "long";
}

struct Video {
    std::int64_t id = 0;
    std::int64_t author_id = 0;
    std::string author_nickname;
    std::string title;
    std::string description;
    std::string video_path;
    std::string cover_path;
    std::int64_t duration_ms = 0;
    /// @brief "short"（≤60 秒）/ "long"（1–60 分钟），由 duration_ms 推导后落库。
    std::string kind = "short";
    int width = 0;
    int height = 0;
    std::string audio_codec;
    bool has_audio = false;
    std::string status;
    std::int64_t like_count = 0;
    std::int64_t comment_count = 0;
    std::int64_t favorite_count = 0;
    std::int64_t share_count = 0;
    std::int64_t play_count = 0;
    std::int64_t created_at = 0;
    std::vector<std::string> tags;
};

struct Tag {
    std::int64_t id = 0;
    std::string name;
    std::int64_t video_count = 0;
};

struct Comment {
    std::int64_t id = 0;
    std::int64_t video_id = 0;
    std::int64_t user_id = 0;
    std::string user_nickname;
    std::int64_t parent_id = 0;  ///< 0 表示一级评论（DB 里是 NULL）
    std::string parent_user;     ///< 父评论作者昵称（空 = 父评论不在结果集内）
    std::string parent_content_preview;  ///< 父评论前 20 字（可为空）
    std::string content;
    std::int64_t like_count = 0;
    bool liked = false;  ///< 当前查看者是否点过赞（评论点赞，2026-11-30）
    std::int64_t created_at = 0;
};

struct Notification {
    std::int64_t id = 0;
    std::string type;
    std::string content;
    /// P3-3：通知目标（DB 已有列，此前未暴露给前端）；0 表示无目标。
    std::int64_t video_id = 0;
    std::int64_t actor_id = 0;
    /// BUG-10：触发者昵称（历史通知正文缺少主语时由前端补显）。
    std::string actor;
    bool is_read = false;
    std::int64_t created_at = 0;
};

/// @brief JSON 字符串转义（只处理必须转义的控制字符与引号/反斜杠）。
inline std::string JsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    out += "\\u00";
                    const char* hex = "0123456789abcdef";
                    out += hex[(ch >> 4) & 0xF];
                    out += hex[ch & 0xF];
                } else {
                    out += ch;
                }
        }
    }
    return out;
}

inline std::string ToJson(const User& user) {
    std::string json = "{\"id\":" + std::to_string(user.id) +
                       ",\"username\":\"" + JsonEscape(user.username) +
                       "\",\"nickname\":\"" + JsonEscape(user.nickname) +
                       "\",\"avatar\":\"" + JsonEscape(user.avatar_path) +
                       "\",\"bio\":\"" + JsonEscape(user.bio) +
                       "\",\"created_at\":" + std::to_string(user.created_at) +
                       ",\"status\":\"" + JsonEscape(user.status) + "\"}";
    return json;
}

inline std::string ToJson(const Tag& tag) {
    return "{\"id\":" + std::to_string(tag.id) + ",\"name\":\"" +
           JsonEscape(tag.name) + "\",\"video_count\":" +
           std::to_string(tag.video_count) + "}";
}

inline std::string ToJson(const Video& video) {
    std::string tags = "[";
    for (std::size_t i = 0; i < video.tags.size(); ++i) {
        if (i != 0) tags += ',';
        tags += "\"" + JsonEscape(video.tags[i]) + "\"";
    }
    tags += ']';
    return "{\"id\":" + std::to_string(video.id) +
           ",\"author_id\":" + std::to_string(video.author_id) +
           ",\"author\":\"" + JsonEscape(video.author_nickname) +
           "\",\"title\":\"" + JsonEscape(video.title) +
           "\",\"description\":\"" + JsonEscape(video.description) +
           "\",\"video\":\"" + JsonEscape(video.video_path) +
           "\",\"cover\":\"" + JsonEscape(video.cover_path) +
           "\",\"duration_ms\":" + std::to_string(video.duration_ms) +
           ",\"kind\":\"" + JsonEscape(video.kind) + "\"" +
           ",\"width\":" + std::to_string(video.width) +
           ",\"height\":" + std::to_string(video.height) +
           ",\"audio_codec\":\"" + JsonEscape(video.audio_codec) +
           "\",\"has_audio\":" + (video.has_audio ? "true" : "false") +
           ",\"tags\":" + tags +
           ",\"like_count\":" + std::to_string(video.like_count) +
           ",\"comment_count\":" + std::to_string(video.comment_count) +
           ",\"favorite_count\":" + std::to_string(video.favorite_count) +
           ",\"share_count\":" + std::to_string(video.share_count) +
           ",\"play_count\":" + std::to_string(video.play_count) +
           ",\"created_at\":" + std::to_string(video.created_at) + "}";
}

inline std::string ToJson(const Comment& comment) {
    return "{\"id\":" + std::to_string(comment.id) +
           ",\"video_id\":" + std::to_string(comment.video_id) +
           ",\"user_id\":" + std::to_string(comment.user_id) +
           ",\"user\":\"" + JsonEscape(comment.user_nickname) +
           "\",\"parent_id\":" + std::to_string(comment.parent_id) +
           ",\"parent_user\":\"" + JsonEscape(comment.parent_user) +
           "\",\"parent_content_preview\":\"" +
           JsonEscape(comment.parent_content_preview) +
           "\",\"content\":\"" + JsonEscape(comment.content) +
           "\",\"like_count\":" + std::to_string(comment.like_count) +
           ",\"liked\":" + (comment.liked ? "true" : "false") +
           ",\"created_at\":" + std::to_string(comment.created_at) + "}";
}

inline std::string ToJson(const Notification& item) {
    // P3-3：无目标时输出 null（前端 Number(null) -> 0，只标记已读不跳转）。
    const std::string video_id = item.video_id > 0
                                      ? std::to_string(item.video_id)
                                      : std::string("null");
    const std::string actor_id = item.actor_id > 0
                                      ? std::to_string(item.actor_id)
                                      : std::string("null");
    return "{\"id\":" + std::to_string(item.id) + ",\"type\":\"" +
           JsonEscape(item.type) + "\",\"content\":\"" + JsonEscape(item.content) +
           "\",\"actor\":\"" + JsonEscape(item.actor) +
           "\",\"video_id\":" + video_id +
           ",\"actor_id\":" + actor_id +
           ",\"is_read\":" + (item.is_read ? "true" : "false") +
           ",\"created_at\":" + std::to_string(item.created_at) + "}";
}

}  // namespace douyin
