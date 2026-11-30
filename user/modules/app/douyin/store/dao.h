// Go2Cpp 抖音骨架 —— DAO（只读查询 + 幂等写）。
//
// 所有 SQL 都显式写列名，不依赖 SELECT *；失败时返回空结果并置 LastError()，
// 不抛异常（与 go2cpp::storage 的错误风格一致）。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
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

    const std::string& LastError() const { return m_last_error; }

private:
    std::vector<std::string> LoadTags(std::int64_t video_id);

    Database& m_db;
    std::string m_last_error;
};

}  // namespace douyin
