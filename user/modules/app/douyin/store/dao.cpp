#include "store/dao.h"

#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "server/security.h"

namespace douyin {

namespace storage = go2cpp::storage;

namespace {

constexpr const char* kUserColumns =
    "id, username, nickname, avatar_path, bio, created_at, status";

constexpr const char* kVideoColumns =
    "v.id, v.author_id, u.nickname, v.title, v.description, v.video_path, "
    "v.cover_path, v.duration_ms, v.width, v.height, v.audio_codec, v.has_audio, "
    "v.status, v.like_count, v.comment_count, v.favorite_count, v.share_count, "
    "v.play_count, v.created_at, v.kind";

User ReadUser(const storage::Rows& row) {
    User user;
    user.id = row.Int64(0);
    user.username = row.Text(1);
    user.nickname = row.Text(2);
    user.avatar_path = row.Text(3);
    user.bio = row.Text(4);
    user.created_at = row.Int64(5);
    user.status = row.Text(6);
    return user;
}

Video ReadVideo(const storage::Rows& row) {
    Video video;
    video.id = row.Int64(0);
    video.author_id = row.Int64(1);
    video.author_nickname = row.Text(2);
    video.title = row.Text(3);
    video.description = row.Text(4);
    video.video_path = row.Text(5);
    video.cover_path = row.Text(6);
    video.duration_ms = row.Int64(7);
    video.width = static_cast<int>(row.Int64(8));
    video.height = static_cast<int>(row.Int64(9));
    video.audio_codec = row.Text(10);
    video.has_audio = row.Int64(11) != 0;
    video.status = row.Text(12);
    video.like_count = row.Int64(13);
    video.comment_count = row.Int64(14);
    video.favorite_count = row.Int64(15);
    video.share_count = row.Int64(16);
    video.play_count = row.Int64(17);
    video.created_at = row.Int64(18);
    video.kind = row.Text(19);
    if (video.kind.empty()) {
        video.kind = VideoKindForDuration(video.duration_ms);
    }
    return video;
}

}  // namespace

std::vector<std::string> Dao::LoadTags(std::int64_t video_id) {
    std::vector<std::string> tags;
    auto result = m_db.raw()->Query(
        "SELECT t.name FROM video_tags vt JOIN tags t ON t.id = vt.tag_id "
        "WHERE vt.video_id = ? ORDER BY t.id",
        video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return tags;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        tags.push_back(rows.Text(0));
    }
    return tags;
}

std::optional<User> Dao::FindUserByUsername(std::string_view username) {
    auto result = m_db.raw()->Query(
        "SELECT id, username, nickname, avatar_path, bio, created_at, status "
        "FROM users WHERE username = ?",
        std::string(username));
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return ReadUser(rows);
}

std::optional<User> Dao::GetUser(std::int64_t id) {
    auto result = m_db.raw()->Query(
        "SELECT id, username, nickname, avatar_path, bio, created_at, status "
        "FROM users WHERE id = ?",
        id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return ReadUser(rows);
}

std::vector<User> Dao::ListUsers(int limit, int offset) {
    std::vector<User> users;
    auto result = m_db.raw()->Query(
        "SELECT id, username, nickname, avatar_path, bio, created_at, status "
        "FROM users ORDER BY id LIMIT ? OFFSET ?",
        static_cast<std::int64_t>(limit), static_cast<std::int64_t>(offset));
    if (!result) {
        m_last_error = result.Err().ToString();
        return users;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        users.push_back(ReadUser(rows));
    }
    return users;
}

std::vector<Tag> Dao::ListTags(int limit) {
    std::vector<Tag> tags;
    auto result = m_db.raw()->Query(
        "SELECT id, name, video_count FROM tags ORDER BY video_count DESC, id LIMIT ?",
        static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return tags;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Tag tag;
        tag.id = rows.Int64(0);
        tag.name = rows.Text(1);
        tag.video_count = rows.Int64(2);
        tags.push_back(std::move(tag));
    }
    return tags;
}

std::vector<Video> Dao::ListVideos(int limit, std::int64_t before_id) {
    std::vector<Video> videos;
    // 7.5 隐私：列表只出公开且未下架的作品（私密/仅粉丝不进公共列表）。
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id" +
                            " WHERE v.visibility = 'public' AND v.taken_down = 0" +
                            (before_id > 0 ? " AND v.id < ?" : "") +
                            " ORDER BY v.id DESC LIMIT ?";
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, before_id, static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

std::vector<Video> Dao::ListFeed(int limit, std::int64_t before_id,
                                 std::int64_t viewer_id) {
    std::vector<Video> videos;
    // 9.4：viewer 已登录时双向过滤 user_blocks（我拉黑的 + 拉黑我的）。
    if (viewer_id > 0 && !EnsureSocialSchema()) {
        return videos;
    }
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id"
                            " WHERE v.status = 'published'"
                            " AND v.visibility = 'public' AND v.taken_down = 0"
                            " AND NOT EXISTS (SELECT 1 FROM video_uploads t"
                            " WHERE t.video_id = v.id AND t.transcode_status = 'failed')" +
                            (viewer_id > 0
                                 ? " AND NOT EXISTS (SELECT 1 FROM user_blocks b"
                                   " WHERE (b.blocker_id = ? AND b.blocked_id = v.author_id)"
                                   " OR (b.blocker_id = v.author_id AND b.blocked_id = ?))"
                                 : "") +
                            (before_id > 0 ? " AND v.id < ?" : "") +
                            " ORDER BY v.created_at DESC, v.id DESC LIMIT ?";
    auto query = [&]() {
        if (viewer_id > 0) {
            if (before_id > 0) {
                return m_db.raw()->Query(sql, viewer_id, viewer_id, before_id,
                                         static_cast<std::int64_t>(limit));
            }
            return m_db.raw()->Query(sql, viewer_id, viewer_id,
                                     static_cast<std::int64_t>(limit));
        }
        if (before_id > 0) {
            return m_db.raw()->Query(sql, before_id,
                                     static_cast<std::int64_t>(limit));
        }
        return m_db.raw()->Query(sql, static_cast<std::int64_t>(limit));
    };
    auto result = query();
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

std::vector<std::int64_t> Dao::ListFollowingIds(std::int64_t follower_id) {
    std::vector<std::int64_t> ids;
    auto result = m_db.raw()->Query(
        "SELECT followee_id FROM follows WHERE follower_id = ? "
        "ORDER BY created_at DESC, id DESC",
        follower_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return ids;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        ids.push_back(rows.Int64(0));
    }
    return ids;
}

std::optional<Video> Dao::GetVideo(std::int64_t id) {
    // 管理/写入路径用：私密档不返回；详情读取走 GetVideoForViewer（owner 可见）。
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id"
                            " WHERE v.id = ? AND v.visibility <> 'private'"
                            " AND v.taken_down = 0";
    auto result = m_db.raw()->Query(sql, id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    Video video = ReadVideo(rows);
    video.tags = LoadTags(video.id);
    return video;
}

std::optional<Video> Dao::GetVideoForViewer(std::int64_t id,
                                            std::int64_t viewer_id) {
    // H56 P1-3：owner 可见自己的 private；他人/游客的 private 仍 404。
    // taken_down 对所有人仍不可见（与 GetVideo 一致，admin 走后台列表）。
    // status 不过滤：deleted 由 handler 显式判定，便于返回明确文案。
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id"
                            " WHERE v.id = ? AND v.taken_down = 0"
                            " AND (v.author_id = ? OR v.visibility <> 'private')";
    auto result = m_db.raw()->Query(sql, id, viewer_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    Video video = ReadVideo(rows);
    video.tags = LoadTags(video.id);
    return video;
}

Dao::VideoVisibility Dao::GetVideoVisibility(std::int64_t video_id) {
    VideoVisibility info;
    auto result = m_db.raw()->Query(
        "SELECT author_id, visibility FROM videos WHERE id = ? AND taken_down = 0",
        video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return info;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return info;
    }
    info.found = true;
    info.author_id = rows.Int64(0);
    info.visibility = rows.Text(1);
    return info;
}

std::vector<Comment> Dao::ListComments(std::int64_t video_id, int limit,
                                       std::int64_t viewer_id) {
    std::vector<Comment> comments;
    // 评论点赞表懒建；建表失败时降级为「不带 liked」的旧查询，评论列表仍可用。
    if (!EnsureEngageSchema()) {
        viewer_id = 0;
    }
    std::string sql =
        "SELECT c.id, c.video_id, c.user_id, u.nickname, COALESCE(c.parent_id, 0), "
        "c.content, c.like_count, c.created_at, COALESCE(pu.nickname, ''), "
        "COALESCE(CASE WHEN length(p.content) > 20 THEN "
        "substr(p.content, 1, 20) || '…' ELSE p.content END, ''), ";
    sql += viewer_id > 0
               ? "EXISTS(SELECT 1 FROM comment_likes cl WHERE cl.comment_id = c.id "
                 "AND cl.user_id = ?) "
               : "0 ";
    sql +=
        "FROM comments c JOIN users u ON u.id = c.user_id "
        "LEFT JOIN comments p ON p.id = c.parent_id "
        "LEFT JOIN users pu ON pu.id = p.user_id WHERE c.video_id = ? "
        "ORDER BY c.created_at ASC, c.id ASC LIMIT ?";
    auto result = viewer_id > 0
                      ? m_db.raw()->Query(sql, viewer_id, video_id,
                                          static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, video_id,
                                          static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return comments;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Comment comment;
        comment.id = rows.Int64(0);
        comment.video_id = rows.Int64(1);
        comment.user_id = rows.Int64(2);
        comment.user_nickname = rows.Text(3);
        comment.parent_id = rows.Int64(4);
        comment.content = rows.Text(5);
        comment.like_count = rows.Int64(6);
        comment.created_at = rows.Int64(7);
        comment.parent_user = rows.Text(8);
        comment.parent_content_preview = rows.Text(9);
        comment.liked = rows.Int64(10) != 0;
        comments.push_back(std::move(comment));
    }
    return comments;
}

bool Dao::AddLike(std::int64_t user_id, std::int64_t video_id, bool* created) {
    if (created != nullptr) {
        *created = false;
    }
    auto exists = m_db.raw()->Query(
        "SELECT 1 FROM likes WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!exists) {
        m_last_error = exists.Err().ToString();
        return false;
    }
    {
        auto rows = std::move(exists).Value();
        if (rows.Next()) {
            return true;  // 幂等：已点赞，不重复计数
        }
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO likes(user_id, video_id, created_at) VALUES(?, ?, strftime('%s','now'))",
        user_id, video_id);
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        return false;
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET like_count = MIN(like_count + 1, 500) WHERE id = ?", video_id);
    if (!updated) {
        m_last_error = updated.Err().ToString();
        return false;
    }
    // BUG-4：点赞成功只通知一次视频作者（自己赞自己不通知），
    // 通知正文带触发者昵称，作者能在消息中心直接看出「是谁赞的」。
    auto author = m_db.raw()->Query(
        "SELECT v.author_id, u.nickname FROM videos v JOIN users u ON u.id = ? "
        "WHERE v.id = ?",
        user_id, video_id);
    if (author) {
        auto author_rows = std::move(author).Value();
        if (author_rows.Next()) {
            const std::int64_t author_id = author_rows.Int64(0);
            const std::string nickname = author_rows.Text(1);
            if (author_id != user_id) {
                // P2-8：同一人反复点赞/收藏同一视频只保留一条通知。
                AddNotification(author_id, "like", user_id, video_id,
                                nickname + " 赞了你的作品");
            }
        }
    }
    if (created != nullptr) {
        *created = true;
    }
    return true;
}

bool Dao::RemoveLike(std::int64_t user_id, std::int64_t video_id) {
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        return false;
    }
    auto deleted = m_db.raw()->Exec(
        "DELETE FROM likes WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!deleted) {
        transaction.Rollback();
        m_last_error = deleted.Err().ToString();
        return false;
    }
    if (deleted.Value().changes > 0) {
        auto updated = m_db.raw()->Exec(
            "UPDATE videos SET like_count = MAX(like_count - 1, 0) WHERE id = ?", video_id);
        if (!updated) {
            transaction.Rollback();
            m_last_error = updated.Err().ToString();
            return false;
        }
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        return false;
    }
    return true;
}

bool Dao::IsLiked(std::int64_t user_id, std::int64_t video_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM likes WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

bool Dao::AddFollow(std::int64_t follower_id, std::int64_t followee_id,
                    bool* created) {
    if (created != nullptr) {
        *created = false;
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO follows(follower_id, followee_id, created_at) "
        "VALUES(?, ?, strftime('%s','now'))",
        follower_id, followee_id);
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        return false;
    }
    const bool did_create = inserted.Value().changes > 0;
    // BUG-9：只有「首次关注」才通知被关注者，重复关注不产生重复通知。
    if (did_create && follower_id != followee_id) {
        auto actor = m_db.raw()->Query("SELECT nickname FROM users WHERE id = ?",
                                       follower_id);
        if (actor) {
            auto actor_rows = std::move(actor).Value();
            if (actor_rows.Next()) {
                AddNotification(followee_id, "follow", follower_id, 0,
                                actor_rows.Text(0) + " 关注了你");
            }
        }
    }
    if (created != nullptr) {
        *created = did_create;
    }
    return true;
}

bool Dao::RemoveFollow(std::int64_t follower_id, std::int64_t followee_id,
                       bool* removed) {
    if (removed != nullptr) {
        *removed = false;
    }
    auto deleted = m_db.raw()->Exec(
        "DELETE FROM follows WHERE follower_id = ? AND followee_id = ?",
        follower_id, followee_id);
    if (!deleted) {
        m_last_error = deleted.Err().ToString();
        return false;
    }
    if (removed != nullptr) {
        *removed = deleted.Value().changes > 0;
    }
    return true;
}

UserStats Dao::GetUserStats(std::int64_t user_id) {
    UserStats stats;
    auto result = m_db.raw()->Query(
        "SELECT (SELECT COUNT(*) FROM videos WHERE author_id = ?), "
        "(SELECT COALESCE(SUM(like_count), 0) FROM videos WHERE author_id = ?), "
        "(SELECT COUNT(*) FROM follows WHERE followee_id = ?), "
        "(SELECT COUNT(*) FROM follows WHERE follower_id = ?)",
        user_id, user_id, user_id, user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return stats;
    }
    auto rows = std::move(result).Value();
    if (rows.Next()) {
        stats.videos = rows.Int64(0);
        stats.likes = rows.Int64(1);
        stats.followers = rows.Int64(2);
        stats.following = rows.Int64(3);
    }
    return stats;
}

CreatorStats Dao::GetCreatorStats(std::int64_t user_id, int days) {
    CreatorStats stats;
    if (days <= 0) days = 7;
    if (days > 30) days = 30;
    // 汇总只计「已发布且未下架」的作品；粉丝/关注来自 follows。
    auto summary = m_db.raw()->Query(
        "SELECT (SELECT COUNT(*) FROM videos WHERE author_id = ?"
        "              AND status = 'published' AND taken_down = 0),"
        " (SELECT COALESCE(SUM(play_count), 0) FROM videos WHERE author_id = ?"
        "              AND status = 'published' AND taken_down = 0),"
        " (SELECT COALESCE(SUM(like_count), 0) FROM videos WHERE author_id = ?"
        "              AND status = 'published' AND taken_down = 0),"
        " (SELECT COUNT(*) FROM follows WHERE followee_id = ?),"
        " (SELECT COUNT(*) FROM follows WHERE follower_id = ?)",
        user_id, user_id, user_id, user_id, user_id);
    if (!summary) {
        m_last_error = summary.Err().ToString();
        return stats;
    }
    {
        auto rows = std::move(summary).Value();
        if (rows.Next()) {
            stats.videos = rows.Int64(0);
            stats.total_views = rows.Int64(1);
            stats.total_likes = rows.Int64(2);
            stats.followers = rows.Int64(3);
            stats.following = rows.Int64(4);
        }
    }
    // 播放趋势：analytics_events(event='play', target='video:<id>') 与已发布作品
    // 关联后按本地日期聚合；点赞趋势：likes 明细按创建日期聚合。
    // 两者都只算仍可见的作品，口径与 summary 一致。
    auto trend = m_db.raw()->Query(
        "WITH RECURSIVE d(day, i) AS ("
        " SELECT date('now', 'localtime', ?), 0"
        " UNION ALL SELECT date(day, '+1 day'), i + 1 FROM d WHERE i + 1 < ?),"
        " plays AS (SELECT date(ae.ts, 'unixepoch', 'localtime') AS day,"
        "                  COUNT(*) AS n"
        "           FROM analytics_events ae"
        "           JOIN videos v ON ae.target = 'video:' || v.id"
        "           WHERE ae.event = 'play' AND v.author_id = ?"
        "             AND v.status = 'published' AND v.taken_down = 0"
        "           GROUP BY 1),"
        " liked AS (SELECT date(l.created_at, 'unixepoch', 'localtime') AS day,"
        "                  COUNT(*) AS n"
        "           FROM likes l JOIN videos v ON v.id = l.video_id"
        "           WHERE v.author_id = ?"
        "             AND v.status = 'published' AND v.taken_down = 0"
        "           GROUP BY 1)"
        " SELECT d.day, COALESCE(plays.n, 0), COALESCE(liked.n, 0)"
        " FROM d LEFT JOIN plays ON plays.day = d.day"
        "        LEFT JOIN liked ON liked.day = d.day"
        " ORDER BY d.day",
        "-" + std::to_string(days - 1) + " day", static_cast<std::int64_t>(days),
        user_id, user_id);
    if (!trend) {
        m_last_error = trend.Err().ToString();
        return stats;
    }
    {
        auto rows = std::move(trend).Value();
        while (rows.Next()) {
            CreatorStats::TrendDay day;
            day.date = rows.Text(0);
            day.views = rows.Int64(1);
            day.likes = rows.Int64(2);
            stats.trend.push_back(std::move(day));
        }
    }
    // 播放量 Top5：只统计仍可见的已发布作品。
    auto top = m_db.raw()->Query(
        "SELECT id, title, cover_path, play_count, like_count FROM videos"
        " WHERE author_id = ? AND status = 'published' AND taken_down = 0"
        " ORDER BY play_count DESC, id DESC LIMIT 5",
        user_id);
    if (!top) {
        m_last_error = top.Err().ToString();
        return stats;
    }
    {
        auto rows = std::move(top).Value();
        while (rows.Next()) {
            CreatorStats::TopVideo video;
            video.id = rows.Int64(0);
            video.title = rows.Text(1);
            video.cover = rows.Text(2);
            video.view_count = rows.Int64(3);
            video.like_count = rows.Int64(4);
            stats.top_videos.push_back(std::move(video));
        }
    }
    return stats;
}

NotificationPage Dao::ListNotifications(std::int64_t user_id, int limit,
                                        std::int64_t before_id) {
    NotificationPage page;
    const std::string sql =
        "SELECT n.id, n.type, n.content, n.is_read, n.created_at, "
        "COALESCE(u.nickname, ''), COALESCE(n.video_id, 0), "
        "COALESCE(n.actor_id, 0) FROM notifications n "
        "LEFT JOIN users u ON u.id = n.actor_id WHERE n.user_id = ?" +
        std::string(before_id > 0 ? " AND n.id < ?" : "") +
        " ORDER BY n.created_at DESC, n.id DESC LIMIT ?";
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, user_id, before_id,
                                          static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, user_id, static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return page;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Notification item;
        item.id = rows.Int64(0);
        item.type = rows.Text(1);
        item.content = rows.Text(2);
        item.is_read = rows.Int64(3) != 0;
        item.created_at = rows.Int64(4);
        item.actor = rows.Text(5);
        item.video_id = rows.Int64(6);
        item.actor_id = rows.Int64(7);
        page.items.push_back(std::move(item));
    }
    auto unread = m_db.raw()->Query(
        "SELECT COUNT(*) FROM notifications WHERE user_id = ? AND is_read = 0", user_id);
    if (unread) {
        auto unread_rows = std::move(unread).Value();
        if (unread_rows.Next()) {
            page.unread = unread_rows.Int64(0);
        }
    } else {
        m_last_error = unread.Err().ToString();
    }
    return page;
}

Counts Dao::Stats() {
    Counts counts;
    const std::pair<const char*, std::int64_t*> queries[] = {
        {"SELECT COUNT(*) FROM users", &counts.users},
        {"SELECT COUNT(*) FROM videos", &counts.videos},
        {"SELECT COUNT(*) FROM tags", &counts.tags},
        {"SELECT COUNT(*) FROM video_tags", &counts.video_tags},
        {"SELECT COUNT(*) FROM likes", &counts.likes},
        {"SELECT COUNT(*) FROM comments", &counts.comments},
        {"SELECT COUNT(*) FROM follows", &counts.follows},
        {"SELECT COUNT(*) FROM favorites", &counts.favorites},
        {"SELECT COUNT(*) FROM notifications", &counts.notifications},
    };
    for (const auto& [sql, slot] : queries) {
        auto result = m_db.raw()->Query(sql);
        if (!result) {
            m_last_error = result.Err().ToString();
            continue;
        }
        auto rows = std::move(result).Value();
        if (rows.Next()) {
            *slot = rows.Int64(0);
        }
    }
    return counts;
}

// =====================================================================
// 本轮（C）：账号安全 / 隐私 / 运营
// 说明：所有新列与新表由 EnsureAccountSchema() 幂等补齐（见下方），
// 不修改 store/schema.sql（多 agent 共用，避免冲突）；查询全部参数化。
// =====================================================================

namespace {

/// @brief 查 PRAGMA table_info 判断列是否存在（ALTER TABLE 前幂等检查）。
bool ColumnExists(storage::DB* db, const char* table, const char* column,
                  bool* exists, std::string* error) {
    const std::string sql = std::string("PRAGMA table_info(") + table + ")";
    auto result = db->Query(sql);
    if (!result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    *exists = false;
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        if (rows.Text(1) == column) {
            *exists = true;
            break;
        }
    }
    return true;
}

/// @brief 缺列才 ALTER TABLE ADD COLUMN（带默认值，旧数据自动补齐）。
bool EnsureColumn(storage::DB* db, const char* table, const char* column,
                  const char* ddl, std::string* error) {
    bool exists = false;
    if (!ColumnExists(db, table, column, &exists, error)) {
        return false;
    }
    if (exists) {
        return true;
    }
    const std::string sql =
        std::string("ALTER TABLE ") + table + " ADD COLUMN " + ddl;
    auto result = db->Exec(sql);
    if (!result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    return true;
}

/// @brief 把「置顶/可见性」附加列拼到主页/后台查询的 SELECT 列表尾部。
std::string VideoColumnsWithPrivacy() {
    return std::string(kVideoColumns) + ", v.pinned_at, v.visibility, v.taken_down";
}

constexpr const char* kPrivacyVisibleSql =
    "(v.visibility = 'public' OR ? = 1 OR "
    "(v.visibility = 'followers' AND EXISTS("
    "SELECT 1 FROM follows f WHERE f.follower_id = ? AND f.followee_id = v.author_id)))";

bool ValidVisibility(std::string_view visibility) {
    return visibility == "public" || visibility == "followers" ||
           visibility == "private";
}

}  // namespace

bool Dao::EnsureAccountSchema(std::string* error) {
    struct ColumnSpec {
        const char* table;
        const char* column;
        const char* ddl;
    };
    const ColumnSpec columns[] = {
        {"users", "deleted_at", "deleted_at INTEGER NOT NULL DEFAULT 0"},
        {"users", "last_login_at", "last_login_at INTEGER NOT NULL DEFAULT 0"},
        {"users", "last_login_ip", "last_login_ip TEXT NOT NULL DEFAULT ''"},
        {"users", "likes_visible", "likes_visible INTEGER NOT NULL DEFAULT 1"},
        {"users", "default_visibility",
         "default_visibility TEXT NOT NULL DEFAULT 'public'"},
        {"users", "is_admin", "is_admin INTEGER NOT NULL DEFAULT 0"},
        {"videos", "visibility", "visibility TEXT NOT NULL DEFAULT 'public'"},
        {"videos", "pinned_at", "pinned_at INTEGER NOT NULL DEFAULT 0"},
        {"videos", "taken_down", "taken_down INTEGER NOT NULL DEFAULT 0"},
        {"videos", "kind", "kind TEXT NOT NULL DEFAULT 'short'"},
    };
    for (const auto& spec : columns) {
        if (!EnsureColumn(m_db.raw(), spec.table, spec.column, spec.ddl, error)) {
            return false;
        }
    }
    // 时长分类回填：旧库新增 kind 列默认 short，按真实时长归一一次（幂等）。
    // 62 个种子视频 5.2–40.1 s 全部 short；历史长视频（若有）自动改 long。
    auto kind_backfill = m_db.raw()->Exec(
        "UPDATE videos SET kind = CASE WHEN duration_ms <= ? THEN 'short' "
        "ELSE 'long' END WHERE kind IS NULL OR kind = '' OR kind <> "
        "CASE WHEN duration_ms <= ? THEN 'short' ELSE 'long' END",
        SHORT_VIDEO_MAX_MS, SHORT_VIDEO_MAX_MS);
    if (!kind_backfill) {
        if (error != nullptr) {
            *error = kind_backfill.Err().ToString();
        }
        return false;
    }
    // P2-8：一次性清理历史重复通知（幂等；只删重复行，不改 schema）。
    // 旧版本没有去重键，同一个人反复点赞/关注/回复会留下多条同键通知；
    // 新写入已由 Dao::AddNotification 合并，这里把存量收敛到「每组保留最新一条」。
    {
        auto has_table = m_db.raw()->Query(
            "SELECT 1 FROM sqlite_master WHERE type = 'table' "
            "AND name = 'notifications'");
        if (!has_table) {
            if (error != nullptr) {
                *error = has_table.Err().ToString();
            }
            return false;
        }
        auto table_rows = std::move(has_table).Value();
        if (table_rows.Next()) {
            const char* prune_sql[] = {
                // 视频审核：同一作者 + 同一视频只留最新一条。
                "DELETE FROM notifications WHERE type = 'review' "
                "AND IFNULL(video_id, 0) > 0 AND id NOT IN ("
                "  SELECT MAX(id) FROM notifications WHERE type = 'review' "
                "  AND IFNULL(video_id, 0) > 0 GROUP BY user_id, video_id)",
                // 互动类：同一接收者 + type + 触发者 + 视频只留最新一条。
                "DELETE FROM notifications WHERE type IN "
                "('like','comment','reply','follow') AND id NOT IN ("
                "  SELECT MAX(id) FROM notifications WHERE type IN "
                "  ('like','comment','reply','follow') GROUP BY user_id, type, "
                "  IFNULL(actor_id, 0), IFNULL(video_id, 0))",
            };
            for (const char* sql : prune_sql) {
                auto pruned = m_db.raw()->Exec(sql);
                if (!pruned) {
                    if (error != nullptr) {
                        *error = pruned.Err().ToString();
                    }
                    return false;
                }
            }
        }
    }
    // 两张新表：审计日志（10.5）与埋点（10.3）。CREATE IF NOT EXISTS 幂等。
    const char* tables =
        "CREATE TABLE IF NOT EXISTS audit_logs ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  actor_id INTEGER NOT NULL DEFAULT 0,"
        "  action TEXT NOT NULL,"
        "  target_type TEXT NOT NULL DEFAULT '',"
        "  target_id INTEGER NOT NULL DEFAULT 0,"
        "  detail TEXT NOT NULL DEFAULT '',"
        "  created_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_audit_created ON audit_logs(created_at);"
        "CREATE TABLE IF NOT EXISTS analytics_events ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL DEFAULT 0,"
        "  event TEXT NOT NULL,"
        "  target TEXT NOT NULL DEFAULT '',"
        "  ts INTEGER NOT NULL,"
        "  created_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_events_ts ON analytics_events(ts);"
        "CREATE INDEX IF NOT EXISTS idx_events_user ON analytics_events(user_id, ts);";
    auto created = m_db.raw()->Exec(tables);
    if (!created) {
        if (error != nullptr) {
            *error = created.Err().ToString();
        }
        return false;
    }
    // 管理员白名单：DOUYIN_ADMIN_USERS（逗号分隔；默认无管理员，安全默认）。
    // 启动时同步 is_admin 列，保证 Dao::IsAdmin 与接口层 AdminCheck 同源；
    // 先清零再按白名单授予，环境变量调整后下次启动即生效。
    auto reset = m_db.raw()->Exec("UPDATE users SET is_admin = 0 WHERE is_admin = 1");
    if (!reset) {
        if (error != nullptr) {
            *error = reset.Err().ToString();
        }
        return false;
    }
    for (const std::string& name : AdminUsernames()) {
        auto grant = m_db.raw()->Exec(
            "UPDATE users SET is_admin = 1 WHERE username = ?", name);
        if (!grant) {
            if (error != nullptr) {
                *error = grant.Err().ToString();
            }
            return false;
        }
    }
    return true;
}


// ============================================================================
// H49：弹幕 @ 提及通知
//
// 复用 H47 的 mention 通道（notifications.type='mention' + 同一 users.nickname
// 解析函数）：评论 @ 与弹幕 @ 对前端是同一条通知类型，弹幕多带 danmaku_id。
// 与评论的差别：每条弹幕是独立事件（danmaku_id 不同），不能走 AddNotification
// 的 300s 互动合并窗口，否则同一人两条弹幕只剩最后一条、danmaku_id 会失真。
// ============================================================================

bool Dao::EnsureDanmakuMentionSchema(std::string* error) {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    // store/schema.sql 只读（多 agent 共用），用幂等 ALTER 补列；旧库/新库同路径。
    return EnsureColumn(m_db.raw(), "notifications", "danmaku_id",
                        "danmaku_id INTEGER", error);
}

bool Dao::AddDanmakuMentionNotification(std::int64_t user_id,
                                        std::int64_t actor_id,
                                        std::int64_t video_id,
                                        std::int64_t danmaku_id,
                                        std::string_view content) {
    if (user_id <= 0 || danmaku_id <= 0) {
        m_last_error = "invalid_danmaku_mention";
        return false;
    }
    if (!EnsureDanmakuMentionSchema(nullptr)) {
        return false;
    }
    auto result = m_db.raw()->Exec(
        "INSERT INTO notifications(user_id, type, actor_id, video_id,"
        " danmaku_id, content, is_read, created_at)"
        " VALUES(?, 'mention', NULLIF(?, 0), NULLIF(?, 0), ?, ?, 0,"
        " strftime('%s','now'))",
        user_id, actor_id, video_id, danmaku_id, std::string(content));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

std::int64_t Dao::NotificationDanmakuId(std::int64_t notification_id) {
    auto result = m_db.raw()->Query(
        "SELECT danmaku_id FROM notifications"
        " WHERE id = ? AND danmaku_id IS NOT NULL",
        notification_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    auto rows = std::move(result).Value();
    return rows.Next() ? rows.Int64(0) : 0;
}

bool Dao::EnsureMentionSchema(std::string* error) {
    // H47：评论 @提及通知需要 type='mention'，但 store/schema.sql 的 CHECK 未含该值，
    // 且该文件只读（多 agent 共用）。SQLite 不能 ALTER CHECK，只能重建表：
    // 仅在检测到旧定义时执行一次，表为空/有新行都按列名搬运，保持 AUTOINCREMENT 序列。
    auto existing = m_db.raw()->Query(
        "SELECT sql FROM sqlite_master WHERE type = 'table' AND name = 'notifications'");
    if (!existing) {
        if (error != nullptr) {
            *error = existing.Err().ToString();
        }
        return false;
    }
    std::string create_sql;
    {
        auto rows = std::move(existing).Value();
        if (!rows.Next()) {
            return true;  // 表不存在：首次建库由 schema.sql 负责
        }
        create_sql = rows.Text(0);
    }
    if (create_sql.find("'mention'") != std::string::npos) {
        return true;  // 已扩展，幂等退出
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        if (error != nullptr) {
            *error = begin.ToString();
        }
        return false;
    }
    const char* rebuild =
        "CREATE TABLE notifications_h47 ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL REFERENCES users(id),"
        "  type TEXT NOT NULL CHECK (type IN ('like', 'comment', 'reply', 'follow',"
        " 'system', 'review', 'mention')),"
        "  actor_id INTEGER REFERENCES users(id),"
        "  video_id INTEGER REFERENCES videos(id),"
        "  content TEXT NOT NULL DEFAULT '',"
        "  is_read INTEGER NOT NULL DEFAULT 0,"
        "  created_at INTEGER NOT NULL);"
        "INSERT INTO notifications_h47"
        "(id, user_id, type, actor_id, video_id, content, is_read, created_at) "
        "SELECT id, user_id, type, actor_id, video_id, content, is_read, created_at "
        "FROM notifications;"
        "DROP TABLE notifications;"
        "ALTER TABLE notifications_h47 RENAME TO notifications;"
        "CREATE INDEX IF NOT EXISTS idx_notifications_user "
        "ON notifications(user_id, is_read, created_at);";
    auto rebuilt = m_db.raw()->Exec(rebuild);
    if (!rebuilt) {
        transaction.Rollback();
        if (error != nullptr) {
            *error = rebuilt.Err().ToString();
        }
        return false;
    }
    if (auto commit = transaction.Commit()) {
        if (error != nullptr) {
            *error = commit.ToString();
        }
        return false;
    }
    return true;
}

bool Dao::EnsureLiveSchema(std::string* error) {
    const char* tables =
        "CREATE TABLE IF NOT EXISTS live_sessions ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  host_id INTEGER NOT NULL,"
        "  title TEXT NOT NULL DEFAULT '',"
        "  status TEXT NOT NULL DEFAULT 'live',"
        "  started_at INTEGER NOT NULL,"
        "  ended_at INTEGER NOT NULL DEFAULT 0,"
        "  viewer_count INTEGER NOT NULL DEFAULT 0,"
        "  last_heartbeat INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_live_status ON live_sessions(status, started_at);"
        "CREATE TABLE IF NOT EXISTS live_messages ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  session_id INTEGER NOT NULL,"
        "  user_id INTEGER NOT NULL,"
        "  content TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_live_msg ON live_messages(session_id, id);"
        "CREATE TABLE IF NOT EXISTS live_viewers ("
        "  session_id INTEGER NOT NULL,"
        "  user_id INTEGER NOT NULL,"
        "  last_seen INTEGER NOT NULL,"
        "  PRIMARY KEY(session_id, user_id));"
        "CREATE INDEX IF NOT EXISTS idx_live_viewers_seen "
        "ON live_viewers(session_id, last_seen);"
        // G1 回放：直播场次 → 结束直播时生成的 videos.id（一对一）。
        "CREATE TABLE IF NOT EXISTS live_replays ("
        "  session_id INTEGER PRIMARY KEY,"
        "  video_id INTEGER NOT NULL,"
        "  created_at INTEGER NOT NULL DEFAULT 0);";
    auto created = m_db.raw()->Exec(tables);
    if (!created) {
        if (error != nullptr) {
            *error = created.Err().ToString();
        }
        return false;
    }
    // H1 向后兼容：旧库的 live_sessions 没有 last_heartbeat，幂等 ALTER 补列
    // （带 default 0，旧行由查询路径按 started_at 兜底判断是否超时）。
    if (!EnsureColumn(m_db.raw(), "live_sessions", "last_heartbeat",
                      "last_heartbeat INTEGER NOT NULL DEFAULT 0", error)) {
        return false;
    }
    // 索引必须在补列之后建：旧库 live_sessions 已存在时 schema.sql 的
    // CREATE TABLE IF NOT EXISTS 不会加列，先建索引会因 no such column 失败。
    auto heartbeat_index = m_db.raw()->Exec(
        "CREATE INDEX IF NOT EXISTS idx_live_heartbeat "
        "ON live_sessions(status, last_heartbeat)");
    if (!heartbeat_index) {
        if (error != nullptr) {
            *error = heartbeat_index.Err().ToString();
        }
        return false;
    }
    // H1 历史数据收敛：同主播只剩最新一场 live，其余标记 ended。
    // 只在启动时执行；幂等（收敛后第二次没有行可改），不会误伤正常单场直播。
    auto collapsed = m_db.raw()->Exec(
        "UPDATE live_sessions SET status = 'ended', "
        "ended_at = CAST(strftime('%s','now') AS INTEGER) "
        "WHERE status = 'live' AND id NOT IN "
        "(SELECT MAX(id) FROM live_sessions WHERE status = 'live' GROUP BY host_id)");
    if (!collapsed) {
        if (error != nullptr) {
            *error = collapsed.Err().ToString();
        }
        return false;
    }
    return true;
}

bool Dao::GetLoginMeta(std::int64_t user_id, LoginMeta* meta) {
    auto result = m_db.raw()->Query(
        "SELECT last_login_at, last_login_ip FROM users WHERE id = ?", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return false;
    }
    if (meta != nullptr) {
        meta->last_login_at = rows.Int64(0);
        meta->last_login_ip = rows.Text(1);
    }
    return true;
}

bool Dao::TouchLogin(std::int64_t user_id, std::string_view ip) {
    auto result = m_db.raw()->Exec(
        "UPDATE users SET last_login_at = strftime('%s','now'), last_login_ip = ? "
        "WHERE id = ?",
        std::string(ip), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

bool Dao::UpdatePassword(std::int64_t user_id, std::string_view password_hash) {
    auto result = m_db.raw()->Exec(
        "UPDATE users SET password_hash = ? WHERE id = ?",
        std::string(password_hash), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

bool Dao::SoftDeleteUser(std::int64_t user_id) {
    auto result = m_db.raw()->Exec(
        "UPDATE users SET status = 'deleted', deleted_at = strftime('%s','now') "
        "WHERE id = ? AND status <> 'deleted'",
        user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

bool Dao::IsAdmin(std::int64_t user_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM users WHERE id = ? AND is_admin = 1 AND status = 'active'",
        user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

bool Dao::GetPrivacy(std::int64_t user_id, PrivacySettings* out) {
    auto result = m_db.raw()->Query(
        "SELECT likes_visible, default_visibility FROM users WHERE id = ?", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return false;
    }
    if (out != nullptr) {
        out->likes_visible = rows.Int64(0) != 0;
        out->default_visibility = rows.Text(1);
    }
    return true;
}

bool Dao::SetLikesVisible(std::int64_t user_id, bool visible) {
    auto result = m_db.raw()->Exec(
        "UPDATE users SET likes_visible = ? WHERE id = ?", visible ? 1 : 0, user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

bool Dao::SetDefaultVisibility(std::int64_t user_id, std::string_view visibility) {
    if (!ValidVisibility(visibility)) {
        m_last_error = "invalid_visibility";
        return false;
    }
    auto result = m_db.raw()->Exec(
        "UPDATE users SET default_visibility = ? WHERE id = ?",
        std::string(visibility), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

bool Dao::SetVideoPinned(std::int64_t video_id, std::int64_t author_id, bool pinned,
                         std::string* error) {
    auto result = m_db.raw()->Query(
        "SELECT author_id, pinned_at FROM videos WHERE id = ?", video_id);
    if (!result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        if (error != nullptr) {
            *error = "video_not_found";
        }
        return false;
    }
    if (rows.Int64(0) != author_id) {
        if (error != nullptr) {
            *error = "forbidden";
        }
        return false;
    }
    const std::int64_t pinned_at = rows.Int64(1);
    if (pinned && pinned_at == 0) {
        auto count = m_db.raw()->Query(
            "SELECT COUNT(*) FROM videos WHERE author_id = ? AND pinned_at > 0 "
            "AND id <> ?",
            author_id, video_id);
        if (!count) {
            if (error != nullptr) {
                *error = count.Err().ToString();
            }
            return false;
        }
        auto count_rows = std::move(count).Value();
        const std::int64_t total = count_rows.Next() ? count_rows.Int64(0) : 0;
        if (total >= 3) {
            if (error != nullptr) {
                *error = "pin_limit";
            }
            return false;
        }
        auto update = m_db.raw()->Exec(
            "UPDATE videos SET pinned_at = strftime('%s','now') WHERE id = ?",
            video_id);
        if (!update) {
            if (error != nullptr) {
                *error = update.Err().ToString();
            }
            return false;
        }
        return true;
    }
    if (!pinned && pinned_at != 0) {
        auto update = m_db.raw()->Exec(
            "UPDATE videos SET pinned_at = 0 WHERE id = ?", video_id);
        if (!update) {
            if (error != nullptr) {
                *error = update.Err().ToString();
            }
            return false;
        }
    }
    return true;
}

bool Dao::SetVideoVisibility(std::int64_t video_id, std::int64_t author_id,
                             std::string_view visibility, std::string* error) {
    if (!ValidVisibility(visibility)) {
        if (error != nullptr) {
            *error = "invalid_visibility";
        }
        return false;
    }
    auto result = m_db.raw()->Query(
        "SELECT author_id FROM videos WHERE id = ?", video_id);
    if (!result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        if (error != nullptr) {
            *error = "video_not_found";
        }
        return false;
    }
    if (rows.Int64(0) != author_id) {
        if (error != nullptr) {
            *error = "forbidden";
        }
        return false;
    }
    auto update = m_db.raw()->Exec(
        "UPDATE videos SET visibility = ? WHERE id = ?", std::string(visibility),
        video_id);
    if (!update) {
        if (error != nullptr) {
            *error = update.Err().ToString();
        }
        return false;
    }
    return true;
}

std::vector<Dao::UserVideoRow> Dao::ListUserVideos(std::int64_t author_id,
                                                   std::int64_t viewer_id,
                                                   bool is_self, int limit) {
    std::vector<UserVideoRow> videos;
    const std::string sql =
        std::string("SELECT ") + VideoColumnsWithPrivacy() +
        " FROM videos v JOIN users u ON u.id = v.author_id"
        " WHERE v.author_id = ? AND v.taken_down = 0"
        " AND v.status IN ('published', 'reviewing')"
        " AND (v.status = 'published' OR ? = 1)"
        " AND " +
        kPrivacyVisibleSql +
        " ORDER BY (v.pinned_at > 0) DESC, v.pinned_at DESC, v.created_at DESC, "
        "v.id DESC LIMIT ?";
    auto result = m_db.raw()->Query(sql, author_id, is_self ? 1 : 0, is_self ? 1 : 0,
                                    viewer_id,
                                    static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        UserVideoRow row;
        row.video = ReadVideo(rows);
        row.video.tags = LoadTags(row.video.id);
        row.pinned = rows.Int64(20) > 0;
        row.visibility = rows.Text(21);
        videos.push_back(std::move(row));
    }
    return videos;
}

std::vector<Video> Dao::ListUserLikes(std::int64_t user_id, int limit) {
    std::vector<Video> videos;
    const std::string sql =
        std::string("SELECT ") + kVideoColumns +
        " FROM likes l JOIN videos v ON v.id = l.video_id"
        " JOIN users u ON u.id = v.author_id"
        " WHERE l.user_id = ? AND v.status = 'published' AND v.taken_down = 0"
        " AND v.visibility = 'public'"
        " ORDER BY l.created_at DESC, l.id DESC LIMIT ?";
    auto result = m_db.raw()->Query(sql, user_id,
                                    static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

std::vector<User> Dao::ListFollowers(std::int64_t user_id, int limit,
                                     std::int64_t before_id) {
    std::vector<User> users;
    const std::string sql =
        std::string("SELECT u.id, u.username, u.nickname, u.avatar_path, u.bio, "
                    "u.created_at, u.status FROM follows f "
                    "JOIN users u ON u.id = f.follower_id "
                    "WHERE f.followee_id = ? AND u.status <> 'deleted'") +
        (before_id > 0 ? " AND f.id < ?" : "") + " ORDER BY f.id DESC LIMIT ?";
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, user_id, before_id,
                                          static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, user_id,
                                          static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return users;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        users.push_back(ReadUser(rows));
    }
    return users;
}

std::vector<User> Dao::ListFollowing(std::int64_t user_id, int limit,
                                     std::int64_t before_id) {
    std::vector<User> users;
    const std::string sql =
        std::string("SELECT u.id, u.username, u.nickname, u.avatar_path, u.bio, "
                    "u.created_at, u.status FROM follows f "
                    "JOIN users u ON u.id = f.followee_id "
                    "WHERE f.follower_id = ? AND u.status <> 'deleted'") +
        (before_id > 0 ? " AND f.id < ?" : "") + " ORDER BY f.id DESC LIMIT ?";
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, user_id, before_id,
                                          static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, user_id,
                                          static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return users;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        users.push_back(ReadUser(rows));
    }
    return users;
}

bool Dao::RemoveFollower(std::int64_t owner_id, std::int64_t follower_id,
                         bool* removed) {
    auto result = m_db.raw()->Exec(
        "DELETE FROM follows WHERE followee_id = ? AND follower_id = ?", owner_id,
        follower_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    if (removed != nullptr) {
        *removed = result.Value().changes > 0;
    }
    return true;
}

bool Dao::IsFollowing(std::int64_t follower_id, std::int64_t followee_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM follows WHERE follower_id = ? AND followee_id = ?",
        follower_id, followee_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

bool Dao::SetUserStatus(std::int64_t user_id, std::string_view status,
                        std::string* error) {
    if (status != "active" && status != "banned") {
        if (error != nullptr) {
            *error = "invalid_status";
        }
        return false;
    }
    auto result = m_db.raw()->Exec("UPDATE users SET status = ? WHERE id = ?",
                                   std::string(status), user_id);
    if (!result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    if (result.Value().changes == 0) {
        if (error != nullptr) {
            *error = "user_not_found";
        }
        return false;
    }
    return true;
}

bool Dao::SetVideoTakenDown(std::int64_t video_id, bool down, std::string* error) {
    auto result = m_db.raw()->Exec(
        "UPDATE videos SET taken_down = ? WHERE id = ?", down ? 1 : 0, video_id);
    if (!result) {
        if (error != nullptr) {
            *error = result.Err().ToString();
        }
        return false;
    }
    if (result.Value().changes == 0) {
        if (error != nullptr) {
            *error = "video_not_found";
        }
        return false;
    }
    return true;
}

std::vector<Dao::AdminUserRow> Dao::ListUsersForAdmin(int limit, int offset,
                                                      std::string_view query,
                                                      std::int64_t* total) {
    std::vector<AdminUserRow> rows_out;
    const std::string like = "%" + std::string(query) + "%";
    auto count = m_db.raw()->Query(
        "SELECT COUNT(*) FROM users WHERE (? = '' OR username LIKE ? OR "
        "nickname LIKE ?)",
        std::string(query), like, like);
    if (!count) {
        m_last_error = count.Err().ToString();
        return rows_out;
    }
    {
        auto count_rows = std::move(count).Value();
        if (total != nullptr) {
            *total = count_rows.Next() ? count_rows.Int64(0) : 0;
        }
    }
    auto result = m_db.raw()->Query(
        "SELECT u.id, u.username, u.nickname, u.avatar_path, u.bio, u.created_at, "
        "u.status, (SELECT COUNT(*) FROM videos WHERE author_id = u.id), "
        "(SELECT COUNT(*) FROM follows WHERE followee_id = u.id) "
        "FROM users u WHERE (? = '' OR u.username LIKE ? OR u.nickname LIKE ?) "
        "ORDER BY u.id DESC LIMIT ? OFFSET ?",
        std::string(query), like, like, static_cast<std::int64_t>(limit),
        static_cast<std::int64_t>(offset));
    if (!result) {
        m_last_error = result.Err().ToString();
        return rows_out;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        AdminUserRow row;
        row.user = ReadUser(rows);
        row.video_count = rows.Int64(7);
        row.follower_count = rows.Int64(8);
        rows_out.push_back(std::move(row));
    }
    return rows_out;
}

std::vector<Dao::AdminVideoRow> Dao::ListVideosForAdmin(int limit, int offset,
                                                        std::string_view filter,
                                                        std::int64_t* total) {
    std::vector<AdminVideoRow> rows_out;
    std::string where;
    if (filter == "taken_down") {
        where = " WHERE v.taken_down = 1";
    } else if (filter == "published") {
        where = " WHERE v.status = 'published' AND v.taken_down = 0";
    }
    const std::string base =
        std::string("SELECT ") + kVideoColumns +
        ", v.taken_down, v.visibility FROM videos v JOIN users u ON u.id = v.author_id";
    auto count = m_db.raw()->Query(
        "SELECT COUNT(*) FROM videos v" + where);
    if (!count) {
        m_last_error = count.Err().ToString();
        return rows_out;
    }
    {
        auto count_rows = std::move(count).Value();
        if (total != nullptr) {
            *total = count_rows.Next() ? count_rows.Int64(0) : 0;
        }
    }
    auto result = m_db.raw()->Query(
        base + where + " ORDER BY v.id DESC LIMIT ? OFFSET ?",
        static_cast<std::int64_t>(limit), static_cast<std::int64_t>(offset));
    if (!result) {
        m_last_error = result.Err().ToString();
        return rows_out;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        AdminVideoRow row;
        row.video = ReadVideo(rows);
        row.video.tags = LoadTags(row.video.id);
        row.taken_down = rows.Int64(20) != 0;
        row.visibility = rows.Text(21);
        rows_out.push_back(std::move(row));
    }
    return rows_out;
}

Dao::AdminStats Dao::GetAdminStats() {
    AdminStats stats;
    auto result = m_db.raw()->Query(
        "SELECT "
        "(SELECT COUNT(*) FROM users),"
        "(SELECT COUNT(*) FROM users WHERE status = 'active'),"
        "(SELECT COUNT(*) FROM users WHERE status = 'banned'),"
        "(SELECT COUNT(*) FROM users WHERE status = 'deleted'),"
        "(SELECT COUNT(*) FROM videos),"
        "(SELECT COUNT(*) FROM videos WHERE status = 'published' AND taken_down = 0),"
        "(SELECT COUNT(*) FROM videos WHERE taken_down = 1),"
        "(SELECT COALESCE(SUM(play_count), 0) FROM videos),"
        "(SELECT COALESCE(SUM(like_count), 0) FROM videos),"
        "(SELECT COALESCE(SUM(comment_count), 0) FROM videos),"
        "(SELECT COALESCE(SUM(favorite_count), 0) FROM videos),"
        "(SELECT COUNT(*) FROM analytics_events),"
        "(SELECT COUNT(*) FROM analytics_events WHERE event = 'play'),"
        "(SELECT COUNT(*) FROM users WHERE created_at >= "
        " CAST(strftime('%s','now','start of day') AS INTEGER))");
    if (!result) {
        m_last_error = result.Err().ToString();
        return stats;
    }
    auto rows = std::move(result).Value();
    if (rows.Next()) {
        stats.users_total = rows.Int64(0);
        stats.users_active = rows.Int64(1);
        stats.users_banned = rows.Int64(2);
        stats.users_deleted = rows.Int64(3);
        stats.videos_total = rows.Int64(4);
        stats.videos_published = rows.Int64(5);
        stats.videos_taken_down = rows.Int64(6);
        stats.plays = rows.Int64(7);
        stats.likes = rows.Int64(8);
        stats.comments = rows.Int64(9);
        stats.favorites = rows.Int64(10);
        stats.events_total = rows.Int64(11);
        stats.play_events = rows.Int64(12);
        stats.new_users_today = rows.Int64(13);
    }
    stats.interactions = stats.likes + stats.comments + stats.favorites;
    const std::int64_t play_base = stats.plays > 0 ? stats.plays : 1;
    stats.interaction_rate =
        static_cast<double>(stats.interactions) / static_cast<double>(play_base);

    // DAU：当日埋点 + 点赞/评论/收藏三类互动去重后的活跃用户数。
    auto dau = m_db.raw()->Query(
        "SELECT COUNT(DISTINCT user_id) FROM ("
        " SELECT user_id FROM analytics_events WHERE user_id > 0 AND ts >= "
        "  CAST(strftime('%s','now','start of day') AS INTEGER)"
        " UNION SELECT user_id FROM likes WHERE created_at >= "
        "  CAST(strftime('%s','now','start of day') AS INTEGER)"
        " UNION SELECT user_id FROM comments WHERE created_at >= "
        "  CAST(strftime('%s','now','start of day') AS INTEGER)"
        " UNION SELECT user_id FROM favorites WHERE created_at >= "
        "  CAST(strftime('%s','now','start of day') AS INTEGER))");
    if (dau) {
        auto dau_rows = std::move(dau).Value();
        if (dau_rows.Next()) {
            stats.dau = dau_rows.Int64(0);
        }
    } else {
        m_last_error = dau.Err().ToString();
    }

    // 次日留存（简化）：昨日活跃集合中今天仍活跃的比例。
    auto retention = m_db.raw()->Query(
        "WITH activity(user_id, at) AS ("
        " SELECT user_id, ts FROM analytics_events WHERE user_id > 0"
        " UNION ALL SELECT user_id, created_at FROM likes"
        " UNION ALL SELECT user_id, created_at FROM comments"
        " UNION ALL SELECT user_id, created_at FROM favorites),"
        " d0 AS (SELECT DISTINCT user_id FROM activity "
        "  WHERE date(at,'unixepoch') = date('now','-1 day')),"
        " d1 AS (SELECT DISTINCT user_id FROM activity "
        "  WHERE date(at,'unixepoch') = date('now'))"
        " SELECT (SELECT COUNT(*) FROM d0),"
        " (SELECT COUNT(*) FROM d0 JOIN d1 ON d1.user_id = d0.user_id)");
    if (retention) {
        auto retention_rows = std::move(retention).Value();
        if (retention_rows.Next()) {
            const std::int64_t base = retention_rows.Int64(0);
            const std::int64_t kept = retention_rows.Int64(1);
            stats.retention_d1 =
                base > 0 ? static_cast<double>(kept) / static_cast<double>(base)
                         : 0.0;
        }
    } else {
        m_last_error = retention.Err().ToString();
    }
    return stats;
}

std::vector<Dao::DailyStat> Dao::GetDailyStats(int days) {
    std::vector<DailyStat> out;
    if (days <= 0) {
        days = 7;
    }
    if (days > 30) {
        days = 30;
    }
    auto result = m_db.raw()->Query(
        "WITH RECURSIVE d(day, i) AS ("
        " SELECT date('now', ?), 0"
        " UNION ALL SELECT date(day, '+1 day'), i + 1 FROM d WHERE i + 1 < ?),"
        " activity(user_id, at, kind) AS ("
        " SELECT user_id, ts, event FROM analytics_events WHERE user_id > 0"
        " UNION ALL SELECT user_id, created_at, 'like' FROM likes"
        " UNION ALL SELECT user_id, created_at, 'comment' FROM comments"
        " UNION ALL SELECT user_id, created_at, 'favorite' FROM favorites)"
        " SELECT d.day,"
        " (SELECT COUNT(DISTINCT user_id) FROM activity "
        "  WHERE date(at,'unixepoch') = d.day),"
        " (SELECT COUNT(*) FROM analytics_events WHERE event = 'play' "
        "  AND date(ts,'unixepoch') = d.day),"
        " (SELECT COUNT(*) FROM activity WHERE kind IN "
        "  ('like','comment','favorite','share') "
        "  AND date(at,'unixepoch') = d.day)"
        " FROM d ORDER BY d.day",
        "-" + std::to_string(days - 1) + " day", static_cast<std::int64_t>(days));
    if (!result) {
        m_last_error = result.Err().ToString();
        return out;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        DailyStat stat;
        stat.date = rows.Text(0);
        stat.dau = rows.Int64(1);
        stat.plays = rows.Int64(2);
        stat.interactions = rows.Int64(3);
        out.push_back(std::move(stat));
    }
    return out;
}

bool Dao::AddAuditLog(std::int64_t actor_id, std::string_view action,
                      std::string_view target_type, std::int64_t target_id,
                      std::string_view detail) {
    auto result = m_db.raw()->Exec(
        "INSERT INTO audit_logs(actor_id, action, target_type, target_id, detail, "
        "created_at) VALUES(?, ?, ?, ?, ?, strftime('%s','now'))",
        actor_id, std::string(action), std::string(target_type), target_id,
        std::string(detail));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

std::vector<Dao::AuditLog> Dao::ListAuditLogs(int limit, int offset,
                                              std::int64_t* total) {
    std::vector<AuditLog> logs;
    auto count = m_db.raw()->Query("SELECT COUNT(*) FROM audit_logs");
    if (!count) {
        m_last_error = count.Err().ToString();
        return logs;
    }
    {
        auto count_rows = std::move(count).Value();
        if (total != nullptr) {
            *total = count_rows.Next() ? count_rows.Int64(0) : 0;
        }
    }
    auto result = m_db.raw()->Query(
        "SELECT a.id, a.actor_id, COALESCE(u.nickname, ''), a.action, "
        "a.target_type, a.target_id, a.detail, a.created_at "
        "FROM audit_logs a LEFT JOIN users u ON u.id = a.actor_id "
        "ORDER BY a.id DESC LIMIT ? OFFSET ?",
        static_cast<std::int64_t>(limit), static_cast<std::int64_t>(offset));
    if (!result) {
        m_last_error = result.Err().ToString();
        return logs;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        AuditLog log;
        log.id = rows.Int64(0);
        log.actor_id = rows.Int64(1);
        log.actor_name = rows.Text(2);
        log.action = rows.Text(3);
        log.target_type = rows.Text(4);
        log.target_id = rows.Int64(5);
        log.detail = rows.Text(6);
        log.created_at = rows.Int64(7);
        logs.push_back(std::move(log));
    }
    return logs;
}

/// @brief F2：有效播放计数原子 +1（与点赞计数同一写法），返回累加后的值。
std::int64_t Dao::IncrementPlayCount(std::int64_t video_id) {
    if (video_id <= 0) {
        m_last_error = "invalid_video";
        return 0;
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET play_count = play_count + 1 WHERE id = ?", video_id);
    if (!updated) {
        m_last_error = updated.Err().ToString();
        return 0;
    }
    auto result = m_db.raw()->Query(
        "SELECT play_count FROM videos WHERE id = ?", video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        m_last_error = "video_not_found";
        return 0;
    }
    return rows.Int64(0);
}

bool Dao::AddEvent(std::int64_t user_id, std::string_view event_name,
                   std::string_view target, std::int64_t ts) {
    if (event_name.empty() || event_name.size() > 64) {
        m_last_error = "invalid_event";
        return false;
    }
    const std::int64_t stamp = ts > 0 ? ts : 0;
    auto result = m_db.raw()->Exec(
        "INSERT INTO analytics_events(user_id, event, target, ts, created_at) "
        "VALUES(?, ?, ?, CASE WHEN ? > 0 THEN ? ELSE strftime('%s','now') END, "
        "strftime('%s','now'))",
        user_id, std::string(event_name), std::string(target), stamp, stamp);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

/* ---------------- 视频弹幕（H45） ---------------- */

namespace {

// danmaku 表懒建标记：schema.sql 已含该表；这里兜住「旧 schema 文件 + 旧库」
// 的首次读写路径（与 EnsureLiveHideSchema 同一模式）。进程内建一次即可。
std::mutex g_danmaku_schema_mutex;
bool g_danmaku_schema_ready = false;

const char* kDanmakuSchema[] = {
    "CREATE TABLE IF NOT EXISTS danmaku("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " video_id INTEGER NOT NULL REFERENCES videos(id) ON DELETE CASCADE,"
    " user_id INTEGER NOT NULL REFERENCES users(id),"
    " content TEXT NOT NULL,"
    " time_ms INTEGER NOT NULL,"
    " color TEXT NOT NULL DEFAULT '#ffffff',"
    " created_at INTEGER NOT NULL)",
    "CREATE INDEX IF NOT EXISTS idx_danmaku_video ON danmaku(video_id, id)",
};

}  // namespace

bool Dao::EnsureDanmakuSchema(std::string* error) {
    std::lock_guard<std::mutex> lock(g_danmaku_schema_mutex);
    if (g_danmaku_schema_ready) {
        return true;
    }
    for (const char* sql : kDanmakuSchema) {
        auto result = m_db.raw()->Exec(sql);
        if (!result) {
            m_last_error = result.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    g_danmaku_schema_ready = true;
    return true;
}

std::vector<Danmaku> Dao::ListDanmaku(std::int64_t video_id,
                                      std::int64_t after_id, int limit) {
    std::vector<Danmaku> items;
    if (!EnsureDanmakuSchema(nullptr)) {
        return items;
    }
    if (limit <= 0) {
        limit = 100;
    }
    auto result = m_db.raw()->Query(
        "SELECT d.id, d.video_id, d.user_id, COALESCE(u.nickname, ''), "
        "d.content, d.time_ms, d.color, d.created_at "
        "FROM danmaku d LEFT JOIN users u ON u.id = d.user_id "
        "WHERE d.video_id = ? AND d.id > ? ORDER BY d.id ASC LIMIT ?",
        video_id, after_id, static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return items;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Danmaku item;
        item.id = rows.Int64(0);
        item.video_id = rows.Int64(1);
        item.user_id = rows.Int64(2);
        item.nickname = rows.Text(3);
        item.content = rows.Text(4);
        item.time_ms = rows.Int64(5);
        item.color = rows.Text(6);
        item.created_at = rows.Int64(7);
        items.push_back(std::move(item));
    }
    return items;
}

std::optional<Danmaku> Dao::AddDanmaku(std::int64_t video_id,
                                       std::int64_t user_id,
                                       std::string_view content,
                                       std::int64_t time_ms,
                                       std::string_view color,
                                       std::string* error) {
    if (!EnsureDanmakuSchema(nullptr)) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    {
        // 先查视频：仅靠外键失败无法区分「视频不存在」和「数据库故障」。
        auto video = m_db.raw()->Query("SELECT 1 FROM videos WHERE id = ?",
                                       video_id);
        if (!video) {
            m_last_error = video.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return std::nullopt;
        }
        auto rows = std::move(video).Value();
        if (!rows.Next()) {
            if (error != nullptr) {
                *error = "video_not_found";
            }
            return std::nullopt;
        }
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO danmaku(video_id, user_id, content, time_ms, color, "
        "created_at) VALUES(?, ?, ?, ?, ?, strftime('%s','now'))",
        video_id, user_id, std::string(content), time_ms, std::string(color));
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    const std::int64_t id = m_db.raw()->LastInsertRowId();
    auto back = m_db.raw()->Query(
        "SELECT d.id, d.video_id, d.user_id, COALESCE(u.nickname, ''), "
        "d.content, d.time_ms, d.color, d.created_at "
        "FROM danmaku d LEFT JOIN users u ON u.id = d.user_id WHERE d.id = ?",
        id);
    if (!back) {
        m_last_error = back.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    auto rows = std::move(back).Value();
    if (!rows.Next()) {
        if (error != nullptr) {
            *error = "danmaku_not_found";
        }
        return std::nullopt;
    }
    Danmaku item;
    item.id = rows.Int64(0);
    item.video_id = rows.Int64(1);
    item.user_id = rows.Int64(2);
    item.nickname = rows.Text(3);
    item.content = rows.Text(4);
    item.time_ms = rows.Int64(5);
    item.color = rows.Text(6);
    item.created_at = rows.Int64(7);
    return item;
}

/* ---------------- 视频合集（H48） ---------------- */

namespace {

// collections / collection_videos 懒建标记：schema.sql 已含两张表；这里兜住
// 「旧 schema 文件 + 旧库」的首次读写路径（与 EnsureDanmakuSchema 同一模式）。
std::mutex g_collections_schema_mutex;
bool g_collections_schema_ready = false;

const char* kCollectionsSchema[] = {
    "CREATE TABLE IF NOT EXISTS collections("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " user_id INTEGER NOT NULL REFERENCES users(id),"
    " title TEXT NOT NULL,"
    " description TEXT NOT NULL DEFAULT '',"
    " cover TEXT,"
    " created_at INTEGER NOT NULL,"
    " updated_at INTEGER NOT NULL)",
    "CREATE INDEX IF NOT EXISTS idx_collections_user"
    " ON collections(user_id, created_at)",
    "CREATE TABLE IF NOT EXISTS collection_videos("
    " collection_id INTEGER NOT NULL REFERENCES collections(id) ON DELETE CASCADE,"
    " video_id INTEGER NOT NULL REFERENCES videos(id) ON DELETE CASCADE,"
    " position INTEGER NOT NULL,"
    " added_at INTEGER NOT NULL,"
    " PRIMARY KEY (collection_id, video_id))",
    "CREATE INDEX IF NOT EXISTS idx_collection_videos_pos"
    " ON collection_videos(collection_id, position)",
};

Collection ReadCollection(const storage::Rows& row) {
    Collection item;
    item.id = row.Int64(0);
    item.user_id = row.Int64(1);
    item.title = row.Text(2);
    item.description = row.Text(3);
    item.cover = row.Text(4);
    item.video_count = row.Int64(5);
    item.created_at = row.Int64(6);
    item.updated_at = row.Int64(7);
    return item;
}

/// @brief 合集内视频对 viewer 的可见性条件，与 handler 的 VideoVisibleToViewer 等价：
///        owner（视频作者）看全部；他人/游客只看 published 且未下架，并且
///        public 或「followers 档 + 已关注作者」。片段含 2 个 ?（viewer 各一次）。
std::string CollectionVideoVisible() {
    return "(v.author_id = ? OR (v.status = 'published' AND v.taken_down = 0"
           " AND (v.visibility = 'public' OR (v.visibility = 'followers'"
           " AND EXISTS(SELECT 1 FROM follows f WHERE f.follower_id = ?"
           " AND f.followee_id = v.author_id)))))";
}

/// @brief 合集查询的公共 SELECT：cover 为空回退第一个**查看者可见**视频封面；
///        video_count 与详情 videos 同口径（只数查看者可见的视频）。
std::string CollectionSelectForViewer() {
    const std::string visible = CollectionVideoVisible();
    return "SELECT c.id, c.user_id, c.title, c.description,"
           " COALESCE(NULLIF(c.cover, ''), ("
           "   SELECT v.cover_path FROM collection_videos cv"
           "   JOIN videos v ON v.id = cv.video_id"
           "   WHERE cv.collection_id = c.id AND " + visible +
           "   ORDER BY cv.position ASC, cv.added_at ASC LIMIT 1), ''),"
           " (SELECT COUNT(*) FROM collection_videos cv"
           "  JOIN videos v ON v.id = cv.video_id"
           "  WHERE cv.collection_id = c.id AND " + visible + "),"
           " c.created_at, c.updated_at"
           " FROM collections c";
}

}  // namespace

bool Dao::EnsureCollectionsSchema(std::string* error) {
    std::lock_guard<std::mutex> lock(g_collections_schema_mutex);
    if (g_collections_schema_ready) {
        return true;
    }
    for (const char* sql : kCollectionsSchema) {
        auto result = m_db.raw()->Exec(sql);
        if (!result) {
            m_last_error = result.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    g_collections_schema_ready = true;
    return true;
}

std::vector<Collection> Dao::ListCollections(std::int64_t user_id,
                                             std::int64_t viewer_id) {
    std::vector<Collection> items;
    if (!EnsureCollectionsSchema(nullptr)) {
        return items;
    }
    const std::string sql = CollectionSelectForViewer() +
                            " WHERE c.user_id = ?"
                            " ORDER BY c.created_at DESC, c.id DESC";
    auto result = m_db.raw()->Query(sql, viewer_id, viewer_id, viewer_id,
                                    viewer_id, user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return items;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        items.push_back(ReadCollection(rows));
    }
    return items;
}

std::optional<Collection> Dao::GetCollection(std::int64_t collection_id,
                                             std::int64_t viewer_id) {
    if (!EnsureCollectionsSchema(nullptr)) {
        return std::nullopt;
    }
    const std::string sql = CollectionSelectForViewer() + " WHERE c.id = ?";
    auto result = m_db.raw()->Query(sql, viewer_id, viewer_id, viewer_id,
                                    viewer_id, collection_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return ReadCollection(rows);
}

std::optional<Collection> Dao::CreateCollection(std::int64_t user_id,
                                                std::string_view title,
                                                std::string_view description,
                                                std::string* error) {
    if (!EnsureCollectionsSchema(nullptr)) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO collections(user_id, title, description, cover,"
        " created_at, updated_at) VALUES(?, ?, ?, NULL,"
        " strftime('%s','now'), strftime('%s','now'))",
        user_id, std::string(title), std::string(description));
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    return GetCollection(m_db.raw()->LastInsertRowId(), user_id);
}

bool Dao::AddCollectionVideo(std::int64_t collection_id, std::int64_t video_id,
                             std::int64_t viewer_id, bool* added,
                             std::string* error) {
    if (added != nullptr) {
        *added = false;
    }
    if (!EnsureCollectionsSchema(nullptr)) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    {
        auto found = m_db.raw()->Query("SELECT 1 FROM collections WHERE id = ?",
                                       collection_id);
        if (!found) {
            m_last_error = found.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
        auto rows = std::move(found).Value();
        if (!rows.Next()) {
            m_last_error = "collection_not_found";
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    {
        // H56 P2-1：合集是公开陈列，加入前按「合集 owner 视角」校验可见性：
        // 他人私密/已删/下架/未关注作者的 followers 档一律 video_not_found；
        // 作者可加自己的 private，但仍须 published 且未下架（P2 展示口径）。
        auto found = m_db.raw()->Query(
            "SELECT 1 FROM videos v WHERE v.id = ?"
            " AND v.status = 'published' AND v.taken_down = 0"
            " AND (v.author_id = ? OR v.visibility = 'public'"
            " OR (v.visibility = 'followers' AND EXISTS("
            " SELECT 1 FROM follows f WHERE f.follower_id = ?"
            " AND f.followee_id = v.author_id)))",
            video_id, viewer_id, viewer_id);
        if (!found) {
            m_last_error = found.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
        auto rows = std::move(found).Value();
        if (!rows.Next()) {
            m_last_error = "video_not_found";
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    // PK(collection_id, video_id) + INSERT OR IGNORE = 去重；position 取 MAX+1 追加。
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO collection_videos(collection_id, video_id,"
        " position, added_at) VALUES(?, ?,"
        " (SELECT COALESCE(MAX(position), 0) + 1 FROM collection_videos"
        "  WHERE collection_id = ?), strftime('%s','now'))",
        collection_id, video_id, collection_id);
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    const bool did_add = inserted.Value().changes > 0;
    if (did_add) {
        auto touched = m_db.raw()->Exec(
            "UPDATE collections SET updated_at = strftime('%s','now')"
            " WHERE id = ?",
            collection_id);
        if (!touched) {
            m_last_error = touched.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    if (added != nullptr) {
        *added = did_add;
    }
    return true;
}

bool Dao::RemoveCollectionVideo(std::int64_t collection_id,
                                std::int64_t video_id, bool* removed,
                                std::string* error) {
    if (removed != nullptr) {
        *removed = false;
    }
    if (!EnsureCollectionsSchema(nullptr)) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto deleted = m_db.raw()->Exec(
        "DELETE FROM collection_videos WHERE collection_id = ? AND video_id = ?",
        collection_id, video_id);
    if (!deleted) {
        m_last_error = deleted.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    const bool did_remove = deleted.Value().changes > 0;
    if (did_remove) {
        auto touched = m_db.raw()->Exec(
            "UPDATE collections SET updated_at = strftime('%s','now')"
            " WHERE id = ?",
            collection_id);
        if (!touched) {
            m_last_error = touched.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    if (removed != nullptr) {
        *removed = did_remove;
    }
    return true;
}

std::vector<Video> Dao::ListCollectionVideos(std::int64_t collection_id,
                                             std::int64_t viewer_id) {
    std::vector<Video> videos;
    if (!EnsureCollectionsSchema(nullptr)) {
        return videos;
    }
    const std::string sql =
        std::string("SELECT ") + kVideoColumns +
        " FROM collection_videos cv JOIN videos v ON v.id = cv.video_id"
        " JOIN users u ON u.id = v.author_id"
        " WHERE cv.collection_id = ? AND " + CollectionVideoVisible() +
        " ORDER BY cv.position ASC, cv.added_at ASC";
    auto result = m_db.raw()->Query(sql, collection_id, viewer_id, viewer_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

bool Dao::DeleteCollection(std::int64_t collection_id, std::int64_t user_id,
                           bool* deleted, std::string* error) {
    if (deleted != nullptr) {
        *deleted = false;
    }
    if (!EnsureCollectionsSchema(nullptr)) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    {
        auto found = m_db.raw()->Query(
            "SELECT user_id FROM collections WHERE id = ?", collection_id);
        if (!found) {
            m_last_error = found.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
        auto rows = std::move(found).Value();
        if (!rows.Next()) {
            m_last_error = "collection_not_found";
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
        if (rows.Int64(0) != user_id) {
            m_last_error = "forbidden";
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    // 成员行显式先删：不依赖连接池每个连接是否都开了 foreign_keys；
    // 结果与 ON DELETE CASCADE 一致，对未开外键的旧库也成立。
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        if (error != nullptr) {
            *error = begin.ToString();
        }
        return false;
    }
    auto cleared = m_db.raw()->Exec(
        "DELETE FROM collection_videos WHERE collection_id = ?", collection_id);
    if (!cleared) {
        transaction.Rollback();
        m_last_error = cleared.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto removed = m_db.raw()->Exec(
        "DELETE FROM collections WHERE id = ?", collection_id);
    if (!removed) {
        transaction.Rollback();
        m_last_error = removed.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    if (deleted != nullptr) {
        *deleted = true;
    }
    return true;
}

}  // namespace douyin
