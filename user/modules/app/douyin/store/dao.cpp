#include "store/dao.h"

#include <utility>

namespace douyin {

namespace storage = go2cpp::storage;

namespace {

constexpr const char* kUserColumns =
    "id, username, nickname, avatar_path, bio, created_at, status";

constexpr const char* kVideoColumns =
    "v.id, v.author_id, u.nickname, v.title, v.description, v.video_path, "
    "v.cover_path, v.duration_ms, v.width, v.height, v.audio_codec, v.has_audio, "
    "v.status, v.like_count, v.comment_count, v.favorite_count, v.share_count, "
    "v.play_count, v.created_at";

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
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id" +
                            (before_id > 0 ? " WHERE v.id < ?" : "") +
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

std::vector<Video> Dao::ListFeed(int limit, std::int64_t before_id) {
    std::vector<Video> videos;
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id"
                            " WHERE v.status = 'published'" +
                            (before_id > 0 ? " AND v.id < ?" : "") +
                            " ORDER BY v.created_at DESC, v.id DESC LIMIT ?";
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

std::optional<Video> Dao::GetVideo(std::int64_t id) {
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM videos v JOIN users u ON u.id = v.author_id"
                            " WHERE v.id = ?";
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

std::vector<Comment> Dao::ListComments(std::int64_t video_id, int limit) {
    std::vector<Comment> comments;
    auto result = m_db.raw()->Query(
        "SELECT c.id, c.video_id, c.user_id, u.nickname, COALESCE(c.parent_id, 0), "
        "c.content, c.like_count, c.created_at, COALESCE(pu.nickname, ''), "
        "COALESCE(CASE WHEN length(p.content) > 20 THEN "
        "substr(p.content, 1, 20) || '…' ELSE p.content END, '') "
        "FROM comments c JOIN users u ON u.id = c.user_id "
        "LEFT JOIN comments p ON p.id = c.parent_id "
        "LEFT JOIN users pu ON pu.id = p.user_id WHERE c.video_id = ? "
        "ORDER BY c.created_at ASC, c.id ASC LIMIT ?",
        video_id, static_cast<std::int64_t>(limit));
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
        comments.push_back(std::move(comment));
    }
    return comments;
}

bool Dao::AddLike(std::int64_t user_id, std::int64_t video_id) {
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
    return true;
}

bool Dao::AddFollow(std::int64_t follower_id, std::int64_t followee_id) {
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO follows(follower_id, followee_id, created_at) "
        "VALUES(?, ?, strftime('%s','now'))",
        follower_id, followee_id);
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        return false;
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

NotificationPage Dao::ListNotifications(std::int64_t user_id, int limit,
                                        std::int64_t before_id) {
    NotificationPage page;
    const std::string sql =
        "SELECT id, type, content, is_read, created_at FROM notifications "
        "WHERE user_id = ?" + std::string(before_id > 0 ? " AND id < ?" : "") +
        " ORDER BY created_at DESC, id DESC LIMIT ?";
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

}  // namespace douyin
