// Go2Cpp 抖音 —— 本轮新增 DAO 实现（账号/上传/评论/收藏/通知已读）。
//
// 与 store/dao.cpp 的只读查询分离：
//   * 写路径全部走显式事务（storage::Transaction），失败 Rollback；
//   * 计数更新与明细写入在同一事务，避免「评论成功但计数没加」；
//   * 幂等：收藏 INSERT OR IGNORE、评论 60 s 去重、上传幂等键表；
//   * SQL 全部参数化，禁止拼接用户输入（S9.3）。
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "store/dao.h"

namespace douyin {

namespace storage = go2cpp::storage;

namespace {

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

Comment ReadComment(const storage::Rows& row) {
    Comment comment;
    comment.id = row.Int64(0);
    comment.video_id = row.Int64(1);
    comment.user_id = row.Int64(2);
    comment.user_nickname = row.Text(3);
    comment.parent_id = row.Int64(4);
    comment.content = row.Text(5);
    comment.like_count = row.Int64(6);
    comment.created_at = row.Int64(7);
    comment.parent_user = row.Text(8);
    comment.parent_content_preview = row.Text(9);
    return comment;
}

}  // namespace

bool Dao::GetAccount(std::string_view account, User* user, std::string* password_hash) {
    auto result = m_db.raw()->Query(
        "SELECT id, username, nickname, avatar_path, bio, created_at, status, "
        "password_hash FROM users WHERE username = ?",
        std::string(account));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return false;
    }
    if (user != nullptr) {
        *user = ReadUser(rows);
    }
    if (password_hash != nullptr) {
        *password_hash = rows.Text(7);
    }
    return true;
}

std::int64_t Dao::CreateUser(std::string_view username, std::string_view nickname,
                             std::string_view password_hash, std::string* error) {
    auto result = m_db.raw()->Exec(
        "INSERT INTO users(username, nickname, password_hash, avatar_path, bio, "
        "created_at, status) VALUES(?, ?, ?, '', '', strftime('%s','now'), 'active')",
        std::string(username), std::string(nickname), std::string(password_hash));
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return 0;
    }
    const std::int64_t id = m_db.raw()->LastInsertRowId();
    if (id <= 0) {
        if (error != nullptr) {
            *error = "insert 未返回 rowid";
        }
        return 0;
    }
    return id;
}

bool Dao::NicknameExists(std::string_view nickname, std::int64_t exclude_user_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM users WHERE nickname = ? AND id <> ?",
        std::string(nickname), exclude_user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return true;  // 查询失败按「已占用」处理，避免重名写入。
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

bool Dao::UpdateProfile(std::int64_t user_id, std::string_view nickname,
                        std::string_view avatar_path, std::string_view bio,
                        std::string* error) {
    auto result = m_db.raw()->Exec(
        "UPDATE users SET nickname = ?, avatar_path = ?, bio = ? WHERE id = ?",
        std::string(nickname), std::string(avatar_path), std::string(bio), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return result.Value().changes > 0;
}

std::optional<std::int64_t> Dao::FindIdempotentVideo(std::string_view scope,
                                                     std::string_view key,
                                                     std::int64_t user_id) {
    auto result = m_db.raw()->Query(
        "SELECT video_id FROM idempotency_keys WHERE scope = ? AND key = ? AND user_id = ?",
        std::string(scope), std::string(key), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return rows.Int64(0);
}

bool Dao::SaveIdempotent(std::string_view scope, std::string_view key,
                         std::int64_t user_id, std::int64_t video_id) {
    auto result = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO idempotency_keys(scope, key, user_id, video_id, created_at) "
        "VALUES(?, ?, ?, ?, strftime('%s','now'))",
        std::string(scope), std::string(key), user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

std::optional<Video> Dao::CreateVideo(const NewVideo& input, std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Video>{};
    };
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO videos(author_id, title, description, video_path, cover_path, "
        "duration_ms, width, height, video_codec, audio_codec, has_audio, status, "
        "created_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, 'h264', ?, ?, ?, "
        "strftime('%s','now'))",
        input.author_id, input.title, input.description, input.video_path,
        input.cover_path, input.duration_ms, static_cast<std::int64_t>(input.width),
        static_cast<std::int64_t>(input.height), input.audio_codec,
        input.has_audio ? 1 : 0, input.status);
    if (!inserted) {
        transaction.Rollback();
        return fail(inserted.Err().ToString());
    }
    const std::int64_t video_id = m_db.raw()->LastInsertRowId();
    if (video_id <= 0) {
        transaction.Rollback();
        return fail("insert 未返回视频 id");
    }
    for (const auto& tag : input.tags) {
        if (tag.empty()) {
            continue;
        }
        auto tag_insert = m_db.raw()->Exec(
            "INSERT INTO tags(name, video_count, created_at) "
            "VALUES(?, 0, strftime('%s','now')) ON CONFLICT(name) DO NOTHING",
            tag);
        if (!tag_insert) {
            transaction.Rollback();
            return fail(tag_insert.Err().ToString());
        }
        auto tag_query = m_db.raw()->Query("SELECT id FROM tags WHERE name = ?", tag);
        if (!tag_query) {
            transaction.Rollback();
            return fail(tag_query.Err().ToString());
        }
        auto tag_rows = std::move(tag_query).Value();
        if (!tag_rows.Next()) {
            transaction.Rollback();
            return fail("标签写入后查不到: " + tag);
        }
        const std::int64_t tag_id = tag_rows.Int64(0);
        auto link = m_db.raw()->Exec(
            "INSERT OR IGNORE INTO video_tags(video_id, tag_id) VALUES(?, ?)",
            video_id, tag_id);
        if (!link) {
            transaction.Rollback();
            return fail(link.Err().ToString());
        }
        auto recount = m_db.raw()->Exec(
            "UPDATE tags SET video_count = (SELECT COUNT(*) FROM video_tags "
            "WHERE tag_id = ?) WHERE id = ?",
            tag_id, tag_id);
        if (!recount) {
            transaction.Rollback();
            return fail(recount.Err().ToString());
        }
    }
    auto upload = m_db.raw()->Exec(
        "INSERT OR REPLACE INTO video_uploads(video_id, original_path, transcode_status, "
        "transcode_error, created_at) VALUES(?, ?, ?, '', strftime('%s','now'))",
        video_id, input.original_path.empty() ? input.video_path : input.original_path,
        input.transcode_status);
    if (!upload) {
        transaction.Rollback();
        return fail(upload.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return GetVideo(video_id);
}

std::optional<Video> Dao::PublishVideo(std::int64_t video_id, std::int64_t author_id,
                                       std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Video>{};
    };
    auto current = m_db.raw()->Query(
        "SELECT author_id, status FROM videos WHERE id = ?", video_id);
    if (!current) {
        return fail(current.Err().ToString());
    }
    auto rows = std::move(current).Value();
    if (!rows.Next()) {
        return fail("video_not_found");
    }
    if (rows.Int64(0) != author_id) {
        return fail("forbidden");
    }
    const std::string status = rows.Text(1);
    if (status != "draft" && status != "reviewing") {
        return fail("invalid_state:" + status);
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET status = 'published' WHERE id = ? AND author_id = ?",
        video_id, author_id);
    if (!updated) {
        transaction.Rollback();
        return fail(updated.Err().ToString());
    }
    auto notify = m_db.raw()->Exec(
        "INSERT INTO notifications(user_id, type, actor_id, video_id, content, is_read, "
        "created_at) VALUES(?, 'review', NULL, ?, '你的视频已通过审核并发布', 0, "
        "strftime('%s','now'))",
        author_id, video_id);
    if (!notify) {
        transaction.Rollback();
        return fail(notify.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return GetVideo(video_id);
}

bool Dao::VideoExists(std::int64_t video_id) {
    auto result = m_db.raw()->Query("SELECT 1 FROM videos WHERE id = ?", video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::optional<Comment> Dao::GetComment(std::int64_t comment_id) {
    auto result = m_db.raw()->Query(
        "SELECT c.id, c.video_id, c.user_id, u.nickname, COALESCE(c.parent_id, 0), "
        "c.content, c.like_count, c.created_at, COALESCE(pu.nickname, ''), "
        "COALESCE(CASE WHEN length(p.content) > 20 THEN "
        "substr(p.content, 1, 20) || '…' ELSE p.content END, '') "
        "FROM comments c JOIN users u ON u.id = c.user_id "
        "LEFT JOIN comments p ON p.id = c.parent_id "
        "LEFT JOIN users pu ON pu.id = p.user_id WHERE c.id = ?",
        comment_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return ReadComment(rows);
}

std::optional<Comment> Dao::FindRecentComment(std::int64_t video_id, std::int64_t user_id,
                                              std::string_view content,
                                              int within_seconds) {
    auto result = m_db.raw()->Query(
        "SELECT id FROM comments WHERE video_id = ? AND user_id = ? AND content = ? "
        "AND created_at >= strftime('%s','now') - ? ORDER BY id DESC LIMIT 1",
        video_id, user_id, std::string(content),
        static_cast<std::int64_t>(within_seconds));
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return GetComment(rows.Int64(0));
}

std::optional<Comment> Dao::AddComment(std::int64_t video_id, std::int64_t user_id,
                                       std::int64_t parent_id, std::string_view content,
                                       std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Comment>{};
    };
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto video = m_db.raw()->Query("SELECT author_id FROM videos WHERE id = ?", video_id);
    if (!video) {
        transaction.Rollback();
        return fail(video.Err().ToString());
    }
    auto video_rows = std::move(video).Value();
    if (!video_rows.Next()) {
        transaction.Rollback();
        return fail("video_not_found");
    }
    const std::int64_t author_id = video_rows.Int64(0);
    if (parent_id > 0) {
        auto parent = m_db.raw()->Query(
            "SELECT video_id FROM comments WHERE id = ?", parent_id);
        if (!parent) {
            transaction.Rollback();
            return fail(parent.Err().ToString());
        }
        auto parent_rows = std::move(parent).Value();
        if (!parent_rows.Next()) {
            transaction.Rollback();
            return fail("parent_comment_not_found");
        }
        if (parent_rows.Int64(0) != video_id) {
            transaction.Rollback();
            return fail("parent_comment_video_mismatch");
        }
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO comments(video_id, user_id, parent_id, content, like_count, "
        "created_at) VALUES(?, ?, NULLIF(?, 0), ?, 0, strftime('%s','now'))",
        video_id, user_id, parent_id, std::string(content));
    if (!inserted) {
        transaction.Rollback();
        return fail(inserted.Err().ToString());
    }
    const std::int64_t comment_id = m_db.raw()->LastInsertRowId();
    auto counter = m_db.raw()->Exec(
        "UPDATE videos SET comment_count = comment_count + 1 WHERE id = ?", video_id);
    if (!counter) {
        transaction.Rollback();
        return fail(counter.Err().ToString());
    }
    std::string nickname;
    auto actor = m_db.raw()->Query("SELECT nickname FROM users WHERE id = ?", user_id);
    if (actor) {
        auto actor_rows = std::move(actor).Value();
        if (actor_rows.Next()) {
            nickname = actor_rows.Text(0);
        }
    }
    const char* type = parent_id > 0 ? "reply" : "comment";
    auto notify = m_db.raw()->Exec(
        "INSERT INTO notifications(user_id, type, actor_id, video_id, content, is_read, "
        "created_at) VALUES(?, ?, ?, ?, ?, 0, strftime('%s','now'))",
        author_id, std::string(type), user_id, video_id,
        nickname + (parent_id > 0 ? " 回复了你的评论" : " 评论了你的视频"));
    if (!notify) {
        transaction.Rollback();
        return fail(notify.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return GetComment(comment_id);
}

bool Dao::AddFavorite(std::int64_t user_id, std::int64_t video_id, bool* created,
                      std::string* error) {
    if (created != nullptr) {
        *created = false;
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto video = m_db.raw()->Query("SELECT author_id FROM videos WHERE id = ?", video_id);
    if (!video) {
        transaction.Rollback();
        return false;
    }
    auto video_rows = std::move(video).Value();
    if (!video_rows.Next()) {
        transaction.Rollback();
        m_last_error = "video_not_found";
        return false;
    }
    const std::int64_t author_id = video_rows.Int64(0);
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO favorites(user_id, video_id, folder, created_at) "
        "VALUES(?, ?, '默认收藏夹', strftime('%s','now'))",
        user_id, video_id);
    if (!inserted) {
        transaction.Rollback();
        m_last_error = inserted.Err().ToString();
        return false;
    }
    const bool did_create = inserted.Value().changes > 0;
    if (did_create) {
        auto counter = m_db.raw()->Exec(
            "UPDATE videos SET favorite_count = MIN(favorite_count + 1, 100000) "
            "WHERE id = ?",
            video_id);
        if (!counter) {
            transaction.Rollback();
            m_last_error = counter.Err().ToString();
            return false;
        }
        if (author_id != user_id) {
            auto notify = m_db.raw()->Exec(
                "INSERT INTO notifications(user_id, type, actor_id, video_id, content, "
                "is_read, created_at) VALUES(?, 'like', ?, ?, '收藏了你的视频', 0, "
                "strftime('%s','now'))",
                author_id, user_id, video_id);
            if (!notify) {
                transaction.Rollback();
                m_last_error = notify.Err().ToString();
                return false;
            }
        }
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        return false;
    }
    if (created != nullptr) {
        *created = did_create;
    }
    return true;
}

bool Dao::RemoveFavorite(std::int64_t user_id, std::int64_t video_id, bool* removed,
                         std::string* error) {
    if (removed != nullptr) {
        *removed = false;
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto deleted = m_db.raw()->Exec(
        "DELETE FROM favorites WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!deleted) {
        transaction.Rollback();
        m_last_error = deleted.Err().ToString();
        return false;
    }
    const bool did_remove = deleted.Value().changes > 0;
    if (did_remove) {
        auto counter = m_db.raw()->Exec(
            "UPDATE videos SET favorite_count = MAX(favorite_count - 1, 0) WHERE id = ?",
            video_id);
        if (!counter) {
            transaction.Rollback();
            m_last_error = counter.Err().ToString();
            return false;
        }
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        return false;
    }
    if (removed != nullptr) {
        *removed = did_remove;
    }
    return true;
}

bool Dao::IsFavorited(std::int64_t user_id, std::int64_t video_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM favorites WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::vector<Video> Dao::ListFavorites(std::int64_t user_id, int limit,
                                      std::int64_t before_id) {
    std::vector<Video> videos;
    const std::string sql =
        std::string("SELECT ") + kVideoColumns +
        " FROM favorites f JOIN videos v ON v.id = f.video_id "
        "JOIN users u ON u.id = v.author_id WHERE f.user_id = ? AND v.status = 'published'" +
        (before_id > 0 ? " AND f.id < ?" : "") + " ORDER BY f.id DESC LIMIT ?";
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, user_id, before_id,
                                          static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, user_id, static_cast<std::int64_t>(limit));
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

bool Dao::MarkNotificationRead(std::int64_t notification_id, std::int64_t user_id) {
    auto result = m_db.raw()->Exec(
        "UPDATE notifications SET is_read = 1 WHERE id = ? AND user_id = ?",
        notification_id, user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

int Dao::MarkAllNotificationsRead(std::int64_t user_id) {
    auto result = m_db.raw()->Exec(
        "UPDATE notifications SET is_read = 1 WHERE user_id = ? AND is_read = 0", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return -1;
    }
    return result.Value().changes;
}

std::int64_t Dao::UnreadNotifications(std::int64_t user_id) {
    auto result = m_db.raw()->Query(
        "SELECT COUNT(*) FROM notifications WHERE user_id = ? AND is_read = 0", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    auto rows = std::move(result).Value();
    return rows.Next() ? rows.Int64(0) : 0;
}

bool Dao::AddNotification(std::int64_t user_id, std::string_view type,
                          std::int64_t actor_id, std::int64_t video_id,
                          std::string_view content) {
    auto result = m_db.raw()->Exec(
        "INSERT INTO notifications(user_id, type, actor_id, video_id, content, is_read, "
        "created_at) VALUES(?, ?, ?, ?, ?, 0, strftime('%s','now'))",
        user_id, std::string(type), actor_id, video_id, std::string(content));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

}  // namespace douyin
