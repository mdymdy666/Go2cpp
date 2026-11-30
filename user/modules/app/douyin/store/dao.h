// Go2Cpp 抖音骨架 —— DAO（只读查询 + 幂等写）。
//
// 所有 SQL 都显式写列名，不依赖 SELECT *；失败时返回空结果并置 LastError()，
// 不抛异常（与 go2cpp::storage 的错误风格一致）。
//
// 本轮（登录/上传/评论/收藏/已读）新增的方法实现集中在 store/dao_social.cpp，
// 与只读查询/点赞/关注分离，便于审查与回滚。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model/models.h"
#include "store/database.h"

namespace douyin {

struct Counts {
    std::int64_t users = 0;
    std::int64_t videos = 0;
    std::int64_t tags = 0;
    std::int64_t video_tags = 0;
    std::int64_t likes = 0;
    std::int64_t comments = 0;
    std::int64_t follows = 0;
    std::int64_t favorites = 0;
    std::int64_t notifications = 0;
};

/// @brief 用户主页聚合计数（videos/likes 来自其作品，followers/following 来自 follows）。
struct UserStats {
    std::int64_t videos = 0;
    std::int64_t likes = 0;
    std::int64_t followers = 0;
    std::int64_t following = 0;
};

/// @brief 通知分页：items + 未读数（消息页红点）。
struct NotificationPage {
    std::vector<Notification> items;
    std::int64_t unread = 0;
};

/// @brief 上传/草稿入库参数（一次事务写 videos + tags + video_tags + video_uploads）。
struct NewVideo {
    std::int64_t author_id = 0;
    std::string title;
    std::string description;
    std::string video_path;
    std::string cover_path;
    std::int64_t duration_ms = 5000;
    int width = 640;
    int height = 360;
    std::string audio_codec = "aac";
    bool has_audio = true;
    std::string status = "draft";
    std::string transcode_status = "pending";
    std::string original_path;
    std::vector<std::string> tags;
};

/// @brief video_uploads 表的转码状态（S6.3 队列 worker 与 status 路由共用）。
struct VideoTranscodeInfo {
    bool found = false;
    std::int64_t video_id = 0;
    std::string original_path;
    std::string transcode_status = "pending";
    std::string transcode_error;
};

class Dao final {
public:
    explicit Dao(Database& db) : m_db(db) {}

    std::optional<User> FindUserByUsername(std::string_view username);
    std::optional<User> GetUser(std::int64_t id);
    std::vector<User> ListUsers(int limit, int offset);

    std::vector<Tag> ListTags(int limit);

    /// @brief 按 id 倒序分页；before_id<=0 表示第一页。
    std::vector<Video> ListVideos(int limit, std::int64_t before_id);
    /// @brief Feed：published 视频按 created_at 倒序，id 作游标。
    std::vector<Video> ListFeed(int limit, std::int64_t before_id);
    std::optional<Video> GetVideo(std::int64_t id);
    std::vector<Comment> ListComments(std::int64_t video_id, int limit);

    /// @brief 幂等点赞：已存在返回 true 且不重复计数。
    bool AddLike(std::int64_t user_id, std::int64_t video_id);
    /// @brief 幂等关注。
    bool AddFollow(std::int64_t follower_id, std::int64_t followee_id);

    /// @brief 用户主页聚合计数（作品数/获赞/粉丝/关注）。
    UserStats GetUserStats(std::int64_t user_id);
    /// @brief 通知列表（created_at 倒序，id 游标）+ 未读数。
    NotificationPage ListNotifications(std::int64_t user_id, int limit,
                                        std::int64_t before_id);
    Counts Stats();

    // ---- 账号（S9） ----
    /// @brief 按登录名（用户名/手机号/邮箱）查用户 + 密码哈希。
    bool GetAccount(std::string_view account, User* user, std::string* password_hash);
    /// @brief 创建用户；返回新 id（0 = 失败，error 写原因）。
    std::int64_t CreateUser(std::string_view username, std::string_view nickname,
                            std::string_view password_hash, std::string* error);
    /// @brief 昵称是否已被其他用户占用。
    bool NicknameExists(std::string_view nickname, std::int64_t exclude_user_id);
    /// @brief 更新昵称/头像/简介（空串表示不修改）；失败写 error。
    bool UpdateProfile(std::int64_t user_id, std::string_view nickname,
                       std::string_view avatar_path, std::string_view bio,
                       std::string* error);

    // ---- 上传/发布（S4.2） ----
    std::optional<std::int64_t> FindIdempotentVideo(std::string_view scope,
                                                    std::string_view key,
                                                    std::int64_t user_id);
    bool SaveIdempotent(std::string_view scope, std::string_view key,
                        std::int64_t user_id, std::int64_t video_id);
    /// @brief 事务创建视频（含标签与转码状态）；失败返回 nullopt。
    std::optional<Video> CreateVideo(const NewVideo& input, std::string* error);
    /// @brief 发布：仅作者本人、且当前状态为 draft/reviewing；成功后写审核通知。
    std::optional<Video> PublishVideo(std::int64_t video_id, std::int64_t author_id,
                                      std::string* error);
    bool VideoExists(std::int64_t video_id);

    // ---- 转码状态（S6.3 异步队列） ----
    /// @brief 读 video_uploads 的转码状态；不存在时 found=false。
    VideoTranscodeInfo GetVideoTranscode(std::int64_t video_id);
    /// @brief 只更新转码状态/错误（队列 worker 用）；失败返回 false。
    bool UpdateVideoTranscode(std::int64_t video_id, std::string_view status,
                              std::string_view error);
    /// @brief 转码成功：更新 videos 的路径/时长/分辨率/音轨，并标记 done。
    bool ApplyTranscodedMedia(std::int64_t video_id, std::string_view video_path,
                              std::string_view cover_path, std::int64_t duration_ms,
                              int width, int height, bool has_audio,
                              std::string_view audio_codec);

    // ---- 评论（S4.1） ----
    /// @brief 新增评论/回复；校验视频与父评论；计数 + 通知作者。
    std::optional<Comment> AddComment(std::int64_t video_id, std::int64_t user_id,
                                      std::int64_t parent_id, std::string_view content,
                                      std::string* error);
    /// @brief 60 秒内同用户同视频同内容的评论（幂等去重）。
    std::optional<Comment> FindRecentComment(std::int64_t video_id, std::int64_t user_id,
                                             std::string_view content, int within_seconds);

    // ---- 收藏（S4.1） ----
    bool AddFavorite(std::int64_t user_id, std::int64_t video_id, bool* created,
                     std::string* error);
    bool RemoveFavorite(std::int64_t user_id, std::int64_t video_id, bool* removed,
                        std::string* error);
    bool IsFavorited(std::int64_t user_id, std::int64_t video_id);
    std::vector<Video> ListFavorites(std::int64_t user_id, int limit,
                                     std::int64_t before_id);

    // ---- 通知已读 ----
    bool MarkNotificationRead(std::int64_t notification_id, std::int64_t user_id);
    int MarkAllNotificationsRead(std::int64_t user_id);
    std::int64_t UnreadNotifications(std::int64_t user_id);

    /// @brief 写一条通知（评论/收藏/审核用）；失败返回 false。
    bool AddNotification(std::int64_t user_id, std::string_view type,
                         std::int64_t actor_id, std::int64_t video_id,
                         std::string_view content);

    const std::string& LastError() const { return m_last_error; }

private:
    std::vector<std::string> LoadTags(std::int64_t video_id);
    std::optional<Comment> GetComment(std::int64_t comment_id);

    Database& m_db;
    std::string m_last_error;
};

}  // namespace douyin
